#!/usr/bin/env qore
# -*- mode: qore; indent-tabs-mode: nil -*-
# Copyright (C) 2026 Qore Technologies, s.r.o.
#
# Child process of connect-targets.qtest: opens each datasource given (a JSON list of hashes with "db" and, if set,
# "host", "port" and "changed": a change for dbg_set_changed_targets()) from a sandboxed Program whose network policy
# allows everything but DeniedAddress, and prints a
# JSON list with the result of each: {"ok": true} if it connected, else the error and its description.  It runs in
# a process of its own so that the test can give it the environment that the Oracle client reads (TNS_ADMIN, HOME,
# ORACLE_HOME).

%modern
%requires oracle
%requires json

#! the address that the sandbox denies
const DeniedAddress = "10.255.255.2";

#! the sandboxed code: it opens a datasource that it creates
const SandboxedSource = "
hash<auto> sub try_open(hash<auto> conn) {
    try {
        Datasource ds({\"type\": \"oracle\", \"user\": \"qtest\", \"pass\": \"qtest\", \"db\": conn.db}
            + (conn.host ? {\"host\": conn.host, \"port\": conn.port} : {}));
        ds.open();
        ds.close();
        return {\"ok\": True};
    } catch (hash<ExceptionInfo> ex) {
        return {\"err\": ex.err, \"desc\": ex.desc};
    }
}
";

Program p(PO_NEW_STYLE);
p.parse(SandboxedSource, "sandboxed");
SandboxManager sm();
sm.setNetworkDefaultPolicy(True);
sm.addNetworkDeniedIPRange(DeniedAddress + "/32");
%ifdef HAVE_SANDBOX_RAW_DATASOURCE_POLICY
# allow raw datasources (qore#8320, qore#8455): the sandboxed code chooses the connection target, which the
# destination check is tested on
sm.setRawDatasourcePolicy(True);
%endif
p.setSandboxManager(sm);

Program tp(PO_NEW_STYLE);
tp.parse(SandboxedSource, "trusted-sandboxed");
SandboxManager tsm();
tsm.setNetworkDefaultPolicy(True);
tsm.addNetworkDeniedIPRange(DeniedAddress + "/32");
tsm.setUncontrolledApiPolicy(True);
%ifdef HAVE_SANDBOX_RAW_DATASOURCE_POLICY
tsm.setRawDatasourcePolicy(True);
%endif
tp.setSandboxManager(tsm);

list<auto> rv = ();
foreach hash<auto> conn in (parse_json(ARGV[0])) {
    if (exists conn.changed) {
        if (!exists_function("dbg_set_changed_targets")) {
            push rv, {"no_hook": True};
            continue;
        }
        call_function("dbg_set_changed_targets", conn.changed);
    }
    on_exit if (exists conn.changed) {
        call_function("dbg_set_changed_targets", 0);
    }
    hash<auto> r = p.callFunction("try_open", conn);
    if (r.err == "NETWORK-ACCESS-DENIED") {
        hash<auto> tr = tp.callFunction("try_open", conn);
        r.trusted_desc = tr.desc;
    }
    rv += r;
}
print(make_json(rv) + "\n");
