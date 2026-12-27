/* -*- mode: c++; indent-tabs-mode: nil -*- */
/*
    LdapReferrals.cpp

    Qore Programming Language

    Copyright 2026 Qore Technologies, s.r.o.

    This library is free software; you can redistribute it and/or
    modify it under the terms of the GNU Lesser General Public
    License as published by the Free Software Foundation; either
    version 2.1 of the License, or (at your option) any later version.

    This library is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
    Lesser General Public License for more details.

    You should have received a copy of the GNU Lesser General Public
    License along with this library; if not, write to the Free Software
    Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA  02110-1301  USA
*/

#include "openldap-module.h"
#include "LdapReferrals.h"

#include <errno.h>
#include <netinet/in.h>
#include <poll.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>

#include <algorithm>
#include <climits>
#include <new>

// not on macOS, where SIGPIPE is blocked as in all of Qore
#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

// the largest answer to a STARTTLS request that is read
static constexpr size_t MAX_ANSWER = 65536;

int QoreLdapReferrals::init(LDAP* ld, bool n_secure, int n_timeout_ms) {
    clear();
    secure = n_secure;
    timeout_ms = n_timeout_ms;
    if (secure) {
        // for every connection from now on
        int hard = LDAP_OPT_X_TLS_HARD;
        if (ldap_set_option(ld, LDAP_OPT_X_TLS, &hard)) {
            return -1;
        }
    }
    if (ldap_set_option(ld, LDAP_OPT_CONNECT_CB, &callbacks) || ldap_set_urllist_proc(ld, opened, this)
        || ldap_set_nextref_proc(ld, next, this)) {
        return -1;
    }
    return 0;
}

int QoreLdapReferrals::check(ExceptionSink* xsink) {
    int rc = 0;
    if (!refusal.err.empty()) {
        xsink->raiseException(refusal.err.c_str(), "%s", refusal.desc.c_str());
        rc = -1;
    } else if (no_memory) {
        xsink->raiseException("LDAP-ERROR", "cannot follow a referral: out of memory");
        rc = -1;
    }
    clear();
    return rc;
}

void QoreLdapReferrals::clear() {
    pending = nullptr;
    current.clear();
    refusal = Refusal();
    no_memory = false;
    tls_failed = false;
}

int QoreLdapReferrals::refuse(const char* err, const std::string& desc) {
    // referrals of LDAP v2 have no list of URLs
    Refusal& r = current.empty() ? refusal : current.back();
    if (r.err.empty()) {
        // the text first: a reason without it is none
        r.desc = "cannot follow the referral to " + server + ": " + desc;
        r.err = err;
    }
    return -1;
}

int QoreLdapReferrals::next(LDAP* ld, char*** refsp, int* cntp, void* params) {
    QoreLdapReferrals& self = *static_cast<QoreLdapReferrals*>(params);
    try {
        if (*cntp < 0) {
            // the first URL
            self.current.emplace_back();
            self.current.back().refs = refsp;
        } else {
            // the ones that arrived and were followed in the meantime are done
            while (!self.current.empty() && self.current.back().refs != refsp) {
                self.current.pop_back();
            }
        }
        if (self.tls_failed) {
            self.tls_failed = false;
            char* text = nullptr;
            if (!ldap_get_option(ld, LDAP_OPT_DIAGNOSTIC_MESSAGE, &text) && text) {
                ON_BLOCK_EXIT(ldap_memfree, text);
                if (*text && !self.current.empty()) {
                    self.current.back().desc += std::string(": ") + text;
                }
            }
        }
        if ((*refsp)[*cntp + 1]) {
            ++*cntp;
            return 0;
        }
        // no URL could be used
        if (!self.current.empty()) {
            if (self.refusal.err.empty()) {
                self.refusal = std::move(self.current.back());
            }
            self.current.pop_back();
        }
    } catch (const std::bad_alloc&) {
        self.no_memory = true;
    }
    *cntp = -1;
    return 0;
}

