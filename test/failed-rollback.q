# -*- mode: qore; indent-tabs-mode: nil -*-
# Copyright (C) 2026 Qore Technologies, s.r.o.
# Invoked by test_failed_rollback.py with OCITransRollback forced to fail.
%modern
%requires oracle

int sub visible(Datasource observer, string table) {
    hash<auto> row = observer.selectRow("select count(*) as n from " + table);
    return int(row.n ?? row.N);
}

sub checkDisconnect(string table) {
    if (table !~ /^q_rb_[0-9a-f]{16}$/) {
        throw "TEST-ERROR", "invalid table name";
    }
    Datasource observer(ENV.QORE_DB_CONNSTR_ORACLE);
    observer.setAutoCommit(True);
    observer.exec("create table " + table + " (id number primary key)");
    on_exit observer.exec("drop table " + table + " purge");

    Datasource writer(ENV.QORE_DB_CONNSTR_ORACLE);
    writer.exec("insert into " + table + " values (1)");
    if (visible(observer, table)) {
        throw "TEST-ERROR", "insert already visible";
    }
    try {
        writer.rollback();
        throw "TEST-ERROR", "rollback fault was not injected";
    } catch (hash<ExceptionInfo> ex) {
        if (ex.err != "DBI:ORACLE:OCI-INVALID-HANDLE") {
            rethrow;
        }
    }
    writer.reset();
    if (visible(observer, table)) {
        throw "TEST-ERROR", "reset committed the failed transaction";
    }
    writer.exec("insert into " + table + " values (2)");
    writer.commit();
    if (visible(observer, table) != 1) {
        throw "TEST-ERROR", "committed insert not visible";
    }
}

try {
    checkDisconnect(ARGV[0]);
    printf("OK\n");
} catch (hash<ExceptionInfo> ex) {
    printf("%s at line %d\n", ex.err, ex.line);
    exit(1);
}
