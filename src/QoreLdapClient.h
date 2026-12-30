/* -*- mode: c++; indent-tabs-mode: nil -*- */
/*
    QoreLdapClient.h

    Qore Programming Language

    Copyright 2012 - 2026 Qore Technologies, s.r.o.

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

#ifndef _QORE_QORELDAPCLIENT_H

#define _QORE_QORELDAPCLIENT_H

#include <ldap.h>

#include "LdapReferrals.h"

#include <errno.h>
#include <string.h>

#include <climits>
#include <memory>
#include <chrono>
#include <set>
#include <vector>

// default ldap operation timeout in milliseconds
#define QORE_LDAP_DEFAULT_TIMEOUT_MS 60000

// default ldap protocol version
#define QORE_LDAP_DEFAULT_PROTOCOL 3

template<typename T>
DLLLOCAL const T* check_hash_key(ExceptionSink *xsink, const QoreHashNode& h, const char* key, const char* err, const char* hash_name = 0) {
    QoreValue p = h.getKeyValue(key);
    if (p.isNullOrNothing()) {
        if (hash_name)
            xsink->raiseException(err, "no value for '%s' key present in %s", key, hash_name);
        return nullptr;
    }

    if (p.getType() != T::getStaticTypeCode()) {
        xsink->raiseException(err, "'%s' key is not type '%s' but is type '%s'", key, T::getStaticTypeName(), p.getTypeName());
        return nullptr;
    }
    return p.get<const T>();
}

template <typename T>
class LdapListHelper {
protected:
   T* l;
   size_t len;

   DLLLOCAL virtual int addElement(const ConstListIterator& li, ExceptionSink* xsink) = 0;

   DLLLOCAL LdapListHelper() : l(0), len(0) {
   }

   DLLLOCAL int init(const QoreListNode* ql, ExceptionSink* xsink) {
      // convert list to attribute list
      if (!ql || ql->empty())
         return 0;

      len = ql->size();

      l = new T[ql->size() + 1];
      ConstListIterator li(ql);
      while (li.next()) {
         if (addElement(li, xsink)) {
            len = li.index();
            return -1;
         }
      }
      // terminate list with a 0
      l[li.max()] = 0;
      return 0;
   }

public:
   DLLLOCAL virtual ~LdapListHelper() {
   }

   DLLLOCAL T* operator*() const {
      return l;
   }

   DLLLOCAL size_t size() const {
      return len;
   }
};

class QoreBerval : public berval {
public:
   DLLLOCAL QoreBerval(const QoreString& str) {
      bv_val = new char[str.size() + 1];
      strcpy(bv_val, str.getBuffer());
      bv_len = str.size();
   }

   DLLLOCAL ~QoreBerval() {
      delete [] bv_val;
   }
};

class BervalListHelper : public LdapListHelper<QoreBerval*> {
protected:
   DLLLOCAL virtual int addElement(const ConstListIterator& li, ExceptionSink* xsink) {
      QoreStringValueHelper str(li.getValue(), QCS_UTF8, xsink);
      if (*xsink)
         return -1;
      QoreBerval*& e = l[li.index()];
      e = new QoreBerval(**str);
      return 0;
   }

public:
   DLLLOCAL BervalListHelper(const QoreListNode* strl, ExceptionSink* xsink) : LdapListHelper<QoreBerval*>() {
      init(strl, xsink);
   }

   DLLLOCAL virtual ~BervalListHelper() {
      for (unsigned i = 0; i < len; ++i)
         delete l[i];
      delete [] l;
   }
};

class AttrListHelper : public LdapListHelper<char*> {
protected:
   DLLLOCAL virtual int addElement(const ConstListIterator& li, ExceptionSink* xsink) {
      QoreStringValueHelper str(li.getValue(), QCS_UTF8, xsink);
      if (*xsink)
         return -1;
      char*& e = l[li.index()];
      e = new char[str->size() + 1];
      strcpy(e, str->getBuffer());
      return 0;
   }

public:
   DLLLOCAL AttrListHelper(const QoreListNode* attrl, ExceptionSink* xsink) : LdapListHelper<char*>() {
      init(attrl, xsink);
   }

   DLLLOCAL virtual ~AttrListHelper() {
      for (unsigned i = 0; i < len; ++i)
         delete [] l[i];
      delete [] l;
   }
};

class QoreLDAPMod : public LDAPMod {
protected:
    DLLLOCAL int assignString(qore_size_t i, QoreValue p, const char* err, ExceptionSink* xsink) {
        QoreStringValueHelper str(p, QCS_UTF8, xsink);
        if (*xsink)
            return -1;

        if (mod_op != LDAP_MOD_DELETE && str->empty())
            return missingValueError(err, xsink);

        mod_values[i] = new char[str->size() + 1];
        strcpy(mod_values[i], str->getBuffer());

        //printd(5, "QoreLDAPMod::assignString() this: %p value[%zd]: '%s'\n", this, i, mod_values[i] ? mod_values[i] : "n/a");
        return 0;
    }

    DLLLOCAL int missingValueError(const char* err, ExceptionSink* xsink) const {
        xsink->raiseException("LDAP-MODIFY-ERROR", "missing value for '%s' operation for attribute '%s'", mod_op == LDAP_MOD_ADD ? "add" : "replace", mod_type);
        return -1;
    }

public:
    DLLLOCAL QoreLDAPMod(int n_mod_op, const char* attr, QoreValue p, const char* err, ExceptionSink* xsink) {
        mod_op = n_mod_op;
        mod_type = (char*)attr;
        mod_values = 0;

        qore_type_t t = p.getType();
        if (t == NT_NOTHING) {
            if (mod_op != LDAP_MOD_DELETE)
                missingValueError(err, xsink);
            return;
        }

        if (t == NT_LIST) {
            const QoreListNode* l = p.get<const QoreListNode>();
            if (l->empty())
                return;

            mod_values = new char*[l->size() + 1];

            ConstListIterator li(l);
            while (li.next()) {
                if (assignString(li.index(), li.getValue(), err, xsink)) {
                    mod_values[li.index() + 1] = 0;
                    return;
                }
            }
            // null-terminate the array
            mod_values[l->size()] = 0;
        }
        else {
            mod_values = new char*[2];
            assignString(0, p, err, xsink);
            mod_values[1] = 0;
        }
    }

    DLLLOCAL ~QoreLDAPMod() {
        if (mod_op & LDAP_MOD_BVALUES) {
            if (mod_bvalues) {
                for (berval** p = mod_bvalues; *p; ++p)
                    delete [] *p;
                delete [] mod_bvalues;
            }
        }
        else {
            if (mod_values) {
                for (char** p = mod_values; *p; ++p)
                    delete [] *p;
                delete [] mod_values;
            }
        }
    }
};

class ModListHelper : public LdapListHelper<QoreLDAPMod*> {
protected:
    bool op_add;

    DLLLOCAL virtual int addElement(const ConstListIterator& li, ExceptionSink* xsink) {
        QoreValue p = li.getValue();
        if (p.getType() != NT_HASH) {
            xsink->raiseException("LDAP-MODIFY-ERROR", "element %zu/%zu (starting from 0) is type '%s'; expecting 'hash'", li.index(), li.max(), p.getTypeName());
            return -1;
        }
        const QoreHashNode* h = p.get<const QoreHashNode>();

        const QoreStringNode* mod = check_hash_key<QoreStringNode>(xsink, *h, "mod", "LDAP-MODIFY-ERROR", "ldap modification hash");
        if (!mod)
            return -1;

        int mod_op = modmap.get(mod->c_str());
        if (mod_op == -1) {
            xsink->raiseException("LDAP-MODIFY-ERROR", "element %zu/%zu (starting with 0) don't know how to process modification action '%s' (expecting one of 'add', 'delete', 'replace')", li.index(), li.max(), mod->c_str());
            return -1;
        }

        const QoreStringNode* attr = check_hash_key<QoreStringNode>(xsink, *h, "attr", "LDAP-MODIFY-ERROR", "ldap modification hash");
        if (!attr)
            return -1;

        p = h->getKeyValue("value");

        std::unique_ptr<QoreLDAPMod> modp(new QoreLDAPMod(mod_op, attr->c_str(), p, "LDAP-MODIFY-ERROR", xsink));
        if (*xsink)
            return -1;

        l[li.index()] = modp.release();
        return 0;
    }

    DLLLOCAL virtual int addElement(size_t index, const ConstHashIterator& hi, ExceptionSink* xsink) {
        std::unique_ptr<QoreLDAPMod> mod(new QoreLDAPMod(LDAP_MOD_ADD, hi.getKey(), hi.get(), "LDAP-ADD-ERROR", xsink));
        if (*xsink)
            return -1;

        l[index] = mod.release();
        return 0;
    }

public:
    DLLLOCAL ModListHelper(ExceptionSink* xsink, const QoreListNode* ql) : LdapListHelper<QoreLDAPMod*>(), op_add(false) {
        init(ql, xsink);

#if 0
        printd(0, "ModListHelper::ModListHelper() this: %p len: %d\n", this, len);
        for (unsigned i = 0; i < len; ++i) {
            printd(0, "ModListHelper::ModListHelper() this: %p i: %d mod: %d attr: '%s'\n", this, i, l[i]->mod_op, l[i]->mod_type);
            if (l[i]->mod_values) {
                for (char** p = l[i]->mod_values; *p; ++p)
                printd(0, "  + val: '%s'\n", *p);
            }
        }
#endif
    }

    DLLLOCAL ModListHelper(ExceptionSink* xsink, const QoreHashNode* attr) : LdapListHelper<QoreLDAPMod*>(), op_add(true) {
        // convert list to attribute list
        if (!attr || attr->empty())
            return;

        len = attr->size();

        l = new QoreLDAPMod*[attr->size() + 1];
        ConstHashIterator hi(attr);
        size_t index = 0;
        while (hi.next()) {
            if (addElement(index, hi, xsink)) {
                len = index;
                return;
            }
            ++index;
        }
        // terminate list with a 0
        l[index] = 0;
        return;
    }

    DLLLOCAL virtual ~ModListHelper() {
        if (!l)
            return;

        for (unsigned i = 0; i < len; ++i)
            delete l[i];
        delete [] l;
    }
};

class QoreLDAPAPIInfoHelper {
private:
    DLLLOCAL QoreLDAPAPIInfoHelper(const QoreLDAPAPIInfoHelper &);
    DLLLOCAL QoreLDAPAPIInfoHelper &operator=(const QoreLDAPAPIInfoHelper &);
protected:
    bool initialized;
    LDAPAPIInfo apiInfo;
public:

    DLLLOCAL QoreLDAPAPIInfoHelper() : initialized(false) {
#if LDAP_API_INFO_VERSION == 1
        apiInfo.ldapai_info_version = LDAP_API_INFO_VERSION;
#else
#error "unsupported LDAP_API_INFO_VERSION"
#endif
    }

    DLLLOCAL ~QoreLDAPAPIInfoHelper() {
        if (initialized) {
            /* from man page for ldap_get_info:
             *  version passed in does not match
             *  the current library version, the expected version number will be
             *  stored in the struct and the call  will  fail.   The  caller  is
             *  responsible  for  freeing  the elements of the ldapai_extensions
             *  array and the array itself using  ldap_memfree(3).   The  caller
             *  must  also  free  the  ldapi_vendor_name.
             */
            ldap_memfree(apiInfo.ldapai_vendor_name);
            apiInfo.ldapai_vendor_name = 0;
            if (apiInfo.ldapai_extensions) {
                for (size_t i = 0; apiInfo.ldapai_extensions[i]; ++i) {
                    ldap_memfree(apiInfo.ldapai_extensions[i]);
                }
                ldap_memfree(apiInfo.ldapai_extensions);
                apiInfo.ldapai_extensions = 0;
            }
        }
    }

    DLLLOCAL int init() {
        assert(!initialized);
        int ec = ldap_get_option(0, LDAP_OPT_API_INFO, &apiInfo);
        if (!ec) {
            initialized = true;
        }
        // error code is returned and handled by caller (checkLibrary)
        return ec;
    }

    DLLLOCAL QoreStringNode* checkVersion() {
        if (apiInfo.ldapai_info_version != LDAP_API_INFO_VERSION)
            return new QoreStringNodeMaker("cannot load the openldap module due to a library info version mismatch; module was compiled with API info version %d but the library provides API info version %d", LDAP_API_INFO_VERSION, apiInfo.ldapai_info_version);

        if (apiInfo.ldapai_api_version != LDAP_API_VERSION)
            return new QoreStringNodeMaker("cannot load the openldap module due to a library version mismatch; module was compiled with API version %d but the library provides API version %d", LDAP_API_VERSION, apiInfo.ldapai_api_version);

        if (strcmp(apiInfo.ldapai_vendor_name, LDAP_VENDOR_NAME))
            return new QoreStringNodeMaker("cannot load the openldap module due to a library vendor name mismatch; module was compiled with a library from '%s' but the library is now running with a library from '%s'", LDAP_VENDOR_NAME, apiInfo.ldapai_vendor_name);

        // OpenLDAP keeps the library's ABI within a release series (major.minor: the vendor version is
        // major * 10000 + minor * 100 + patch), so a patch release of the library that the module was built with is
        // accepted; a library from another release series is not
        if (apiInfo.ldapai_vendor_version / 100 != LDAP_VENDOR_VERSION / 100) {
            return new QoreStringNodeMaker("cannot load the openldap module due to a library vendor version "
                "mismatch; module was compiled with OpenLDAP %d.%d (API vendor version %d) but the library provides "
                "OpenLDAP %d.%d (API vendor version %d)", LDAP_VENDOR_VERSION / 10000, (LDAP_VENDOR_VERSION / 100) % 100,
                LDAP_VENDOR_VERSION, apiInfo.ldapai_vendor_version / 10000,
                (apiInfo.ldapai_vendor_version / 100) % 100, apiInfo.ldapai_vendor_version);
        }

        return 0;
    }

    DLLLOCAL void fillInfoHash(QoreHashNode* h) {
        assert(h);
        h->setKeyValue("ApiVersion", apiInfo.ldapai_api_version, nullptr);
        h->setKeyValue("ProtocolVersion", apiInfo.ldapai_protocol_version, nullptr);
        h->setKeyValue("VendorName", new QoreStringNode(apiInfo.ldapai_vendor_name), nullptr);
        h->setKeyValue("VendorVersion", apiInfo.ldapai_vendor_version, nullptr);

        QoreListNode* el = new QoreListNode(autoTypeInfo);
        for (unsigned i = 0; apiInfo.ldapai_extensions[i]; ++i)
            el->push(new QoreStringNode(apiInfo.ldapai_extensions[i]), nullptr);

        h->setKeyValue("Extensions", el, nullptr);
    }
};

