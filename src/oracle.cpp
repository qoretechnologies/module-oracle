/* -*- mode: c++; indent-tabs-mode: nil -*- */
/*
    oracle.cpp

    Oracle OCI Interface to Qore DBI layer

    Qore Programming Language

    Copyright (C) 2003 - 2026 Qore Technologies, s.r.o.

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

#include "oracle.h"

#if defined(QDBI_METHOD_SELECT_COLUMNAR) || defined(QDBI_METHOD_STMT_FETCH_COLUMNAR)
#include <qore/QoreColumnarResult.h>
#endif
#include "oracle-module.h"
#include "OracleConnectTargets.h"
#include "oracleobject.h"

#include <atomic>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <ctype.h>
#include <strings.h>
#include <assert.h>

#include <memory>

void init_oracle_functions(QoreNamespace& ns);
TypedHashDecl* init_hashdecl_OracleSessionInfo(QoreNamespace& ns);

const TypedHashDecl* hashdeclOracleSessionInfo = nullptr;
QoreClass* initAQMessageClass(QoreNamespace& ns);
QoreClass* initAQQueueClass(QoreNamespace& ns);
#ifdef DEBUG
DLLLOCAL extern QoreClass* QC_AQQUEUE;
//! Qore::Oracle::dbg_aq_with_queue_lock(AQQueue queue, code code): calls the code while the calling thread holds the
//! lock of the queue (see AQQueuePriv::dbgWithLock()); DEBUG builds only
DLLLOCAL QoreValue aq_dbg_with_queue_lock(const QoreListNode* args, RuntimeConfig& rc, ExceptionSink* xsink);
//! Qore::Oracle::dbg_aq_stop_and_post(): stops the AQ watchdog and callback dispatcher as the module's delete
//! function does, then posts a callback and starts a subscription, and returns a hash describing what happened (see
//! test/aq-dispatcher-stop.qtest); DEBUG builds only, and the process can use no AQ subscription afterwards
DLLLOCAL QoreValue aq_dbg_stop_and_post(const QoreListNode* args, RuntimeConfig& rc, ExceptionSink* xsink);
//! Qore::Oracle::dbg_aq_callback(AQQueue queue, bool lost, bool here): makes a callback of the queue's active
//! subscription, queued for the dispatch thread or on the calling thread, with no notification from the server (see
//! AQQueuePriv::dbgCallback()); DEBUG builds only
DLLLOCAL QoreValue aq_dbg_callback(const QoreListNode* args, RuntimeConfig& rc, ExceptionSink* xsink);
//! Qore::Oracle::dbg_aq_fail_dispatch(bool fail): makes the AQ callback dispatcher refuse every callback, as if it
//! could not be queued, so that the notification thread and the watchdog make the callbacks themselves, or accept
//! them again; DEBUG builds only
DLLLOCAL QoreValue aq_dbg_fail_dispatch(const QoreListNode* args, RuntimeConfig& rc, ExceptionSink* xsink);
//! Qore::Oracle::dbg_aq_force_lost(AQQueue queue): makes the watchdog's next check of the queue's subscription in a
//! round requested with dbg_aq_check_now() handle it as lost and not restorable; raises AQQUEUE-ERROR if the queue has
//! no active subscription; DEBUG builds only
DLLLOCAL QoreValue aq_dbg_force_lost(const QoreListNode* args, RuntimeConfig& rc, ExceptionSink* xsink);
//! Qore::Oracle::dbg_aq_check_now(): makes the AQ watchdog check every subscription now, waits until it has, and
//! returns the watchdog's OS thread (see dbg_native_thread_id()), or 0 if no watchdog runs, if it left its loop
//! before it served the request, or if another watchdog thread was started meanwhile; DEBUG builds only
DLLLOCAL QoreValue aq_dbg_check_now(const QoreListNode* args, RuntimeConfig& rc, ExceptionSink* xsink);
//! Qore::Oracle::dbg_aq_notify(list<AQQueue> queues): delivers a notification of each queue's subscription, in
//! order, on a new thread that Qore did not start, as the Oracle client's notification thread does, waits for the
//! thread, and returns its OS thread (see dbg_native_thread_id()); DEBUG builds only
DLLLOCAL QoreValue aq_dbg_notify(const QoreListNode* args, RuntimeConfig& rc, ExceptionSink* xsink);
//! Qore::Oracle::dbg_aq_subscription_token(AQQueue queue): returns the token of the queue's active subscription that
//! the Oracle client passes to the notification callback, or 0 if the queue has no active subscription (see
//! AQNotifyRegistry); DEBUG builds only
DLLLOCAL QoreValue aq_dbg_subscription_token(const QoreListNode* args, RuntimeConfig& rc, ExceptionSink* xsink);
//! Qore::Oracle::dbg_aq_notify_tokens(list<int> tokens): delivers a notification for each token, in order, on a new
//! thread that Qore did not start, as the Oracle client's notification thread calls the notification callback with
//! a subscription's context, waits for the thread, and returns the result of each (\c "dropped", \c "queued",
//! \c "made" or \c "stopped"; see AQQueuePriv::notify()); DEBUG builds only
DLLLOCAL QoreValue aq_dbg_notify_tokens(const QoreListNode* args, RuntimeConfig& rc, ExceptionSink* xsink);
//! Qore::Oracle::dbg_aq_notify_at_exit(object obj): registers a subscription without a connection whose
//! AQQueue::onAsyncMessage() callback is made on the object, and arms a static object that delivers a notification of
//! it, as the Oracle client's notification thread does, when the static objects are destroyed as the process ends
//! with exit(), and prints the result on stderr (\c "AQ-EXIT-NOTIFY: <result>", see AQQueuePriv::notify()); returns
//! the subscription's token; nothing is delivered if the process ends normally (see test/aq-exit-notify.qtest); DEBUG
//! builds only
DLLLOCAL QoreValue aq_dbg_notify_at_exit(const QoreListNode* args, RuntimeConfig& rc, ExceptionSink* xsink);

//! Qore::Oracle::dbg_set_failover_enabled(bool enabled): connections count as having Transparent Application Failover,
//! as if the database service had turned it on; DEBUG builds only
DLLLOCAL QoreValue ora_dbg_set_failover_enabled(const QoreListNode* args, RuntimeConfig& rc, ExceptionSink* xsink);
#ifdef QDBI_METHOD_GET_CONNECT_TARGETS
//! Qore::Oracle::dbg_set_changed_targets(int change): the destinations of a connection have changed after they were
//! checked: 1: the last one is gone, 2: the first has another port; 3: the thread is cancelled before the check of the
//! connected address; 0: no change; DEBUG builds only
DLLLOCAL QoreValue ora_dbg_set_changed_targets(const QoreListNode* args, RuntimeConfig& rc, ExceptionSink* xsink);
#endif
//! Qore::Oracle::dbg_oci_check_status(int status, *string who): handles an OCI status as checkerr() does for the
//! statuses that need no connection (QoreOracleConnection::checkStatus()), and returns its result; DEBUG builds only
DLLLOCAL QoreValue ora_dbg_oci_check_status(const QoreListNode* args, RuntimeConfig& rc, ExceptionSink* xsink);
//! Qore::Oracle::dbg_oci_invalid_handle(*string who): makes an Oracle client call with a null handle, handles its
//! status as checkerr() does (raising DBI:ORACLE:OCI-INVALID-HANDLE), and returns the status; DEBUG builds only
DLLLOCAL QoreValue ora_dbg_oci_invalid_handle(const QoreListNode* args, RuntimeConfig& rc, ExceptionSink* xsink);
//! Qore::Oracle::dbg_oci_warnings(hash conn, list records): returns the warning events that clearWarnings() raises
//! for the given diagnostic records (hashes with "code" and "text" keys) with the values of the datasource hash
//! masked; DEBUG builds only
DLLLOCAL QoreValue ora_dbg_oci_warnings(const QoreListNode* args, RuntimeConfig& rc, ExceptionSink* xsink);
//! Qore::Oracle::dbg_oci_client_warnings(hash conn, string input): makes the Oracle client report an invalid number
//! for the input (OCI-22062, whose message repeats the input) on an error handle without a connection, and returns
//! the warning events that clearWarnings() raises for its diagnostic records; DEBUG builds only
DLLLOCAL QoreValue ora_dbg_oci_client_warnings(const QoreListNode* args, RuntimeConfig& rc, ExceptionSink* xsink);

//! Qore::Oracle::dbg_native_thread_id(): returns an identifier of the calling OS thread, which, unlike the Qore
//! thread ID, does not change when a thread that Qore did not start registers with Qore again; DEBUG builds only
static QoreValue ora_dbg_native_thread_id(const QoreListNode* args, RuntimeConfig& rc, ExceptionSink* xsink) {
   return static_cast<int64>(reinterpret_cast<uintptr_t>(reinterpret_cast<void*>(pthread_self())));
}
#endif
DLLLOCAL void aq_module_delete();
DLLLOCAL int aq_register_fork_handlers();

#ifdef _QORE_HAS_FORK_CHILD_QUICK_EXIT
//! true once the Oracle client has been used in the process (or in the parent of a child created with fork())
static std::atomic<bool> oracle_client_used{false};

//! the registration of oracle_fork_child()
static QoreForkHandlerRegistration* oracle_fork_reg = nullptr;

// runs in the child of fork(): once the Oracle client has been used, its exit-time code (the atexit() handler of
// libnnz, which frees the client's OpenSSL state) takes locks that a thread of the client in the parent can hold when
// the process is copied, so such a child ends without running exit-time handlers (see QoreForkHandler.h).  Takes no
// lock and allocates nothing.
static void oracle_fork_child(void*) {
   if (oracle_client_used.load(std::memory_order_relaxed)) {
      qore_fork_child_exit_quickly();
   }
}
#endif

void oracle_client_init() {
#ifdef _QORE_HAS_FORK_CHILD_QUICK_EXIT
   oracle_client_used.store(true, std::memory_order_relaxed);
#endif
}

static void oracle_module_init(QoreModuleInitContext& ctx, ExceptionSink& xsink);
static void oracle_module_ns_init(QoreNamespace* rns, QoreNamespace* qns, ExceptionSink& xsink);
static void oracle_module_delete();

// the module's namespace; purged when the module is deleted (see QoreModuleInfo::ns)
QoreNamespace OraNS("Qore::Oracle");

extern "C" DLLEXPORT void oracle_qore_module_desc(QoreModuleInfo& mod_info) {
    mod_info.name = "oracle";
    mod_info.version = PACKAGE_VERSION;
    mod_info.desc = "Oracle database driver";
    mod_info.author = "David Nichols <david@qore.org>";
    mod_info.url = "http://qore.org";
    mod_info.api_major = QORE_MODULE_API_MAJOR;
    mod_info.api_minor = QORE_MODULE_API_MINOR;
    mod_info.init = oracle_module_init;
    mod_info.ns_init = oracle_module_ns_init;
    mod_info.del = oracle_module_delete;
#ifdef QORE_HAS_MODULE_NS_PURGE
    // the namespace is purged when the module is deleted, before the types are freed (see QoreModuleInfo::ns)
    mod_info.ns = &OraNS;
#endif
    // The native module includes the LGPL OCILIB implementation.
    mod_info.license = QL_LGPL;
    mod_info.license_str = "LGPL-2.1-or-later";
}

DBIDriver* DBID_ORACLE = nullptr;

// capabilities of this driver
static int dbi_oracle_caps = (
   DBI_CAP_TRANSACTION_MANAGEMENT
   |DBI_CAP_STORED_PROCEDURES
#ifdef QORE_HAVE_DBI_DESTINATION_OPTIONS
   // the driver declares the options that choose the connection target: none of its options does, so the setters of
   // its options are not counted as code that chose the connection in the sandbox checks of the Qore library
   // (qore#8346)
   | DBI_CAP_DESTINATION_OPTIONS
#endif
   |DBI_CAP_CHARSET_SUPPORT
   |DBI_CAP_LOB_SUPPORT
   |DBI_CAP_BIND_BY_VALUE
   |DBI_CAP_BIND_BY_PLACEHOLDER
   |DBI_CAP_HAS_EXECRAW
   |DBI_CAP_TIME_ZONE_SUPPORT
   |DBI_CAP_HAS_NUMBER_SUPPORT
   |DBI_CAP_SERVER_TIME_ZONE
   |DBI_CAP_AUTORECONNECT
   |DBI_CAP_EVENTS
   |DBI_CAP_HAS_ARRAY_BIND
   |DBI_CAP_HAS_RESULTSET_OUTPUT
#ifdef QDBI_METHOD_SELECT_TYPED
   |DBI_CAP_HAS_TYPED_SELECT
#endif
#ifdef QDBI_METHOD_SELECT_COLUMNAR
   |DBI_CAP_HAS_COLUMNAR_SELECT
#endif
);

static int oracle_commit(Datasource* ds, ExceptionSink* xsink) {
   // a lost connection that cannot be made again is closed after the call
   QoreOracleCallGuard cg(ds, xsink);
   QoreOracleConnection& conn = ds->getPrivateDataRef<QoreOracleConnection>();
   return conn.commit(xsink);
}

static int oracle_rollback(Datasource* ds, ExceptionSink* xsink) {
   // a lost connection that cannot be made again is closed after the call
   QoreOracleCallGuard cg(ds, xsink);
   QoreOracleConnection& conn = ds->getPrivateDataRef<QoreOracleConnection>();
   return conn.rollback(xsink);
}

static QoreValue oracle_exec(Datasource* ds, const QoreString* qstr, const QoreListNode* args, ExceptionSink* xsink) {
    QoreOracleCallGuard cg(ds, xsink);
    QorePreparedStatementHelper bg(ds, xsink);

    if (bg.prepare(qstr, args, true, xsink))
        return QoreValue();

    return bg.execWithPrologue(xsink, false);
}

static QoreValue oracle_select(Datasource* ds, const QoreString* qstr, const QoreListNode* args, ExceptionSink* xsink) {
    QoreOracleCallGuard cg(ds, xsink);
    QorePreparedStatementHelper bg(ds, xsink);

    if (bg.prepare(qstr, args, true, xsink))
        return QoreValue();

    return bg.execWithPrologue(xsink, false, true);
}

#ifdef QDBI_METHOD_SELECT_TYPED
static QoreValue oracle_select_typed(Datasource* ds, const QoreString* qstr, const QoreListNode* args,
        ExceptionSink* xsink) {
    QoreOracleCallGuard cg(ds, xsink);
    QorePreparedStatementHelper bg(ds, xsink);

    if (bg.prepare(qstr, args, true, xsink)) {
        return QoreValue();
    }

    return bg.execWithPrologueTyped(xsink, false);
}
#endif

#ifdef QDBI_METHOD_SELECT_COLUMNAR
static QoreColumnarResult* oracle_select_columnar(Datasource* ds, const QoreString* qstr, const QoreListNode* args,
        ExceptionSink* xsink) {
    QoreOracleCallGuard cg(ds, xsink);
    QorePreparedStatementHelper bg(ds, xsink);

    if (bg.prepare(qstr, args, true, xsink)) {
        return nullptr;
    }

    return bg.execWithPrologueColumnar(xsink);
}
#endif

static QoreValue oracle_exec_raw(Datasource* ds, const QoreString* qstr, ExceptionSink* xsink) {
    QoreOracleCallGuard cg(ds, xsink);
    QorePreparedStatementHelper bg(ds, xsink);

    if (bg.prepare(qstr, 0, false, xsink))
        return QoreValue();

    return bg.execWithPrologue(xsink, false);
}

#ifdef QDBI_METHOD_BULK_LOAD_BEGIN
static int oracle_bulk_load_begin(Datasource* ds, const QoreString* table, const QoreListNode* columns,
        const QoreHashNode* options, ExceptionSink* xsink) {
    QoreOracleCallGuard cg(ds, xsink);
    QoreOracleConnection& conn = ds->getPrivateDataRef<QoreOracleConnection>();
    return conn.bulkLoadBegin(table, columns, options, xsink);
}

static int oracle_bulk_load_rows(Datasource* ds, const QoreHashNode* rows, ExceptionSink* xsink) {
    QoreOracleCallGuard cg(ds, xsink);
    QoreOracleConnection& conn = ds->getPrivateDataRef<QoreOracleConnection>();
    return conn.bulkLoadRows(rows, xsink);
}

static int oracle_bulk_load_end(Datasource* ds, bool success, ExceptionSink* xsink) {
    QoreOracleCallGuard cg(ds, xsink);
    QoreOracleConnection& conn = ds->getPrivateDataRef<QoreOracleConnection>();
    return conn.bulkLoadEnd(success, xsink);
}
#endif

static QoreHashNode* oracle_select_row(Datasource* ds, const QoreString* qstr, const QoreListNode* args, ExceptionSink* xsink) {
    QoreOracleCallGuard cg(ds, xsink);
    QorePreparedStatementHelper bg(ds, xsink);

    if (bg.prepare(qstr, args, true, xsink))
        return 0;

    return bg.selectRow(xsink);
}

static QoreValue oracle_exec_rows(Datasource* ds, const QoreString* qstr, const QoreListNode* args, ExceptionSink* xsink) {
    QoreOracleCallGuard cg(ds, xsink);
    QorePreparedStatementHelper bg(ds, xsink);

    if (bg.prepare(qstr, args, true, xsink))
        return QoreValue();

    return bg.execWithPrologue(xsink, true);
}

#ifdef QDBI_METHOD_SELECT_TYPED
static QoreValue oracle_exec_rows_typed(Datasource* ds, const QoreString* qstr, const QoreListNode* args,
        ExceptionSink* xsink) {
    QoreOracleCallGuard cg(ds, xsink);
    QorePreparedStatementHelper bg(ds, xsink);

    if (bg.prepare(qstr, args, true, xsink)) {
        return QoreValue();
    }

    return bg.execWithPrologueTyped(xsink, true);
}
#endif

static int oracle_open(Datasource* ds, ExceptionSink* xsink) {
    //printd(5, "oracle_open() datasource %p for DB=%s open\n", ds, ds->getDBName());

    if (!ds->getUsername()) {
        xsink->raiseException("DATASOURCE-MISSING-USERNAME", "Datasource has an empty username parameter");
        return -1;
    }
    if (!ds->getPassword()) {
        xsink->raiseException("DATASOURCE-MISSING-PASSWORD", "Datasource has an empty password parameter");
        return -1;
    }
    if (!ds->getDBName()) {
        xsink->raiseException("DATASOURCE-MISSING-DBNAME", "Datasource has an empty dbname parameter");
        return -1;
    }

    int port = ds->getPort();

    if (port && !ds->getHostName()) {
        xsink->raiseException("DATASOURCE-MISSING-HOSTNAME", "port is set to %d, but no hostname is set; both hostname and port must be set to make a direct connection without TNS", port);
        return -1;
    }

    if (!port && ds->getHostName()) {
        xsink->raiseException("DATASOURCE-MISSING-PORT", "a hostname is set, but no port is set; both hostname and port must be set to make a direct connection without TNS");
        return -1;
    }

    std::unique_ptr<QoreOracleConnection> conn(new QoreOracleConnection(*ds, xsink));
    if (*xsink)
        return -1;

    ds->setPrivateData((void *)conn.release());
    return 0;
}

static int oracle_close(Datasource* ds) {
    QORE_TRACE("oracle_close()");

    QoreOracleConnection *conn = (QoreOracleConnection *)ds->getPrivateData();

    delete conn;

    ds->setPrivateData(0);

    return 0;
}

static QoreValue oracle_get_server_version(Datasource* ds, ExceptionSink* xsink) {
   // get private data structure for connection
   QoreOracleConnection& conn = ds->getPrivateDataRef<QoreOracleConnection>();
   return conn.getServerVersion(xsink);
}

#ifdef HAVE_OCICLIENTVERSION
static QoreValue oracle_get_client_version(const Datasource* ds, ExceptionSink* xsink) {
    sword major, minor, update, patch, port_update;

    OCIClientVersion(&major, &minor, &update, &patch, &port_update);
    QoreHashNode* h = new QoreHashNode(autoTypeInfo);
    h->setKeyValue("major", major, xsink);
    h->setKeyValue("minor", minor, xsink);
    h->setKeyValue("update", update, xsink);
    h->setKeyValue("patch", patch, xsink);
    h->setKeyValue("port_update", port_update, xsink);
    return h;
}
#endif

static int oracle_stmt_prepare(SQLStatement* stmt, const QoreString &str, const QoreListNode* args, ExceptionSink* xsink) {
   // closing a lost connection closes its statements, including this one: it is closed after the call
   QoreOracleCallGuard cg(stmt->getDatasource(), xsink);
   assert(!stmt->getPrivateData());

   QorePreparedStatement* bg = new QorePreparedStatement(stmt->getDatasource());
   stmt->setPrivateData(bg);

   return bg->prepare(str, args, true, xsink);
}

static int oracle_stmt_prepare_raw(SQLStatement* stmt, const QoreString &str, ExceptionSink* xsink) {
   // closing a lost connection closes its statements, including this one: it is closed after the call
   QoreOracleCallGuard cg(stmt->getDatasource(), xsink);
   assert(!stmt->getPrivateData());

   QorePreparedStatement* bg = new QorePreparedStatement(stmt->getDatasource());
   stmt->setPrivateData(bg);

   return bg->prepare(str, 0, false, xsink);
}

static int oracle_stmt_bind(SQLStatement* stmt, const QoreListNode& l, ExceptionSink* xsink) {
   // closing a lost connection closes its statements, including this one: it is closed after the call
   QoreOracleCallGuard cg(stmt->getDatasource(), xsink);
   QorePreparedStatement* bg = (QorePreparedStatement*)stmt->getPrivateData();
   assert(bg);

   return bg->bind(&l, xsink);
}

static int oracle_stmt_bind_placeholders(SQLStatement* stmt, const QoreListNode& l, ExceptionSink* xsink) {
   // closing a lost connection closes its statements, including this one: it is closed after the call
   QoreOracleCallGuard cg(stmt->getDatasource(), xsink);
   QorePreparedStatement* bg = (QorePreparedStatement*)stmt->getPrivateData();
   assert(bg);

   return bg->bindPlaceholders(&l, xsink);
}

static int oracle_stmt_bind_values(SQLStatement* stmt, const QoreListNode& l, ExceptionSink* xsink) {
   // closing a lost connection closes its statements, including this one: it is closed after the call
   QoreOracleCallGuard cg(stmt->getDatasource(), xsink);
   QorePreparedStatement* bg = (QorePreparedStatement*)stmt->getPrivateData();
   assert(bg);

   return bg->bindValues(&l, xsink);
}

static int oracle_stmt_exec(SQLStatement* stmt, ExceptionSink* xsink) {
   // closing a lost connection closes its statements, including this one: it is closed after the call
   QoreOracleCallGuard cg(stmt->getDatasource(), xsink);
   QorePreparedStatement* bg = (QorePreparedStatement*)stmt->getPrivateData();
   assert(bg);

   return bg->exec(xsink);
}

static int oracle_stmt_exec_describe(SQLStatement* stmt, ExceptionSink* xsink) {
   // closing a lost connection closes its statements, including this one: it is closed after the call
   QoreOracleCallGuard cg(stmt->getDatasource(), xsink);
   QorePreparedStatement* bg = (QorePreparedStatement*)stmt->getPrivateData();
   assert(bg);

   return bg->execDescribe(xsink);
}

static int oracle_stmt_define(SQLStatement* stmt, ExceptionSink* xsink) {
   // closing a lost connection closes its statements, including this one: it is closed after the call
   QoreOracleCallGuard cg(stmt->getDatasource(), xsink);
   QorePreparedStatement* bg = (QorePreparedStatement*)stmt->getPrivateData();
   assert(bg);

   return bg->define(xsink);
}

static int oracle_stmt_affected_rows(SQLStatement* stmt, ExceptionSink* xsink) {
   // closing a lost connection closes its statements, including this one: it is closed after the call
   QoreOracleCallGuard cg(stmt->getDatasource(), xsink);
   QorePreparedStatement* bg = (QorePreparedStatement*)stmt->getPrivateData();
   assert(bg);

   return bg->affectedRows(xsink);
}

static QoreHashNode* oracle_stmt_get_output(SQLStatement* stmt, ExceptionSink* xsink) {
   // closing a lost connection closes its statements, including this one: it is closed after the call
   QoreOracleCallGuard cg(stmt->getDatasource(), xsink);
   QorePreparedStatement* bg = (QorePreparedStatement*)stmt->getPrivateData();
   assert(bg);

   return bg->getOutput(xsink);
}

static QoreHashNode* oracle_stmt_get_output_rows(SQLStatement* stmt, ExceptionSink* xsink) {
   // closing a lost connection closes its statements, including this one: it is closed after the call
   QoreOracleCallGuard cg(stmt->getDatasource(), xsink);
   QorePreparedStatement* bg = (QorePreparedStatement*)stmt->getPrivateData();
   assert(bg);

   return bg->getOutputRows(xsink);
}

static QoreHashNode* oracle_stmt_fetch_row(SQLStatement* stmt, ExceptionSink* xsink) {
   // closing a lost connection closes its statements, including this one: it is closed after the call
   QoreOracleCallGuard cg(stmt->getDatasource(), xsink);
   QorePreparedStatement* bg = (QorePreparedStatement*)stmt->getPrivateData();
   assert(bg);

   return bg->fetchRow(xsink);
}

static QoreListNode* oracle_stmt_fetch_rows(SQLStatement* stmt, int rows, ExceptionSink* xsink) {
   // closing a lost connection closes its statements, including this one: it is closed after the call
   QoreOracleCallGuard cg(stmt->getDatasource(), xsink);
   QorePreparedStatement* bg = (QorePreparedStatement*)stmt->getPrivateData();
   assert(bg);

   return bg->fetchRows(rows, xsink);
}

static QoreHashNode* oracle_stmt_fetch_columns(SQLStatement* stmt, int rows, ExceptionSink* xsink) {
   // closing a lost connection closes its statements, including this one: it is closed after the call
   QoreOracleCallGuard cg(stmt->getDatasource(), xsink);
   QorePreparedStatement* bg = (QorePreparedStatement*)stmt->getPrivateData();
   assert(bg);

   return bg->fetchColumns(rows, xsink);
}

#ifdef QDBI_METHOD_STMT_FETCH_COLUMNAR
static QoreColumnarResult* oracle_stmt_fetch_columnar(SQLStatement* stmt, int rows, ExceptionSink* xsink) {
   // closing a lost connection closes its statements, including this one: it is closed after the call
   QoreOracleCallGuard cg(stmt->getDatasource(), xsink);
   QorePreparedStatement* bg = (QorePreparedStatement*)stmt->getPrivateData();
   assert(bg);

   return bg->fetchColumnar(rows, xsink);
}
#endif

static QoreHashNode* oracle_stmt_describe(SQLStatement* stmt, ExceptionSink* xsink) {
   // closing a lost connection closes its statements, including this one: it is closed after the call
   QoreOracleCallGuard cg(stmt->getDatasource(), xsink);
   QorePreparedStatement* bg = (QorePreparedStatement*)stmt->getPrivateData();
   assert(bg);

   return bg->describe(xsink);
}

static bool oracle_stmt_next(SQLStatement* stmt, ExceptionSink* xsink) {
   // closing a lost connection closes its statements, including this one: it is closed after the call
   QoreOracleCallGuard cg(stmt->getDatasource(), xsink);
   QorePreparedStatement* bg = (QorePreparedStatement*)stmt->getPrivateData();
   assert(bg);

   return bg->next(xsink);
}

static int oracle_stmt_free(SQLStatement* stmt, ExceptionSink* xsink) {
   QorePreparedStatement* bg = (QorePreparedStatement*)stmt->getPrivateData();
   assert(bg);

   if (bg->isForkedChild()) {
      // the handles belong to the parent's session (see QoreOracleConnection::isForkedChild())
      return 0;
   }

   // free all handles without closing the statement or freeing private data
   bg->clear(xsink);
   return *xsink ? -1 : 0;
}

static int oracle_stmt_close(SQLStatement* stmt, ExceptionSink* xsink) {
   QorePreparedStatement* bg = (QorePreparedStatement*)stmt->getPrivateData();
   assert(bg);

   if (bg->isForkedChild()) {
      // the statement and its handles belong to the parent's session (see QoreOracleConnection::isForkedChild()):
      // they are abandoned; the memory is released with the process
      stmt->setPrivateData(0);
      return 0;
   }

   bg->reset(xsink);
   delete bg;
   stmt->setPrivateData(0);
   return *xsink ? -1 : 0;
}

static int oracle_opt_set(Datasource* ds, const char* opt, const QoreValue val, ExceptionSink* xsink) {
   // get private data structure for connection
   QoreOracleConnection& conn = ds->getPrivateDataRef<QoreOracleConnection>();
   return conn.setOption(opt, val, xsink);
}

static QoreValue oracle_opt_get(const Datasource* ds, const char* opt) {
   // get private data structure for connection
   QoreOracleConnection& conn = ds->getPrivateDataRef<QoreOracleConnection>();
   return conn.getOption(opt);
}

static void oracle_module_init(QoreModuleInitContext& ctx, ExceptionSink& xsink) {
   QORE_TRACE("oracle_module_init()");

   // registered in the initialization function, as fork handlers must be (see QoreForkHandler.h); nothing below
   // fails, so they are removed only when the module is deleted
   if (aq_register_fork_handlers()) {
      xsink.outOfMemory();
      return;
   }
#ifdef _QORE_HAS_FORK_CHILD_QUICK_EXIT
   oracle_fork_reg = qore_register_fork_handler(QFR_MODULE_LEAF, "oracle_exit", nullptr, nullptr, oracle_fork_child,
      nullptr);
   if (!oracle_fork_reg) {
      aq_module_delete();
      xsink.outOfMemory();
      return;
   }
#endif

   hashdeclOracleSessionInfo = init_hashdecl_OracleSessionInfo(OraNS);
   init_oracle_functions(OraNS);
   OraNS.addSystemClass(initAQMessageClass(OraNS));
   OraNS.addSystemClass(initAQQueueClass(OraNS));
#ifdef DEBUG
   OraNS.addBuiltinVariant("dbg_aq_with_queue_lock", aq_dbg_with_queue_lock, QCF_NO_FLAGS, QDOM_THREAD_CONTROL,
      autoTypeInfo, 2, QC_AQQUEUE->getTypeInfo(), QORE_PARAM_NO_ARG, "queue", codeTypeInfo, QORE_PARAM_NO_ARG, "code");
   OraNS.addBuiltinVariant("dbg_aq_stop_and_post", aq_dbg_stop_and_post, QCF_NO_FLAGS, QDOM_THREAD_CONTROL,
      hashTypeInfo, 0);
   OraNS.addBuiltinVariant("dbg_aq_callback", aq_dbg_callback, QCF_NO_FLAGS, QDOM_THREAD_CONTROL,
      stringTypeInfo, 3, QC_AQQUEUE->getTypeInfo(), QORE_PARAM_NO_ARG, "queue", boolTypeInfo, QORE_PARAM_NO_ARG,
      "lost", boolTypeInfo, QORE_PARAM_NO_ARG, "here");
   OraNS.addBuiltinVariant("dbg_native_thread_id", ora_dbg_native_thread_id, QCF_NO_FLAGS, QDOM_THREAD_INFO,
      bigIntTypeInfo, 0);
   OraNS.addBuiltinVariant("dbg_aq_fail_dispatch", aq_dbg_fail_dispatch, QCF_NO_FLAGS, QDOM_THREAD_CONTROL,
      nothingTypeInfo, 1, boolTypeInfo, QORE_PARAM_NO_ARG, "fail");
   OraNS.addBuiltinVariant("dbg_aq_force_lost", aq_dbg_force_lost, QCF_NO_FLAGS, QDOM_THREAD_CONTROL,
      nothingTypeInfo, 1, QC_AQQUEUE->getTypeInfo(), QORE_PARAM_NO_ARG, "queue");
   OraNS.addBuiltinVariant("dbg_aq_check_now", aq_dbg_check_now, QCF_NO_FLAGS, QDOM_THREAD_CONTROL,
      bigIntTypeInfo, 0);
   OraNS.addBuiltinVariant("dbg_aq_notify", aq_dbg_notify, QCF_NO_FLAGS, QDOM_THREAD_CONTROL,
      bigIntTypeInfo, 1, listTypeInfo, QORE_PARAM_NO_ARG, "queues");
   OraNS.addBuiltinVariant("dbg_set_failover_enabled", ora_dbg_set_failover_enabled, QCF_NO_FLAGS, QDOM_DATABASE,
      nothingTypeInfo, 1, boolTypeInfo, QORE_PARAM_NO_ARG, "enabled");
#ifdef QDBI_METHOD_GET_CONNECT_TARGETS
   OraNS.addBuiltinVariant("dbg_set_changed_targets", ora_dbg_set_changed_targets, QCF_NO_FLAGS, QDOM_DATABASE,
      nothingTypeInfo, 1, bigIntTypeInfo, QORE_PARAM_NO_ARG, "change");
#endif
   OraNS.addBuiltinVariant("dbg_oci_check_status", ora_dbg_oci_check_status, QCF_NO_FLAGS, QDOM_DATABASE,
      bigIntTypeInfo, 2, bigIntTypeInfo, QORE_PARAM_NO_ARG, "status", stringOrNothingTypeInfo, QORE_PARAM_NO_ARG,
      "who");
   OraNS.addBuiltinVariant("dbg_oci_invalid_handle", ora_dbg_oci_invalid_handle, QCF_NO_FLAGS, QDOM_DATABASE,
      bigIntTypeInfo, 1, stringOrNothingTypeInfo, QORE_PARAM_NO_ARG, "who");
   OraNS.addBuiltinVariant("dbg_oci_warnings", ora_dbg_oci_warnings, QCF_NO_FLAGS, QDOM_DATABASE,
      listTypeInfo, 2, hashTypeInfo, QORE_PARAM_NO_ARG, "conn", listTypeInfo, QORE_PARAM_NO_ARG, "records");
   OraNS.addBuiltinVariant("dbg_oci_client_warnings", ora_dbg_oci_client_warnings, QCF_NO_FLAGS, QDOM_DATABASE,
      listTypeInfo, 2, hashTypeInfo, QORE_PARAM_NO_ARG, "conn", stringTypeInfo, QORE_PARAM_NO_ARG, "input");
   OraNS.addBuiltinVariant("dbg_aq_subscription_token", aq_dbg_subscription_token, QCF_NO_FLAGS, QDOM_THREAD_INFO,
      bigIntTypeInfo, 1, QC_AQQUEUE->getTypeInfo(), QORE_PARAM_NO_ARG, "queue");
   OraNS.addBuiltinVariant("dbg_aq_notify_tokens", aq_dbg_notify_tokens, QCF_NO_FLAGS, QDOM_THREAD_CONTROL,
      listTypeInfo, 1, listTypeInfo, QORE_PARAM_NO_ARG, "tokens");
   OraNS.addBuiltinVariant("dbg_aq_notify_at_exit", aq_dbg_notify_at_exit, QCF_NO_FLAGS, QDOM_THREAD_CONTROL,
      bigIntTypeInfo, 1, objectTypeInfo, QORE_PARAM_NO_ARG, "obj");
#endif

   // register driver with DBI subsystem
   qore_dbi_method_list methods;
   methods.add(QDBI_METHOD_OPEN, oracle_open);
   methods.add(QDBI_METHOD_CLOSE, oracle_close);
   methods.add(QDBI_METHOD_SELECT, oracle_select);
   methods.add(QDBI_METHOD_SELECT_ROWS, oracle_exec_rows);
#ifdef QDBI_METHOD_SELECT_TYPED
   methods.add(QDBI_METHOD_SELECT_TYPED, oracle_select_typed);
   methods.add(QDBI_METHOD_SELECT_ROWS_TYPED, oracle_exec_rows_typed);
#endif
#ifdef QDBI_METHOD_SELECT_COLUMNAR
   methods.add(QDBI_METHOD_SELECT_COLUMNAR, oracle_select_columnar);
#endif
   methods.add(QDBI_METHOD_SELECT_ROW, oracle_select_row);
   methods.add(QDBI_METHOD_EXEC, oracle_exec);
   methods.add(QDBI_METHOD_EXECRAW, oracle_exec_raw);
#ifdef QDBI_METHOD_BULK_LOAD_BEGIN
   methods.add(QDBI_METHOD_BULK_LOAD_BEGIN, oracle_bulk_load_begin);
   methods.add(QDBI_METHOD_BULK_LOAD_ROWS, oracle_bulk_load_rows);
   methods.add(QDBI_METHOD_BULK_LOAD_END, oracle_bulk_load_end);
#endif
   methods.add(QDBI_METHOD_COMMIT, oracle_commit);
   methods.add(QDBI_METHOD_ROLLBACK, oracle_rollback);
   methods.add(QDBI_METHOD_GET_SERVER_VERSION, oracle_get_server_version);
#ifdef HAVE_OCICLIENTVERSION
   methods.add(QDBI_METHOD_GET_CLIENT_VERSION, oracle_get_client_version);
#endif

   methods.add(QDBI_METHOD_STMT_PREPARE, oracle_stmt_prepare);
   methods.add(QDBI_METHOD_STMT_PREPARE_RAW, oracle_stmt_prepare_raw);
   methods.add(QDBI_METHOD_STMT_BIND, oracle_stmt_bind);
   methods.add(QDBI_METHOD_STMT_BIND_PLACEHOLDERS, oracle_stmt_bind_placeholders);
   methods.add(QDBI_METHOD_STMT_BIND_VALUES, oracle_stmt_bind_values);
   methods.add(QDBI_METHOD_STMT_EXEC, oracle_stmt_exec);
   methods.add(QDBI_METHOD_STMT_EXEC_DESCRIBE, oracle_stmt_exec_describe);
   methods.add(QDBI_METHOD_STMT_DEFINE, oracle_stmt_define);
   methods.add(QDBI_METHOD_STMT_FETCH_ROW, oracle_stmt_fetch_row);
   methods.add(QDBI_METHOD_STMT_FETCH_ROWS, oracle_stmt_fetch_rows);
   methods.add(QDBI_METHOD_STMT_FETCH_COLUMNS, oracle_stmt_fetch_columns);
#ifdef QDBI_METHOD_STMT_FETCH_COLUMNAR
   methods.add(QDBI_METHOD_STMT_FETCH_COLUMNAR, oracle_stmt_fetch_columnar);
#endif
   methods.add(QDBI_METHOD_STMT_DESCRIBE, oracle_stmt_describe);
   methods.add(QDBI_METHOD_STMT_NEXT, oracle_stmt_next);
   methods.add(QDBI_METHOD_STMT_CLOSE, oracle_stmt_close);
   methods.add(QDBI_METHOD_STMT_FREE, oracle_stmt_free);
   methods.add(QDBI_METHOD_STMT_AFFECTED_ROWS, oracle_stmt_affected_rows);
   methods.add(QDBI_METHOD_STMT_GET_OUTPUT, oracle_stmt_get_output);
   methods.add(QDBI_METHOD_STMT_GET_OUTPUT_ROWS, oracle_stmt_get_output_rows);

   methods.add(QDBI_METHOD_OPT_SET, oracle_opt_set);
   methods.add(QDBI_METHOD_OPT_GET, oracle_opt_get);
#ifdef QDBI_METHOD_GET_CONNECT_TARGETS
   // the destinations of a connection, which the Qore library checks against the sandbox of the code that chose it
   methods.add(QDBI_METHOD_GET_CONNECT_TARGETS, qore_oracle_targets::get_connect_targets);
#endif

   // the options choose nothing (no connection target, no credential): with a Qore library that has destination
   // options, they are registered with option flags (without QDBI_OPT_DESTINATION and QDBI_OPT_SENSITIVE), as the
   // driver declares DBI_CAP_DESTINATION_OPTIONS (qore#8346)
   auto register_plain_option = [&methods](const char* name, const char* desc, const QoreTypeInfo* type = nullptr) {
#ifdef QORE_HAVE_DBI_DESTINATION_OPTIONS
       methods.registerOption(name, desc, type, 0);
#else
       methods.registerOption(name, desc, type);
#endif
   };
   register_plain_option(DBI_OPT_NUMBER_OPT, "when set, number values are returned as integers if possible, otherwise as arbitrary-precision number values; the argument is ignored; setting this option turns it on and turns off 'string-numbers' and 'numeric-numbers'");
   register_plain_option(DBI_OPT_NUMBER_STRING, "when set, number values are returned as strings for backwards-compatibility; the argument is ignored; setting this option turns it on and turns off 'optimal-numbers' and 'numeric-numbers'");
   register_plain_option(DBI_OPT_NUMBER_NUMERIC, "when set, number values are returned as arbitrary-precision number values; the argument is ignored; setting this option turns it on and turns off 'string-numbers' and 'optimal-numbers'");
   register_plain_option(DBI_OPT_TIMEZONE, "set the server-side timezone, value must be a string in the format accepted by Timezone::constructor() on the client (ie either a region name or a UTC offset like \"+01:00\"), if not set the server's time zone will be assumed to be the same as the client's", stringTypeInfo);

   register_plain_option(ORACLE_OPT_RECV_TIMEOUT, "the Oracle Net receive timeout of the connection in milliseconds: a call that waits longer than this for data from the server ends with ORA-12609, and the connection is closed; 0 (the default) means no timeout; see the oracle_cancellation section of the driver documentation", bigIntTypeInfo);
   register_plain_option(ORACLE_OPT_MAX_RESPONSE_SIZE, "maximum result size in bytes for a single Oracle query (0 = no limit, default: 0); counts server payload bytes plus 8 bytes per cell while rows and LOB chunks arrive", bigIntTypeInfo);

   DBID_ORACLE = DBI.registerDriver("oracle", methods, dbi_oracle_caps);

   // free per-thread session information when each Qore thread terminates
   tclist.push(ora_thread_session_info_cleanup, nullptr);
}

static void oracle_module_ns_init(QoreNamespace* rns, QoreNamespace* qns, ExceptionSink& xsink) {
   QORE_TRACE("oracle_module_ns_init()");
   qns->addInitialNamespace(OraNS.copy());
}

static void oracle_module_delete() {
   QORE_TRACE("oracle_module_delete()");
   // stop the AQ subscription watchdog thread
   aq_module_delete();
#ifdef _QORE_HAS_FORK_CHILD_QUICK_EXIT
   qore_unregister_fork_handler(oracle_fork_reg);
   oracle_fork_reg = nullptr;
#endif
   // free the session information of the thread deleting the module; the thread cleanup function is
   // deliberately not removed with tclist.pop(): that removes the most recently pushed function, which
   // can belong to another module, and binary modules are never unloaded, so the function stays valid
   ora_thread_session_info_cleanup(nullptr);
}
