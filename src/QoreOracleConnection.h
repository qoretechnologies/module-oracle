/* -*- mode: c++; indent-tabs-mode: nil -*- */
/*
    QoreOracleConnection.h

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

#ifndef _QORE_ORACLEDATA_H

#define _QORE_ORACLEDATA_H

#include <stdarg.h>
#include <unistd.h>

#include <set>
#include <string>
#include <utility>
#include <vector>

#include "OracleRedact.h"

#ifndef QORE_HAS_DBI_CONNECT_DENIED_MSG
#error "qore-oracle-module requires Qore headers providing qore_dbi_msg_restricted() and qore_dbi_raise_connect_denied() (QORE_HAS_DBI_CONNECT_DENIED_MSG)"
#endif

//! returns true if the Oracle error code during logon is a server-side login refusal (qore#10174)
static inline bool qore_oracle_is_server_connect_refusal(sb4 code) {
    switch (code) {
        case 18:    // ORA-00018: maximum number of sessions exceeded
        case 19:    // ORA-00019: maximum number of session licenses exceeded
        case 20:    // ORA-00020: maximum number of processes exceeded
        case 1005:  // ORA-01005: null password given; logon denied
        case 1017:  // ORA-01017: invalid username/password; logon denied
        case 1033:  // ORA-01033: ORACLE initialization or shutdown in progress
        case 1034:  // ORA-01034: ORACLE not available
        case 1045:  // ORA-01045: user lacks CREATE SESSION privilege; logon denied
        case 1089:  // ORA-01089: immediate shutdown in progress
        case 1090:  // ORA-01090: shutdown in progress
        case 2391:  // ORA-02391: exceeded simultaneous SESSIONS_PER_USER limit
        case 28000: // ORA-28000: the account is locked
        case 28001: // ORA-28001: the password has expired
        case 28002: // ORA-28002: the password will expire
        case 28009: // ORA-28009: connection as SYS should be as SYSDBA or SYSOPER
        case 28040: // ORA-28040: no matching authentication protocol
            return true;
        default:
            return false;
    }
}

//! returns true if the Oracle error code indicates a lost or terminated connection/session (used when no ping
//! confirmed the connection is still alive; excludes codes like ORA-00031 and ORA-03150 that occur on a good
//! connection; qore#10174)
static inline bool qore_oracle_is_connection_lost(sb4 code) {
    switch (code) {
        case 28:    // ORA-00028: your session has been killed
        case 1012:  // ORA-01012: not logged on
        case 1033:  // ORA-01033: ORACLE initialization or shutdown in progress
        case 1034:  // ORA-01034: ORACLE not available
        case 1041:  // ORA-01041: internal error. hostdef extension doesn't exist
        case 1089:  // ORA-01089: immediate shutdown in progress
        case 1090:  // ORA-01090: shutdown in progress
        case 1092:  // ORA-01092: ORACLE instance terminated. Disconnection forced
        case 2396:  // ORA-02396: exceeded maximum idle time, please connect again
        case 2397:  // ORA-02397: exceeded PRIVATE_SGA limit
        case 2399:  // ORA-02399: exceeded maximum connect time, you are being logged off
        case 3113:  // ORA-03113: end-of-file on communication channel
        case 3114:  // ORA-03114: not connected to ORACLE
        case 3135:  // ORA-03135: connection lost contact
        case 3136:  // ORA-03136: inbound connection timed out
        case 12152: // ORA-12152: TNS: unable to send break message
        case 12170: // ORA-12170: TNS: connect timeout occurred
        case 12537: // ORA-12537: TNS: connection closed
        case 12547: // ORA-12547: TNS: lost contact
        case 12570: // ORA-12570: TNS: packet reader failure
        case 12571: // ORA-12571: TNS: packet writer failure
        case 12609: // ORA-12609: TNS: receive timeout occurred
        case 24324: // ORA-24324: service handle not initialized
        case 24327: // ORA-24327: need explicit attach before authenticating a user
        case 25408: // ORA-25408: can not safely replay call
        case 28860: // ORA-28860: Fatal SSL error
        case 28864: // ORA-28864: SSL connection closed gracefully
            return true;
        default:
            return false;
    }
}

// the size of a buffer that holds the largest message of the Oracle client
#ifdef OCI_ERROR_MAXMSG_SIZE2
#define QORE_OCI_ERROR_MSG_SIZE OCI_ERROR_MAXMSG_SIZE2
#else
#define QORE_OCI_ERROR_MSG_SIZE 3072
#endif

//#define QORE_OCI_FLAGS (OCI_DEFAULT|OCI_THREADED|OCI_NO_MUTEX|OCI_OBJECT)
#define QORE_OCI_FLAGS (OCI_DEFAULT|OCI_THREADED|OCI_OBJECT|OCI_ENV_EVENTS)

#ifndef VERSION_BUF_SIZE
#define VERSION_BUF_SIZE 512
#endif

// date format used when creating OCIDateTime values with year < 2 as OCIDateTimeConstruct will fail
#define ORA_BACKUP_DATE_FMT "YYYYMMDDHH24MISSFF6"

class QoreOracleEnvironment {
protected:
    OCIEnv* envhp;

public:
    DLLLOCAL QoreOracleEnvironment() : envhp(0) {
    }

    DLLLOCAL ~QoreOracleEnvironment() {
        if (envhp)
            OCIHandleFree(envhp, OCI_HTYPE_ENV);
    }

    //! Forgets the environment without freeing it (see QoreOracleConnection::isForkedChild())
    DLLLOCAL void abandon() {
        envhp = nullptr;
    }

    DLLLOCAL int init() {
        return OCIEnvCreate(&envhp, QORE_OCI_FLAGS | OCI_NO_UCB, 0, 0, 0, 0, 0, 0) == OCI_SUCCESS ? 0 : -1;
    }

    DLLLOCAL int init(unsigned short charset) {
        return OCIEnvNlsCreate(&envhp, QORE_OCI_FLAGS | OCI_NO_UCB, 0, 0, 0, 0, 0, 0, charset, charset) == OCI_SUCCESS ? 0 : -1;
    }

    DLLLOCAL int nlsNameMapToOracle(const char *name, QoreString &out) {
        return nlsNameMap(name, out, OCI_NLS_CS_IANA_TO_ORA);
    }

    DLLLOCAL int nlsNameMapToQore(const char *name, QoreString &out) {
        return nlsNameMap(name, out, OCI_NLS_CS_ORA_TO_IANA);
    }

    DLLLOCAL int nlsNameMap(const char *name, QoreString &out, int dir) {
        assert(envhp);

        out.clear();
        out.reserve(OCI_NLS_MAXBUFSZ);

        int rc = OCINlsNameMap(envhp, (oratext*)out.getBuffer(), OCI_NLS_MAXBUFSZ, (oratext*)name, dir) == OCI_SUCCESS ? 0 : -1;
        if (!rc)
            out.terminate(strlen(out.getBuffer()));
        return rc;
    }

    DLLLOCAL unsigned short nlsCharSetNameToId(const char *name) {
        assert(envhp);
        return OCINlsCharSetNameToId(envhp, (oratext*)name);
    }

    DLLLOCAL operator bool() const {
        return envhp;
    }

    DLLLOCAL OCIEnv *operator*() const {
        return envhp;
    }
};

#define OPT_NUM_OPTIMAL 0  // return numbers as int64 if it fits or "number" if not
#define OPT_NUM_STRING  1  // always return number types as strings
#define OPT_NUM_NUMERIC 2  // always return number types as "number"

// return optimal numeric values if options are supported
#define OPT_NUM_DEFAULT OPT_NUM_OPTIMAL

//! the DBI option that sets the Oracle Net receive timeout of the connection in milliseconds
#define ORACLE_OPT_RECV_TIMEOUT "recv-timeout"
#define ORACLE_OPT_MAX_RESPONSE_SIZE "max_response_size"

//! Parses and validates the max_response_size option (non-negative integer or strict base-10 integer string; qore#10299)
static inline int qore_oracle_parse_max_response_size(const QoreValue& v, int64& limit, ExceptionSink* xsink) {
    if (v.getType() == NT_INT) {
        int64 val = v.getAsBigInt();
        if (val < 0) {
            xsink->raiseException("ORACLE-OPTION-ERROR", "max_response_size must be >= 0 (got %lld)",
                static_cast<long long>(val));
            return -1;
        }
        limit = val;
        return 0;
    }
    if (v.getType() == NT_STRING) {
        QoreStringDataHelper value(v);
        QoreString str(value.c_str(), value.size(), value.getEncoding());
        str.trim();
        const char* s = str.c_str();
        if (!s || !*s) {
            xsink->raiseException("ORACLE-OPTION-ERROR",
                "max_response_size must be a non-negative integer (got empty string)");
            return -1;
        }
        if (*s == '-') {
            xsink->raiseException("ORACLE-OPTION-ERROR",
                "max_response_size must be >= 0 (got '%s')", s);
            return -1;
        }
        errno = 0;
        char* end = nullptr;
        long long val = strtoll(s, &end, 10);
        if (errno == ERANGE || !end || end == s || *end != '\0' || val < 0) {
            xsink->raiseException("ORACLE-OPTION-ERROR",
                "max_response_size must be a non-negative integer (got '%s')", s);
            return -1;
        }
        limit = static_cast<int64>(val);
        return 0;
    }
    xsink->raiseException("ORACLE-OPTION-ERROR",
        "max_response_size must be a non-negative integer (got type '%s')", v.getTypeName());
    return -1;
}

//! the largest receive timeout in milliseconds that the Oracle client accepts (a ub4 value)
#define ORACLE_RECV_TIMEOUT_MAX 4294967295LL

//! Oracle session attributes reported in V$SESSION that can be set per thread
/** @see QoreOracleConnection::applyThreadSessionInfo()
*/
enum OraSessionAttr : unsigned {
    ORA_SA_MODULE = 0,
    ORA_SA_ACTION,
    ORA_SA_CLIENT_INFO,
    ORA_SA_CLIENT_IDENTIFIER,
    ORA_SA_COUNT,
};