int QoreLdapReferrals::connected(LDAP* ld, Sockbuf* sb, LDAPURLDesc* srv, struct sockaddr* addr,
        struct ldap_conncb* ctx) {
    QoreLdapReferrals& self = *static_cast<QoreLdapReferrals*>(ctx->lc_arg);
    try {
        self.server = std::string(srv->lud_scheme) + "://" + (srv->lud_host ? srv->lud_host : "");
        if (srv->lud_port) {
            self.server += ":" + std::to_string(srv->lud_port);
        }
        if (self.checkAddress(srv, addr)) {
            return -1;
        }
        if (!self.secure) {
            return 0;
        }
        if (strcmp(srv->lud_scheme, "ldaps")) {
            // libldap starts no TLS on a connection over UDP
            if (!strcmp(srv->lud_scheme, "cldap")) {
                return self.refuse("LDAP-ERROR", "TLS cannot be used with this protocol");
            }
            if (self.startTls(sb)) {
                return -1;
            }
            // done: libldap would make the request again for the extension "StartTLS" of a URL
            if (srv->lud_exts) {
                ldap_memvfree(reinterpret_cast<void**>(srv->lud_exts));
                srv->lud_exts = nullptr;
                srv->lud_crit_exts = 0;
            }
        }
        // for the message of a TLS error, see next()
        ldap_set_option(ld, LDAP_OPT_DIAGNOSTIC_MESSAGE, nullptr);
        self.pending = sb;
        return 0;
    } catch (const std::bad_alloc&) {
        self.no_memory = true;
        return -1;
    }
}

int QoreLdapReferrals::opened(LDAP* ld, LDAPURLDesc** urllist, LDAPURLDesc** url, void* params) {
    static_cast<QoreLdapReferrals*>(params)->pending = nullptr;
    return 0;
}

void QoreLdapReferrals::closed(LDAP* ld, Sockbuf* sb, struct ldap_conncb* ctx) {
    QoreLdapReferrals& self = *static_cast<QoreLdapReferrals*>(ctx->lc_arg);
    if (!sb || sb != self.pending) {
        return;
    }
    self.pending = nullptr;
    try {
        // the message of the library cannot be read here, as the options are locked
        self.tls_failed = self.current.empty() || self.current.back().err.empty();
        self.refuse("LDAP-ERROR", "TLS could not be started");
    } catch (const std::bad_alloc&) {
        self.no_memory = true;
    }
}

int QoreLdapReferrals::checkAddress(const LDAPURLDesc* srv, const struct sockaddr* addr) {
    QoreSandboxManagerHelper policy(QoreSandboxManagerHelper::Policy);
    if (!policy) {
        return 0;
    }
    socklen_t len = sizeof(struct sockaddr_un);
    int proto = QSEC_NET_UNIX;
    const char* host = srv->lud_host;
    if (addr->sa_family == AF_INET || addr->sa_family == AF_INET6) {
        len = addr->sa_family == AF_INET ? sizeof(struct sockaddr_in) : sizeof(struct sockaddr_in6);
        proto = strcmp(srv->lud_scheme, "cldap") ? QSEC_NET_TCP : QSEC_NET_UDP;
    } else {
        host = reinterpret_cast<const struct sockaddr_un*>(addr)->sun_path;
    }
    ExceptionSink xsink;
    if (policy->checkNetworkAccess(host, addr, len, proto, &xsink)) {
        return 0;
    }
    std::string err = "NETWORK-ACCESS-DENIED";
    std::string desc;
    QoreValue v = xsink.getExceptionErr();
    if (v.getType() == NT_STRING) {
        err = v.get<const QoreStringNode>()->c_str();
    }
    v = xsink.getExceptionDesc();
    if (v.getType() == NT_STRING) {
        desc = v.get<const QoreStringNode>()->c_str();
    }
    xsink.clear();
    return refuse(err.c_str(), desc);
}

