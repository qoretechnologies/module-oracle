moddir = $(userlibdir)

AUTOMAKE_OPTIONS = foreign subdir-objects

SUBDIRS = src

noinst_HEADERS = src/oracle-config.h \
	src/oracle.h \
	src/oracleobject.h \
	src/oracle-module.h \
	src/QoreOracleStatement.h \
	src/QorePreparedStatement.h \
	src/QoreOracleConnection.h \
	src/OraColumnValue.h \
	src/OraResultSet.h \
	src/AQMessagePriv.h \
	src/AQQueuePriv.h \
	src/AQNotifyRegistry.h \
	src/ocilib/oci_api.h \
	src/ocilib/ocilib_checks.h \
	src/ocilib/ocilib_internal.h \
	src/ocilib/oci_types.h \
	src/ocilib/oci_defs.h \
	src/ocilib/ocilib_defs.h \
	src/ocilib/ocilib_types.h \
	src/ocilib/oci_import.h \
	src/ocilib/ocilib.h \
	src/ocilib/oci_loader.h

USER_MODULES = qlib/OracleExtensions.qm

EXTRA_DIST = COPYING.MIT COPYING.LGPL AUTHORS README \
	RELEASE-NOTES \
	src/ql_oracle.qpp \
	src/QC_AQMessage.qpp \
	src/QC_AQQueue.qpp \
	test/db.qtest \
	test/sql-stmt.qtest \
	test/aq-test.q \
	test/sql-stmt-describe.q \
    test/oracle.qtest \
	test/oracle-native-bulk-load.qtest \
	test/oracle-commit-outcome.qtest \
	test/oracle-lost-connection.qtest \
	test/session-kill.qtest \
	$(USER_MODULES) \
	qore-oracle-module.spec

ACLOCAL_AMFLAGS=-I m4

dist_mod_DATA = $(USER_MODULES)

if COND_DOXYGEN

# Doxygen 1.17 introduced graph batching. Render one graph per dot process to keep
# graph_legend.svg reproducible with older Graphviz (qore#9535).
DOXYGEN_DOT_BATCH = if version=$$("$(DOXYGEN_CMD)" --version 2>/dev/null); then \
    printf '%s\n' "$$version" | $(AWK) -F. 'NR == 1 && $$1 ~ /^[[:space:]]*[0-9]/ && \
        ($$1 + 0 > 1 || ($$1 + 0 == 1 && $$2 + 0 >= 17)) { print "DOT_BATCH_SIZE = 1" }' >> $@; \
    fi

DOX = oracle OracleExtensions
DOXYGEN_OUTPUT = docs/oracle/html docs/OracleExtensions/html
DOXYFILES = docs/doxyfile docs/mainpage.doxygen
DOXYFILES += docs/guide-ora_releasenotes.dox docs/guide-ora_known_issues.dox docs/guide-aq.dox docs/guide-named_types.dox docs/guide-select_with_dup_col.dox docs/guide-bindings_and_types.dox docs/guide-ora_options.dox docs/guide-ora_native_bulk_load.dox docs/guide-ora_thread_session_info.dox docs/guide-ora_lost_connections.dox
DOXYFILES_SRC = docs/doxyfile.tmpl docs/footer_template.html docs/qlib/Doxyfile.tmpl
QLIB_TMP_DOXYFILES = docs/qlib/OracleExtensions.qm.dox.h docs/qlib/Doxyfile.OracleExtensions
QDX = qdx
DX_CLEANFILES = ${DOXYFILES} $(QLIB_TMP_DOXYFILES)

docs/qlib/Doxyfile.tmp: docs/qlib/Doxyfile.tmpl Makefile
	sed s:__USERMODDIR__:${usermoddir}: $< > $@
	$(DOXYGEN_DOT_BATCH)

docs/qlib/Doxyfile.OracleExtensions: docs/qlib/Doxyfile.tmp
	$(QDX) -M=qlib/OracleExtensions.qm:qlib/OracleExtensions.qm.dox.h $< $@

docs/qlib/OracleExtensions.qm.dox.h: qlib/OracleExtensions.qm
	$(QDX) $< $@

docs/OracleExtensions/html: docs/qlib/OracleExtensions.qm.dox.h docs/qlib/Doxyfile.OracleExtensions
	cd docs; $(DOXYGEN_CMD) qlib/Doxyfile.OracleExtensions
	$(QDX) --post docs/OracleExtensions/html docs/OracleExtensions/html/search

docs/oracle/html: $(DOXYFILES)
	cd docs; $(DOXYGEN_CMD) doxyfile;
	$(QDX) --post docs/oracle/html docs/oracle/html/search

docs/mainpage.doxygen: docs/mainpage.doxygen.tmpl
	$(QDX) -d $< $@

docs/doxyfile: docs/doxyfile.tmpl Makefile
	sed -e s/__VERSION__/${VERSION}/ -e s:__USERMODDIR__:${usermoddir}: $< > $@
	$(DOXYGEN_DOT_BATCH)

docs/guide-ora_releasenotes.dox: docs/guide-ora_releasenotes.dox.tmpl
	$(QDX) -d $< $@

docs/guide-ora_known_issues.dox: docs/guide-ora_known_issues.dox.tmpl
	$(QDX) -d $< $@

docs/guide-aq.dox: docs/guide-aq.dox.tmpl
	$(QDX) -d $< $@

docs/guide-named_types.dox: docs/guide-named_types.dox.tmpl
	$(QDX) -d $< $@

docs/guide-select_with_dup_col.dox: docs/guide-select_with_dup_col.dox.tmpl
	$(QDX) -d $< $@

docs/guide-bindings_and_types.dox: docs/guide-bindings_and_types.dox.tmpl
	$(QDX) -d $< $@

docs/guide-ora_options.dox: docs/guide-ora_options.dox.tmpl
	$(QDX) -d $< $@

docs/guide-ora_lost_connections.dox: docs/guide-ora_lost_connections.dox.tmpl
	$(QDX) -d $< $@

docs/guide-ora_native_bulk_load.dox: docs/guide-ora_native_bulk_load.dox.tmpl
	$(QDX) -d $< $@

docs/guide-ora_thread_session_info.dox: docs/guide-ora_thread_session_info.dox.tmpl
	$(QDX) -d $< $@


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

mostlyclean-local:
	rm -rf ${DOXYGEN_OUTPUT} ${DX_CLEANFILES}

else
doxygen-doc:
	echo no doxygen support
endif

libtool: $(LIBTOOL_DEPS)
	$(SHELL) ./config.status --recheck

# Documentation guide sources shipped with the module.
EXTRA_DIST += docs/guide-ora_releasenotes.dox.tmpl \
	docs/guide-ora_known_issues.dox.tmpl \
	docs/guide-aq.dox.tmpl \
	docs/guide-named_types.dox.tmpl \
	docs/guide-select_with_dup_col.dox.tmpl \
	docs/guide-bindings_and_types.dox.tmpl \
	docs/guide-ora_options.dox.tmpl \
	docs/guide-ora_native_bulk_load.dox.tmpl \
	docs/guide-ora_thread_session_info.dox.tmpl \
	docs/guide-ora_lost_connections.dox.tmpl