//! Maximum length in bytes that OCI accepts for any of the session attributes in OraSessionAttr
/** Longer values are truncated on a character boundary, matching what \c DBMS_APPLICATION_INFO does
    on the server.
*/
#define ORA_SESSION_ATTR_MAX_BYTES 64

//! Session attribute values for one thread; all values are UTF-8 and an empty value means NULL
class OracleSessionInfo {
public:
    //! the attribute values, indexed by OraSessionAttr
    std::string val[ORA_SA_COUNT];

    //! returns true if no attribute is set
    DLLLOCAL bool empty() const {
        for (unsigned i = 0; i < ORA_SA_COUNT; ++i) {
            if (!val[i].empty()) {
                return false;
            }
        }
        return true;
    }
};

//! Returns the session attribute hash key for the given attribute
DLLLOCAL const char* ora_session_attr_key(unsigned attr);

//! Returns the session information set for the current thread, or nullptr if none is set
DLLLOCAL const OracleSessionInfo* ora_get_thread_session_info();

//! Replaces the session information for the current thread
/** @param info a hash with optional \c module, \c action, \c client_info, and \c client_identifier string
    keys; nullptr or a hash with no non-empty values clears the thread's session information
    @param xsink exception sink

    @return 0 for OK, -1 if an exception was raised
*/
DLLLOCAL int ora_set_thread_session_info(const QoreHashNode* info, ExceptionSink* xsink);

//! Returns the session information for the current thread as a hash, or nullptr if none is set
DLLLOCAL QoreHashNode* ora_get_thread_session_info_hash(ExceptionSink* xsink);

//! Releases the current thread's session information; registered as a Qore thread cleanup function
DLLLOCAL void ora_thread_session_info_cleanup(void* arg);

//! Gives the current thread no session information while the object exists, then restores what the thread had
/** A thread that runs callbacks for many callers (the AQ callback threads) makes each callback within such a scope:
    the session information that a callback sets belongs to that callback only, so it is never sent with the SQL of
    the next callback on the thread, which can belong to other code, and no callback can read what another one set.
    The session information that the callback leaves is freed when the object is destroyed.
*/
class OraThreadSessionInfoScope {
public:
    //! Takes the current thread's session information out of the thread, which has none afterwards
    DLLLOCAL OraThreadSessionInfoScope() noexcept;

    //! Frees the session information that was set in the scope and restores the information taken
    DLLLOCAL ~OraThreadSessionInfoScope();

private:
    //! the session information that the thread had when the scope was entered, owned by the object
    OracleSessionInfo* saved;

    // non-copyable
    OraThreadSessionInfoScope(const OraThreadSessionInfoScope&) = delete;
    OraThreadSessionInfoScope& operator=(const OraThreadSessionInfoScope&) = delete;
};

//! Truncates a UTF-8 string to at most the given number of bytes on a character boundary
DLLLOCAL void ora_truncate_utf8(std::string& str, size_t max_bytes);

// forward reference
class QorePreparedStatement;
#ifdef QDBI_METHOD_BULK_LOAD_BEGIN
class QoreOracleBulkLoadState;
#endif

//! Records that the Oracle client is used in this process (see oracle.cpp)
DLLLOCAL void oracle_client_init();

//! if an OCI call can commit the transaction
enum class OracleCommitKind : unsigned char {
    //! the call never commits
    None,
    //! the call can commit: DDL, PL/SQL, or a statement whose type is not known
    Possible,
    //! the call is a commit
    Commit,
};

//! an OCI call that can commit and whether the server's answer to it was lost (qore#9796)
struct OracleCommitCall {
    const OracleCommitKind kind;
    //! true if it is not known whether the call committed
    bool unknown = false;

    DLLLOCAL explicit OracleCommitCall(OracleCommitKind kind) : kind(kind) {
    }

    //! the server can have executed the call, but its answer is not known
    DLLLOCAL void setUnknown() {
        if (kind != OracleCommitKind::None) {
            unknown = true;
        }
    }
};

class QoreOracleConnection {
public:
    QoreOracleEnvironment env;

    OCIError* errhp;
    OCISvcCtx* svchp;
    OCIServer* srvhp;
    OCISession* usrhp;

    ub2 charsetid;
    // "fake" connection for OCILIB stuff
    OCI_Connection* ocilib_cn;
    Datasource& ds;
    bool ocilib_init;
    const AbstractQoreZoneInfo* server_tz;