struct TimeoutHelper : public timeval {
    DLLLOCAL TimeoutHelper(int ms) {
        assign(ms);
    }

    DLLLOCAL TimeoutHelper& operator=(int ms) {
        assign(ms);
        return *this;
    }

    DLLLOCAL void assign(int ms) {
        if (ms < 0)
            ms = 0;
        tv_sec = ms / 1000;
        tv_usec = (ms - (tv_sec * 1000)) * 1000;
    }
};

// RAII helper to convert a Qore list of LdapControlInfo hashes to an LDAPControl** array
class LdapControlListHelper {
protected:
    using ControlPtr = std::unique_ptr<LDAPControl, decltype(&ldap_control_free)>;
    std::vector<ControlPtr> owned_ctrls;
    std::vector<LDAPControl*> ctrls;

public:
    DLLLOCAL LdapControlListHelper() {
    }

    DLLLOCAL LdapControlListHelper(const QoreListNode* l, ExceptionSink* xsink) {
        if (!l || l->empty()) {
            return;
        }

        ConstListIterator li(l);
        size_t count = 0;
        while (li.next()) {
            if (!(count++ % 100) && qore_check_cancel(xsink)) {
                return;
            }
            QoreValue v = li.getValue();
            if (v.getType() != NT_HASH) {
                xsink->raiseException("LDAP-CONTROL-ERROR",
                    "control list element %zd/%zd is type '%s'; expecting 'hash'",
                    li.index(), li.max(), v.getTypeName());
                return;
            }
            const QoreHashNode* ch = v.get<const QoreHashNode>();

            // get OID (required)
            const QoreStringNode* oid = check_hash_key<QoreStringNode>(xsink, *ch, "oid",
                "LDAP-CONTROL-ERROR", "LDAP control hash");
            if (!oid) {
                return;
            }

            // get criticality (optional, default false)
            bool critical = ch->getKeyValue("critical").getAsBool();

            // get value (optional binary data)
            QoreValue val_node = ch->getKeyValue("value");
            struct berval bv = {0, 0};
            struct berval* bvp = nullptr;
            std::string value_storage;
            char empty_value = 0;
            if (!val_node.isNullOrNothing()) {
                if (val_node.getType() == NT_BINARY) {
                    const BinaryNode* bn = val_node.get<const BinaryNode>();
                    bv.bv_len = bn->size();
                    // An empty value is present; a null pointer would omit it on the wire.
                    bv.bv_val = bv.bv_len
                        ? const_cast<char*>(static_cast<const char*>(bn->getPtr())) : &empty_value;
                    bvp = &bv;
                } else if (val_node.getType() == NT_STRING) {
                    QoreStringValueHelper sn(val_node);
                    value_storage.assign(sn->c_str(), sn->size());
                    bv.bv_val = const_cast<char*>(value_storage.data());
                    bv.bv_len = value_storage.size();
                    bvp = &bv;
                } else {
                    xsink->raiseException("LDAP-CONTROL-ERROR",
                        "control 'value' key is type '%s'; expecting 'binary' or 'string'",
                        val_node.getTypeName());
                    return;
                }
            }

            LDAPControl* ctrl = nullptr;
            // The control owns its value: never transfer Qore or temporary string storage.
            int rc = ldap_control_create(oid->c_str(), critical ? 1 : 0, bvp, 1, &ctrl);
            ControlPtr owned_ctrl(ctrl, &ldap_control_free);
            if (rc != LDAP_SUCCESS || !ctrl) {
                xsink->raiseException("LDAP-CONTROL-ERROR",
                    "failed to create LDAP control with OID '%s': %s",
                    oid->c_str(), ldap_err2string(rc));
                return;
            }
            owned_ctrls.push_back(std::move(owned_ctrl));
            ctrls.push_back(ctrl);
        }
    }

    // Returns NULL-terminated LDAPControl** array, or nullptr if empty
    DLLLOCAL LDAPControl** getControls() {
        if (ctrls.empty()) {
            return nullptr;
        }
        // ensure NULL terminator
        if (ctrls.back() != nullptr) {
            ctrls.push_back(nullptr);
        }
        return ctrls.data();
    }

    DLLLOCAL operator LDAPControl**() {
        return getControls();
    }

    DLLLOCAL bool empty() const {
        return ctrls.empty();
    }
};

// Helper to extract response controls from an LDAP result message and convert to Qore data
class LdapResponseControlHelper {
public:
    DLLLOCAL static QoreListNode* getResponseControls(LDAP* ldp, LDAPMessage* res, ExceptionSink* xsink) {
        LDAPControl** resp_ctrls = nullptr;
        int rc = ldap_parse_result(ldp, res, nullptr, nullptr, nullptr, nullptr, &resp_ctrls, 0);
        if (rc != LDAP_SUCCESS || !resp_ctrls) {
            return nullptr;
        }

        ReferenceHolder<QoreListNode> result(new QoreListNode(autoTypeInfo), xsink);

        for (int i = 0; resp_ctrls[i]; ++i) {
            LDAPControl* ctrl = resp_ctrls[i];
            ReferenceHolder<QoreHashNode> ch(new QoreHashNode(autoTypeInfo), xsink);
            ch->setKeyValue("oid", new QoreStringNode(ctrl->ldctl_oid), xsink);
            ch->setKeyValue("critical", ctrl->ldctl_iscritical ? true : false, xsink);
            if (ctrl->ldctl_value.bv_len > 0) {
                BinaryNode* bn = new BinaryNode;
                bn->append(ctrl->ldctl_value.bv_val, ctrl->ldctl_value.bv_len);
                ch->setKeyValue("value", bn, xsink);
            }
            result->push(ch.release(), xsink);
        }

        ldap_controls_free(resp_ctrls);
        return result->empty() ? nullptr : result.release();
    }
};

// Data structure for SASL interactive bind callback
struct QoreSaslInteractData {
    const char* authcid;   // authentication identity
    const char* authzid;   // authorization identity
    const char* realm;     // SASL realm
    const char* password;  // password/credentials
};

// SASL interaction callback for ldap_sasl_interactive_bind_s()
static int qore_sasl_interact_cb(LDAP* ld, unsigned flags, void* defaults, void* interact) {
    sasl_interact_t* in = (sasl_interact_t*)interact;
    QoreSaslInteractData* data = (QoreSaslInteractData*)defaults;
    for (; in->id != SASL_CB_LIST_END; ++in) {
        in->result = nullptr;
        in->len = 0;
        switch (in->id) {
            case SASL_CB_AUTHNAME:
                if (data->authcid) {
                    in->result = data->authcid;
                    in->len = strlen(data->authcid);
                }
                break;
            case SASL_CB_USER:
                if (data->authzid) {
                    in->result = data->authzid;
                    in->len = strlen(data->authzid);
                }
                break;
            case SASL_CB_PASS:
                if (data->password) {
                    in->result = data->password;
                    in->len = strlen(data->password);
                }
                break;
            case SASL_CB_GETREALM:
                if (data->realm) {
                    in->result = data->realm;
                    in->len = strlen(data->realm);
                }
                break;
            default:
                // use default if available
                if (in->defresult) {
                    in->result = in->defresult;
                    in->len = strlen(in->defresult);
                }
                break;
        }
    }
    return LDAP_SUCCESS;
}

class QoreStringBervalHelper : public berval, public QoreStringValueHelper {
public:
    DLLLOCAL QoreStringBervalHelper(const AbstractQoreNode* n, ExceptionSink* xsink) : QoreStringValueHelper(n, QCS_UTF8, xsink) {
        if (*xsink)
            return;

        if (!**this) {
            bv_val = 0;
            bv_len = 0;
        }
        else {
            bv_val = (char*)(*this)->getBuffer();
            bv_len = (*this)->size();
        }
    }
};

class QoreLdapClient;