int QoreLdapReferrals::transfer(int fd, char* buf, size_t size, bool write, Clock::time_point end) {
    while (size) {
        int64 left = std::max<int64>(
            std::chrono::duration_cast<std::chrono::milliseconds>(end - Clock::now()).count(), 0);
        struct pollfd pfd = {fd, static_cast<short>(write ? POLLOUT : POLLIN), 0};
        int rc = poll(&pfd, 1, static_cast<int>(std::min<int64>(left, INT_MAX)));
        if (!rc) {
            return refuse("LDAP-ERROR", "timeout waiting for the answer to the STARTTLS request");
        }
        ssize_t bytes = rc;
        if (rc > 0) {
            bytes = write ? send(fd, buf, size, MSG_DONTWAIT | MSG_NOSIGNAL) : recv(fd, buf, size, MSG_DONTWAIT);
        }
        if (bytes < 0) {
            if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) {
                continue;
            }
            return refuse("LDAP-ERROR", std::string("the STARTTLS request failed: ") + strerror(errno));
        }
        if (!bytes) {
            return refuse("LDAP-ERROR", "the server closed the connection after the STARTTLS request");
        }
        buf += bytes;
        size -= bytes;
    }
    return 0;
}

int QoreLdapReferrals::startTls(Sockbuf* sb) {
    // LDAPMessage: messageID 1, ExtendedRequest with the requestName LDAP_EXOP_START_TLS
    static const char request[] = "\x30\x1d\x02\x01\x01\x77\x18\x80\x16" LDAP_EXOP_START_TLS;
    static_assert(sizeof(request) == 9 + 22 + 1, "the lengths in the request are for this OID");

    int fd = -1;
    if (ber_sockbuf_ctrl(sb, LBER_SB_OPT_GET_FD, &fd) != 1 || fd < 0) {
        return refuse("LDAP-ERROR", "the connection has no descriptor");
    }

    Clock::time_point end = Clock::now() + std::chrono::milliseconds(timeout_ms);
    if (transfer(fd, const_cast<char*>(request), sizeof(request) - 1, true, end)) {
        return -1;
    }

    // the answer: the tag, the size in the short or the long form, and the message; nothing after it is read
    std::vector<char> msg(2);
    if (transfer(fd, msg.data(), 2, false, end)) {
        return -1;
    }
    size_t size = static_cast<unsigned char>(msg[1]);
    if (size & 0x80) {
        unsigned char bytes[4];
        size_t count = size & 0x7f;
        size = MAX_ANSWER + 1;
        if (count && count <= sizeof(bytes)) {
            if (transfer(fd, reinterpret_cast<char*>(bytes), count, false, end)) {
                return -1;
            }
            size = 0;
            for (size_t i = 0; i < count; ++i) {
                size = (size << 8) | bytes[i];
                msg.push_back(static_cast<char>(bytes[i]));
            }
        }
    }
    if (msg[0] != 0x30 || size > MAX_ANSWER) {
        return refuse("LDAP-ERROR", "the server did not answer the STARTTLS request with an LDAP message");
    }
    size_t header = msg.size();
    msg.resize(header + size);
    if (transfer(fd, msg.data() + header, size, false, end)) {
        return -1;
    }

    struct berval bv;
    bv.bv_len = msg.size();
    bv.bv_val = msg.data();
    BerElement* ber = ber_init(&bv);
    if (!ber) {
        throw std::bad_alloc();
    }
    ON_BLOCK_EXIT(ber_free, ber, 1);

    ber_int_t id = 0;
    ber_tag_t tag = 0;
    ber_int_t code = LDAP_OTHER;
    struct berval matched, text;
    if (ber_scanf(ber, "{it{emm", &id, &tag, &code, &matched, &text) == LBER_ERROR || id != 1
        || tag != LDAP_RES_EXTENDED) {
        return refuse("LDAP-ERROR", "the server did not answer the STARTTLS request");
    }
    if (code != LDAP_SUCCESS) {
        std::string desc = "the server refused the STARTTLS request with error code " + std::to_string(code) + ": "
            + ldap_err2string(code);
        if (text.bv_len) {
            desc += ": ";
            desc.append(text.bv_val, text.bv_len);
        }
        return refuse("LDAP-ERROR", desc);
    }
    return 0;
}
