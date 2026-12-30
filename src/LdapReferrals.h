/* -*- mode: c++; indent-tabs-mode: nil -*- */
/*
    LdapReferrals.h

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

#ifndef _QORE_LDAPREFERRALS_H

#define _QORE_LDAPREFERRALS_H

#include <ldap.h>

#include <chrono>
#include <string>
#include <vector>

//! the connections that libldap opens to follow referrals, for one session
/** They use the same TLS settings as the first connection: if that one is secure, libldap is told to start TLS on
    every other one as soon as it is connected (LDAP_OPT_X_TLS_HARD), and the callback for new connections makes the
    STARTTLS request before, unless the scheme is ldaps://.  This is done here and not in a rebind function (see
    ldap_set_rebind_proc()), as libldap frees all requests of the session when that one fails, so that an operation
    that waits for the rest of its answer would do so until its timeout.

    libldap ignores a referral that it cannot follow, so the reason is kept here until the operation ends.  It counts
    if no URL of the referral could be used; the URLs of one referral are alternatives.
*/
class QoreLdapReferrals {
public:
    DLLLOCAL QoreLdapReferrals() {
        callbacks.lc_add = connected;
        callbacks.lc_del = closed;
        callbacks.lc_arg = this;
    }

    //! sets the callbacks of a session whose first connection is open
    /** @param ld the session
        @param n_secure if the first connection uses TLS
        @param n_timeout_ms the time limit for the answer to the STARTTLS request
        @param n_sandboxed if the session was opened by sandboxed code
        @param n_sandbox_tls_ready if the per-session sandboxed TLS context has already been created on \a ld

        @return 0 for OK, -1 if an option could not be set
    */
    DLLLOCAL int init(LDAP* ld, bool n_secure, int n_timeout_ms, bool n_sandboxed = false,
        bool n_sandbox_tls_ready = false);

    //! raises an exception if a referral of the operation was refused; to be called when the operation has ended
    /** @return 0 for OK, -1 if an exception was raised
    */
    DLLLOCAL int check(ExceptionSink* xsink);

    //! forgets the state of a session that was closed
    DLLLOCAL void clear();

private:
    typedef std::chrono::steady_clock Clock;

    //! why a referral was not followed
    struct Refusal {
        std::string err;
        std::string desc;
        //! where libldap has the URLs of the referral: tells the ones that are being followed apart
        char*** refs = nullptr;
    };

    // the callbacks have a pointer to this object
    DLLLOCAL QoreLdapReferrals(const QoreLdapReferrals&) = delete;
    DLLLOCAL QoreLdapReferrals& operator=(const QoreLdapReferrals&) = delete;

    //! called with a new connection, before anything is sent on it
    DLLLOCAL static int connected(LDAP* ld, Sockbuf* sb, LDAPURLDesc* srv, struct sockaddr* addr,
        struct ldap_conncb* ctx);
    //! called before a connection is closed; the options of the session are locked
    DLLLOCAL static void closed(LDAP* ld, Sockbuf* sb, struct ldap_conncb* ctx);
    //! called when a connection is open, with TLS if it is used
    DLLLOCAL static int opened(LDAP* ld, LDAPURLDesc** urllist, LDAPURLDesc** url, void* params);
    //! returns the next URL of a referral
    DLLLOCAL static int next(LDAP* ld, char*** refsp, int* cntp, void* params);

    //! checks a new connection with the sandbox policy; returns 0 for OK
    /** An operation is refused before it starts where the network is restricted, see qore_ldap_check_network(); this is
        for a policy that is set while the operation runs
    */
    DLLLOCAL int checkAddress(const LDAPURLDesc* srv, const struct sockaddr* addr);
    //! makes the STARTTLS request (RFC 4511 4.14); returns 0 if the server is ready for TLS
    DLLLOCAL int startTls(Sockbuf* sb);
    //! reads or writes all bytes; returns 0 for OK
    DLLLOCAL int transfer(int fd, char* buf, size_t size, bool write, Clock::time_point end);
    //! keeps the reason why the current URL is not used
    DLLLOCAL int refuse(const char* err, const std::string& desc);

    struct ldap_conncb callbacks;
    bool secure = false;
    bool sandboxed = false;
    bool sandbox_tls_ready = false;
    int timeout_ms = 0;
    //! the connection that TLS is being started on, and the server
    Sockbuf* pending = nullptr;
    std::string server;
    //! the referrals that are being followed, the last one is the current one
    /** One can arrive while libldap logs in to the server of another one.  An entry stays when its referral was
        followed, until the operation ends.
    */
    std::vector<Refusal> current;
    //! the reason for the exception
    Refusal refusal;
    //! TLS could not be started for the current URL, and the message of the library is to be added to the reason
    bool tls_failed = false;
    //! there was no memory for the reason
    bool no_memory = false;
};

//! Configures a per-session TLS context on \a ld without process client certificate or key, copying all global
//! TLS verification/CA/protocol/cipher/CRL settings and reading every option back to verify.
DLLLOCAL int qore_ldap_configure_sandboxed_tls(LDAP* ld, std::string& err_desc);

//! Returns true only when \a uri is non-empty and every whitespace/comma-separated URL begins with ldap:// or
//! ldapi:// (any case) and has no query/extension part ('?').
DLLLOCAL bool qore_ldap_uri_is_plain(const char* uri);

#endif