class QoreLdapParseResultHelper {
protected:
    const char* meth;
    const char* f;
    QoreLdapClient* l;
    ExceptionSink* xsink;
    int err;
    char* matched;
    char* text;
    char** refs;

public:
    //! parses the result of an operation
    /** @param n_meth the name of the method
        @param n_f the name of the library function
        @param n_l the client
        @param msg the result
        @param xs any errors in parsing the result are raised here
        @param ctrls if given, the controls of the response are returned here; they must be freed by the caller
        @param free_msg if true, the result is freed
    */
    DLLLOCAL QoreLdapParseResultHelper(const char *n_meth, const char* n_f, QoreLdapClient* n_l, LDAPMessage* msg,
        ExceptionSink* xs, LDAPControl*** ctrls = nullptr, bool free_msg = true);

    DLLLOCAL ~QoreLdapParseResultHelper() {
        if (matched)
            ldap_memfree(matched);
        if (text)
            ldap_memfree(text);
        if (refs)
            ldap_memvfree((void**)refs);
    }

    DLLLOCAL int getError() const {
        return err;
    }

    DLLLOCAL int check() const;
};

// the c++ object
class QoreLdapClient : public AbstractPrivateData {
    friend class QoreLdapParseResultHelper;

protected:
    // ldap context
    LDAP* ldp;
    // mutual-exclusion lock
    mutable QoreThreadLock m;
    // the connections for referrals
    mutable QoreLdapReferrals referrals;
    // saved URI
    QoreStringNode* uri;
    // saved bind parameters
    QoreHashNode* bh;
    // ldap protocol version
    int prot;
    // ldap default timeout in ms
    int timeout_ms;
    // maximum response size in bytes (0 = unlimited)
    int64 max_response_size;
    // boolean flags
    bool tls : 1,        // issue a STARTTLS command if the session is not already secure
        no_referrals : 1, // do not follow referrals
        all_binary : 1;  // return all attribute values as binary

public:
    // set of attribute names that should be returned as binary
    typedef std::set<std::string> strset_t;

protected:
    strset_t binary_attrs;

    // built-in list of known binary attributes
    static const strset_t default_binary_attrs;

    QoreStringNode* getErrorText(const char* meth, const char* f, int ec) const {
        QoreStringNode* desc = new QoreStringNode("ldap server ");
        if (uri)
            desc->sprintf("'%s' ", uri->getBuffer());
        desc->sprintf("returned error code %d", ec);
        desc->sprintf(" when calling %s() in LdapClient::%s(): %s", f, meth, ldap_err2string(ec));
        return desc;
    }

    void doLdapError(const char* meth, const char* f, int ec, ExceptionSink* xsink) const {
        xsink->raiseException("LDAP-ERROR", getErrorText(meth, f, ec));
    }

    // Check if an attribute should be returned as binary
    DLLLOCAL bool isBinaryAttribute(const char* attr, const strset_t* search_binary = nullptr) const {
        if (all_binary) {
            return true;
        }
        std::string attr_lc(attr);
        // case-insensitive comparison: convert to lowercase
        for (auto& c : attr_lc) {
            c = tolower(c);
        }
        if (search_binary && search_binary->count(attr_lc)) {
            return true;
        }
        if (binary_attrs.count(attr_lc)) {
            return true;
        }
        return default_binary_attrs.count(attr_lc) > 0;
    }

    int checkLdapError(const char* meth, const char* f, int ec, ExceptionSink* xsink) const {
        //printd(5, "QoreLdapClient::checkLdapError() %s() rc: %d\n", f, ec);
        if (referrals.check(xsink)) {
            return -1;
        }
        if (ec == LDAP_SUCCESS)
            return 0;
        doLdapError(meth, f, ec, xsink);
        return -1;
    }

    DLLLOCAL static bool getOptionalSaslIntOption(const QoreHashNode& opts, const char* key, int& value,
            ExceptionSink* xsink) {
        QoreValue v = opts.getKeyValue(key);
        if (v.isNullOrNothing()) {
            return false;
        }
        if (v.getType() != NT_INT) {
            xsink->raiseException("LDAP-SASL-BIND-ERROR", "'%s' key is not type 'int' but is type '%s'",
                key, v.getTypeName());
            return false;
        }
        int64 i = v.getAsBigInt();
        if (i < 0 || i > INT_MAX) {
            xsink->raiseException("LDAP-SASL-BIND-ERROR", "'%s' key must be between 0 and %d", key, INT_MAX);
            return false;
        }
        value = (int)i;
        return true;
    }

    DLLLOCAL static bool getOptionalSaslBoolOption(const QoreHashNode& opts, const char* key, int& value,
            ExceptionSink* xsink) {
        QoreValue v = opts.getKeyValue(key);
        if (v.isNullOrNothing()) {
            return false;
        }
        if (v.getType() != NT_BOOLEAN) {
            xsink->raiseException("LDAP-SASL-BIND-ERROR", "'%s' key is not type 'bool' but is type '%s'",
                key, v.getTypeName());
            return false;
        }
        value = v.getAsBool() ? 1 : 0;
        return true;
    }

    DLLLOCAL static bool parseSaslChannelBinding(const QoreHashNode& opts, int& value, ExceptionSink* xsink) {
        QoreValue v = opts.getKeyValue("channel-binding");
        if (v.isNullOrNothing()) {
            return false;
        }
#ifndef HAVE_LDAP_SASL_CBINDING
        xsink->raiseException("LDAP-SASL-BIND-ERROR",
            "SASL channel binding is not supported by the linked OpenLDAP library; "
            "OpenLDAP 2.6 or later is required");
        return false;
#else
        if (v.getType() == NT_INT) {
            int64 i = v.getAsBigInt();
            if (i < 0 || i > INT_MAX) {
                xsink->raiseException("LDAP-SASL-BIND-ERROR",
                    "'channel-binding' key must be between 0 and %d", INT_MAX);
                return false;
            }
            value = (int)i;
            return true;
        }
        if (v.getType() != NT_STRING) {
            xsink->raiseException("LDAP-SASL-BIND-ERROR",
                "'channel-binding' key is not type 'string' or 'int' but is type '%s'", v.getTypeName());
            return false;
        }

        QoreStringValueHelper str(v, QCS_UTF8, xsink);
        if (*xsink) {
            return false;
        }
        if (!strcasecmp(str->c_str(), "none")) {
            value = LDAP_OPT_X_SASL_CBINDING_NONE;
        } else if (!strcasecmp(str->c_str(), "tls-unique")) {
            value = LDAP_OPT_X_SASL_CBINDING_TLS_UNIQUE;
        } else if (!strcasecmp(str->c_str(), "tls-endpoint")
                || !strcasecmp(str->c_str(), "tls-server-end-point")) {
            value = LDAP_OPT_X_SASL_CBINDING_TLS_ENDPOINT;
        } else {
            xsink->raiseException("LDAP-SASL-BIND-ERROR",
                "unsupported SASL channel-binding value '%s'; supported values are 'none', 'tls-unique', and "
                "'tls-endpoint'", str->c_str());
            return false;
        }
        return true;
#endif
    }

    DLLLOCAL int setLdapIntOption(const char* meth, const char* name, int option, int value,
            ExceptionSink* xsink) const {
        if (ldap_set_option(ldp, option, &value)) {
            xsink->raiseException("LDAP-ERROR", "failed to set %s in LdapClient::%s(); ldap_set_option() failed",
                name, meth);
            return -1;
        }
        return 0;
    }

    DLLLOCAL int checkFreeResult(const char* meth, const char* f, LDAPMessage* res, ExceptionSink* xsink) {
        QoreLdapParseResultHelper prh(meth, f, this, res, xsink);
        if (*xsink)
            return -1;
        return prh.check();
    }

    //! raises an exception if a search did not end with success; does not free the result
    /** The entries that arrived before the error are not all entries, so the search has no result then
        (https://github.com/qoretechnologies/qore/issues/10234)
    */
    DLLLOCAL int checkSearchResult(LDAPMessage* res, ExceptionSink* xsink, LDAPControl*** ctrls = nullptr) {
        QoreLdapParseResultHelper prh("search", "ldap_search_ext", this, res, xsink, ctrls, false);
        return *xsink ? -1 : prh.check();
    }

    //! raises an exception if there is no result, or if a referral was refused; frees the result then
    /** After a timeout, the request is abandoned; otherwise, the library would keep an answer that arrives later until
        the session is closed.  A login cannot be abandoned (RFC 4511 4.11): its msgid is given as 0
    */
    DLLLOCAL int checkLdapResult(const char* meth, const char* f, int msgid, int ec, LDAPMessage*& res,
            ExceptionSink* xsink) const {
        //printd(5, "QoreLdapClient::checkLdapResult() rc: %d\n", ec);
        int rc = referrals.check(xsink);
        // timeout
        if (!ec) {
            if (!rc) {
                doLdapError(meth, f, LDAP_TIMEOUT, xsink);
            }
            // there is no answer to this request; if it fails, the next operation reports the error of the connection
            if (msgid) {
                ldap_abandon_ext(ldp, msgid, nullptr, nullptr);
            }
            return -1;
        }
        if (rc) {
            if (res) {
                ldap_msgfree(res);
                res = nullptr;
            }
            return -1;
        }
        if (ec == -1) {
            doLdapError(meth, f, ec, xsink);
            return -1;
        }
        return 0;
    }

    DLLLOCAL int checkValidIntern(const char* m, ExceptionSink* xsink) const {
        if (!ldp) {
            xsink->raiseException("LDAP-NO-CONTEXT", "cannot execute LdapClient::%s(); the LdapClient object has been destroyed or the session context has been unbound", m);
            return -1;
        }

        return 0;
    }

    //! checks the session for an operation that can make a connection (also to a referral)
    DLLLOCAL int checkUseIntern(const char* m, ExceptionSink* xsink) const {
        if (checkValidIntern(m, xsink)) {
            return -1;
        }
        return qore_ldap_check_network(m, xsink);
    }

    DLLLOCAL int unbindIntern(ExceptionSink* xsink, int my_timeout_ms = 0) {
        closeIntern();

        return initIntern(xsink, "bind", my_timeout_ms);
    }

    DLLLOCAL void closeIntern() {
        if (ldp) {
            ldap_unbind_ext_s(ldp, 0, 0);
            ldp = 0;
            referrals.clear();
        }
    }

    DLLLOCAL int initIntern(ExceptionSink* xsink, const char* m, const QoreStringNode& uristr) {
        assert(!ldp);
        assert(!uri);
        uri = uristr.stringRefSelf();
        return initIntern(xsink, m);
    }

    //! sets the time limit for connecting to an address of the server, and for the TLS handshake
    DLLLOCAL int setNetworkTimeout(int ms, ExceptionSink* xsink) {
        TimeoutHelper timeout(ms);
        if (ldap_set_option(ldp, LDAP_OPT_NETWORK_TIMEOUT, &timeout)) {
            xsink->raiseException("LDAP-ERROR", "failed to set the LDAP network timeout to %d ms; ldap_set_option(LDAP_OPT_NETWORK_TIMEOUT) failed", ms);
            return -1;
        }
        return 0;
    }