    OCI_Library ocilib;

#ifdef QDBI_METHOD_BULK_LOAD_BEGIN
    //! active OCI direct path load state
    QoreOracleBulkLoadState* bulk_load;

    //! marks the active direct path load, if any, as ended, as its session is gone; see logon()
    DLLLOCAL void bulkLoadSessionLost();
#endif

    //! the service and session handles of earlier sessions, which statements can still refer to; see logon()
    std::vector<std::pair<OCISvcCtx*, OCISession*>> retired_handles;

    QoreString cstr; // connection string
    int number_support;

    //! the Oracle Net receive timeout of the connection in milliseconds; 0 = no timeout
    /** set with the \c "recv-timeout" option, and on the server handle again after every server attach, so that a
        connection made again after it was lost has the same timeout
    */
    ub4 recv_timeout_ms = 0;

    //! how many driver calls holding statements on the stack are in progress (see QoreOracleCallGuard)
    int call_depth = 0;
    //! true if the connection was lost and could not be made again during a call: it is closed when the call ends
    bool abort_pending = false;
    //! true while logon() runs: an error then is the logon's own, never a connection lost by a call
    bool in_logon = false;

    //! the generation of the type descriptions in the cache; it changes when they are retired
    unsigned type_generation = 0;
    //! the objects and collections held by values of statements that use the descriptions in the cache
    size_t current_objects = 0;
    //! the objects and collections held by values of statements that use retired descriptions
    size_t retired_objects = 0;
    //! the list items of the type descriptions of earlier sessions (see retireTypeDescriptions())
    /** The items of the cache are kept, so that retiring needs no allocation.
    */
    OCI_Item* retired_types = nullptr;

    //! closes and frees the retired type descriptions
    DLLLOCAL void closeRetiredTypeDescriptions();

private:
    //! the connection's values (user name, password, database) that are masked in messages; see redact()
    qore_oracle_redact::secret_list_t secrets;

    //! sets the values that are masked in messages from the datasource's values
    DLLLOCAL void initSecrets();

    //! the process that created the connection; see isForkedChild()
    const pid_t pid = getpid();

public:

    DLLLOCAL QoreOracleConnection(Datasource &n_ds, ExceptionSink* xsink);
    DLLLOCAL ~QoreOracleConnection();

    //! Returns true in a child process created with fork() after the connection was created
    /** The child shares the session's network connection with the parent, and a thread of the parent can have held
        a lock of the connection's Oracle client environment when the process was created: the child abandons the
        session's handles instead of ending the session, which would end the parent's session or wait for a reply
        that the parent can read.
    */
    DLLLOCAL bool isForkedChild() const {
        return getpid() != pid;
    }

    DLLLOCAL int checkerr(sword status, const char *query_name, ExceptionSink* xsink, bool* retry = nullptr,
            OracleCommitCall* call = nullptr);

    //! sets \c commit_outcome_unknown in the argument of all exceptions raised, including chained ones
    /** It uses no connection: the connection can have been closed and deleted when the error was handled.
    */
    DLLLOCAL static void markCommitOutcomeUnknown(ExceptionSink* xsink);

    //! handles the OCI statuses that need no connection: all but OCI_ERROR and OCI_SUCCESS_WITH_INFO
    /** Used by checkerr(); raises the driver's exception for the status, whose description does not name the
        connection's values (user name, password, database)

        @param status the status of an OCI call: neither OCI_ERROR nor OCI_SUCCESS_WITH_INFO
        @param query_name the name of the operation, or nullptr
        @param xsink for exceptions

        @return 0 for OCI_SUCCESS, -1 if an exception was raised
    */
    DLLLOCAL static int checkStatus(sword status, const char* query_name, ExceptionSink* xsink);

    //! reads the diagnostic records of an OCI error handle, from the first, and passes each one's code and masked
    //! message to the given function
    /** Used by clearWarnings(), which raises a warning for each record.

        @param get reads a record as OCIErrorGet() does: <tt>sword get(ub4 index, sb4* code, text* buf, ub4 size)</tt>;
        the records end at the first index for which it does not return OCI_SUCCESS
        @param secrets the connection's values, which are masked in the messages (see redact())
        @param emit called for each record: <tt>void emit(int code, const std::string& desc)</tt>, with the message
        without its trailing newlines and with the connection's values masked

        @return the number of records read
    */
    template <typename Get, typename Emit>
    DLLLOCAL static unsigned readDiagnostics(Get&& get, const qore_oracle_redact::secret_list_t& secrets,
            Emit&& emit) {
        // the largest message of the Oracle client, so that no connection value in it is cut (and not masked)
        text errbuf[QORE_OCI_ERROR_MSG_SIZE];
        unsigned count = 0;
        for (ub4 ix = 1; ; ++ix) {
            sb4 errcode = 0;
            // empty unless the call sets it
            errbuf[0] = 0;
            if (get(ix, &errcode, errbuf, (ub4)sizeof(errbuf)) != OCI_SUCCESS) {
                break;
            }
            // terminated in any case
            errbuf[sizeof(errbuf) - 1] = 0;
            std::string desc = remove_trailing_newlines((char*)errbuf);
            qore_oracle_redact::redact(desc, secrets);
            emit((int)errcode, desc);
            ++count;
        }
        return count;
    }

    //! sets the keys of a warning event that doWarning() raises
    DLLLOCAL static void setWarningEvent(QoreHashNode* h, const char* warn, const char* desc) {
        h->setKeyValue("warning", new QoreStringNode(warn), nullptr);
        h->setKeyValue("desc", new QoreStringNode(desc), nullptr);
    }

    //! handles an OCI_ERROR status
    /** @param xsink for exceptions
        @param who the name of the operation that failed
        @param can_retry if true, then the connection is made again if it has been lost, and the caller can retry the
        operation if the return value is true
        @param stmt the statement being executed, if any; if the connection is made again, the statement is prepared
        and bound again on the new session, as are all registered statements
        @param call if the call can commit, whether its outcome is unknown is set here; the caller marks the
        exceptions with markCommitOutcomeUnknown()

        @return true if the connection was lost and has been made again, and the operation can be retried; false if
        an exception has been raised
    */
    DLLLOCAL bool handleError(ExceptionSink* xsink, const char* who, bool can_retry,
            QorePreparedStatement* stmt = nullptr, OracleCommitCall* call = nullptr);

    //! returns true if the server connection has been lost and has not been made again
    /** session resources (like temporary LOBs) cannot be freed in this state; the server released them when the
        session ended
    */
    DLLLOCAL bool isLost() const {
        return lost;
    }

    //! returns true if \a session_svchp is the service context of the current session and it is not lost
    /** a session resource (like a temporary LOB) can be freed only on the session that made it: every logon makes a
        new service context and keeps the old ones until the connection is destroyed, so the address of a service
        context names one session
    */
    DLLLOCAL bool isCurrentSession(const OCISvcCtx* session_svchp) const {
        return !lost && session_svchp == svchp;
    }

