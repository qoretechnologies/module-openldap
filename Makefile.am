modverdir = $(libdir)/$(mymodverdir)
usermoddir = $(datadir)/qore-modules

AUTOMAKE_OPTIONS = foreign

SUBDIRS = src

noinst_HEADERS = src/LdapReferrals.h src/QoreLdapClient.h

USER_MODULES = qlib/LdapHelper.qm qlib/LdapConnectionPool.qm

EXTRA_DIST = COPYING.MIT COPYING.LGPL AUTHORS README \
	RELEASE-NOTES \
	src/QC_LdapClient.qpp \
	src/ldap-api.h \
	src/openldap-module.h \
	qore-openldap-module.spec \
	$(USER_MODULES)

bin_SCRIPTS = bin/qldapadd bin/qldapcompare bin/qldapdelete bin/qldapmodify bin/qldappasswd bin/qldapsearch bin/qldapwhoami

dist_man1_MANS = debian/man/qldapadd.1 debian/man/qldapcompare.1 debian/man/qldapdelete.1 \
	debian/man/qldapmodify.1 debian/man/qldappasswd.1 debian/man/qldapsearch.1 debian/man/qldapwhoami.1

usermod_DATA = $(USER_MODULES)

ACLOCAL_AMFLAGS=-I m4

if COND_DOXYGEN

# Doxygen 1.17 introduced graph batching. Render one graph per dot process to keep
# graph_legend.svg reproducible with older Graphviz (qore#9535).
DOXYGEN_DOT_BATCH = if version=$$("$(DOXYGEN_CMD)" --version 2>/dev/null); then \
    printf '%s\n' "$$version" | $(AWK) -F. 'NR == 1 && $$1 ~ /^[[:space:]]*[0-9]/ && \
        ($$1 + 0 > 1 || ($$1 + 0 == 1 && $$2 + 0 >= 17)) { print "DOT_BATCH_SIZE = 1" }' >> $@; \
    fi

DOX = openldap
DOXYGEN_OUTPUT=docs/openldap/html
DOXYFILES = docs/doxyfile docs/mainpage.doxygen
DOXYFILES_SRC = docs/doxyfile.tmpl docs/qlib/Doxyfile.tmpl docs/footer_template.html
QDX = qdx
DX_CLEANFILES = ${DOXYFILES}

docs/openldap/html: $(DOXYFILES)
	cd docs; $(DOXYGEN_CMD) doxyfile;
	$(QDX) --post docs/openldap/html/*html
	$(QDX) --post docs/openldap/html/search/*html

docs/mainpage.doxygen: docs/mainpage.doxygen.tmpl
	$(QDX) -d $< $@

docs/doxyfile: docs/doxyfile.tmpl Makefile
	sed -e s/__VERSION__/${VERSION}/ -e s:__USERMODDIR__:${usermoddir}: $< > $@
	$(DOXYGEN_DOT_BATCH)

doxygen-doc: $(DOXYGEN_OUTPUT)

EXTRA_DIST += $(DOXYGEN_OUTPUT)

html-local: $(DOXYGEN_OUTPUT)

install-html-local:
	for dox in $(DOX); do $(MKDIR_P) $(DESTDIR)$(datadir)/$(PACKAGE)/docs/$$dox/html/search; done
	for dir in $(DOXYGEN_OUTPUT); do \
	   for f in $$dir/*; do if [ -f $$f ]; then $(INSTALL_DATA) $$f $(DESTDIR)$(datadir)/$(PACKAGE)/$$dir; fi; done; \
	   for f in $$dir/search/*; do $(INSTALL_DATA) $$f $(DESTDIR)$(datadir)/$(PACKAGE)/$$dir/search; done; \
	done

clean-local:
	$(RM) -rf $(DOXYGEN_OUTPUT)

uninstall-local:
	$(RM) -rf $(DESTDIR)$(datadir)/$(PACKAGE)/docs

else
doxygen-doc:
	echo no doxygen support
endif

mostlyclean-local:
	rm -rf ${DOXYGEN_OUTPUT} ${DX_CLEANFILES}

libtool: $(LIBTOOL_DEPS)
	$(SHELL) ./config.status --recheck