    DLLLOCAL int initIntern(ExceptionSink* xsink, const char* m, int my_timeout_ms = 0) {
        int rc = openIntern(xsink, m, my_timeout_ms);
        // the timeout of the call does not apply to later connections
        if (!rc && my_timeout_ms) {
            rc = setNetworkTimeout(timeout_ms, xsink);
        }
        // if STARTTLS is required, a context without it is not left behind: the next operation would use it
        if (rc && tls) {
            closeIntern();
        }
        return rc;
    }

    //! issues a STARTTLS as the first request on the open connection, if it is not already secure
    /** RFC 4511 4.14.1: no other operation may be outstanding.  A server can count a request as outstanding for a
        moment after the client has its answer, so nothing may be sent before.
    */
    DLLLOCAL int startTlsIntern(ExceptionSink* xsink, const char* m, int my_timeout_ms) {
        if (ldap_tls_inplace(ldp)) {
            return 0;
        }
        // ldap_start_tls_s() has no timeout argument: it waits for the answer as long as this option says
        bool own_timeout = my_timeout_ms && my_timeout_ms != timeout_ms;
        if (own_timeout) {
            TimeoutHelper timeout(my_timeout_ms);
            ldap_set_option(ldp, LDAP_OPT_TIMEOUT, &timeout);
        }
        int rc = ldap_start_tls_s(ldp, 0, 0);
        if (own_timeout) {
            TimeoutHelper timeout(timeout_ms);
            ldap_set_option(ldp, LDAP_OPT_TIMEOUT, &timeout);
        }
        return checkLdapError(m, "ldap_start_tls_s", rc, xsink);
    }

    DLLLOCAL int openIntern(ExceptionSink* xsink, const char* m, int my_timeout_ms) {
        // the session connects to the server below
        if (qore_ldap_check_network(m, xsink)) {
            return -1;
        }

        bool sandboxed = false;
        {
            QoreSandboxManagerHelper smh(QoreSandboxManagerHelper::Policy);
            sandboxed = (bool)smh;
        }
        // Sandboxed callers must pass an explicit non-empty URI (do not fall back to ldap.conf or library defaults).
        if (sandboxed && (!uri || uri->empty())) {
            xsink->raiseException("LDAP-OPTION-ERROR",
                "option 'uri' must be non-empty for sandboxed code");
            return -1;
        }

        if (checkLdapError(m, "ldap_initialize", ldap_initialize(&ldp, uri->getBuffer()), xsink))
            return -1;

        // Give sandboxed sessions their own per-session TLS context with no process client certificate or key
        // unless it is certain that no TLS follows (no starttls option, and every URL in uri begins with ldap:// or
        // ldapi:// with no extension part); plain sessions defer this until a referral needs TLS.
        bool sandbox_tls_ready = false;
        if (sandboxed && (tls || !qore_ldap_uri_is_plain(uri->c_str()))) {
            std::string err_desc;
            if (qore_ldap_configure_sandboxed_tls(ldp, err_desc)) {
                closeIntern();
                xsink->raiseException("LDAP-ERROR", "%s", err_desc.c_str());
                return -1;
            }
            sandbox_tls_ready = true;
        }

        // set protocol version
        if (ldap_set_option(ldp, LDAP_OPT_PROTOCOL_VERSION, &prot)) {
            xsink->raiseException("LDAP-ERROR", "failed to set LDAP protocol v%d; ldap_set_option(LDAP_OPT_PROTOCOL_VERSION) failed", prot);
            return -1;
        }

        // set restart option
        if (ldap_set_option(ldp, LDAP_OPT_RESTART, LDAP_OPT_ON)) {
            xsink->raiseException("LDAP-ERROR", "failed to set LDAP restart option; ldap_set_option(LDAP_OPT_RESTART) failed");
            return -1;
        }

        // set timeout
        TimeoutHelper timeout(timeout_ms);

        if (ldap_set_option(ldp, LDAP_OPT_TIMEOUT, &timeout)) {
            xsink->raiseException("LDAP-ERROR", "failed to set default LDAP timeout to %d ms; ldap_set_option(LDAP_OPT_TIMEOUT) failed", timeout_ms);
            return -1;
        }

        if (setNetworkTimeout(my_timeout_ms ? my_timeout_ms : timeout_ms, xsink)) {
            return -1;
        }

        // disable referrals if necessary
        if (no_referrals && ldap_set_option(ldp, LDAP_OPT_REFERRALS, LDAP_OPT_OFF)) {
            xsink->raiseException("LDAP-ERROR", "failed to disable LDAP referrals; ldap_set_option(LDAP_OPT_REFERRALS) failed");
            return -1;
        }

        if (my_timeout_ms && my_timeout_ms != timeout_ms)
            timeout = my_timeout_ms;

        // Check for interrupt before connection
        if (qore_check_cancel(xsink))
            return -1;

        // sends no request; with ldaps:// (which can be one of several URIs) the connection is secure then
        if (checkLdapError(m, "ldap_connect", ldap_connect(ldp), xsink)) {
            return -1;
        }

        // the connections that libldap opens from now on follow referrals
        if (referrals.init(ldp, tls || ldap_tls_inplace(ldp), timeout_ms, sandboxed, sandbox_tls_ready)) {
            xsink->raiseException("LDAP-ERROR", "failed to set the options for referrals; ldap_set_option() failed");
            return -1;
        }

        if (tls) {
            return startTlsIntern(xsink, m, my_timeout_ms);
        }

        // check the connection to the server with a search of the root DSE and ignore the result; without a base,
        // libldap takes the one of its configuration
        int msgid;
        if (checkLdapError(m, "ldap_search_ext", ldap_search_ext(ldp, "", LDAP_SCOPE_BASE, 0, 0, 0, 0, 0, 0, 0, &msgid), xsink))
            return -1;
        LDAPMessage* res = 0;
        if (checkLdapResult(m, "ldap_search_ext", msgid, ldap_result(ldp, msgid, LDAP_MSG_ALL, &timeout, &res), res, xsink)) {
            assert(!res);
            return -1;
        }
        ldap_msgfree(res);

        return 0;
    }

    DLLLOCAL int bindInitIntern(ExceptionSink* xsink, const char* m, const QoreHashNode& bindh, int my_timeout_ms = 0) {
        assert(ldp);

        const QoreStringNode* password = check_hash_key<QoreStringNode>(xsink, bindh, "password", "LDAP-BIND-ERROR");

        const QoreStringNode* binddn = check_hash_key<QoreStringNode>(xsink, bindh, "binddn", "LDAP-BIND-ERROR");
        if (!binddn) {
            if (password && !password->empty()) {
                xsink->raiseException("LDAP-BIND-ERROR", "password given but no bind DN given for bind");
            }
            return -1;
        }

        QoreStringValueHelper bstr(binddn, QCS_UTF8, xsink);
        if (*xsink) {
            return -1;
        }

        QoreStringBervalHelper passwd(password, xsink);
        if (*xsink) {
            return -1;
        }

        // Check for interrupt before bind
        if (qore_check_cancel(xsink)) {
            return -1;
        }

        int msgid;

        if (checkLdapError(m, "ldap_sasl_bind", ldap_sasl_bind(ldp, bstr->getBuffer(), LDAP_SASL_SIMPLE, &passwd, 0, 0, &msgid), xsink)) {
            return -1;
        }

        LDAPMessage* result = 0;
        TimeoutHelper timeout(my_timeout_ms);

        if (checkLdapResult(m, "ldap_sasl_bind", 0, ldap_result(ldp, msgid, LDAP_MSG_ALL, my_timeout_ms ? &timeout : 0, &result), result, xsink)) {
            assert(!result);
            return -1;
        }

        int rc = checkFreeResult(m, "ldap_sasl_bind", result, xsink);
        if (!rc) {
            // save bind parameters for copy constructor
            if (bh) {
                bh->deref(xsink);
            }
            bh = bindh.hashRefSelf();
        }
        return rc;
    }

public:
    DLLLOCAL static int parseMaxResponseSize(QoreValue val, int64& out, ExceptionSink* xsink) {
        qore_type_t t = val.getType();
        if (t == NT_INT) {
            int64 v = val.getAsBigInt();
            if (v < 0) {
                xsink->raiseException("LDAP-OPTION-ERROR",
                    "'max_response_size' must be a non-negative integer (got " QLLD ")", v);
                return -1;
            }
            out = v;
            return 0;
        }
        if (t == NT_STRING) {
            const QoreStringNode* s = val.get<const QoreStringNode>();
            const char* p = s->c_str();
            const char* end = p + s->size();
            while (p < end && isspace(static_cast<unsigned char>(*p))) {
                ++p;
            }
            while (end > p && isspace(static_cast<unsigned char>(*(end - 1)))) {
                --end;
            }
            if (p == end) {
                xsink->raiseException("LDAP-OPTION-ERROR",
                    "'max_response_size' must be a non-negative integer");
                return -1;
            }
            if (*p == '+') {
                ++p;
            }
            if (p == end) {
                xsink->raiseException("LDAP-OPTION-ERROR",
                    "'max_response_size' must be a non-negative integer");
                return -1;
            }
            uint64_t acc = 0;
            const uint64_t max_i64 = static_cast<uint64_t>(LLONG_MAX);
            for (; p < end; ++p) {
                unsigned char ch = static_cast<unsigned char>(*p);
                if (ch < '0' || ch > '9') {
                    xsink->raiseException("LDAP-OPTION-ERROR",
                        "'max_response_size' must be a non-negative base-10 integer");
                    return -1;
                }
                uint64_t d = static_cast<uint64_t>(ch - '0');
                if (acc > (max_i64 - d) / 10) {
                    xsink->raiseException("LDAP-OPTION-ERROR",
                        "'max_response_size' integer value overflows 64-bit signed integer");
                    return -1;
                }
                acc = acc * 10 + d;
            }
            out = static_cast<int64>(acc);
            return 0;
        }
        xsink->raiseException("LDAP-OPTION-ERROR",
            "'max_response_size' must be a non-negative integer (got type '%s')", val.getTypeName());
        return -1;
    }

    DLLLOCAL static int accountResponseBytes(size_t& used, size_t bytes, int64 limit, ExceptionSink* xsink) {
        if (limit <= 0) {
            return 0;
        }
        size_t ulimit = static_cast<size_t>(limit);
        if (used >= ulimit || bytes > ulimit - used) {
            xsink->raiseException("LDAP-RESPONSE-SIZE-ERROR",
                "LDAP response size exceeded the configured max_response_size limit of " QLLD " bytes",
                limit);
            return -1;
        }
        used += bytes;
        return 0;
    }