    //! frees a temporary LOB of the current session without handling an error as a lost connection
    /** It runs while the nodes of statements are cleared or reset, where the handling of a lost connection would
        clear or reset them again.  ORA-12609 (the receive timeout) leaves the client and the server out of step on
        the session: see detachOutOfStepSession().
    */
    DLLLOCAL void freeTemporaryLob(OCILobLocator* loc);

    //! closes the network connection of a session whose client and server are out of step (ORA-12609)
    /** No statement is touched and the server is not called: the detach makes no round trip.  The session counts as
        lost, so that its temporary LOBs are not freed, and every later call that goes to the server fails with
        ORA-03114, which is handled as a lost connection.
    */
    DLLLOCAL void detachOutOfStepSession() {
        setLost(true);
        if (server_attached) {
            OCIServerDetach(srvhp, errhp, OCI_DEFAULT);
            server_attached = false;
        }
    }

    //! A lost connection is neither closed nor made again by the call that finds it lost
    /** Set by an owner that keeps handles of the session (see AQQueuePriv): they must be freed before the connection
        is closed.  The owner checks isLost() before it uses the connection again.
    */
    DLLLOCAL void setOwnerReconnects() {
        owner_reconnects = true;
    }

    //! closes the datasource of a lost connection that could not be made again
    /** In a driver call that holds statements on the stack (see QoreOracleCallGuard), the connection is closed when
        the call ends, after the statements have freed their handles: closing it deletes this object and frees the
        handles' environment, which the statements would then use.
    */
    DLLLOCAL void abortConnection(ExceptionSink* xsink) {
        // free the state of all registered statements while the session handles are still valid
        resetStatements(xsink);
        if (call_depth) {
            abort_pending = true;
            return;
        }
        ds.connectionAborted(xsink);
    }

    //! true while the server handle is attached (between OCIServerAttach() and OCIServerDetach())
    bool server_attached = false;

    DLLLOCAL int doException(const char *query_name, text errbuf[], sb4 errcode, ExceptionSink *xsink,
            bool conn_alive = false);

    DLLLOCAL int descriptorAlloc(void **descpp, unsigned type, const char *who, ExceptionSink* xsink);

    DLLLOCAL int handleAlloc(void **descpp, unsigned type, const char *who, ExceptionSink* xsink);

    DLLLOCAL int logon(ExceptionSink* xsink);

    //! raises an exception and returns -1 if the Oracle client would make this connection again by itself
    DLLLOCAL int checkNoFailover(ExceptionSink* xsink);

#ifdef QDBI_METHOD_BULK_LOAD_BEGIN
    /** Starts a driver-native OCI direct path load operation.
        @param table target table name
        @param columns ordered target column names
        @param options native direct-path options, or `nullptr`
        @param xsink exception sink
        @return 0 when native loading started, 1 when dynamically unavailable, -1 on error
        @throw DBI:ORACLE:DIRECT-PATH-ERROR for invalid options, identifiers, or OCI setup failures
    */
    DLLLOCAL int bulkLoadBegin(const QoreString* table, const QoreListNode* columns,
        const QoreHashNode* options, ExceptionSink* xsink);

    /** Loads one hash-of-columns block through the active OCI direct path operation.
        @param rows hash of column names to equally-sized lists or broadcast scalar values
        @param xsink exception sink
        @return 0 on success, -1 on error
        @throw DBI:ORACLE:DIRECT-PATH-ERROR for invalid row shapes, values, or OCI load failures
    */
    DLLLOCAL int bulkLoadRows(const QoreHashNode* rows, ExceptionSink* xsink);

    /** Finishes and commits or aborts the active OCI direct path operation.
        @param success `true` to finish and commit, `false` to abort
        @param xsink exception sink
        @return 0 on success, -1 on error
        @throw DBI:ORACLE:DIRECT-PATH-ERROR when OCI cannot finish or abort the operation
    */
    DLLLOCAL int bulkLoadEnd(bool success, ExceptionSink* xsink);
#endif

    //! masks the connection's user name, password and database in a message of the Oracle client or server
    /** see OracleRedact.h for how the values are matched
    */
    DLLLOCAL void redact(std::string& text) const {
        qore_oracle_redact::redact(text, secrets);
    }

    //! raises an exception whose description is masked with redact()
    /** For the driver's own descriptions that can name a connection value: the name of a named type that the caller
        gives (as in bindOracleObject()) or that the server describes can be qualified with its schema, which is the
        connection's user for the user's own types (qore#7031)
    */
    DLLLOCAL void raiseMaskedException(ExceptionSink* xsink, const char* err, const char* fmt, ...) const
        QORE_PRINTF_FORMAT(4, 5);

    //! raises a warning event for each diagnostic record of the connection's error handle (see readDiagnostics())
    DLLLOCAL void clearWarnings() {
        readDiagnostics([this] (ub4 ix, sb4* code, text* buf, ub4 size) -> sword {
            return OCIErrorGet(errhp, ix, (text*)nullptr, code, buf, size, OCI_HTYPE_ERROR);
        }, secrets, [this] (int code, const std::string& desc) {
            doWarning(code, "ORACLE-WARNING", desc.c_str());
        });
    }

    //! End a session only after a successful rollback
    DLLLOCAL void logoff() {
        assert(svchp);
        if (!server_attached) {
            return;
        }

        if (lost) {
            abandonSession();
            return;
        }

        // OCISessionEnd commits pending work. The core can have cleared its transaction flag even when
        // rollback failed. Use OCI directly here: cleanup must not be cancelled or start a reconnect.
        sword rc = OCITransRollback(svchp, errhp, OCI_DEFAULT);
        if (rc != OCI_SUCCESS && rc != OCI_SUCCESS_WITH_INFO) {
            abandonSession();
            return;
        }

        if (ocilib_cn) {
            retireTypeDescriptions();
        }
        OCISessionEnd(svchp, errhp, usrhp, OCI_DEFAULT);
        OCIServerDetach(srvhp, errhp, OCI_DEFAULT);
        server_attached = false;
    }

    //! closes the connection without ending its session, for a session that cannot be used any more
    /** The server sees a lost connection, ends the session and rolls its transaction back.
    */
    DLLLOCAL void abandonSession() {
        assert(svchp);
        if (ocilib_cn)
            retireTypeDescriptions();
        // the server can have been detached already (detachOutOfStepSession())
        if (server_attached) {
            OCIServerDetach(srvhp, errhp, OCI_DEFAULT);
            server_attached = false;
        }
    }

    //! retires the type descriptions of the session, which a new session describes again
    /** An object or a collection of the session that is held when the session ends (ex: by the statement of the
        call that ended it) uses its type description until it is freed: the descriptions are closed when no object
        of an earlier session is left and no call is in progress, and at the latest in the destructor.
    */
    DLLLOCAL void retireTypeDescriptions();

    //! counts an object or a collection that is held by a value of a statement; returns its session generation
    DLLLOCAL unsigned objectCreated() {
        ++current_objects;
        return type_generation;
    }

    //! counts an object or a collection of the given session generation that was freed
    DLLLOCAL void objectFreed(unsigned generation) {
        if (generation == type_generation) {
            assert(current_objects);
            --current_objects;
            return;
        }
        assert(retired_objects);
        if (!--retired_objects && !call_depth) {
            closeRetiredTypeDescriptions();
        }
    }

