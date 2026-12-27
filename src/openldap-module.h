/* -*- mode: c++; indent-tabs-mode: nil -*- */
/*
  openldap-module.h

  Qore Programming Language

  Copyright 2003 - 2026 David Nichols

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

#ifndef _QORE_OPENLDAP_MODULE_H
#define _QORE_OPENLDAP_MODULE_H

#include <config.h>

#include <qore/Qore.h>
#include <qore/QoreSandboxManager.h>

#include <ldap.h>
#include <sasl/sasl.h>

// the library functions as the module binds them (see ldap-api.h)
#include "ldap-api.h"

#include <map>
#include <string>

typedef std::map<std::string, int> strintmap_t;

class ModMap : public strintmap_t {
private:
   DLLLOCAL ModMap(const ModMap &);
   DLLLOCAL ModMap& operator=(const ModMap&);

public:
   DLLLOCAL ModMap() {
      insert(ModMap::value_type("add", LDAP_MOD_ADD));
      insert(ModMap::value_type("delete", LDAP_MOD_DELETE));
      insert(ModMap::value_type("replace", LDAP_MOD_REPLACE));
   }

   DLLLOCAL ~ModMap() {
   }

   DLLLOCAL int get(const char* mod) const {
      const ModMap::const_iterator i = find(mod);
      return i == end() ? -1 : i->second;
   }
};

DLLLOCAL extern ModMap modmap;

//! Refuses an LDAP connection, or an operation that can make one, where the network or the filesystem is restricted
/** LDAP connections are refused where the network or the filesystem is restricted, whatever the URI is, as a
    connection of a database driver that cannot report its destinations is.  The sandbox is the one that governs the
    code (also through the object's provenance); inside a system-policy capability, or through a policy barrier whose
    code was made before the restricted caller ran, the caller's sandbox does not govern it (a barrier masks the
    caller's policy but not provenance, so code made while serving the caller is still governed through its
    provenance), and without a sandbox nothing is refused.  A bind policy alone does not count: only
    the policy of outgoing connections (QoreNetworkSecurityManager::isRestricting(), which is the OR over the members
    of a composition of sandbox managers) and the filesystem policy do.

    Without the predicates of the sandbox (\c _QORE_HAS_SANDBOX_RESTRICTS_API) nothing is checked: no released Qore
    without them has a sandbox manager.

    @param meth the method for the error
    @param xsink for the exception

    @return 0 if allowed, -1 if refused (\c NETWORK-ACCESS-DENIED raised)
*/
static inline int qore_ldap_check_network(const char* meth, ExceptionSink* xsink) {
#ifdef _QORE_HAS_SANDBOX_RESTRICTS_API
    QoreSandboxManagerHelper smh(QoreSandboxManagerHelper::Policy);
    if (!smh || (!smh->network().isRestricting() && !smh->filesystemRestricts())) {
        return 0;
    }
    xsink->raiseException("NETWORK-ACCESS-DENIED", "LdapClient::%s(): LDAP connections are refused where the network "
        "or the filesystem is restricted", meth);
    return -1;
#else
    return 0;
#endif
}

#endif