    DLLLOCAL QoreLdapClient(const QoreStringNode* uristr, const QoreHashNode* opth, ExceptionSink* xsink) : ldp(0), uri(0), bh(0), prot(QORE_LDAP_DEFAULT_PROTOCOL), timeout_ms(QORE_LDAP_DEFAULT_TIMEOUT_MS), max_response_size(0), tls(false), no_referrals(false), all_binary(false) {
        if (opth) {
            QoreValue p = opth->getKeyValue("protocol");
            int i = p.getAsBigInt();
            if (i) {
                prot = i;
            }

            i = getMsZeroInt(opth->getKeyValue("timeout"));
            if (i) {
                timeout_ms = i;
            }

            QoreValue mrs = opth->getKeyValue("max_response_size");
            if (!mrs.isNullOrNothing()) {
                if (parseMaxResponseSize(mrs, max_response_size, xsink)) {
                    return;
                }
            }

            p = opth->getKeyValue("no-referrals");
            bool refp = p.getAsBool();
            if (refp)
                no_referrals = true;

            p = opth->getKeyValue("starttls");
            tls = p.getAsBool();

            // binary attribute options
            p = opth->getKeyValue("all-binary");
            all_binary = p.getAsBool();

            QoreValue ba = opth->getKeyValue("binary-attributes");
            if (!ba.isNullOrNothing() && ba.getType() == NT_LIST) {
                const QoreListNode* bal = ba.get<const QoreListNode>();
                ConstListIterator li(bal);
                while (li.next()) {
                    QoreStringValueHelper str(li.getValue(), QCS_UTF8, xsink);
                    if (*xsink) {
                        return;
                    }
                    std::string s(str->c_str());
                    for (auto& c : s) {
                        c = tolower(c);
                    }
                    binary_attrs.insert(std::move(s));
                }
            }
        }

        if (initIntern(xsink, "constructor", *uristr))
            return;

        if (opth) {
            bindInitIntern(xsink, "constructor", *opth);
            if (*xsink)
                return;
        }
    }

    DLLLOCAL QoreLdapClient(const QoreLdapClient& old, ExceptionSink* xsink) : ldp(0), uri(0), bh(0), prot(old.prot), timeout_ms(old.timeout_ms), max_response_size(0), tls(old.tls), no_referrals(old.no_referrals), all_binary(old.all_binary), binary_attrs(old.binary_attrs) {
        AutoLocker al(old.m);
        max_response_size = old.max_response_size;
        if (old.checkValidIntern("copy", xsink))
            return;

        if (initIntern(xsink, "copy", *old.uri))
            return;

        if (old.bh && bindInitIntern(xsink, "copy", *old.bh))
            return;
    }

    DLLLOCAL ~QoreLdapClient() {
        assert(!ldp);
        assert(!uri);
        assert(!bh);
    }

    DLLLOCAL int destructor(ExceptionSink* xsink) {
        AutoLocker al(m);
        closeIntern();

        if (uri) {
            uri->deref();
            uri = 0;
        }

        if (bh) {
            bh->deref(xsink);
            bh = 0;
        }

        return 0;
    }

    DLLLOCAL bool isSecure(ExceptionSink* xsink) {
        AutoLocker al(m);
        if (checkValidIntern("isSecure", xsink))
            return false;

        return ldap_tls_inplace(ldp);
    }

    DLLLOCAL int bind(ExceptionSink* xsink, const QoreHashNode& bindh, int my_timeout_ms = 0) {
        AutoLocker al(m);
        // LDAP connections are refused where the sandbox restricts the network or filesystem, whatever the URI (name-lookup series)
        if (qore_ldap_check_network("bind", xsink)) {
            return -1;
        }
        // a client whose last connection could not be made secure has no context, but can bind again
        if (!uri && checkValidIntern("bind", xsink))
            return -1;

        if (unbindIntern(xsink, my_timeout_ms))
            return -1;

        return bindInitIntern(xsink, "bind", bindh, my_timeout_ms);
    }

    DLLLOCAL int saslBind(ExceptionSink* xsink, const QoreHashNode& opts, int my_timeout_ms = 0) {
        // extract mechanism (required)
        const QoreStringNode* mechanism = check_hash_key<QoreStringNode>(xsink, opts, "mechanism", "LDAP-SASL-BIND-ERROR", "SASL bind options");
        if (!mechanism) {
            return -1;
        }
        QoreStringValueHelper mechstr(mechanism, QCS_UTF8, xsink);
        if (*xsink) {
            return -1;
        }

        // extract optional parameters
        const QoreStringNode* authcid_node = check_hash_key<QoreStringNode>(xsink, opts, "authcid", "LDAP-SASL-BIND-ERROR");
        if (*xsink) {
            return -1;
        }
        const QoreStringNode* authzid_node = check_hash_key<QoreStringNode>(xsink, opts, "authzid", "LDAP-SASL-BIND-ERROR");
        if (*xsink) {
            return -1;
        }
        const QoreStringNode* realm_node = check_hash_key<QoreStringNode>(xsink, opts, "realm", "LDAP-SASL-BIND-ERROR");
        if (*xsink) {
            return -1;
        }
        const QoreStringNode* password_node = check_hash_key<QoreStringNode>(xsink, opts, "password", "LDAP-SASL-BIND-ERROR");
        if (*xsink) {
            return -1;
        }
        const QoreStringNode* secprops_node = check_hash_key<QoreStringNode>(xsink, opts, "secprops", "LDAP-SASL-BIND-ERROR");
        if (*xsink) {
            return -1;
        }

        int ssf_min = 0;
        bool has_ssf_min = getOptionalSaslIntOption(opts, "ssf-min", ssf_min, xsink);
        if (*xsink) {
            return -1;
        }
        int ssf_max = 0;
        bool has_ssf_max = getOptionalSaslIntOption(opts, "ssf-max", ssf_max, xsink);
        if (*xsink) {
            return -1;
        }
        int maxbufsize = 0;
        bool has_maxbufsize = getOptionalSaslIntOption(opts, "maxbufsize", maxbufsize, xsink);
        if (*xsink) {
            return -1;
        }
        int external_ssf = 0;
        bool has_external_ssf = getOptionalSaslIntOption(opts, "external-ssf", external_ssf, xsink);
        if (*xsink) {
            return -1;
        }
        int nocanon = 0;
        bool has_nocanon = getOptionalSaslBoolOption(opts, "nocanon", nocanon, xsink);
        if (*xsink) {
            return -1;
        }
        int channel_binding = 0;
        bool has_channel_binding = parseSaslChannelBinding(opts, channel_binding, xsink);
        if (*xsink) {
            return -1;
        }

        // convert optional strings to UTF-8 (stack-allocated)
        QoreString authcid_buf, authzid_buf, realm_buf, password_buf, secprops_buf;
        if (authcid_node) {
            QoreStringValueHelper tmp(authcid_node, QCS_UTF8, xsink);
            if (*xsink) {
                return -1;
            }
            authcid_buf = **tmp;
        }
        if (authzid_node) {
            QoreStringValueHelper tmp(authzid_node, QCS_UTF8, xsink);
            if (*xsink) {
                return -1;
            }
            authzid_buf = **tmp;
        }
        if (realm_node) {
            QoreStringValueHelper tmp(realm_node, QCS_UTF8, xsink);
            if (*xsink) {
                return -1;
            }
            realm_buf = **tmp;
        }
        if (password_node) {
            QoreStringValueHelper tmp(password_node, QCS_UTF8, xsink);
            if (*xsink) {
                return -1;
            }
            password_buf = **tmp;
        }
        if (secprops_node) {
            QoreStringValueHelper tmp(secprops_node, QCS_UTF8, xsink);
            if (*xsink) {
                return -1;
            }
            if (tmp->empty()) {
                xsink->raiseException("LDAP-SASL-BIND-ERROR", "'secprops' key cannot be empty");
                return -1;
            }
            secprops_buf = **tmp;
        }

        // set up interaction data
        QoreSaslInteractData interact_data;
        interact_data.authcid = authcid_node ? authcid_buf.c_str() : nullptr;
        interact_data.authzid = authzid_node ? authzid_buf.c_str() : nullptr;
        interact_data.realm = realm_node ? realm_buf.c_str() : nullptr;
        interact_data.password = password_node ? password_buf.c_str() : nullptr;

        AutoLocker al(m);
        if (checkUseIntern("saslBind", xsink)) {
            return -1;
        }

        // Sandboxed callers may use only explicit-credential / anonymous SASL mechanisms (never GSSAPI or EXTERNAL,
        // as no caller-supplied client certificate can be configured here and GSSAPI/EXTERNAL use process credentials).
        {
            QoreSandboxManagerHelper smh(QoreSandboxManagerHelper::Policy);
            if (smh) {
                static const char* const allowed_mechs[] = {
                    "ANONYMOUS", "PLAIN", "CRAM-MD5", "DIGEST-MD5",
                    "SCRAM-SHA-1", "SCRAM-SHA-256", "SCRAM-SHA-512", "OAUTHBEARER",
                };
                const char* p = mechstr->c_str();
                bool saw_tok = false;
                while (*p) {
                    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') {
                        ++p;
                    }
                    if (!*p) {
                        break;
                    }
                    const char* start = p;
                    while (*p && *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n') {
                        ++p;
                    }
                    saw_tok = true;
                    std::string tok(start, static_cast<size_t>(p - start));
                    bool ok = false;
                    for (const char* a : allowed_mechs) {
                        if (!strcasecmp(tok.c_str(), a)) {
                            ok = true;
                            break;
                        }
                    }
                    if (!ok) {
                        xsink->raiseException("LDAP-SASL-BIND-ERROR",
                            "option 'mechanism' value '%s' is not allowed for sandboxed code", tok.c_str());
                        return -1;
                    }
                }
                if (!saw_tok) {
                    xsink->raiseException("LDAP-SASL-BIND-ERROR",
                        "option 'mechanism' must be non-empty for sandboxed code");
                    return -1;
                }
            }
        }

        // Check for interrupt before SASL bind
        if (qore_check_cancel(xsink)) {
            return -1;
        }

        if (secprops_node && ldap_set_option(ldp, LDAP_OPT_X_SASL_SECPROPS, secprops_buf.c_str())) {
            xsink->raiseException("LDAP-ERROR",
                "failed to set LDAP_OPT_X_SASL_SECPROPS in LdapClient::saslBind(); ldap_set_option() failed");
            return -1;
        }
        if (has_ssf_min && setLdapIntOption("saslBind", "LDAP_OPT_X_SASL_SSF_MIN",
                LDAP_OPT_X_SASL_SSF_MIN, ssf_min, xsink)) {
            return -1;
        }
        if (has_ssf_max && setLdapIntOption("saslBind", "LDAP_OPT_X_SASL_SSF_MAX",
                LDAP_OPT_X_SASL_SSF_MAX, ssf_max, xsink)) {
            return -1;
        }
        if (has_maxbufsize && setLdapIntOption("saslBind", "LDAP_OPT_X_SASL_MAXBUFSIZE",
                LDAP_OPT_X_SASL_MAXBUFSIZE, maxbufsize, xsink)) {
            return -1;
        }
        if (has_external_ssf && setLdapIntOption("saslBind", "LDAP_OPT_X_SASL_SSF_EXTERNAL",
                LDAP_OPT_X_SASL_SSF_EXTERNAL, external_ssf, xsink)) {
            return -1;
        }
        if (has_nocanon && setLdapIntOption("saslBind", "LDAP_OPT_X_SASL_NOCANON",
                LDAP_OPT_X_SASL_NOCANON, nocanon, xsink)) {
            return -1;
        }
#ifdef HAVE_LDAP_SASL_CBINDING
        if (has_channel_binding && setLdapIntOption("saslBind", "LDAP_OPT_X_SASL_CBINDING",
                LDAP_OPT_X_SASL_CBINDING, channel_binding, xsink)) {
            return -1;
        }
#else
        // parseSaslChannelBinding() already rejects "channel-binding" at parse time
        // when the library lacks support, so has_channel_binding is always false here
        (void)has_channel_binding;
        (void)channel_binding;
#endif

        // set timeout on connection before calling the synchronous SASL bind
        if (my_timeout_ms) {
            TimeoutHelper timeout(my_timeout_ms);
            ldap_set_option(ldp, LDAP_OPT_TIMEOUT, &timeout);
        }