    //! closes the retired type descriptions when no object of an earlier session is left (no call is in progress)
    DLLLOCAL void callEnded() {
        assert(!call_depth);
        if (!retired_objects && retired_types) {
            closeRetiredTypeDescriptions();
        }
    }

    DLLLOCAL int commit(ExceptionSink* xsink);
    DLLLOCAL int rollback(ExceptionSink* xsink);

    //! Makes this connection's session attributes match the current thread's session information
    /** Sets the \c MODULE, \c ACTION, \c CLIENT_INFO, and \c CLIENT_IDENTIFIER session attributes
        with OCIAttrSet() on the session handle; this is a client-side operation: OCI sends the
        values to the server with the next call that makes a round trip, so no additional statement
        or round trip is needed.

        Only attributes that differ from the values last sent on this connection are set.  When the
        current thread has no session information, attributes left on the connection by another
        thread are cleared, so values never leak between threads sharing pooled connections.

        Must be called immediately before each OCI call that makes a server round trip on behalf of
        the current thread.

        @return 0 for OK, -1 if an exception was raised
    */
    DLLLOCAL int applyThreadSessionInfo(ExceptionSink* xsink);

    DLLLOCAL DateTimeNode* getTimestamp(bool get_tz, OCIDateTime *odt, ExceptionSink* xsink);

    DLLLOCAL DateTimeNode* getDate(OCIDate* dt);

    DLLLOCAL DateTimeNode* getIntervalYearMonth(OCIInterval *oi, ExceptionSink* xsink) {
        sb4 year, month;
        if (checkerr(OCIIntervalGetYearMonth(*env, errhp, &year, &month, oi), "QoreOracleConnection::getIntervalYearMonth()", xsink))
            return nullptr;

        return new DateTimeNode(year, month, 0, 0, 0, 0, 0, true);
    }

    DLLLOCAL DateTimeNode *getIntervalDaySecond(OCIInterval *oi, ExceptionSink* xsink) {
        //printd(5, "QoreOracleConnection::getIntervalDaySecond() using INTERVAL_DS handle %p\n", buf.oi);
        sb4 day, hour, minute, second, nanosecond;
        if (checkerr(OCIIntervalGetDaySecond(*env, errhp, &day, &hour, &minute, &second, &nanosecond, oi), "QoreOracleConnection::getIntervalDaySecond()", xsink))
            return nullptr;

        return DateTimeNode::makeRelative(0, 0, day, hour, minute, second, nanosecond / 1000);
    }

    //! Classifies a relative DateTime as INTERVAL YEAR TO MONTH (is_ym=true) or INTERVAL DAY TO SECOND (is_ym=false)
    DLLLOCAL static int classifyInterval(const DateTime& d, bool& is_ym, ExceptionSink* xsink) {
        qore_tm info;
        d.getInfo(info);
        bool has_ym = (info.year != 0 || info.month != 0);
        bool has_ds = (info.day != 0 || info.hour != 0 || info.minute != 0 || info.second != 0 || info.us != 0);
        if (has_ym && has_ds) {
            xsink->raiseException("DBI:ORACLE:BIND-ERROR",
                "cannot bind relative date with both year-month (%dy %dm) and day-second (%dd %dh %dm %ds %dus) "
                "components to Oracle; Oracle supports INTERVAL YEAR TO MONTH or INTERVAL DAY TO SECOND separately",
                info.year, info.month, info.day, info.hour, info.minute, info.second, info.us);
            return -1;
        }
        is_ym = has_ym;
        return 0;
    }

    DLLLOCAL int intervalYearMonthConstruct(OCIInterval* oi, const DateTime& d, ExceptionSink* xsink) {
        qore_tm info;
        d.getInfo(info);
        int64 total_m = (int64)info.year * 12LL + info.month;
        int64 year = total_m / 12;
        int64 month = total_m % 12;
        if (year < INT32_MIN || year > INT32_MAX) {
            xsink->raiseException("DBI:ORACLE:BIND-ERROR",
                "relative date year component " QLLD " is out of range for Oracle INTERVAL YEAR TO MONTH", year);
            return -1;
        }
        return checkerr(OCIIntervalSetYearMonth(*env, errhp, (sb4)year, (sb4)month, oi),
            "QoreOracleConnection::intervalYearMonthConstruct()", xsink);
    }

    DLLLOCAL int intervalDaySecondConstruct(OCIInterval* oi, const DateTime& d, ExceptionSink* xsink) {
        qore_tm info;
        d.getInfo(info);
        if (info.year != 0 || info.month != 0) {
            xsink->raiseException("DBI:ORACLE:BIND-ERROR",
                "cannot bind relative date with year (%d) or month (%d) components as INTERVAL DAY TO SECOND",
                info.year, info.month);
            return -1;
        }
        int64 total_s = (int64)info.day * 86400LL + (int64)info.hour * 3600LL + (int64)info.minute * 60LL
            + info.second;
        int64 us = info.us;
        total_s += us / 1000000LL;
        us %= 1000000LL;
        if (total_s > 0 && us < 0) {
            --total_s;
            us += 1000000LL;
        } else if (total_s < 0 && us > 0) {
            ++total_s;
            us -= 1000000LL;
        }
        int64 sec = total_s % 60;
        int64 total_m = total_s / 60;
        int64 min = total_m % 60;
        int64 total_h = total_m / 60;
        int64 hour = total_h % 24;
        int64 day = total_h / 24;
        if (day < INT32_MIN || day > INT32_MAX) {
            xsink->raiseException("DBI:ORACLE:BIND-ERROR",
                "relative date day component " QLLD " is out of range for Oracle INTERVAL DAY TO SECOND", day);
            return -1;
        }
        return checkerr(OCIIntervalSetDaySecond(*env, errhp, (sb4)day, (sb4)hour, (sb4)min, (sb4)sec,
            (sb4)(us * 1000LL), oi), "QoreOracleConnection::intervalDaySecondConstruct()", xsink);
    }

