#!/usr/bin/env qore
# -*- mode: qore; indent-tabs-mode: nil -*-
# Copyright (C) 2026 Qore Technologies, s.r.o.
#
# Child process of aq-exit-notify.qtest: registers an AQ subscription without a connection with
# Qore::Oracle::dbg_aq_notify_at_exit(), whose notification the module delivers when its static objects are destroyed,
# and ends with exit() while the subscription is active, as a program can, or, with the argument "normal", ends
# normally, when the module's delete function ends the subscription without delivering its notification.  Prints
# "SKIP" and ends normally if the module is not a debug build.

%modern
%requires oracle

#! the object whose onAsyncMessage() callback the subscription makes; it must never be called while the process exits
class AqExitTarget {
    nothing onAsyncMessage() {
        printf("AQ-EXIT-CALLBACK\n");
        flush();
    }
}

AqExitTarget target();
int token;
try {
    token = call_function("Qore::Oracle::dbg_aq_notify_at_exit", target);
} catch (hash<ExceptionInfo> ex) {
    if (ex.err == "NO-FUNCTION") {
        printf("SKIP\n");
        return;
    }
    rethrow;
}
printf("token: %d\n", token);
flush();
if (ARGV[0] == "normal") {
    return;
}
exit(0);