        int rc = ldap_sasl_interactive_bind_s(ldp, nullptr, mechstr->c_str(),
            nullptr, nullptr, LDAP_SASL_QUIET, qore_sasl_interact_cb, &interact_data);

        // restore default timeout
        if (my_timeout_ms) {
            TimeoutHelper timeout(timeout_ms);
            ldap_set_option(ldp, LDAP_OPT_TIMEOUT, &timeout);
        }

        if (rc != LDAP_SUCCESS) {
            doLdapError("saslBind", "ldap_sasl_interactive_bind_s", rc, xsink);
            return -1;
        }

        return 0;
    }

    DLLLOCAL int setMaxResponseSize(QoreValue val, ExceptionSink* xsink) {
        int64 limit = 0;
        if (parseMaxResponseSize(val, limit, xsink)) {
            return -1;
        }
        AutoLocker al(m);
        max_response_size = limit;
        return 0;
    }

    DLLLOCAL int64 getMaxResponseSize() const {
        AutoLocker al(m);
        return max_response_size;
    }

    // Helper: extract one LDAP entry message and append to hash h
    DLLLOCAL void extractSingleEntry(QoreHashNode* h, LDAPMessage* e, int& entry_index, size_t& response_bytes,
            int64 limit, ExceptionSink* xsink, const strset_t* search_binary = nullptr) {
        char* p = ldap_get_dn(ldp, e);
        QoreStringMaker fallback_key("<entry-%d>", entry_index);
        const char* dn_key = p ? p : fallback_key.c_str();
        size_t dn_len = p ? strlen(p) : fallback_key.size();

        if (accountResponseBytes(response_bytes, dn_len + 8, limit, xsink)) {
            if (p) {
                ldap_memfree(p);
            }
            return;
        }

        ReferenceHolder<QoreHashNode> he(new QoreHashNode, xsink);

        BerElement* ber = nullptr;
        char* attr = ldap_first_attribute(ldp, e, &ber);
        for (; attr; attr = ldap_next_attribute(ldp, e, ber)) {
            if (accountResponseBytes(response_bytes, strlen(attr) + 8, limit, xsink)) {
                ldap_memfree(attr);
                if (ber) {
                    ber_free(ber, 0);
                }
                if (p) {
                    ldap_memfree(p);
                }
                return;
            }

            struct berval** vals;
            ReferenceHolder<> aval(xsink);
            QoreListNode* al = 0;
            if ((vals = ldap_get_values_len(ldp, e, attr))) {
                bool is_binary = isBinaryAttribute(attr, search_binary);
                for (unsigned j = 0; vals[j]; ++j) {
                    if (accountResponseBytes(response_bytes, vals[j]->bv_len + 8, limit, xsink)) {
                        ber_bvecfree(vals);
                        ldap_memfree(attr);
                        if (ber) {
                            ber_free(ber, 0);
                        }
                        if (p) {
                            ldap_memfree(p);
                        }
                        return;
                    }
                    AbstractQoreNode* val_node;
                    if (is_binary) {
                        BinaryNode* bn = new BinaryNode;
                        bn->append(vals[j]->bv_val, vals[j]->bv_len);
                        val_node = bn;
                    } else {
                        val_node = new QoreStringNode(vals[j]->bv_val, vals[j]->bv_len, QCS_UTF8);
                    }
                    if (!j) {
                        aval = val_node;
                    } else {
                        if (j == 1) {
                            al = new QoreListNode(autoTypeInfo);
                            al->push(aval.release(), xsink);
                            aval = al;
                        }
                        al->push(val_node, xsink);
                    }
                }
                ber_bvecfree(vals);
            }
            he->setKeyValue(attr, aval.release(), 0);
            ldap_memfree(attr);
        }
        if (ber) {
            ber_free(ber, 0);
        }

        h->setKeyValue(dn_key, he.release(), 0);
        if (p) {
            ldap_memfree(p);
        }
        ++entry_index;
    }

    // Helper: read search results for one ldap_search_ext() msgid.
    // When effective_limit == 0, uses LDAP_MSG_ALL (exact legacy path).
    // When effective_limit > 0, reads message by message (LDAP_MSG_ONE) under a single overall deadline,
    // accounting each entry as it arrives and calling ldap_abandon_ext() if the limit is exceeded.
    DLLLOCAL int readSearchResults(int msgid, int my_timeout_ms, QoreHashNode* h, int& entry_index,
            size_t& response_bytes, int64 effective_limit, ExceptionSink* xsink,
            const strset_t* search_binary = nullptr, LDAPControl*** resp_ctrls = nullptr) {
        if (effective_limit <= 0) {
            LDAPMessage* res = nullptr;
            TimeoutHelper timeout(my_timeout_ms);
            if (checkLdapResult("search", "ldap_search_ext", msgid, ldap_result(ldp, msgid, LDAP_MSG_ALL,
                    my_timeout_ms ? &timeout : nullptr, &res), res, xsink)) {
                assert(!res);
                return -1;
            }
            ON_BLOCK_EXIT(ldap_msgfree, res);
            if (checkSearchResult(res, xsink, resp_ctrls)) {
                if (resp_ctrls && *resp_ctrls) {
                    ldap_controls_free(*resp_ctrls);
                    *resp_ctrls = nullptr;
                }
                return -1;
            }
            for (LDAPMessage* e = ldap_first_entry(ldp, res); e; e = ldap_next_entry(ldp, e)) {
                extractSingleEntry(h, e, entry_index, response_bytes, 0, xsink, search_binary);
                if (*xsink) {
                    return -1;
                }
            }
            return 0;
        }

        // effective_limit > 0: stream message by message with a single overall deadline
        const bool has_timeout = my_timeout_ms > 0;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(my_timeout_ms);

        while (true) {
            if (qore_check_cancel(xsink)) {
                ldap_abandon_ext(ldp, msgid, nullptr, nullptr);
                return -1;
            }

            TimeoutHelper remaining_tv(0);
            struct timeval* tv_ptr = nullptr;
            if (has_timeout) {
                auto now = std::chrono::steady_clock::now();
                if (now >= deadline) {
                    ldap_abandon_ext(ldp, msgid, nullptr, nullptr);
                    doLdapError("search", "ldap_search_ext", LDAP_TIMEOUT, xsink);
                    return -1;
                }
                auto rem_ms = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count();
                if (rem_ms <= 0) {
                    rem_ms = 1;
                }
                remaining_tv = static_cast<int>(rem_ms);
                tv_ptr = &remaining_tv;
            }

            LDAPMessage* msg = nullptr;
            int rc = ldap_result(ldp, msgid, LDAP_MSG_ONE, tv_ptr, &msg);
            if (checkLdapResult("search", "ldap_search_ext", msgid, rc, msg, xsink)) {
                assert(!msg);
                return -1;
            }

            ON_BLOCK_EXIT(ldap_msgfree, msg);
            if (rc == LDAP_RES_SEARCH_ENTRY) {
                extractSingleEntry(h, msg, entry_index, response_bytes, effective_limit, xsink, search_binary);
                if (*xsink) {
                    ldap_abandon_ext(ldp, msgid, nullptr, nullptr);
                    return -1;
                }
            } else if (rc == LDAP_RES_SEARCH_RESULT) {
                if (checkSearchResult(msg, xsink, resp_ctrls)) {
                    if (resp_ctrls && *resp_ctrls) {
                        ldap_controls_free(*resp_ctrls);
                        *resp_ctrls = nullptr;
                    }
                    return -1;
                }
                return 0;
            }
        }
    }

    DLLLOCAL QoreHashNode* search(ExceptionSink* xsink, const QoreStringNode* base, int scope, const QoreStringNode* filter, const QoreListNode* attrl = 0, bool attrsonly = false, int my_timeout_ms = 0, const QoreListNode* server_controls = nullptr, const strset_t* search_binary = nullptr, int64 override_limit = -1) {
        // convert strings to UTF-8 if necessary
        QoreStringValueHelper bstr(base, QCS_UTF8, xsink);
        if (*xsink)
            return 0;

        QoreStringValueHelper fstr(filter, QCS_UTF8, xsink);
        if (*xsink)
            return 0;

        // get attribute list
        AttrListHelper attrs(attrl, xsink);
        if (*xsink)
            return 0;

        // build server controls array
        LdapControlListHelper sctrls(server_controls, xsink);
        if (*xsink)
            return 0;

        AutoLocker al(m);
        if (checkUseIntern("search", xsink))
            return 0;

        // Check for interrupt before search
        if (qore_check_cancel(xsink))
            return 0;

        int64 effective_limit = override_limit >= 0 ? override_limit : max_response_size;

        int msgid;
        if (checkLdapError("search", "ldap_search_ext", ldap_search_ext(ldp, bstr->getBuffer(), scope, fstr->empty() ? 0 : fstr->getBuffer(), *attrs, (int)attrsonly, sctrls, 0, 0, 0, &msgid), xsink))
            return 0;

        ReferenceHolder<QoreHashNode> h(new QoreHashNode, xsink);
        int entry_index = 0;
        size_t response_bytes = 0;
        if (readSearchResults(msgid, my_timeout_ms, *h, entry_index, response_bytes, effective_limit, xsink, search_binary)) {
            return nullptr;
        }
        return h.release();
    }

    // Helper: extract entries from an LDAP result message and append to hash h
    DLLLOCAL void extractSearchEntries(QoreHashNode* h, LDAPMessage* res, int& entry_index, ExceptionSink* xsink, const strset_t* search_binary = nullptr) {
        LDAPMessage* e = ldap_first_entry(ldp, res);
        for (; e; e = ldap_next_entry(ldp, e), ++entry_index) {
            ReferenceHolder<QoreHashNode> he(new QoreHashNode, xsink);

            BerElement* ber;
            char* attr = ldap_first_attribute(ldp, e, &ber);
            for (; attr; attr = ldap_next_attribute(ldp, e, ber)) {
                struct berval** vals;
                ReferenceHolder<> aval(xsink);
                QoreListNode* al = 0;
                if ((vals = ldap_get_values_len(ldp, e, attr))) {
                    bool is_binary = isBinaryAttribute(attr, search_binary);
                    for (unsigned j = 0; vals[j]; ++j) {
                        AbstractQoreNode* val_node;
                        if (is_binary) {
                            BinaryNode* bn = new BinaryNode;
                            bn->append(vals[j]->bv_val, vals[j]->bv_len);
                            val_node = bn;
                        } else {
                            val_node = new QoreStringNode(vals[j]->bv_val, vals[j]->bv_len, QCS_UTF8);
                        }
                        if (!j) {
                            aval = val_node;
                        } else {
                            if (j == 1) {
                                al = new QoreListNode(autoTypeInfo);
                                al->push(aval.release(), xsink);
                                aval = al;
                            }
                            al->push(val_node, xsink);
                        }
                    }
                    ber_bvecfree(vals);
                }
                he->setKeyValue(attr, aval.release(), 0);
                ldap_memfree(attr);
            }
            if (ber) {
                ber_free(ber, 0);
            }

            char* p = ldap_get_dn(ldp, e);
            if (p) {
                h->setKeyValue(p, he.release(), 0);
                ldap_memfree(p);
            } else {
                QoreStringMaker key("<entry-%d>", entry_index);
                h->setKeyValue(key.c_str(), he.release(), 0);
            }
        }
    }

    //! makes a paged search (RFC 2696) and returns the entries of all pages, or of one page
    /** @param page_cookie if not nullptr, only one page is read: the one that this cookie of the page before stands for,
        or the first one if it is empty
        @param next_cookie set if \a page_cookie is not nullptr: the cookie for the next page; empty after the last one
    */
    DLLLOCAL QoreHashNode* searchPaged(ExceptionSink* xsink, const QoreStringNode* base, int scope, const QoreStringNode* filter, const QoreListNode* attrl = 0, bool attrsonly = false, int page_size = 500, int my_timeout_ms = 0, const QoreListNode* extra_controls = nullptr, const strset_t* search_binary = nullptr,
            const BinaryNode* page_cookie = nullptr, SimpleRefHolder<BinaryNode>* next_cookie = nullptr, int64 override_limit = -1) {
        // convert strings to UTF-8 if necessary
        QoreStringValueHelper bstr(base, QCS_UTF8, xsink);
        if (*xsink) {
            return nullptr;
        }
        QoreStringValueHelper fstr(filter, QCS_UTF8, xsink);
        if (*xsink) {
            return nullptr;
        }
        AttrListHelper attrs(attrl, xsink);
        if (*xsink) {
            return nullptr;
        }
        // build extra server controls
        LdapControlListHelper extra_sctrls(extra_controls, xsink);
        if (*xsink) {
            return nullptr;
        }

        AutoLocker al(m);
        if (checkUseIntern("search", xsink)) {
            return nullptr;
        }
        if (qore_check_cancel(xsink)) {
            return nullptr;
        }

        ReferenceHolder<QoreHashNode> h(new QoreHashNode, xsink);
        int entry_index = 0;
        size_t response_bytes = 0;
        int64 effective_limit = override_limit >= 0 ? override_limit : max_response_size;
        struct berval cookie = {0, nullptr};
        if (page_cookie && page_cookie->size()) {
            struct berval bv = {page_cookie->size(),
                const_cast<char*>(static_cast<const char*>(page_cookie->getPtr()))};
            if (!ber_dupbv(&cookie, &bv)) {
                doLdapError("search", "ber_dupbv", LDAP_NO_MEMORY, xsink);
                return nullptr;
            }
        }

        do {
            // check for cancellation between pages
            if (qore_check_cancel(xsink)) {
                if (cookie.bv_val) {
                    ber_memfree(cookie.bv_val);
                }
                return nullptr;
            }

            // create paged results control
            LDAPControl* page_ctrl = nullptr;
            int rc = ldap_create_page_control(ldp, page_size, &cookie, 0, &page_ctrl);
            if (rc != LDAP_SUCCESS) {
                if (cookie.bv_val) {
                    ber_memfree(cookie.bv_val);
                }
                doLdapError("search", "ldap_create_page_control", rc, xsink);
                return nullptr;
            }

            // build combined controls array: paged control + any extra controls
            std::vector<LDAPControl*> ctrl_array;
            ctrl_array.push_back(page_ctrl);
            LDAPControl** extra = extra_sctrls.getControls();
            if (extra) {
                for (int i = 0; extra[i]; ++i) {
                    ctrl_array.push_back(extra[i]);
                }
            }
            ctrl_array.push_back(nullptr);

            int msgid;
            rc = ldap_search_ext(ldp,
                bstr->getBuffer(),
                scope,
                fstr->empty() ? nullptr : fstr->getBuffer(),
                *attrs, (int)attrsonly,
                ctrl_array.data(), nullptr, nullptr, 0, &msgid);

            ldap_control_free(page_ctrl);

            if (rc != LDAP_SUCCESS) {
                if (cookie.bv_val) {
                    ber_memfree(cookie.bv_val);
                }
                doLdapError("search", "ldap_search_ext", rc, xsink);
                return nullptr;
            }

            // free old cookie
            if (cookie.bv_val) {
                ber_memfree(cookie.bv_val);
                cookie.bv_val = nullptr;
                cookie.bv_len = 0;
            }

            LDAPControl** resp_ctrls = nullptr;
            if (readSearchResults(msgid, my_timeout_ms, *h, entry_index, response_bytes, effective_limit, xsink,
                    search_binary, &resp_ctrls)) {
                return nullptr;
            }

            if (resp_ctrls) {
                for (int i = 0; resp_ctrls[i]; ++i) {
                    if (!strcmp(resp_ctrls[i]->ldctl_oid, LDAP_CONTROL_PAGEDRESULTS)) {
                        ber_int_t total_count = 0;
                        // without the cookie, this would look like the last page
                        // the library reads a value even if there is none
                        rc = resp_ctrls[i]->ldctl_value.bv_len
                            ? ldap_parse_pageresponse_control(ldp, resp_ctrls[i], &total_count, &cookie)
                            : LDAP_DECODING_ERROR;
                        if (rc != LDAP_SUCCESS) {
                            doLdapError("search", "ldap_parse_pageresponse_control", rc, xsink);
                        }
                        break;
                    }
                }
                ldap_controls_free(resp_ctrls);
            }
            // an error while the entries were read ends the search
        } while (!*xsink && !page_cookie && cookie.bv_val && cookie.bv_len > 0);

        if (page_cookie) {
            *next_cookie = new BinaryNode;
            if (cookie.bv_val) {
                (*next_cookie)->append(cookie.bv_val, cookie.bv_len);
            }
        }

        if (cookie.bv_val) {
            ber_memfree(cookie.bv_val);
        }

        return *xsink ? nullptr : h.release();
    }

    DLLLOCAL int add(ExceptionSink* xsink, const QoreStringNode* dn, const QoreHashNode* attr, int my_timeout_ms = 0, const QoreListNode* server_controls = nullptr) {
        // convert strings to UTF-8 if necessary
        QoreStringValueHelper dnstr(dn, QCS_UTF8, xsink);
        if (*xsink)
            return -1;

        ModListHelper mods(xsink, attr);
        if (*xsink)
            return -1;

        // build server controls array
        LdapControlListHelper sctrls(server_controls, xsink);
        if (*xsink)
            return -1;

        AutoLocker al(m);
        if (checkUseIntern("add", xsink))
            return -1;

        // Check for interrupt before add
        if (qore_check_cancel(xsink))
            return -1;

        int msgid;
        if (checkLdapError("add", "ldap_add_ext", ldap_add_ext(ldp, dnstr->empty() ? 0 : dnstr->getBuffer(), (LDAPMod**)*mods, sctrls, 0, &msgid), xsink))
            return -1;

        LDAPMessage* res = 0;
        TimeoutHelper timeout(my_timeout_ms);

        if (checkLdapResult("add", "ldap_add_ext", msgid, ldap_result(ldp, msgid, LDAP_MSG_ALL, my_timeout_ms ? &timeout : 0, &res), res, xsink)) {
            assert(!res);
            return -1;
        }

        return checkFreeResult("add", "ldap_add_ext", res, xsink);
    }

    DLLLOCAL int modify(ExceptionSink* xsink, const QoreStringNode* dn, const QoreListNode* ml, int my_timeout_ms = 0, const QoreListNode* server_controls = nullptr) {
        // convert strings to UTF-8 if necessary
        QoreStringValueHelper dnstr(dn, QCS_UTF8, xsink);
        if (*xsink)
            return -1;

        ModListHelper mods(xsink, ml);
        if (*xsink)
            return -1;

        // build server controls array
        LdapControlListHelper sctrls(server_controls, xsink);
        if (*xsink)
            return -1;

        AutoLocker al(m);
        if (checkUseIntern("modify", xsink))
            return -1;

        // Check for interrupt before modify
        if (qore_check_cancel(xsink))
            return -1;

        int msgid;
        if (checkLdapError("modify", "ldap_modify_ext", ldap_modify_ext(ldp, dnstr->empty() ? 0 : dnstr->getBuffer(), (LDAPMod**)*mods, sctrls, 0, &msgid), xsink))
            return -1;

        LDAPMessage* res = 0;
        TimeoutHelper timeout(my_timeout_ms);

        if (checkLdapResult("modify", "ldap_modify_ext", msgid, ldap_result(ldp, msgid, LDAP_MSG_ALL, my_timeout_ms ? &timeout : 0, &res), res, xsink)) {
            assert(!res);
            return -1;
        }

        return checkFreeResult("modify", "ldap_modify_ext", res, xsink);
    }

    DLLLOCAL int del(ExceptionSink* xsink, const QoreStringNode* dn, int my_timeout_ms = 0, const QoreListNode* server_controls = nullptr) {
        // convert strings to UTF-8 if necessary
        QoreStringValueHelper dnstr(dn, QCS_UTF8, xsink);
        if (*xsink)
            return -1;

        // build server controls array
        LdapControlListHelper sctrls(server_controls, xsink);
        if (*xsink)
            return -1;

        AutoLocker al(m);
        if (checkUseIntern("del", xsink))
            return -1;

        // Check for interrupt before delete
        if (qore_check_cancel(xsink))
            return -1;

        int msgid;
        if (checkLdapError("del", "ldap_delete_ext", ldap_delete_ext(ldp, dnstr->empty() ? 0 : dnstr->getBuffer(), sctrls, 0, &msgid), xsink))
            return -1;

        LDAPMessage* res = 0;
        TimeoutHelper timeout(my_timeout_ms);

        if (checkLdapResult("del", "ldap_delete_ext", msgid, ldap_result(ldp, msgid, LDAP_MSG_ALL, my_timeout_ms ? &timeout : 0, &res), res, xsink)) {
            assert(!res);
            return -1;
        }

        return checkFreeResult("del", "ldap_delete_ext", res, xsink);
    }

    DLLLOCAL bool compare(ExceptionSink* xsink, const QoreStringNode* dn, const QoreStringNode* attr, const QoreListNode* vl, int my_timeout_ms = 0, const QoreListNode* server_controls = nullptr) {
        // convert strings to UTF-8 if necessary
        QoreStringValueHelper dnstr(dn, QCS_UTF8, xsink);
        if (*xsink)
            return false;

        QoreStringValueHelper attrstr(attr, QCS_UTF8, xsink);
        if (*xsink)
            return false;

        BervalListHelper bval(vl, xsink);
        if (*xsink)
            return false;

        // build server controls array
        LdapControlListHelper sctrls(server_controls, xsink);
        if (*xsink)
            return false;

        AutoLocker al(m);
        if (checkUseIntern("compare", xsink))
            return false;

        // Check for interrupt before compare
        if (qore_check_cancel(xsink))
            return false;

        int msgid;
        if (checkLdapError("compare", "ldap_compare_ext", ldap_compare_ext(ldp, dnstr->empty() ? 0 : dnstr->getBuffer(), attrstr->empty() ? 0 : attrstr->getBuffer(), **bval, sctrls, 0, &msgid), xsink))
            return false;

        LDAPMessage* res = 0;
        TimeoutHelper timeout(my_timeout_ms);

        if (checkLdapResult("compare", "ldap_compare_ext", msgid, ldap_result(ldp, msgid, LDAP_MSG_ALL, my_timeout_ms ? &timeout : 0, &res), res, xsink)) {
            assert(!res);
            return false;
        }

        QoreLdapParseResultHelper prh("compare", "ldap_compare_ext", this, res, xsink);
        if (*xsink)
            return false;

        int rc = prh.getError();
        if (rc == LDAP_COMPARE_TRUE)
            return true;
        if (rc == LDAP_COMPARE_FALSE)
            return false;

        prh.check();
        return false;
    }

    DLLLOCAL int rename(ExceptionSink* xsink, const QoreStringNode* dn, const QoreStringNode* newrdn, const QoreStringNode* newparent, bool deleteoldrdn = true, int my_timeout_ms = 0, const QoreListNode* server_controls = nullptr) {
        // convert strings to UTF-8 if necessary
        QoreStringValueHelper dnstr(dn, QCS_UTF8, xsink);
        if (*xsink)
            return -1;

        QoreStringValueHelper newrdnstr(newrdn, QCS_UTF8, xsink);
        if (*xsink)
            return -1;

        QoreStringValueHelper newparentstr(newparent, QCS_UTF8, xsink);
        if (*xsink)
            return -1;

        // build server controls array
        LdapControlListHelper sctrls(server_controls, xsink);
        if (*xsink)
            return -1;

        AutoLocker al(m);
        if (checkUseIntern("rename", xsink))
            return -1;

        // Check for interrupt before rename
        if (qore_check_cancel(xsink))
            return -1;

        int msgid;
        if (checkLdapError("rename", "ldap_rename", ldap_rename(ldp, dnstr->empty() ? 0 : dnstr->getBuffer(), newrdnstr->empty() ? 0 : newrdnstr->getBuffer(), newparentstr->empty() ? 0 : newparentstr->getBuffer(), (int)deleteoldrdn, sctrls, 0, &msgid), xsink))
            return -1;

        LDAPMessage* res = 0;
        TimeoutHelper timeout(my_timeout_ms);

        if (checkLdapResult("rename", "ldap_rename", msgid, ldap_result(ldp, msgid, LDAP_MSG_ALL, my_timeout_ms ? &timeout : 0, &res), res, xsink)) {
            assert(!res);
            return -1;
        }

        return checkFreeResult("rename", "ldap_rename", res, xsink);
    }

    DLLLOCAL int passwd(ExceptionSink* xsink, const QoreStringNode* dn, const QoreStringNode* op, const QoreStringNode* np, int my_timeout_ms = 0, const QoreListNode* server_controls = nullptr) {
        // convert strings to UTF-8 if necessary
        QoreStringBervalHelper dnstr(dn, xsink);
        if (*xsink)
            return -1;

        QoreStringBervalHelper opstr(op, xsink);
        if (*xsink)
            return -1;

        QoreStringBervalHelper npstr(np, xsink);
        if (*xsink)
            return -1;

        // build server controls array
        LdapControlListHelper sctrls(server_controls, xsink);
        if (*xsink)
            return -1;

        AutoLocker al(m);
        if (checkUseIntern("passwd", xsink))
            return -1;

        // Check for interrupt before passwd
        if (qore_check_cancel(xsink))
            return -1;

        int msgid;
        if (checkLdapError("passwd", "ldap_passwd", ldap_passwd(ldp, &dnstr, &opstr, &npstr, sctrls, 0, &msgid), xsink))
            return -1;

        LDAPMessage* res = 0;
        TimeoutHelper timeout(my_timeout_ms);

        if (checkLdapResult("passwd", "ldap_passwd", msgid, ldap_result(ldp, msgid, LDAP_MSG_ALL, my_timeout_ms ? &timeout : 0, &res), res, xsink)) {
            assert(!res);
            return -1;
        }

        return checkFreeResult("passwd", "ldap_passwd", res, xsink);
    }

    DLLLOCAL QoreHashNode* extendedOp(ExceptionSink* xsink, const QoreStringNode* oid, const BinaryNode* value = nullptr, int my_timeout_ms = 0) {
        // convert OID to UTF-8
        QoreStringValueHelper oidstr(oid, QCS_UTF8, xsink);
        if (*xsink) {
            return nullptr;
        }

        // prepare request data
        struct berval reqdata = {0, nullptr};
        if (value && value->size() > 0) {
            reqdata.bv_val = (char*)value->getPtr();
            reqdata.bv_len = value->size();
        }

        AutoLocker al(m);
        if (checkUseIntern("extendedOp", xsink)) {
            return nullptr;
        }

        // Check for interrupt
        if (qore_check_cancel(xsink)) {
            return nullptr;
        }

        int msgid;
        if (checkLdapError("extendedOp", "ldap_extended_operation",
                ldap_extended_operation(ldp, oidstr->c_str(),
                    value && value->size() > 0 ? &reqdata : nullptr,
                    nullptr, nullptr, &msgid), xsink)) {
            return nullptr;
        }

        LDAPMessage* res = nullptr;
        TimeoutHelper timeout(my_timeout_ms);

        if (checkLdapResult("extendedOp", "ldap_extended_operation",
                msgid, ldap_result(ldp, msgid, LDAP_MSG_ALL,
                    my_timeout_ms ? &timeout : nullptr, &res), res, xsink)) {
            assert(!res);
            return nullptr;
        }

        ON_BLOCK_EXIT(ldap_msgfree, res);

        // parse extended result
        char* retoid = nullptr;
        struct berval* retdata = nullptr;
        int rc = ldap_parse_extended_result(ldp, res, &retoid, &retdata, 0);
        if (rc != LDAP_SUCCESS) {
            if (retoid) {
                ldap_memfree(retoid);
            }
            if (retdata) {
                ber_bvfree(retdata);
            }
            doLdapError("extendedOp", "ldap_parse_extended_result", rc, xsink);
            return nullptr;
        }

        // check the result code from the response
        int err = 0;
        ldap_parse_result(ldp, res, &err, nullptr, nullptr, nullptr, nullptr, 0);
        if (err != LDAP_SUCCESS) {
            if (retoid) {
                ldap_memfree(retoid);
            }
            if (retdata) {
                ber_bvfree(retdata);
            }
            doLdapError("extendedOp", "ldap_extended_operation", err, xsink);
            return nullptr;
        }

        // build result hash
        size_t ext_bytes = 0;
        if (retoid && accountResponseBytes(ext_bytes, strlen(retoid) + 8, max_response_size, xsink)) {
            ldap_memfree(retoid);
            if (retdata) {
                ber_bvfree(retdata);
            }
            return nullptr;
        }
        if (retdata && retdata->bv_len > 0 && accountResponseBytes(ext_bytes, retdata->bv_len + 8, max_response_size, xsink)) {
            if (retoid) {
                ldap_memfree(retoid);
            }
            ber_bvfree(retdata);
            return nullptr;
        }

        ReferenceHolder<QoreHashNode> h(new QoreHashNode(autoTypeInfo), xsink);
        if (retoid) {
            h->setKeyValue("oid", new QoreStringNode(retoid), xsink);
            ldap_memfree(retoid);
        }
        if (retdata && retdata->bv_len > 0) {
            BinaryNode* bn = new BinaryNode;
            bn->append(retdata->bv_val, retdata->bv_len);
            h->setKeyValue("value", bn, xsink);
        }
        if (retdata) {
            ber_bvfree(retdata);
        }

        return h.release();
    }

    DLLLOCAL BinaryNode* txnStart(ExceptionSink* xsink, int my_timeout_ms = 0) {
        AutoLocker al(m);
        if (checkUseIntern("txnStart", xsink)) {
            return nullptr;
        }
        if (qore_check_cancel(xsink)) {
            return nullptr;
        }

        // set timeout before synchronous call
        if (my_timeout_ms) {
            TimeoutHelper timeout(my_timeout_ms);
            ldap_set_option(ldp, LDAP_OPT_TIMEOUT, &timeout);
        }

        struct berval* txnid = nullptr;
        int rc = ldap_txn_start_s(ldp, nullptr, nullptr, &txnid);
        std::unique_ptr<berval, decltype(&ber_bvfree)> txnid_holder(txnid, &ber_bvfree);

        // restore default timeout
        if (my_timeout_ms) {
            TimeoutHelper timeout(timeout_ms);
            ldap_set_option(ldp, LDAP_OPT_TIMEOUT, &timeout);
        }

        if (referrals.check(xsink)) {
            return nullptr;
        }
        if (rc != LDAP_SUCCESS) {
            doLdapError("txnStart", "ldap_txn_start_s", rc, xsink);
            return nullptr;
        }

        // Transaction IDs are opaque and OpenLDAP deliberately uses a zero-length ID.
        if (!txnid || (txnid->bv_len && !txnid->bv_val)) {
            xsink->raiseException("LDAP-TXN-ERROR", "ldap_txn_start_s returned a missing or invalid transaction ID");
            return nullptr;
        }

        ReferenceHolder<BinaryNode> bn(new BinaryNode, xsink);
        if (txnid->bv_len) {
            bn->append(txnid->bv_val, txnid->bv_len);
        }
        return bn.release();
    }

    DLLLOCAL int txnEnd(ExceptionSink* xsink, const BinaryNode* txnid, bool commit, int my_timeout_ms = 0) {
        if (!txnid) {
            xsink->raiseException("LDAP-TXN-ERROR", "missing transaction ID");
            return -1;
        }

        char empty_value = 0;
        struct berval bv;
        bv.bv_len = txnid->size();
        bv.bv_val = bv.bv_len
            ? const_cast<char*>(static_cast<const char*>(txnid->getPtr())) : &empty_value;

        AutoLocker al(m);
        if (checkUseIntern("txnEnd", xsink)) {
            return -1;
        }
        if (qore_check_cancel(xsink)) {
            return -1;
        }

        // set timeout before synchronous call
        if (my_timeout_ms) {
            TimeoutHelper timeout(my_timeout_ms);
            ldap_set_option(ldp, LDAP_OPT_TIMEOUT, &timeout);
        }

        int retidp = 0;
        int rc = ldap_txn_end_s(ldp, commit ? 1 : 0, &bv, nullptr, nullptr, &retidp);

        // restore default timeout
        if (my_timeout_ms) {
            TimeoutHelper timeout(timeout_ms);
            ldap_set_option(ldp, LDAP_OPT_TIMEOUT, &timeout);
        }

        if (referrals.check(xsink)) {
            return -1;
        }
        if (rc != LDAP_SUCCESS) {
            QoreStringNode* desc = getErrorText("txnEnd", "ldap_txn_end_s", rc);
            if (retidp > 0) {
                desc->sprintf(" (failed operation message ID: %d)", retidp);
            }
            xsink->raiseException("LDAP-TXN-ERROR", desc);
            return -1;
        }

        return 0;
    }

    DLLLOCAL QoreStringNode* getUriStr() const {
        assert(uri);
        return uri->stringRefSelf();
    }

    DLLLOCAL static QoreStringNode* checkLibrary() {
        QoreLDAPAPIInfoHelper ai;
        int ec = ai.init();
        if (ec)
            return new QoreStringNodeMaker("the openldap library returned error code %d: %s to the ldap_get_option(LDAP_OPT_API_INFO) function", ec, ldap_err2string(ec));

        QoreStringNode *ret = ai.checkVersion();
        return ret;
    }

    DLLLOCAL static QoreHashNode* getInfo() {
        QoreHashNode* h = new QoreHashNode;

        QoreLDAPAPIInfoHelper ai;
        if (ai.init())
            return h;

        ai.fillInfoHash(h);
        return h;
    }
};

#endif