    //! Decodes an Oracle binary OCINumber (SQLT_VNU) to a canonical C-locale decimal string independent of NLS_NUMERIC_CHARACTERS
    DLLLOCAL static void ociNumberToString(const OCINumber* num, QoreString& out) {
        assert(num);
        const ub1* p = num->OCINumberPart;
        int len = (int)p[0];
        if (len <= 0 || (len == 1 && p[1] == 0x80)) {
            out.concat('0');
            return;
        }
        if (len == 2 && p[1] == 0xff && p[2] == 0x65) {
            out.concat("inf");
            return;
        }
        if (len == 1 && p[1] == 0x00) {
            out.concat("-inf");
            return;
        }
        if (len > OCI_NUMBER_SIZE - 1) {
            len = OCI_NUMBER_SIZE - 1;
        }

        bool neg = (p[1] & 0x80) == 0;
        int exp100 = neg ? (((int)((~p[1]) & 0x7f)) - 65) : (((int)(p[1] & 0x7f)) - 65);
        int end = len;
        if (neg && end >= 2 && p[end] == 102) {
            --end;
        }
        int m = end - 1;
        if (m <= 0) {
            out.concat('0');
            return;
        }

        char buf[44];
        int pos = 0;
        int dec_exp = 0;
        for (int k = 0; k < m && k < 20; ++k) {
            int dk = neg ? (101 - (int)p[2 + k]) : ((int)p[2 + k] - 1);
            if (dk < 0) {
                dk = 0;
            } else if (dk > 99) {
                dk = 99;
            }
            if (k == 0) {
                if (dk >= 10) {
                    buf[pos++] = (char)('0' + (dk / 10));
                    buf[pos++] = (char)('0' + (dk % 10));
                    dec_exp = exp100 * 2 + 1;
                } else {
                    buf[pos++] = (char)('0' + dk);
                    dec_exp = exp100 * 2;
                }
            } else {
                buf[pos++] = (char)('0' + (dk / 10));
                buf[pos++] = (char)('0' + (dk % 10));
            }
        }
        while (pos > 1 && buf[pos - 1] == '0') {
            --pos;
        }
        if (pos == 1 && buf[0] == '0') {
            out.concat('0');
            return;
        }

        if (neg) {
            out.concat('-');
        }
        if (dec_exp >= -6 && dec_exp < 40) {
            if (dec_exp >= 0) {
                int int_digits = dec_exp + 1;
                if (pos <= int_digits) {
                    out.concat(buf, pos);
                    for (int i = pos; i < int_digits; ++i) {
                        out.concat('0');
                    }
                } else {
                    out.concat(buf, int_digits);
                    out.concat('.');
                    out.concat(buf + int_digits, pos - int_digits);
                }
            } else {
                out.concat("0.");
                for (int i = 0; i < -dec_exp - 1; ++i) {
                    out.concat('0');
                }
                out.concat(buf, pos);
            }
        } else {
            out.concat(buf[0]);
            if (pos > 1) {
                out.concat('.');
                out.concat(buf + 1, pos - 1);
            }
            out.sprintf("e%+d", dec_exp);
        }
    }

    //! Encodes a canonical C-locale decimal/scientific string into an Oracle binary OCINumber (SQLT_VNU)
    DLLLOCAL static int stringToOciNumber(const char* str, OCINumber& out, ExceptionSink* xsink) {
        memset(&out, 0, sizeof(out));
        if (!str) {
            xsink->raiseException("DBI:ORACLE:BIND-ERROR", "cannot bind empty numeric string as Oracle NUMBER");
            return -1;
        }
        const char* p = str;
        while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') {
            ++p;
        }
        bool neg = false;
        if (*p == '-') {
            neg = true;
            ++p;
        } else if (*p == '+') {
            ++p;
        }

        std::string digits;
        bool seen_digit = false;
        bool seen_dot = false;
        int dec_exp = 0;
        bool seen_nonzero = false;

        while (*p) {
            if (*p >= '0' && *p <= '9') {
                seen_digit = true;
                if (*p != '0' || seen_nonzero) {
                    if (!seen_nonzero) {
                        seen_nonzero = true;
                        if (!seen_dot) {
                            dec_exp = 0;
                        }
                    } else if (!seen_dot) {
                        ++dec_exp;
                    }
                    digits.push_back(*p);
                } else if (seen_dot) {
                    --dec_exp;
                }
                ++p;
            } else if (*p == '.' && !seen_dot) {
                seen_dot = true;
                if (!seen_nonzero) {
                    dec_exp = -1;
                }
                ++p;
            } else {
                break;
            }
        }

        if (!seen_digit) {
            xsink->raiseException("DBI:ORACLE:BIND-ERROR",
                "invalid numeric value '%s' for Oracle NUMBER bind", str);
            return -1;
        }

        if (*p == 'e' || *p == 'E') {
            ++p;
            bool exp_neg = false;
            if (*p == '-') {
                exp_neg = true;
                ++p;
            } else if (*p == '+') {
                ++p;
            }
            if (!(*p >= '0' && *p <= '9')) {
                xsink->raiseException("DBI:ORACLE:BIND-ERROR",
                    "invalid exponent in numeric value '%s' for Oracle NUMBER bind", str);
                return -1;
            }
            int64 exp_val = 0;
            while (*p >= '0' && *p <= '9') {
                if (exp_val < 1000000) {
                    exp_val = exp_val * 10 + (*p - '0');
                }
                ++p;
            }
            dec_exp += (int)(exp_neg ? -exp_val : exp_val);
        }

