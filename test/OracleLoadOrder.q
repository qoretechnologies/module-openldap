#!/usr/bin/env qore
# The caller loads both modules with -l in each order, in separate processes (#9976).
%modern
%requires openldap

LdapClient ldap(ENV.LDAP_URI);
ldap.bind({"binddn": "", "password": ""});
hash<auto> root = ldap.search({"base": "", "scope": LDAP_SCOPE_BASE, "filter": "(objectClass=*)"});
if (!root.size()) {
    throw "ROOT-DSE-ERROR", "empty root DSE search result";
}
printf("bind and search succeeded\n");