        while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') {
            ++p;
        }
        if (*p) {
            xsink->raiseException("DBI:ORACLE:BIND-ERROR",
                "trailing characters in numeric value '%s' for Oracle NUMBER bind", str);
            return -1;
        }

        // Strip trailing zeros
        while (!digits.empty() && digits.back() == '0') {
            digits.pop_back();
        }
        if (digits.empty()) {
            out.OCINumberPart[0] = 1;
            out.OCINumberPart[1] = 0x80;
            return 0;
        }

        // Align to base-100
        int exp100 = (dec_exp >= 0) ? (dec_exp / 2) : ((dec_exp - 1) / 2);
        if (dec_exp == exp100 * 2) {
            digits.insert(digits.begin(), '0');
        }

        // Round half away from zero if more than 40 base-100-aligned decimal digits (20 bytes)
        if (digits.size() > 40) {
            bool round_up = (digits[40] >= '5');
            digits.resize(40);
            if (round_up) {
                int carry = 1;
                for (int i = 39; i >= 0 && carry; --i) {
                    int v = (digits[i] - '0') + carry;
                    if (v >= 10) {
                        digits[i] = '0';
                        carry = 1;
                    } else {
                        digits[i] = (char)('0' + v);
                        carry = 0;
                    }
                }
                if (carry) {
                    digits.insert(0, "01");
                    digits.resize(40);
                    ++exp100;
                }
            }
        }

        if (exp100 < -65) {
            xsink->raiseException("DBI:ORACLE:BIND-ERROR",
                "numeric value '%s' underflows Oracle NUMBER range", str);
            return -1;
        }
        if (exp100 > 62) {
            xsink->raiseException("DBI:ORACLE:BIND-ERROR",
                "numeric value '%s' is out of Oracle NUMBER range", str);
            return -1;
        }

        if (digits.size() & 1) {
            digits.push_back('0');
        }
        int m = (int)(digits.size() / 2);
        int d[20];
        for (int k = 0; k < m; ++k) {
            d[k] = (digits[k * 2] - '0') * 10 + (digits[k * 2 + 1] - '0');
        }
        while (m > 1 && d[m - 1] == 0) {
            --m;
        }
        if (m == 1 && d[0] == 0) {
            out.OCINumberPart[0] = 1;
            out.OCINumberPart[1] = 0x80;
            return 0;
        }

        if (!neg) {
            out.OCINumberPart[0] = (ub1)(1 + m);
            out.OCINumberPart[1] = (ub1)(0x80 | (exp100 + 65));
            for (int k = 0; k < m; ++k) {
                out.OCINumberPart[2 + k] = (ub1)(d[k] + 1);
            }
        } else {
            out.OCINumberPart[1] = (ub1)(~(0x80 | (exp100 + 65)) & 0xff);
            for (int k = 0; k < m; ++k) {
                out.OCINumberPart[2 + k] = (ub1)(101 - d[k]);
            }
            if (m < 20) {
                out.OCINumberPart[2 + m] = 102;
                out.OCINumberPart[0] = (ub1)(2 + m);
            } else {
                out.OCINumberPart[0] = (ub1)(1 + m);
            }
        }
        return 0;
    }

    DLLLOCAL BinaryNode *getBinary(OCIRaw *rawp) {
        BinaryNode *b = new BinaryNode;
        b->append(OCIRawPtr(*env, rawp), OCIRawSize(*env, rawp));
        return b;
    }

    DLLLOCAL int rawResize(OCIRaw **rawp, unsigned short size, ExceptionSink* xsink) {
        return checkerr(OCIRawResize(*env, errhp, size, rawp), "QoreOracleConnection::rawResize()", xsink);
    }

    DLLLOCAL int rawFree(OCIRaw **rawp, ExceptionSink* xsink) {
        return rawResize(rawp, 0, xsink);
    }

    DLLLOCAL int dateTimeConstruct(OCIDateTime *odt, const DateTime &d, ExceptionSink* xsink) {
        // get broken-down time information in the server's time zone
        qore_tm info;
        d.getInfo(getTZ(), info);

        // only use OCIDateTimeConstruct if the year > 0001
        if (info.year > 1) {
            // issue #2448 Oracle does not handle time zone information correctly for DATE values in selects
            // because we convert the date/time value to the server's expected timezone, and because Oracle
            // always assumes that timestamp values without a timezone component have the current session
            // timezone, we leave it off which also fixes the date issue

            //printd(5, "QoreOracleConnection::dateTimeConstruct(year: %d, month: %d, day: %d, hour: %d, minute: %d, second: %d, us: %d) server tz: %s\n", info.year, info.month, info.day, info.hour, info.minute, info.second, info.us, info.regionName());
            return checkerr(OCIDateTimeConstruct(*env, errhp, odt, info.year, info.month, info.day, info.hour, info.minute, info.second, (info.us * 1000), (oratext*)0, 6), "QoreOracleConnection::dateTimeConstruct()", xsink);
        }

        QoreString dstr;
        dstr.sprintf("%04d%02d%02d%02d%02d%02d%06d", info.year, info.month, info.day, info.hour, info.minute,
            info.second, info.us);

        //printd(5, "QoreOracleConnection::dateTimeConstruct() d: %s (%s)\n", dstr.getBuffer(), ORA_BACKUP_DATE_FMT);

        return checkerr(OCIDateTimeFromText(*env, errhp, (OraText*)dstr.getBuffer(),
                                            dstr.strlen(), (OraText*)ORA_BACKUP_DATE_FMT,
                                            sizeof(ORA_BACKUP_DATE_FMT), 0, 0, odt), "QoreOracleConnection::dateTimeConstruct() fromText", xsink);
    }

    DLLLOCAL QoreStringNode *getServerVersion(ExceptionSink* xsink) {
        //printd(0, "QoreOracleConnection::getServerVersion() this: %p ds: %p envhp: %p svchp: %p errhp: %p\n", this, &ds, *env, svchp, errhp);
        // buffer for version information
        char version_buf[VERSION_BUF_SIZE + 1];

        // execute OCIServerVersion and check status code
        if (checkerr(OCIServerVersion(svchp, errhp, (OraText*)version_buf, VERSION_BUF_SIZE, OCI_HTYPE_SVCCTX), "QoreOracleConnection::getServerVersion()", xsink))
            return nullptr;

        return new QoreStringNode(version_buf);
    }

    //! returns true if the locator has no LOB: the value of EMPTY_BLOB() or EMPTY_CLOB() in a query, which cannot be
    //! read
    /** @param lobp the locator
        @param csfrm set to the character set form of the LOB
    */
    DLLLOCAL bool isEmptyLob(OCILobLocator* lobp, ub1& csfrm);

    DLLLOCAL BinaryNode *readBlob(OCILobLocator *lobp, ExceptionSink* xsink,
            uint64_t* remaining_bytes = nullptr, int64 max_limit = 0);
    DLLLOCAL QoreStringNode *readClob(OCILobLocator *lobp, const QoreEncoding *enc, ExceptionSink* xsink,
            uint64_t* remaining_bytes = nullptr, int64 max_limit = 0);

    DLLLOCAL int writeLob(OCILobLocator* lobp, void* bufp, oraub8 buflen, bool clob, const char* desc, ExceptionSink* xsink);

    DLLLOCAL int setOption(const char* opt, QoreValue val, ExceptionSink* xsink) {
        if (!strcasecmp(opt, DBI_OPT_NUMBER_OPT)) {
            number_support = OPT_NUM_OPTIMAL;
            return 0;
        }
        if (!strcasecmp(opt, DBI_OPT_NUMBER_STRING)) {
            number_support = OPT_NUM_STRING;
            return 0;
        }
        if (!strcasecmp(opt, DBI_OPT_NUMBER_NUMERIC)) {
            number_support = OPT_NUM_NUMERIC;
            return 0;
        }
        if (!strcasecmp(opt, ORACLE_OPT_RECV_TIMEOUT)) {
            return setRecvTimeout(val, xsink);
        }
        if (!strcasecmp(opt, ORACLE_OPT_MAX_RESPONSE_SIZE)) {
            return qore_oracle_parse_max_response_size(val, max_response_size, xsink);
        }
        if (!strcasecmp(opt, DBI_OPT_TIMEZONE)) {
            assert(val.getType() == NT_STRING);
            QoreStringValueHelper str(val);
            const AbstractQoreZoneInfo* tz = find_create_timezone(str->c_str(), xsink);
            if (*xsink)
                return -1;
            server_tz = tz;
            return 0;
        }
        xsink->raiseException("ORACLE-OPTION-ERROR", "invalid option '%s'; please try again with a valid option name (syntax: option=value)", opt);
        return -1;
    }

    DLLLOCAL QoreValue getOption(const char* opt) {
        if (!strcasecmp(opt, DBI_OPT_NUMBER_OPT))
            return number_support == OPT_NUM_OPTIMAL;

        if (!strcasecmp(opt, DBI_OPT_NUMBER_STRING))
            return number_support == OPT_NUM_STRING;

        if (!strcasecmp(opt, DBI_OPT_NUMBER_NUMERIC))
            return number_support == OPT_NUM_NUMERIC;

        if (!strcasecmp(opt, ORACLE_OPT_RECV_TIMEOUT))
            return (int64)recv_timeout_ms;

        if (!strcasecmp(opt, ORACLE_OPT_MAX_RESPONSE_SIZE))
            return max_response_size;

        assert(!strcasecmp(opt, DBI_OPT_TIMEZONE));
        return new QoreStringNode(tz_get_region_name(server_tz));
    }

    //! sets the Oracle Net receive timeout of the connection from the value of the \c "recv-timeout" option
    /** @param val the timeout in milliseconds: a positive integer, or 0 (or no value) for no timeout

        @return 0 for OK, -1 if an exception was raised: the value is not valid, or the client cannot set it; the
        current timeout is unchanged then
    */
    DLLLOCAL int setRecvTimeout(const QoreValue val, ExceptionSink* xsink);

    //! sets the receive timeout on the attached server handle
    /** @return 0 for OK, -1 if an exception was raised
    */
    DLLLOCAL int applyRecvTimeout(ub4 ms, ExceptionSink* xsink);

    DLLLOCAL int64 getMaxResponseSize() const {
        return max_response_size;
    }

    DLLLOCAL const AbstractQoreZoneInfo* getTZ() const {
        return server_tz;
    }

    DLLLOCAL int getNumberOption() const {
        return number_support;
    }

    DLLLOCAL QoreValue getNumberOptimal(const char* str) const {
        // see if the value is a plain base-10 integer that fits in int64
        const char* p = str;
        bool sign = (*p == '-');
        if (sign) {
            ++p;
        }
        size_t len = 0;
        bool all_digits = (*p != '\0');
        for (; p[len] != '\0'; ++len) {
            if (p[len] < '0' || p[len] > '9') {
                all_digits = false;
                break;
            }
        }
        if (all_digits
            && (len < 19
                || (len == 19 &&
                    ((!sign && strcmp(str, "9223372036854775807") <= 0)
                    || (sign && strcmp(str, "-9223372036854775808") <= 0))))) {
            return strtoll(str, 0, 10);
        }

        return new QoreNumberNode(str);
    }

    DLLLOCAL void doWarning(int errcode, const char* warn, const char* desc) {
        Queue* q;
        QoreHashNode* h = ds.getEventQueueHash(q, QDBI_EVENT_WARNING);
        if (!h) {
            //printd(5, "QoreOracleConnection::doWarning() this: %p %s: %s: IGNORING WARNING (h: %p q: %p)\n", this, warn, desc, h, q);
            return;
        }
        setWarningEvent(h, warn, desc);
        q->pushAndTakeRef(h);
        //printd(5, "QoreOracleConnection::doWarning() this: %p %s: %s: RAISED WARNING (q: %p size: %d)\n", this, warn, desc, q, q->size());
    }

#if 0
    DLLLOCAL void doWarningString(AbstractQoreNode* info, const char* warn, const char* fmt, ...) {
        Queue* q;
        QoreHashNode* h = ds.getEventQueueHash(q, QDBI_EVENT_WARNING);
        if (!h)
            return;

        va_list args;
        QoreStringNode* desc = new QoreStringNode;

        while (true) {
            va_start(args, fmt);
            int rc = desc->vsprintf(fmt, args);
            va_end(args);
            if (!rc)
                break;
        }

        h->setKeyValue("warning", new QoreStringNode(warn), 0);
        h->setKeyValue("desc", desc, 0);
        if (info)
            h->setKeyValue("info", info, 0);
        q->pushAndTakeRef(h);
    }
#endif

    DLLLOCAL void registerStatement(QorePreparedStatement* stmt) {
        assert(stmt_set.find(stmt) == stmt_set.end());
        stmt_set.insert(stmt);
    }

    DLLLOCAL void deregisterStatement(QorePreparedStatement* stmt) {
        stmt_set_t::iterator i = stmt_set.find(stmt);
        if (i != stmt_set.end()) {
            stmt_set.erase(i);
        }
    }

    DLLLOCAL static void descriptorFree(void *descp, unsigned type) {
        OCIDescriptorFree(descp, type);
    }

    DLLLOCAL static void handleFree(void *hndlp, unsigned type) {
        OCIHandleFree(hndlp, type);
    }

protected:
    typedef std::set<QorePreparedStatement*> stmt_set_t;
    stmt_set_t stmt_set;

    //! true while the server connection is lost and has not been made again (see isLost())
    bool lost = false;

    //! true if the object that made the connection closes it after a loss (see setOwnerReconnects())
    bool owner_reconnects = false;

    //! sets \a lost, also in the ocilib connection
    DLLLOCAL void setLost(bool l);

    //! frees the state of all registered statements; reset() deregisters each statement
    DLLLOCAL void resetStatements(ExceptionSink* xsink);

    //! frees the session state of all registered statements and of \a stmt, if it is not registered
    /** the statements keep their SQL and bind values, so that they can be prepared again on a new session; the set is
        copied, as a statement can change it
    */
    DLLLOCAL void clearStatements(QorePreparedStatement* stmt, ExceptionSink* xsink);

    //! the session attribute values (UTF-8) last set on this connection; only valid if session_info_known
    std::string session_attr[ORA_SA_COUNT];
    //! true if session_attr reflects the values set on the session; false after every logon
    bool session_info_known = false;
    //! maximum result size in bytes for a single query (0 = no limit; qore#10299)
    int64 max_response_size = 0;

    struct LobReadCtx {
        void* out;
        uint64_t* remaining;
        bool exceeded;
    };

    //! Sets one session attribute on the session handle, converting it to the connection's encoding
    DLLLOCAL int setSessionAttr(unsigned attr, const std::string& value, ExceptionSink* xsink);

    DLLLOCAL static sb4 readClobCallback(void *sp, CONST dvoid *bufp, ub4 len, ub1 piece) {
        //printd(5, "QoreOracleConnection::readClobCallback(%p, %p, %d, %d)\n", sp, bufp, len, piece);
        LobReadCtx* ctx = reinterpret_cast<LobReadCtx*>(sp);
        if (ctx->remaining) {
            if (static_cast<uint64_t>(len) > *ctx->remaining) {
                ctx->exceeded = true;
                return OCI_ERROR;
            }
            *ctx->remaining -= static_cast<uint64_t>(len);
        }
        reinterpret_cast<QoreStringNode*>(ctx->out)->concat((char*)bufp, len);
        return OCI_CONTINUE;
    }

    DLLLOCAL static sb4 readBlobCallback(void *bp, CONST dvoid *bufp, ub4 len, ub1 piece) {
        //printd(5, "QoreOracleConnection::readBlobCallback(%p, %p, %d, %d)\n", bp, bufp, len, piece);
        LobReadCtx* ctx = reinterpret_cast<LobReadCtx*>(bp);
        if (ctx->remaining) {
            if (static_cast<uint64_t>(len) > *ctx->remaining) {
                ctx->exceeded = true;
                return OCI_ERROR;
            }
            *ctx->remaining -= static_cast<uint64_t>(len);
        }
        reinterpret_cast<BinaryNode*>(ctx->out)->append((char*)bufp, len);
        return OCI_CONTINUE;
    }
};

//! Marks a driver call that holds statements on the stack; declare it before them, so that it ends after them
/** A connection lost during the call that cannot be made again is closed when the outermost such call ends (see
    QoreOracleConnection::abortConnection()).
*/
class QoreOracleCallGuard {
public:
    DLLLOCAL QoreOracleCallGuard(Datasource* ds, ExceptionSink* xsink) : ds(ds), xsink(xsink),
            conn(&ds->getPrivateDataRef<QoreOracleConnection>()) {
        ++conn->call_depth;
    }

    DLLLOCAL ~QoreOracleCallGuard() {
        assert(conn->call_depth > 0);
        if (!--conn->call_depth) {
            conn->callEnded();
            if (conn->abort_pending) {
                conn->abort_pending = false;
                // deletes the connection
                ds->connectionAborted(xsink);
            }
        }
    }

    QoreOracleCallGuard(const QoreOracleCallGuard&) = delete;
    QoreOracleCallGuard& operator=(const QoreOracleCallGuard&) = delete;

private:
    Datasource* ds;
    ExceptionSink* xsink;
    QoreOracleConnection* conn;
};

#endif
