/* -*- mode: c++; indent-tabs-mode: nil -*- */
/*
    QoreOracleConnection.cpp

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
#include "OracleConnectTargets.h"
#include "OraclePeerCheck.h"

#include "ocilib_internal.h"

#include <map>
#include <memory>
#include <mutex>

// ensure that numeric values are returned with no thousands separator and a dot decimal separator
// despite the locale because we currently retrieve number values as strings
static char session_sql[] = "alter session set nls_numeric_characters = \". \"";

// hash keys and OCI attribute codes for the session attributes, indexed by OraSessionAttr
static const char* ora_session_attr_keys[ORA_SA_COUNT] = {
    "module",
    "action",
    "client_info",
    "client_identifier",
};

static const ub4 ora_session_attr_codes[ORA_SA_COUNT] = {
    OCI_ATTR_MODULE,
    OCI_ATTR_ACTION,
    OCI_ATTR_CLIENT_INFO,
    OCI_ATTR_CLIENT_IDENTIFIER,
};

// the session information for the current thread; owned by the thread, freed by
// ora_thread_session_info_cleanup() when the Qore thread terminates
static thread_local OracleSessionInfo* ora_thread_session_info = nullptr;

const char* ora_session_attr_key(unsigned attr) {
    assert(attr < ORA_SA_COUNT);
    return ora_session_attr_keys[attr];
}

void ora_truncate_utf8(std::string& str, size_t max_bytes) {
    if (str.size() <= max_bytes) {
        return;
    }
    size_t len = max_bytes;
    // do not split a multi-byte character: back up over continuation bytes to the character's lead byte
    while (len && (static_cast<unsigned char>(str[len]) & 0xc0) == 0x80) {
        --len;
    }
    str.resize(len);
}

const OracleSessionInfo* ora_get_thread_session_info() {
    return ora_thread_session_info;
}

int ora_set_thread_session_info(const QoreHashNode* info, ExceptionSink* xsink) {
    std::unique_ptr<OracleSessionInfo> new_info;
    if (info) {
        new_info.reset(new OracleSessionInfo);
        for (unsigned i = 0; i < ORA_SA_COUNT; ++i) {
            QoreValue v = info->getKeyValue(ora_session_attr_keys[i]);
            if (v.isNullOrNothing()) {
                continue;
            }
            if (v.getType() != NT_STRING) {
                xsink->raiseException("ORACLE-SESSION-INFO-ERROR", "key '%s' must be a string; got type '%s' "
                    "instead", ora_session_attr_keys[i], v.getTypeName());
                return -1;
            }
            // note: short values can be held in inline short string storage, which has no QoreStringNode
            QoreStringDataHelper data(v);
            if (data.getEncoding() == QCS_UTF8) {
                new_info->val[i].assign(data.c_str(), data.size());
            } else {
                QoreString src(data.c_str(), data.size(), data.getEncoding());
                TempEncodingHelper str(src, QCS_UTF8, xsink);
                if (*xsink) {
                    return -1;
                }
                new_info->val[i].assign(str->c_str(), str->size());
            }
            ora_truncate_utf8(new_info->val[i], ORA_SESSION_ATTR_MAX_BYTES);
        }
        if (new_info->empty()) {
            new_info.reset();
        }
    }

    delete ora_thread_session_info;
    ora_thread_session_info = new_info.release();
    return 0;
}

QoreHashNode* ora_get_thread_session_info_hash(ExceptionSink* xsink) {
    const OracleSessionInfo* info = ora_thread_session_info;
    if (!info) {
        return nullptr;
    }

    ReferenceHolder<QoreHashNode> h(new QoreHashNode(hashdeclOracleSessionInfo, xsink), xsink);
    for (unsigned i = 0; i < ORA_SA_COUNT; ++i) {
        if (info->val[i].empty()) {
            continue;
        }
        h->setKeyValue(ora_session_attr_keys[i], new QoreStringNode(info->val[i].c_str(), QCS_UTF8), xsink);
        if (*xsink) {
            return nullptr;
        }
    }
    return h.release();
}

void ora_thread_session_info_cleanup(void* arg) {
    delete ora_thread_session_info;
    ora_thread_session_info = nullptr;
}

OraThreadSessionInfoScope::OraThreadSessionInfoScope() noexcept : saved(ora_thread_session_info) {
    ora_thread_session_info = nullptr;
}

OraThreadSessionInfoScope::~OraThreadSessionInfoScope() {
    delete ora_thread_session_info;
    ora_thread_session_info = saved;
}

int QoreOracleConnection::setSessionAttr(unsigned attr, const std::string& value, ExceptionSink* xsink) {
    assert(attr < ORA_SA_COUNT);
    const QoreEncoding* enc = ds.getQoreEncoding();

    // OCI expects the value in the environment's character set
    if (value.empty() || !enc || enc == QCS_UTF8) {
        return checkerr(OCIAttrSet(usrhp, OCI_HTYPE_SESSION, (void*)value.c_str(), (ub4)value.size(),
            ora_session_attr_codes[attr], errhp), "QoreOracleConnection::setSessionAttr()", xsink);
    }

    // a character can need more bytes in the connection's encoding than in UTF-8; drop characters from the
    // end until the converted value fits
    std::string src = value;
    while (true) {
        QoreString utf8(src.c_str(), src.size(), QCS_UTF8);
        TempEncodingHelper str(utf8, enc, xsink);
        if (*xsink) {
            return -1;
        }
        if (str->size() <= ORA_SESSION_ATTR_MAX_BYTES) {
            return checkerr(OCIAttrSet(usrhp, OCI_HTYPE_SESSION, (void*)str->c_str(), (ub4)str->size(),
                ora_session_attr_codes[attr], errhp), "QoreOracleConnection::setSessionAttr()", xsink);
        }
        assert(!src.empty());
        ora_truncate_utf8(src, src.size() - 1);
    }
}

int QoreOracleConnection::applyThreadSessionInfo(ExceptionSink* xsink) {
    const OracleSessionInfo* info = ora_thread_session_info;
    static const std::string empty_value;

    for (unsigned i = 0; i < ORA_SA_COUNT; ++i) {
        const std::string& value = info ? info->val[i] : empty_value;
        if (session_info_known && session_attr[i] == value) {
            continue;
        }
        if (setSessionAttr(i, value, xsink)) {
            // the session state is no longer known; set every attribute again on the next call
            session_info_known = false;
            return -1;
        }
        session_attr[i] = value;
    }
    session_info_known = true;
    return 0;
}

//! adds the values of the service, SID, instance name and host parameters in a connect descriptor
static void add_descriptor_names(const qore_oracle_targets::Param& p, std::vector<std::string>& names) {
    if (!p.has_children && (p.name == "SERVICE_NAME" || p.name == "SID" || p.name == "INSTANCE_NAME"
            || p.name == "HOST")) {
        std::string v = qore_oracle_targets::trim(p.value);
        if (v.size() > 1 && v.front() == '"' && v.back() == '"') {
            v = v.substr(1, v.size() - 2);
        }
        names.push_back(v);
    }
    for (const qore_oracle_targets::Param& c : p.children) {
        add_descriptor_names(c, names);
    }
}

namespace {
//! the state of a file that the resolution of a TNS alias depends on
struct AliasFileState {
    std::string path;
    bool exists = false;
    dev_t dev = 0;
    ino_t ino = 0;
    off_t size = 0;
    long long mtime_ns = 0;

    bool operator==(const AliasFileState& o) const {
        return path == o.path && exists == o.exists && dev == o.dev && ino == o.ino && size == o.size
            && mtime_ns == o.mtime_ns;
    }
};

//! returns the modification time of a file in nanoseconds: struct stat has st_mtim on Linux (POSIX.1-2008) and
//! st_mtimespec on macOS, and only st_mtime elsewhere; the overload that the type has is chosen at compile time
template <typename S>
static auto stat_mtime_ns(const S& sb, int) -> decltype(sb.st_mtim.tv_nsec, 0LL) {
    return (long long)sb.st_mtim.tv_sec * 1000000000LL + sb.st_mtim.tv_nsec;
}

template <typename S>
static auto stat_mtime_ns(const S& sb, long) -> decltype(sb.st_mtimespec.tv_nsec, 0LL) {
    return (long long)sb.st_mtimespec.tv_sec * 1000000000LL + sb.st_mtimespec.tv_nsec;
}

template <typename S>
static long long stat_mtime_ns(const S& sb, ...) {
    return (long long)sb.st_mtime * 1000000000LL;
}

static AliasFileState alias_file_state(const std::string& path) {
    AliasFileState st;
    st.path = path;
    struct stat sb;
    if (!stat(path.c_str(), &sb)) {
        st.exists = true;
        st.dev = sb.st_dev;
        st.ino = sb.st_ino;
        st.size = sb.st_size;
        st.mtime_ns = stat_mtime_ns(sb, 0);
    }
    return st;
}

//! the configuration files that the Oracle client may read for an alias, with their states
static std::vector<AliasFileState> alias_config_states() {
    std::vector<std::string> files;
    qore_oracle_targets::config_files("sqlnet.ora", ".sqlnet.ora", files);
    qore_oracle_targets::config_files("tnsnames.ora", ".tnsnames.ora", files);
    std::vector<AliasFileState> rv;
    rv.reserve(files.size());
    for (const std::string& f : files) {
        rv.push_back(alias_file_state(f));
    }
    return rv;
}

//! a resolution of a TNS alias for the masking of the names of its definition
struct AliasResolution {
    //! the configuration files found and the files read (also those included), with their states
    std::vector<AliasFileState> config;
    std::vector<AliasFileState> read;
    bool ok = false;
    std::vector<std::string> names;
};

static std::mutex alias_cache_lock;
//! the resolutions by alias (upper case) and environment; the TNS files are read again only when they change
static std::map<std::string, AliasResolution> alias_cache;
//! the most aliases cached; the cache is cleared when it is full
static constexpr size_t ALIAS_CACHE_MAX = 64;

//! returns the cache key of an alias: the alias and the environment that selects the files
static std::string alias_cache_key(const std::string& alias) {
    std::string key = qore_oracle_targets::upper(alias);
    for (const char* var : {"TNS_ADMIN", "ORACLE_HOME", "HOME"}) {
        key += '\0';
        if (const char* v = getenv(var)) {
            key += v;
        }
    }
    return key;
}

static bool alias_states_current(const std::vector<AliasFileState>& states) {
    for (const AliasFileState& s : states) {
        if (!(alias_file_state(s.path) == s)) {
            return false;
        }
    }
    return true;
}
} // namespace

//! the names of the service, SID and instance of a TNS alias's definition, for the masking of its messages
/** The TNS files are read only when the alias was not resolved before with the same files, or when one of them
    changed (qore#7031): a connection opens without reading them otherwise.

    @return true if the alias was resolved; false if it cannot be, in which case the names that the server gives in
    its messages are masked by their templates only (see qore_oracle_redact::redact())
*/
static bool get_alias_names(const std::string& alias, std::vector<std::string>& names) {
    std::string key = alias_cache_key(alias);
    std::vector<AliasFileState> config = alias_config_states();
    {
        std::lock_guard<std::mutex> g(alias_cache_lock);
        auto i = alias_cache.find(key);
        if (i != alias_cache.end() && i->second.config == config && alias_states_current(i->second.read)) {
            names = i->second.names;
            return i->second.ok;
        }
    }
    AliasResolution r;
    r.config = config;
    std::vector<std::string> read_files;
    qore_oracle_targets::Param root;
    std::string err;
    r.ok = qore_oracle_targets::resolve_alias(alias, root, err, &read_files);
    if (r.ok) {
        add_descriptor_names(root, r.names);
    }
    for (const std::string& f : read_files) {
        r.read.push_back(alias_file_state(f));
    }
    names = r.names;
    bool ok = r.ok;
    std::lock_guard<std::mutex> g(alias_cache_lock);
    if (alias_cache.size() >= ALIAS_CACHE_MAX) {
        alias_cache.clear();
    }
    alias_cache[key] = std::move(r);
    return ok;
}

void QoreOracleConnection::initSecrets() {
    // a TNS alias: the server can name the service, SID, instance or host of its definition (ex: ORA-12514), so
    // these are masked as well, if the alias can be resolved as the Oracle client resolves it; otherwise the names
    // that the server gives are masked by the templates of its messages (qore#7031)
    std::vector<std::string> names;
    const char* db = ds.getDBName();
    const char* host = ds.getHostName();
    if (db && (!host || !*host)) {
        std::string d = qore_oracle_targets::trim(db);
        if (!d.empty() && d[0] != '(' && d.find_first_of("/:[,") == std::string::npos) {
            get_alias_names(d, names);
        }
    }
    secrets = qore_oracle_redact::get_secrets(ds.getUsername(), ds.getPassword(), db, &names, host, ds.getPort());
}

QoreOracleConnection::QoreOracleConnection(Datasource &n_ds, ExceptionSink *xsink)
  : errhp(0), svchp(0), srvhp(0), usrhp(0), ocilib_cn(0), ds(n_ds), ocilib_init(false),
    server_tz(currentTZ()),
#ifdef QDBI_METHOD_BULK_LOAD_BEGIN
    bulk_load(nullptr),
#endif
    number_support(OPT_NUM_DEFAULT) {
   // locking is done on the level above with the Datasource class

   // the connection uses the Oracle client (see oracle_client_init())
   oracle_client_init();

   // before anything can raise an Oracle error
   initSecrets();

   int port = ds.getPort();

   if (port)
      cstr.sprintf("//%s:%d/%s", ds.getHostName(), port, ds.getDBName());
   else
      cstr.concat(ds.getDBName());

   //printd(5, "QoreOracleConnection::QoreOracleConnection() (oracle encoding: %s) xsink: %d\n", ds.getDBEncoding() ? ds.getDBEncoding() : "(none)", (bool)*xsink);

   bool set_charset = false;

   QoreString encoding;

   {
      // create temporary environment handle
      QoreOracleEnvironment tmpenv;
      tmpenv.init();

      if (ds.getDBEncoding()) {
         set_charset = true;

         // get character set ID
         charsetid = tmpenv.nlsCharSetNameToId(ds.getDBEncoding());
      } else { // get Oracle character set name from OS character set name
         if (tmpenv.nlsNameMapToOracle(QCS_DEFAULT->getCode(), encoding) != OCI_SUCCESS) {
            xsink->raiseException("DBI:ORACLE:UNKNOWN-CHARACTER-ENCODING", "cannot map default OS encoding '%s' to Oracle character encoding", QCS_DEFAULT->getCode());
            return;
         }
         ds.setDBEncoding(encoding.getBuffer());
         ds.setQoreEncoding(QCS_DEFAULT);

         // get character set ID
         charsetid = tmpenv.nlsCharSetNameToId(encoding.getBuffer());
         // printd(5, "QoreOracleConnection::QoreOracleConnection() setting Oracle encoding to '%s' from default OS encoding '%s'\n", charset, QCS_DEFAULT->getCode());
      }
   }

   if (!charsetid) {
      xsink->raiseException("DBI:ORACLE:UNKNOWN-CHARACTER-ENCODING", "this installation of Oracle does not support the '%s' character encoding", ds.getDBEncoding());
      return;
   }

   // printd(5, "Oracle character encoding '%s' has ID %d, OCI_FLAGS=%d\n", charset, charsetid, OCI_FLAGS);
   // create environment with default character set
   if (env.init(charsetid)) {
      xsink->raiseException("DBI:ORACLE:OPEN-ERROR", "error creating new environment handle with encoding '%s'", ds.getDBEncoding());
      return;
   }

   //printd(5, "QoreOracleConnection::QoreOracleConnection() ds=%p allocated envhp=%p\n", ds, *env);

   // map the Oracle character set to a qore character set
   if (set_charset) {
      // map Oracle character encoding name to QORE/OS character encoding name
      if (!env.nlsNameMapToQore(ds.getDBEncoding(), encoding)) {
         //printd(5, "QoreOracleConnection::QoreOracleConnection() Oracle character encoding '%s' mapped to '%s' character encoding\n", ds.getDBEncoding(), encoding.getBuffer());
         assert(encoding.strlen());
         ds.setQoreEncoding(encoding.getBuffer());
      }
      else {
         xsink->raiseException("DBI:ORACLE:OPEN-ERROR", "error mapping Oracle character encoding '%s' to a qore encoding: unknown encoding", ds.getDBEncoding());
         return;
      }
   }

   // cannot use handleAlloc() here as we are allocating errhp now
   if (OCIHandleAlloc(*env, (dvoid **) &errhp, OCI_HTYPE_ERROR, 0, 0) != OCI_SUCCESS) {
      xsink->raiseException("DBI:ORACLE:OPEN-ERROR", "failed to allocate error handle for connection");
      return;
   }

   if (OCIHandleAlloc(*env, (dvoid **) &srvhp, OCI_HTYPE_SERVER, 0, 0) != OCI_SUCCESS) {
       xsink->raiseException("DBI:ORACLE:OPEN-ERROR", "failed to allocate server handle for connection");
       return;
   }

   // first clear warnings before logging in again
   clearWarnings();
   //printd(5, "QoreOracleConnection::QoreOracleConnection() about to call OCILogon()\n");
   if (logon(xsink))
      return;
   // check and clear warnings again
   clearWarnings();

   //printd(5, "QoreOracleConnection::QoreOracleConnection() datasource %p for DB=%s open (envhp=%p)\n", &ds, cstr.getBuffer(), *env);

   if (!OCI_Initialize2(&ocilib, *env, errhp, ocilib_err_handler, 0, QORE_OCI_FLAGS)) {
      xsink->raiseException("DBI:ORACLE:OPEN-ERROR", "failed to allocate OCILIB support handlers");
      return;
   }

   ocilib_init = true;

   //printd(5, "ocilib=%p mode=%d\n", &ocilib, ocilib.env_mode);

   ocilib_cn = new OCI_Connection;
   // fake the OCI_Connection
   ocilib_cn->err = errhp;
   ocilib_cn->cxt = svchp;
   ocilib_cn->session_lost = lost;
   ocilib_cn->tinfs = OCI_ListCreate2(&ocilib, OCI_IPC_TYPE_INFO);

   ocilib_cn->svr = srvhp;                        // OCI server handle
   ocilib_cn->ses = usrhp;                        // OCI session handle

   // then reset unused attributes
   ocilib_cn->db = 0;
   ocilib_cn->user = 0;                           // user
   ocilib_cn->pwd = 0;                            // password
   ocilib_cn->stmts = 0;                          // list of statements
   ocilib_cn->trsns = 0;                          // list of transactions

   ocilib_cn->trs = 0;                            // pointer to current transaction object
   ocilib_cn->pool = 0;                           // pointer to connection pool parent
   ocilib_cn->svopt = 0;                          // Pointer to server output object
   ocilib_cn->autocom = false;                    // auto commit mode
   ocilib_cn->nb_files = 0;                       // number of OCI_File opened by the connection
   ocilib_cn->mode = 0;                           // session mode
   ocilib_cn->cstate = 0;                         // connection state
   // the connection, so that ocilib_err_handler() masks its values in messages
   ocilib_cn->usrdata = this;                     // user data

   ocilib_cn->fmt_date = 0;                       // date string format for conversion
   ocilib_cn->fmt_num = 0;                        // numeric string format for conversion
   ocilib_cn->ver_str = 0;                        // string  server version
   ocilib_cn->ver_num = ocilib.version_runtime;   // numeric server version
   ocilib_cn->trace = 0;                          // trace information
   ocilib_cn->type_depth = 0;                     // type descriptions in progress

   //printd(5, "QoreOracleConnection::QoreOracleConnection() this: %p ds: %p envhp: %p svchp: %p errhp: %p xsink: %d\n", this, &ds, *env, svchp, errhp, (bool)*xsink);
}

QoreOracleConnection::~QoreOracleConnection() {
   if (isForkedChild()) {
      // the session belongs to the parent: its handles are abandoned, and their memory is released with the process
      env.abandon();
      return;
   }
   //printd(5, "QoreOracleConnection::~QoreOracleConnection() this=%p ds=%p envhp=%p svchp=%p ocilib envhp=%p\n", this, &ds, *env, svchp, ocilib.env);
   //printd(5, "QoreOracleConnection::~QoreOracleConnection(): svchp, errhp: %p, %p\n", svchp, errhp);
#ifdef QDBI_METHOD_BULK_LOAD_BEGIN
   if (bulk_load) {
      ExceptionSink xsink;
      bulkLoadEnd(false, &xsink);
   }
#endif

   if (svchp)
      logoff();

   if (ocilib_cn) {
      // every statement and its values are freed before the connection
      assert(!current_objects);
      assert(!retired_objects);
      closeRetiredTypeDescriptions();
      if (ocilib_cn->tinfs) {
         // the cache is not retired when the session was abandoned or detached before (see logoff())
         OCI_ListForEach(&ocilib, ocilib_cn->tinfs, (boolean (*)(void *)) OCI_TypeInfoClose);
         OCI_ListFree(&ocilib, ocilib_cn->tinfs);
      }

      OCI_FREE(ocilib_cn->fmt_num);

      if (ocilib_cn->trace)
         OCI_MemFree(ocilib_cn->trace);

      ocilib_cn->usrdata = nullptr;
      delete ocilib_cn;
      ocilib_cn = nullptr;
   }

   if (ocilib_init) {
      ExceptionSink xsink;
      OCI_Cleanup2(&ocilib, &xsink);
#ifndef DEBUG
      // ignore cleanup exceptions in non-debugging mode
      xsink.clear();
#endif
   }

   if (errhp)
      OCIHandleFree(errhp, OCI_HTYPE_ERROR);

   if (srvhp)
       OCIHandleFree(srvhp, (ub4) OCI_HTYPE_SERVER);
   if (usrhp)
       OCIHandleFree(usrhp, (ub4) OCI_HTYPE_SESSION);
   if (svchp)
       OCIHandleFree(svchp, OCI_HTYPE_SVCCTX);
   for (auto& i : retired_handles) {
       OCIHandleFree(i.second, OCI_HTYPE_SESSION);
       OCIHandleFree(i.first, OCI_HTYPE_SVCCTX);
   }
}

void QoreOracleConnection::retireTypeDescriptions() {
    OCI_List* list = ocilib_cn->tinfs;
    {
        AutoLocker al(list->mutex);
        // the items of the list are put in front of the retired ones, which needs no allocation; the
        // descriptions are kept until no object can use them
        if (list->head) {
            OCI_Item* last = list->head;
            while (last->next) {
                last = last->next;
            }
            last->next = retired_types;
            retired_types = list->head;
            list->head = nullptr;
            list->count = 0;
        }
    }
    retired_objects += current_objects;
    current_objects = 0;
    ++type_generation;
    if (!retired_objects && !call_depth) {
        closeRetiredTypeDescriptions();
    }
}

void QoreOracleConnection::closeRetiredTypeDescriptions() {
    OCI_Item* item = retired_types;
    retired_types = nullptr;
    while (item) {
        OCI_Item* next = item->next;
        OCI_TypeInfo* typinf = static_cast<OCI_TypeInfo*>(item->data);
        OCI_TypeInfoClose(typinf);
        OCI_MemFree(typinf);
        OCI_MemFree(item);
        item = next;
    }
}

void QoreOracleConnection::markCommitOutcomeUnknown(ExceptionSink* xsink) {
    if (!xsink->isException()) {
        return;
    }
    // takes the exceptions out of the sink
    ReferenceHolder<QoreHashNode> info(xsink->getExceptionInfo(), xsink);
    for (const QoreHashNode* ex = *info; ex; ex = ex->getKeyValue("next").get<const QoreHashNode>()) {
        QoreValue old = ex->getKeyValue("arg");
        // a new hash, as the type of the old one can refuse the key
        ReferenceHolder<QoreHashNode> arg(new QoreHashNode(autoTypeInfo), xsink);
        if (old.getType() == NT_HASH) {
            arg->merge(old.get<const QoreHashNode>(), nullptr);
        } else if (old) {
            arg->setKeyValue("arg", old.refSelf(), nullptr);
        }
        arg->setKeyValue("commit_outcome_unknown", true, nullptr);
        QoreStringValueHelper err(ex->getKeyValue("err"));
        QoreStringValueHelper desc(ex->getKeyValue("desc"));
        xsink->raiseException(new QoreStringNode(**err), new QoreStringNode(**desc), arg.release());
    }
}

// what a lost connection means for the transaction in progress
static const char* oracle_lost_transaction(const OracleCommitCall* call) {
    switch (call ? call->kind : OracleCommitKind::None) {
        case OracleCommitKind::Commit:
            return "it is not known if the transaction was committed";
        case OracleCommitKind::Possible:
            return "transaction has been lost, unless the call committed it";
        case OracleCommitKind::None:
            break;
    }
    return "transaction has been lost";
}

// server errors that say that the outcome of the call or of the transaction is not known, although the session can
// still be used
static bool oracle_outcome_unknown(sb4 errcode) {
    switch (errcode) {
        // user requested cancel of current operation
        case 1013:
        // transaction rolled back, some remote databases may be in-doubt
        case 2050:
        // transaction in-doubt
        case 2054:
        // transaction status unknown
        case 25405:
        // cannot safely replay call
        case 25408:
            return true;
    }
    return false;
}

int QoreOracleConnection::checkerr(sword status, const char* query_name, ExceptionSink* xsink, bool* retry,
        OracleCommitCall* call) {
    sb4 errcode = 0;

    //printd(5, "QoreOracleConnection::checkerr(%p, %d, %s, isEvent=%d)\n", errhp, status, query_name ? query_name : "none", *xsink);
    switch (status) {
        case OCI_SUCCESS:
            return 0;

        case OCI_SUCCESS_WITH_INFO: {
            text errbuf[QORE_OCI_ERROR_MSG_SIZE];
            // empty if there is no error record (OCI_NO_DATA)
            errbuf[0] = 0;

            OCIErrorGet((dvoid *)errhp, (ub4) 1, (text *) NULL, &errcode, errbuf, (ub4) sizeof(errbuf), OCI_HTYPE_ERROR);
            //printd(5, "WARNING: %s returned OCI_SUCCESS_WITH_INFO: %s\n", query_name ? query_name : "<unknown>", remove_trailing_newlines((char *)errbuf));
            // ignore SUCCESS_WITH_INFO codes
            return 0;
        }

        case OCI_ERROR: {
            bool retry_flag = handleError(xsink, query_name, (bool)retry, nullptr, call);
            if (retry) {
                assert(!*retry);
                *retry = retry_flag;
            }
            break;
        }

        default:
            return checkStatus(status, query_name, xsink);
    }
    return -1;
}

int QoreOracleConnection::checkStatus(sword status, const char* query_name, ExceptionSink* xsink) {
    // the descriptions do not name the connection's values (user name, password, database)
    assert(status != OCI_ERROR && status != OCI_SUCCESS_WITH_INFO);
    switch (status) {
        case OCI_SUCCESS:
            return 0;

        case OCI_INVALID_HANDLE:
            if (query_name) {
                xsink->raiseException("DBI:ORACLE:OCI-INVALID-HANDLE", "%s: an invalid OCI handle was used", query_name);
            } else {
                xsink->raiseException("DBI:ORACLE:OCI-INVALID-HANDLE", "an invalid OCI handle was used");
            }
            break;

        case OCI_NEED_DATA:
            xsink->raiseException("DBI:ORACLE:OCI-NEED-DATA", "Oracle OCI error");
            break;

        case OCI_NO_DATA:
            xsink->raiseException("DBI:ORACLE:OCI-NODATA", "Oracle OCI error");
            break;

        case OCI_STILL_EXECUTING:
            xsink->raiseException("DBI:ORACLE:OCI-STILL-EXECUTING", "Oracle OCI error");
            break;

        case OCI_CONTINUE:
            xsink->raiseException("DBI:ORACLE:OCI-CONTINUE", "Oracle OCI error");
            break;

        default:
            xsink->raiseException("DBI:ORACLE:UNKNOWN-ERROR", "unknown OCI error code %d", status);
            break;
    }
    return -1;
}

int QoreOracleConnection::setRecvTimeout(const QoreValue val, ExceptionSink* xsink) {
    int64 ms;
    if (val.getType() == NT_STRING) {
        // a value from a connection string: it must be an integer, as any other text would silently mean 0
        QoreStringValueHelper str(val);
        const char* p = str->c_str();
        const char* digits = (*p == '-') ? p + 1 : p;
        bool ok = *digits;
        for (const char* c = digits; *c; ++c) {
            if (*c < '0' || *c > '9') {
                ok = false;
                break;
            }
        }
        if (!ok || strlen(digits) > 19) {
            xsink->raiseException("ORACLE-OPTION-ERROR", "invalid value '%s' for the '" ORACLE_OPT_RECV_TIMEOUT
                "' option; the receive timeout must be an integer number of milliseconds", p);
            return -1;
        }
        ms = strtoll(p, nullptr, 10);
    } else if (val.isNothing() || val.getType() == NT_INT) {
        // no value means no timeout
        ms = val.getAsBigInt();
    } else {
        xsink->raiseException("ORACLE-OPTION-ERROR", "invalid value of type '%s' for the '" ORACLE_OPT_RECV_TIMEOUT
            "' option; the receive timeout must be an integer number of milliseconds", val.getFullTypeName());
        return -1;
    }
    if (ms < 0 || ms > ORACLE_RECV_TIMEOUT_MAX) {
        xsink->raiseException("ORACLE-OPTION-ERROR", "invalid value " QLLD " for the '" ORACLE_OPT_RECV_TIMEOUT
            "' option; the receive timeout must be a number of milliseconds from 1 to " QLLD ", or 0 for no timeout",
            ms, ORACLE_RECV_TIMEOUT_MAX);
        return -1;
    }
    if (server_attached && applyRecvTimeout((ub4)ms, xsink)) {
        return -1;
    }
    recv_timeout_ms = (ub4)ms;
    return 0;
}

int QoreOracleConnection::applyRecvTimeout(ub4 ms, ExceptionSink* xsink) {
#ifdef OCI_ATTR_RECEIVE_TIMEOUT
    return checkerr(OCIAttrSet(srvhp, OCI_HTYPE_SERVER, &ms, 0, OCI_ATTR_RECEIVE_TIMEOUT, errhp),
        "QoreOracleConnection::applyRecvTimeout() set the receive timeout", xsink);
#else
    if (!ms) {
        return 0;
    }
    xsink->raiseException("ORACLE-OPTION-ERROR", "the '" ORACLE_OPT_RECV_TIMEOUT "' option cannot be set: the module "
        "was built with Oracle client headers that do not define OCI_ATTR_RECEIVE_TIMEOUT");
    return -1;
#endif
}

bool QoreOracleConnection::handleError(ExceptionSink* xsink, const char* who, bool can_retry,
        QorePreparedStatement* stmt, OracleCommitCall* call) {
    // see if we have a lost connection from the error code
    int ping = -1;

    // get and save error information
    sb4 errcode = 0;
    // the largest message of the Oracle client, so that no connection value in it is cut (and not masked); empty if
    // there is no error record (OCIErrorGet() returns OCI_NO_DATA and leaves the buffer as it is)
    text errbuf[QORE_OCI_ERROR_MSG_SIZE];
    errbuf[0] = 0;
    OCIErrorGet((dvoid*)errhp, (ub4)1, (text*)nullptr, &errcode, errbuf, (ub4)sizeof(errbuf), OCI_HTYPE_ERROR);

    // an error while logging on is the logon's own: the session being made is not a lost connection (a ping on it
    // fails), so it is not handled again here, which closed the connection without reporting the error
    if (in_logon) {
        doException(who, errbuf, errcode, xsink);
        return false;
    }
    // ORA-03113 and ORA-03114 are lost connections
    // issue #802: ORA-01041 is only raised due to a bug in Oracle pre 12c
    if (errcode == 3113 || errcode == 3114 || errcode == 1041)
        ping = 0;

    // ORA-12609: the connection's receive timeout (the "recv-timeout" option) ended the call; the client and the
    // server are no longer in step on the connection (the server can still be running the statement, or the client
    // can be waiting for the answer to a break that the server never got), so the session cannot be used again: the
    // timeout is reported, and the connection is made again, so that the datasource can be used; the statement is
    // not executed again, as it can have run on the server, and a transaction in progress is lost
    if (errcode == 12609) {
        if (call) {
            call->setUnknown();
        }
        doException(who, errbuf, errcode, xsink);
        if (ds.activeTransaction()) {
            xsink->raiseException("DBI:ORACLE:TRANSACTION-ERROR", "the receive timeout of the connection to the "
                "Oracle database server ended a call while in a transaction; %s", oracle_lost_transaction(call));
        }
        // Clearing array binds must not try to free temporary LOBs on the timed-out session.
        setLost(true);
        if (owner_reconnects) {
            return false;
        }
        clearStatements(nullptr, xsink);
        ds.connectionLost(xsink);
        // the connection is closed without ending the session: ending it (OCISessionEnd()) asks the server to end the
        // session, which commits its transaction once the server gets to it, and the server would commit the lost
        // transaction when its statement ends; a closed connection is a lost connection to the server, which rolls
        // the transaction back; the statement handle of the call is kept, as it belongs to the environment, and is
        // freed by its caller
        abandonSession();
#ifdef QORE_HAS_DBI_CHECK_RECONNECT
        // check internal reconnect against the datasource's sandbox policies using a clean sink (qore#8669)
        {
            ExceptionSink check_xsink;
            if (qore_dbi_check_reconnect(&ds, &check_xsink)) {
                xsink->assimilate(check_xsink);
                abortConnection(xsink);
                return false;
            }
        }
#endif
        if (logon(xsink)) {
            abortConnection(xsink);
            return false;
        }
        setLost(false);
        clearWarnings();
        // close all statements and remove private data but leave datasource open
        ds.connectionRecovered(xsink);
        return false;
    }

    //dbg();
    // see if server is connected; call OCIPing() directly so a failed ping never invokes ocilib_err_handler()
    if (ping == -1 && svchp && errhp) {
        sword rc = OCIPing(svchp, errhp, (ub4)OCI_DEFAULT);
        ping = (rc == OCI_SUCCESS || rc == OCI_SUCCESS_WITH_INFO) ? 1 : 0;
    }

    if (ping) {
        //printd(5, "QoreOracleConnection::handleError() error, but it's connected; who: %s\n", who);
        if (call && oracle_outcome_unknown(errcode)) {
            call->setUnknown();
        }
        // ping confirmed the connection is alive: treat as an ordinary statement error (qore#10174)
        doException(who, errbuf, errcode, xsink, true);
        return false;
    }

    // the session is gone: its resources (ex: temporary LOBs) were released by the server and cannot be freed
    setLost(true);
    // the server can have executed the call before the connection was lost
    if (call) {
        call->setUnknown();
    }

    // if there is at least one SQLStatement active on the connection, there will be a transaction in place
    // therefore in all cases all statements will be invalidated and closed when we lose a connection
    // we can only recover a plain "exec" or "select" call
    if (ds.activeTransaction()) {
        QoreHashNode* arg = new QoreHashNode(autoTypeInfo);
        arg->setKeyValue("alterr", new QoreStringNodeMaker("OCI-%05d", (int)errcode), xsink);
        if (qore_dbi_msg_restricted()) {
            xsink->raiseExceptionArg("DBI:ORACLE:TRANSACTION-ERROR", arg, "connection to the Oracle database server "
                "lost while in a transaction; %s", oracle_lost_transaction(call));
        } else {
            // the original error is included, so that callers can see why the transaction was lost
            std::string msg = remove_trailing_newlines((char*)errbuf);
            redact(msg);
            xsink->raiseExceptionArg("DBI:ORACLE:TRANSACTION-ERROR", arg, "connection to the Oracle database server "
                "lost while in a transaction; %s: %s: %s", oracle_lost_transaction(call), who ? who : "<unknown>",
                msg.c_str());
        }
    }

    if (owner_reconnects) {
        doException(who, errbuf, errcode, xsink);
        return false;
    }

    // free the session state of the statements while the driver-specific context data is still present
    clearStatements(stmt, xsink);
    // free and reset statement states for all active statements while the driver-specific context data is still
    // present
    ds.connectionLost(xsink);

    if (can_retry) {
        // The connection is lost. Do not send a rollback or end the session on it.
        abandonSession();

#ifdef QORE_HAS_DBI_CHECK_RECONNECT
        // check internal reconnect against the datasource's sandbox policies using a clean sink (qore#8669);
        // raise the call's lost-connection error first (as the logon-failure path below does) before the denial
        {
            ExceptionSink check_xsink;
            if (qore_dbi_check_reconnect(&ds, &check_xsink)) {
                doException(who, errbuf, errcode, xsink);
                xsink->assimilate(check_xsink);
                // free state completely and close the datasource
                abortConnection(xsink);
                return false;
            }
        }
#endif

        //printd(5, "QoreOracleConnection::handleError() about to execute OCILogon() for reconnect (trans: %d)\n",
        //    ds.activeTransaction());
        // logon errors are the logon's own (see in_logon); the call's error is raised first, so that the caller sees
        // that the connection was lost
        ExceptionSink logon_xsink;
        if (logon(&logon_xsink)) {
            //printd(5, "QoreOracleConnection::handleError() reconnect failed, marking connection as closed\n");
            doException(who, errbuf, errcode, xsink);
            xsink->assimilate(logon_xsink);
            // free state completely and close the datasource
            abortConnection(xsink);
            return false;
        }

        setLost(false);

        // clear warnings
        clearWarnings();

        // don't execute again if any exceptions have occured, including if the connection was aborted while in a
        // transaction
        if (*xsink) {
            // close all statements and remove private data but leave datasource open
            ds.connectionRecovered(xsink);
            return false;
        }

        // prepare and bind the statements again on the new session; the binds of the lost session (ex: temporary
        // LOBs) cannot be used again; the set is copied, as a statement can change it
        {
            stmt_set_t tmp = stmt_set;
            for (auto& i : tmp) {
                if (i->rebindAbortedConnection(xsink)) {
                    return false;
                }
            }
        }
        if (stmt && stmt_set.find(stmt) == stmt_set.end() && stmt->rebindAbortedConnection(xsink)) {
            return false;
        }

        return true;
    }

    // the call's own error says that the connection was lost
    doException(who, errbuf, errcode, xsink);
    // free state completely and close the datasource
    abortConnection(xsink);
    return false;
}

void QoreOracleConnection::freeTemporaryLob(OCILobLocator* loc) {
    if (OCILobFreeTemporary(svchp, errhp, loc) != OCI_ERROR) {
        return;
    }
    sb4 code = 0;
    text buf[QORE_OCI_ERROR_MSG_SIZE];
    OCIErrorGet(errhp, 1, nullptr, &code, buf, sizeof(buf), OCI_HTYPE_ERROR);
    if (code == 12609) {
        detachOutOfStepSession();
    }
}

void qore_oracle_session_out_of_step(void* usrdata) {
    if (usrdata) {
        static_cast<QoreOracleConnection*>(usrdata)->detachOutOfStepSession();
    }
}

void QoreOracleConnection::setLost(bool l) {
    lost = l;
    // the temporary LOBs of objects and collections (ocilib) ask the same
    if (ocilib_cn) {
        ocilib_cn->session_lost = l;
    }
}

void QoreOracleConnection::resetStatements(ExceptionSink* xsink) {
    while (!stmt_set.empty()) {
        QorePreparedStatement* stmt = *stmt_set.begin();
        stmt->reset(xsink);
        // reset() deregisters the statement; ensure that the loop ends in any case
        deregisterStatement(stmt);
    }
}

void QoreOracleConnection::clearStatements(QorePreparedStatement* stmt, ExceptionSink* xsink) {
    {
        stmt_set_t tmp = stmt_set;
        for (auto& i : tmp) {
            i->clear(xsink);
        }
    }
    if (stmt && stmt_set.find(stmt) == stmt_set.end()) {
        stmt->clear(xsink);
    }
}

void QoreOracleConnection::raiseMaskedException(ExceptionSink* xsink, const char* err, const char* fmt, ...) const {
    QoreString formatted;
    // QoreString::vsprintf() returns non-zero when it has made room for the text, which is then formatted again
    while (true) {
        va_list args;
        va_start(args, fmt);
        int rc = formatted.vsprintf(fmt, args);
        va_end(args);
        if (!rc) {
            break;
        }
    }
    std::string desc(formatted.c_str(), formatted.size());
    redact(desc);
    xsink->raiseException(err, new QoreStringNode(desc.c_str(), desc.size(), QCS_DEFAULT));
}

int QoreOracleConnection::doException(const char *query_name, text errbuf[], sb4 errcode, ExceptionSink *xsink,
        bool conn_alive) {
    // for restricted callers whose connect failed or whose working connection was lost, emit fixed neutral text
    // without Oracle client, TNS, or server text; when no connection was made and the error is not a server refusal,
    // omit alterr as well so client/TNS codes cannot distinguish unknown host from no listener; when a ping
    // confirmed the connection is still alive (conn_alive == true), keep ordinary statement errors (qore#10174)
    if (qore_dbi_msg_restricted()) {
        if (in_logon) {
            if (qore_oracle_is_server_connect_refusal(errcode)) {
                QoreHashNode* arg = new QoreHashNode(autoTypeInfo);
                arg->setKeyValue("alterr", new QoreStringNodeMaker("OCI-%05d", (int)errcode), xsink);
                xsink->raiseExceptionArg("DBI:ORACLE:OCI-ERROR", arg,
                    "the oracle server refused the connection (ORA-%05d)", (int)errcode);
            } else {
                xsink->raiseException("DBI:ORACLE:OCI-ERROR", "cannot connect to the oracle server");
            }
            return -1;
        }
        if (lost || (!conn_alive && qore_oracle_is_connection_lost(errcode))) {
            QoreHashNode* arg = new QoreHashNode(autoTypeInfo);
            if (errcode > 0) {
                arg->setKeyValue("alterr", new QoreStringNodeMaker("OCI-%05d", (int)errcode), xsink);
                xsink->raiseExceptionArg("DBI:ORACLE:OCI-ERROR", arg,
                    "the connection to the oracle server was lost (ORA-%05d)", (int)errcode);
            } else {
                xsink->raiseExceptionArg("DBI:ORACLE:OCI-ERROR", arg,
                    "the connection to the oracle server was lost");
            }
            return -1;
        }
    }
    // add ORA-xxxxx code to exception in arg hash in the "alterr" key
    // the description does not name the connection's values (user name, password, database), and they are masked in
    // the message of the Oracle client or server, which can name them (ex: a service name or a schema)
    std::string msg = remove_trailing_newlines((char*)errbuf);
    redact(msg);
    QoreHashNode* arg = new QoreHashNode(autoTypeInfo);
    arg->setKeyValue("alterr", new QoreStringNodeMaker("OCI-%05d", (int)errcode), xsink);
    if (query_name)
       xsink->raiseExceptionArg("DBI:ORACLE:OCI-ERROR", arg, "%s: %s", query_name, msg.c_str());
    else
       xsink->raiseExceptionArg("DBI:ORACLE:OCI-ERROR", arg, "%s", msg.c_str());
    return -1;
}

int QoreOracleConnection::logon(ExceptionSink *xsink) {
   // a new session starts without the attributes set on a previous session; set all of them again
   session_info_known = false;

   // errors here are the logon's own (see handleError())
   assert(!in_logon);
   in_logon = true;
   struct LogonFlagHelper {
       bool& flag;
       ~LogonFlagHelper() {
           flag = false;
       }
   } logon_flag_helper{in_logon};

   const std::string &user = ds.getUsernameStr();
   const std::string &pass = ds.getPasswordStr();

   // format potential db link string: host[:port]/SID or SID only
   QoreString dblink;
#ifdef QDBI_METHOD_GET_CONNECT_TARGETS
   // a connection checked against a sandbox connects to the checked addresses only, also when it reconnects
   if (const QoreListNode* checked = ds.getCheckedConnectTargets()) {
       std::string desc;
       if (qore_oracle_targets::checked_connect_string(ds, checked, desc, xsink)) {
           return -1;
       }
       dblink.concat(desc.c_str());
   } else
#endif
   {
       if (ds.getHostName() && strlen(ds.getHostName())) {
           dblink.concat(ds.getHostName());
           if (ds.getPort()) {
               dblink.concat(":");
               dblink.sprintf("%d", ds.getPort());
           }
           dblink.concat("/");
       }
       dblink.concat(ds.getDBName());
   }

   int e;

   // An abandoned session was never ended. Reusing its session handle for another login can fail
   // with ORA-24315. The service context also points at that session, so replace both together.
   // Statements and a direct path load made on the old session refer to the old handles until they are freed, which
   // can be after this call (ex: the statement whose execution found the connection lost), so the old handles are
   // kept until the connection is destroyed.
   retired_handles.reserve(retired_handles.size() + 1);
   OCISvcCtx* service = nullptr;
   OCISession* session = nullptr;
   if (OCIHandleAlloc(*env, (dvoid **)&service, OCI_HTYPE_SVCCTX, 0, 0) != OCI_SUCCESS) {
       xsink->raiseException("DBI:ORACLE:OPEN-ERROR", "failed to allocate service handle for connection");
       return -1;
   }
   if (OCIHandleAlloc(*env, (dvoid **)&session, OCI_HTYPE_SESSION, 0, 0) != OCI_SUCCESS) {
       OCIHandleFree(service, OCI_HTYPE_SVCCTX);
       xsink->raiseException("DBI:ORACLE:OPEN-ERROR", "failed to allocate session handle for connection");
       return -1;
   }
   if (svchp) {
#ifdef QDBI_METHOD_BULK_LOAD_BEGIN
       bulkLoadSessionLost();
#endif
       retired_handles.emplace_back(svchp, usrhp);
   }
   svchp = service;
   usrhp = session;
   if (ocilib_cn) {
       ocilib_cn->cxt = svchp;
       ocilib_cn->ses = usrhp;
   }

   // user session login creds.
   e = checkerr(OCIAttrSet(usrhp, OCI_HTYPE_SESSION, (text *)user.c_str(), user.size(), OCI_ATTR_USERNAME, errhp), "QoreOracleConnection::logon() Set username", xsink);
   if (e) return -1;

   e = checkerr(OCIAttrSet(usrhp, OCI_HTYPE_SESSION, (text *)pass.c_str(), pass.size(), OCI_ATTR_PASSWORD, errhp), "QoreOracleConnection::logon() Set password", xsink);
   if (e) return -1;

   // Check for interrupt before server attach
   if (qore_check_cancel(xsink)) {
      return -1;
   }

#ifdef QORE_ORACLE_PEER_CHECK
   // a connection chosen by code under a sandbox that restricts the network: the address that the client is
   // connected to after the attach (a listener can redirect it) is checked before the login
   OraclePeerCheck peer_check;
   if (peer_check.start(ds, xsink)) {
       return -1;
   }
#endif

   /* attach to the server - use default host? */
   sword rc = OCIServerAttach(srvhp, errhp, reinterpret_cast<const OraText*>(dblink.getBuffer()),
       dblink.size(), OCI_DEFAULT);
   // an attached server is detached on every failure from here until the session has begun (also when the thread is
   // cancelled right after the attach), so that nothing more is sent on the connection
   if (rc == OCI_SUCCESS || rc == OCI_SUCCESS_WITH_INFO) {
       server_attached = true;
   }
   struct AttachGuard {
       QoreOracleConnection& conn;
       bool logged_in = false;
       ~AttachGuard() {
           if (!logged_in && conn.server_attached) {
               OCIServerDetach(conn.srvhp, conn.errhp, OCI_DEFAULT);
               conn.server_attached = false;
           }
       }
   } attach_guard{*this};

   if (qore_check_cancel(xsink, "attaching to the Oracle server")) {
       return -1;
   }
   if (checkerr(rc, "QoreOracleConnection::logon() server attach", xsink)) {
       return -1;
   }

#ifdef QORE_ORACLE_PEER_CHECK
   // before anything is sent on the connection, and before the login sends the credentials
   if (peer_check.check(ds, xsink)) {
       return -1;
   }
#endif

   // a connection made again after it was lost has the receive timeout that was set on it
   if (recv_timeout_ms && applyRecvTimeout(recv_timeout_ms, xsink)) {
       return -1;
   }

   /* set the server attribute in the service context */
   e = checkerr(OCIAttrSet(svchp, OCI_HTYPE_SVCCTX, srvhp, 0, OCI_ATTR_SERVER, errhp), "QoreOracleConnection::logon() server to service context", xsink);
   if (e) return -1;

   // Check for interrupt before session begin
   if (qore_check_cancel(xsink)) {
      return -1;
   }

   /* log on */
   rc = OCI_ERROR;
   bool cancelled = false;
   {
       QoreOracleCancelHelper cancel_helper(svchp, errhp);
       cancelled = cancel_helper.checkCancel(xsink, "starting the Oracle session");
       if (!cancelled) {
           rc = OCISessionBegin(svchp, errhp, usrhp, OCI_CRED_RDBMS, OCI_DEFAULT);
       }
   }
   if (cancelled || qore_check_cancel(xsink, "starting the Oracle session")) {
       return -1;
   }
   if (checkerr(rc, "QoreOracleConnection::logon() session begin", xsink)) {
       return -1;
   }
#ifdef QORE_ORACLE_PEER_CHECK
   // the server can turn on failover for a service, whatever the connect descriptor says, which is known only now
   if (peer_check.isActive() && checkNoFailover(xsink)) {
       return -1;
   }
#endif
   attach_guard.logged_in = true;

   /* set the session attribute in the service context */
   e = checkerr(OCIAttrSet(svchp, OCI_HTYPE_SVCCTX, usrhp, 0, OCI_ATTR_SESSION, errhp), "QoreOracleConnection::logon() set the session attribute in the service context", xsink);
   if (e) return -1;

//      return checkerr(OCILogon(*env, errhp, &svchp, (text *)user.c_str(), user.size(), (text *)pass.c_str(), pass.size(), (text *)cstr.getBuffer(), cstr.strlen()), "QoreOracleConnection::logon()", xsink);

   //printd(5, "QoreOracleConnection::logon() succeeded\n");

   // make sure we can read number characters
   QoreOracleSimpleStatement stmt(*this);
   return stmt.exec(session_sql, sizeof(session_sql), xsink);
}

#ifdef DEBUG
//! set by a test: connections count as having failover
static std::atomic<bool> ora_dbg_failover_enabled{false};

DLLLOCAL QoreValue ora_dbg_set_failover_enabled(const QoreListNode* args, RuntimeConfig& rc, ExceptionSink* xsink) {
    ora_dbg_failover_enabled = get_param_value(args, 0).getAsBool();
    return QoreValue();
}

#ifdef QDBI_METHOD_GET_CONNECT_TARGETS
DLLLOCAL QoreValue ora_dbg_set_changed_targets(const QoreListNode* args, RuntimeConfig& rc, ExceptionSink* xsink) {
    qore_oracle_targets::dbg_changed_targets = (int)get_param_value(args, 0).getAsBigInt();
    return QoreValue();
}
#endif
#endif

#ifdef QORE_ORACLE_PEER_CHECK
int QoreOracleConnection::checkNoFailover(ExceptionSink* xsink) {
    // the attribute is an int (boolean) or a ub4, depending on the version of the client
    ub4 enabled = 0;
    if (checkerr(OCIAttrGet(srvhp, OCI_HTYPE_SERVER, &enabled, nullptr, OCI_ATTR_TAF_ENABLED, errhp),
            "QoreOracleConnection::checkNoFailover()", xsink)) {
        return -1;
    }
#ifdef DEBUG
    if (ora_dbg_failover_enabled) {
        enabled = 1;
    }
#endif
    if (!enabled) {
        return 0;
    }
    qore_oracle_targets::raise_denied(xsink, "the Oracle connection has Transparent Application Failover, "
        "which the database service can turn on: the Oracle client would make a lost connection again by itself, "
        "without a check against the sandbox; use a service without failover");
    return -1;
}
#endif

int QoreOracleConnection::descriptorAlloc(void** descpp, unsigned type, const char* who, ExceptionSink* xsink) {
   return checkerr(OCIDescriptorAlloc(*env, descpp, type, 0, 0), who, xsink);
}

int QoreOracleConnection::handleAlloc(void** hndlpp, unsigned type, const char* who, ExceptionSink* xsink) {
   return checkerr(OCIHandleAlloc(*env, hndlpp, type, 0, 0), who, xsink);
}

int QoreOracleConnection::commit(ExceptionSink* xsink) {
   if (qore_check_cancel(xsink, "committing Oracle transaction")) {
      return -1;
   }
   // the commit's round trip carries any session attribute change, so the session reports the
   // committing thread's context, or no context if the thread has none
   if (applyThreadSessionInfo(xsink)) {
      return -1;
   }
   if (qore_check_cancel(xsink, "committing Oracle transaction")) {
      return -1;
   }
   // Do not register QoreOracleCancelHelper around OCITransCommit(): once the commit is sent,
   // cancelling it with OCIBreak() leaves the transaction outcome unknown.
   sword rc = OCITransCommit(svchp, errhp, (ub4) 0);
   OracleCommitCall call(OracleCommitKind::Commit);
   if (checkerr(rc, "QoreOracleConnection:commit()", xsink, nullptr, &call)) {
      // the connection can have been deleted here
      if (call.unknown) {
         markCommitOutcomeUnknown(xsink);
      }
      return -1;
   }
   return 0;
}

int QoreOracleConnection::rollback(ExceptionSink* xsink) {
#ifdef QDBI_METHOD_BULK_LOAD_BEGIN
   // ManagedDatasource rolls back before it invokes the low-level close callback.  OCI rejects an
   // ordinary transaction rollback while a direct path transaction is active, so terminate that
   // protocol first.  The core's later close backstop is harmless because bulk_load is already null.
   if (bulk_load && bulkLoadEnd(false, xsink)) {
      return -1;
   }
#endif
   if (qore_check_cancel(xsink)) {
      return -1;
   }
   // the rollback's round trip carries any session attribute change; see commit()
   if (applyThreadSessionInfo(xsink)) {
      return -1;
   }
   sword rc = OCI_ERROR;
   bool cancelled = false;
   {
      QoreOracleCancelHelper cancel_helper(svchp, errhp);
      cancelled = cancel_helper.checkCancel(xsink, "rolling back Oracle transaction");
      if (!cancelled) {
         rc = OCITransRollback(svchp, errhp, (ub4) 0);
      }
   }
   if (cancelled) {
      return -1;
   }
   return checkerr(rc, "QoreOracleConnection:rollback()", xsink);
}

DateTimeNode* QoreOracleConnection::getDate(OCIDate* dt) {
    sb2 year;
    ub1 month, day;
    OCIDateGetDate(dt, &year, &month, &day);

    ub1 hour, minute, second;
    OCIDateGetTime(dt, &hour, &minute, &second);

    return DateTimeNode::makeAbsolute(getTZ(), year, month, day, hour, minute, second, 0);
}

DateTimeNode* QoreOracleConnection::getTimestamp(bool get_tz, OCIDateTime *odt, ExceptionSink *xsink) {
    //printd(5, "QoreOracleConnection::getTimestamp() using TIMESTAMP handle %p\n", odt);
    sb2 year;
    ub1 month, day;
    if (checkerr(OCIDateTimeGetDate(*env, errhp, odt, &year, &month, &day), "OCIDateTimeGetDate()", xsink))
        return nullptr;

    ub1 hour, minute, second;
    ub4 ns; // nanoseconds
    if (checkerr(OCIDateTimeGetTime(*env, errhp, odt, &hour, &minute, &second, &ns), "OCIDateTimeGetTime()", xsink))
        return nullptr;

    const AbstractQoreZoneInfo *zone;
    if (!get_tz)
        zone = getTZ();
    else {
        // try to get time zone from date value
        // time zone offset, hour and minute
        sb1 oh = 0, om = 0;
        sword err = OCIDateTimeGetTimeZoneOffset(*env, errhp, odt, &oh, &om);
        if (err == OCI_SUCCESS) {
            //printd(5, "err=%d, oh=%d, om=%d, se=%d\n", err, (int)oh, (int)om, oh * 3600 + om * 60);
            zone = findCreateOffsetZone(oh * 3600 + om * 60);
        }
        else {
            //printd(5, "QoreOracleConnection::getTimestamp() this=%p time zone retrieval failed (%04d-%02d-%02d %02d:%02d:%02d)\n", this, year, month, day, hour, minute, second);
            // no time zone info, assume local time
            zone = getTZ();
        }
    }
    return DateTimeNode::makeAbsolute(zone, year, month, day, hour, minute, second, ns / 1000);
}

bool QoreOracleConnection::isEmptyLob(OCILobLocator* lobp, ub1& csfrm) {
    csfrm = SQLCS_IMPLICIT;
    // this call does not contact the server; it fails for the value of EMPTY_BLOB() and EMPTY_CLOB()
    if (OCILobCharSetForm(*env, errhp, lobp, &csfrm) == OCI_SUCCESS) {
        return false;
    }
    csfrm = SQLCS_IMPLICIT;
    ub4 len = 0;
    return OCILobGetLength(svchp, errhp, lobp, &len) == OCI_SUCCESS && !len;
}

BinaryNode *QoreOracleConnection::readBlob(OCILobLocator *lobp, ExceptionSink *xsink,
        uint64_t* remaining_bytes, int64 max_limit) {
    // check for interrupt before LOB read
    if (qore_check_cancel(xsink)) {
        return nullptr;
    }
    ub1 csfrm;
    if (isEmptyLob(lobp, csfrm)) {
        return new BinaryNode;
    }

    // retrieve *LOB data
    void *dbuf = malloc(LOB_BLOCK_SIZE);
    if (!dbuf) {
        xsink->outOfMemory();
        return nullptr;
    }
    ON_BLOCK_EXIT(free, dbuf);
    ub4 amt = 0;

    SimpleRefHolder<BinaryNode> b(new BinaryNode);
    LobReadCtx ctx{*b, remaining_bytes, false};
    // read LOB data in streaming callback mode with cancel helper for interruptibility
    sword rc = OCI_ERROR;
    bool cancelled = false;
    {
        QoreOracleCancelHelper cancel_helper(svchp, errhp);
        cancelled = cancel_helper.checkCancel(xsink, "reading Oracle BLOB");
        if (!cancelled) {
            rc = OCILobRead(svchp, errhp, lobp, &amt, 1, dbuf, LOB_BLOCK_SIZE, &ctx, readBlobCallback, 0, 0);
        }
    }
    if (cancelled) {
        return nullptr;
    }
    if (ctx.exceeded) {
        xsink->raiseException("DBI:ORACLE:RESPONSE-SIZE-ERROR",
            "Oracle query result exceeded max_response_size limit of %lld bytes",
            static_cast<long long>(max_limit));
        return nullptr;
    }
    if (checkerr(rc, "QoreOracleConnection::readBlob()", xsink))
        return nullptr;
    return b.release();
}

QoreStringNode *QoreOracleConnection::readClob(OCILobLocator *lobp, const QoreEncoding *enc, ExceptionSink *xsink,
        uint64_t* remaining_bytes, int64 max_limit) {
    // check for interrupt before LOB read
    if (qore_check_cancel(xsink)) {
        return nullptr;
    }
    // an NCLOB is read with the character set form of its locator
    ub1 csfrm;
    if (isEmptyLob(lobp, csfrm)) {
        return new QoreStringNode(enc);
    }

    void *dbuf = malloc(LOB_BLOCK_SIZE);
    if (!dbuf) {
        xsink->outOfMemory();
        return nullptr;
    }
    ON_BLOCK_EXIT(free, dbuf);
    ub4 amt = 0;

    QoreStringNodeHolder str(new QoreStringNode(enc));
    LobReadCtx ctx{*str, remaining_bytes, false};
    // read LOB data in streaming callback mode with cancel helper for interruptibility
    sword rc = OCI_ERROR;
    bool cancelled = false;
    {
        QoreOracleCancelHelper cancel_helper(svchp, errhp);
        cancelled = cancel_helper.checkCancel(xsink, "reading Oracle CLOB");
        if (!cancelled) {
            rc = OCILobRead(svchp, errhp, lobp, &amt, 1, dbuf, LOB_BLOCK_SIZE, &ctx, readClobCallback, (ub2)charsetid,
                csfrm);
        }
    }
    if (cancelled) {
        return nullptr;
    }
    if (ctx.exceeded) {
        xsink->raiseException("DBI:ORACLE:RESPONSE-SIZE-ERROR",
            "Oracle query result exceeded max_response_size limit of %lld bytes",
            static_cast<long long>(max_limit));
        return nullptr;
    }
    if (checkerr(rc, "QoreOracleConnection::readClob()", xsink))
        return nullptr;
    return str.release();
}

int QoreOracleConnection::writeLob(OCILobLocator* lobp, void* bufp, oraub8 buflen, bool clob, const char* desc, ExceptionSink* xsink) {
    // check for interrupt before LOB write
    if (qore_check_cancel(xsink)) {
        return -1;
    }
#ifdef HAVE_OCILOBWRITE2
    oraub8 amtp = buflen;
    if (buflen <= LOB_BLOCK_SIZE) {
        sword rc = OCI_ERROR;
        bool cancelled = false;
        {
            QoreOracleCancelHelper cancel_helper(svchp, errhp);
            cancelled = cancel_helper.checkCancel(xsink, "writing Oracle LOB");
            if (!cancelled) {
                rc = OCILobWrite2(svchp, errhp, lobp, &amtp, 0, 1, bufp, buflen, OCI_ONE_PIECE, 0, 0, charsetid, SQLCS_IMPLICIT);
            }
        }
        if (cancelled) {
            return -1;
        }
        return checkerr(rc, desc, xsink);
    }

    // retrieve *LOB data
    void* dbuf = malloc(LOB_BLOCK_SIZE);
    if (!dbuf) {
        xsink->outOfMemory();
        return -1;
    }
    ON_BLOCK_EXIT(free, dbuf);

    oraub8 offset = 0;
    while (true) {
        // check for interrupt periodically during chunked LOB write
        if (offset && qore_check_cancel(xsink)) {
            OCIBreak(svchp, errhp);
            OCIReset(svchp, errhp);
            return -1;
        }
        ub1 piece;
        oraub8 len = buflen - offset;
        if (len > LOB_BLOCK_SIZE) {
            len = LOB_BLOCK_SIZE;
            piece = offset ? OCI_NEXT_PIECE : OCI_FIRST_PIECE;
            //printd(5, "QoreOracleConnection::writeLob() piece = %s\n", offset ? "OCI_NEXT_PIECE" : "OCI_FIRST_PIECE");
        }
        else {
            piece = OCI_LAST_PIECE;
            //printd(5, "QoreOracleConnection::writeLob() piece = OCI_LAST_PIECE\n");
        }

        // copy data to buffer
        memcpy(dbuf, ((char*)bufp) + offset, len);

        sword rc = OCI_ERROR;
        bool cancelled = false;
        {
            QoreOracleCancelHelper cancel_helper(svchp, errhp);
            cancelled = cancel_helper.checkCancel(xsink, "writing Oracle LOB");
            if (!cancelled) {
                rc = OCILobWrite2(svchp, errhp, lobp, &amtp, 0, 1, dbuf, len, piece, 0, 0, charsetid, SQLCS_IMPLICIT);
            }
        }
        if (cancelled) {
            if (offset) {
                OCIBreak(svchp, errhp);
                OCIReset(svchp, errhp);
            }
            return -1;
        }
        //printd(5, "QoreOracleConnection::writeLob() offset: "QLLD" len: "QLLD" amtp: "QLLD" total: "QLLD" rc: %d\n", offset, len, amtp, buflen, (int)rc);
        if (piece == OCI_LAST_PIECE) {
            if (rc != OCI_SUCCESS) {
                checkerr(rc, desc, xsink);
                return -1;
            }
            break;
        }
        if (rc != OCI_NEED_DATA) {
            checkerr(rc, desc, xsink);
            assert(*xsink);
            return -1;
        }
        offset += len;
    }
#else
    ub4 amtp = buflen;
    if (buflen <= LOB_BLOCK_SIZE) {
        sword rc = OCI_ERROR;
        bool cancelled = false;
        {
            QoreOracleCancelHelper cancel_helper(svchp, errhp);
            cancelled = cancel_helper.checkCancel(xsink, "writing Oracle LOB");
            if (!cancelled) {
                rc = OCILobWrite(svchp, errhp, lobp, &amtp, 1, bufp, buflen, OCI_ONE_PIECE, 0, 0, charsetid, SQLCS_IMPLICIT);
            }
        }
        if (cancelled) {
            return -1;
        }
        return checkerr(rc, desc, xsink);
    }

    // retrieve *LOB data
    void* dbuf = malloc(LOB_BLOCK_SIZE);
    if (!dbuf) {
        xsink->outOfMemory();
        return -1;
    }
    ON_BLOCK_EXIT(free, dbuf);

    ub4 offset = 0;
    while (true) {
        // check for interrupt periodically during chunked LOB write
        if (offset && qore_check_cancel(xsink)) {
            OCIBreak(svchp, errhp);
            OCIReset(svchp, errhp);
            return -1;
        }
        ub1 piece;
        ub4 len = buflen - offset;
        if (len > LOB_BLOCK_SIZE) {
            len = LOB_BLOCK_SIZE;
            piece = offset ? OCI_NEXT_PIECE : OCI_FIRST_PIECE;
            //printd(5, "QoreOracleConnection::writeLob() piece = %s\n", offset ? "OCI_NEXT_PIECE" : "OCI_FIRST_PIECE");
        }
        else {
            piece = OCI_LAST_PIECE;
            //printd(5, "QoreOracleConnection::writeLob() piece = OCI_LAST_PIECE\n");
        }

        // copy data to buffer
        memcpy(dbuf, ((char*)bufp) + offset, len);

        sword rc = OCI_ERROR;
        bool cancelled = false;
        {
            QoreOracleCancelHelper cancel_helper(svchp, errhp);
            cancelled = cancel_helper.checkCancel(xsink, "writing Oracle LOB");
            if (!cancelled) {
                rc = OCILobWrite(svchp, errhp, lobp, &amtp, 1, dbuf, len, piece, 0, 0, charsetid, SQLCS_IMPLICIT);
            }
        }
        if (cancelled) {
            if (offset) {
                OCIBreak(svchp, errhp);
                OCIReset(svchp, errhp);
            }
            return -1;
        }
        //printd(5, "QoreOracleConnection::writeLob() offset: "QLLD" len: "QLLD" amtp: "QLLD" total: "QLLD" rc: %d\n", offset, len, amtp, buflen, (int)rc);
        if (piece == OCI_LAST_PIECE) {
            if (rc != OCI_SUCCESS) {
                checkerr(rc, desc, xsink);
                return -1;
            }
            break;
        }
        if (rc != OCI_NEED_DATA) {
            checkerr(rc, desc, xsink);
            assert(*xsink);
            return -1;
        }
        offset += len;
    }
#endif
    return 0;
}

#ifdef DEBUG
// the values that the debug hooks below mask, from a hash with the keys of a datasource: "user", "pass", "db", "host"
// and "port"
static qore_oracle_redact::secret_list_t ora_dbg_secrets(const QoreHashNode* h) {
    QoreStringDataHelper user(h->getKeyValue("user"));
    QoreStringDataHelper pass(h->getKeyValue("pass"));
    QoreStringDataHelper db(h->getKeyValue("db"));
    QoreStringDataHelper host(h->getKeyValue("host"));
    return qore_oracle_redact::get_secrets(user.c_str(), pass.c_str(), db.c_str(), nullptr, host.c_str(),
        (int)h->getKeyValue("port").getAsBigInt());
}

// the warning events that clearWarnings() raises for the records that get() reads, with the keys that doWarning() sets
template <typename Get>
static QoreListNode* ora_dbg_warning_events(Get&& get, const qore_oracle_redact::secret_list_t& secrets,
        ExceptionSink* xsink) {
    ReferenceHolder<QoreListNode> rv(new QoreListNode(hashTypeInfo), xsink);
    QoreOracleConnection::readDiagnostics(get, secrets, [&rv, xsink] (int code, const std::string& desc) {
        QoreHashNode* h = new QoreHashNode(autoTypeInfo);
        QoreOracleConnection::setWarningEvent(h, "ORACLE-WARNING", desc.c_str());
        rv->push(h, xsink);
    });
    return rv.release();
}

DLLLOCAL QoreValue ora_dbg_oci_check_status(const QoreListNode* args, RuntimeConfig& rc, ExceptionSink* xsink) {
    int64 status = get_param_value(args, 0).getAsBigInt();
    if (status == OCI_ERROR || status == OCI_SUCCESS_WITH_INFO) {
        xsink->raiseException("ORACLE-DEBUG-ERROR", "status %lld needs the error handle of a connection",
            (long long)status);
        return QoreValue();
    }
    QoreStringDataHelper who(get_param_value(args, 1));
    return static_cast<int64>(QoreOracleConnection::checkStatus((sword)status, who.c_str(), xsink));
}

DLLLOCAL QoreValue ora_dbg_oci_invalid_handle(const QoreListNode* args, RuntimeConfig& rc, ExceptionSink* xsink) {
    // the Oracle client's own status for a call with a null handle; no environment is needed
    ub4 value = 0;
    sword status = OCIAttrSet(nullptr, OCI_HTYPE_SESSION, &value, 0, OCI_ATTR_USERNAME, nullptr);
    QoreStringDataHelper who(get_param_value(args, 0));
    QoreOracleConnection::checkStatus(status, who.c_str(), xsink);
    return static_cast<int64>(status);
}

namespace {
// a diagnostic record given to ora_dbg_oci_warnings()
struct OraDbgRecord {
    sb4 code;
    std::string text;
};
}

DLLLOCAL QoreValue ora_dbg_oci_warnings(const QoreListNode* args, RuntimeConfig& rc, ExceptionSink* xsink) {
    const QoreHashNode* conn = get_param_value(args, 0).get<const QoreHashNode>();
    const QoreListNode* l = get_param_value(args, 1).get<const QoreListNode>();
    std::vector<OraDbgRecord> records;
    ConstListIterator i(l);
    while (i.next()) {
        QoreValue v = i.getValue();
        const QoreHashNode* h = v.getType() == NT_HASH ? v.get<const QoreHashNode>() : nullptr;
        if (!h || h->getKeyValue("text").getType() != NT_STRING) {
            xsink->raiseException("ORACLE-DEBUG-ERROR", "record %d is not a hash with a string \"text\" key",
                (int)i.index());
            return QoreValue();
        }
        records.push_back(OraDbgRecord{(sb4)h->getKeyValue("code").getAsBigInt(),
            QoreStringDataHelper(h->getKeyValue("text")).c_str()});
    }
    // the records are read as OCIErrorGet() reads them: copied into the buffer, cut to its size and terminated
    return ora_dbg_warning_events([&records] (ub4 ix, sb4* code, text* buf, ub4 size) -> sword {
        if (!ix || ix > records.size()) {
            return OCI_NO_DATA;
        }
        const OraDbgRecord& r = records[ix - 1];
        *code = r.code;
        size_t len = std::min(r.text.size(), (size_t)size - 1);
        memcpy(buf, r.text.c_str(), len);
        buf[len] = 0;
        return OCI_SUCCESS;
    }, ora_dbg_secrets(conn), xsink);
}

DLLLOCAL QoreValue ora_dbg_oci_client_warnings(const QoreListNode* args, RuntimeConfig& rc, ExceptionSink* xsink) {
    const QoreHashNode* conn = get_param_value(args, 0).get<const QoreHashNode>();
    QoreStringDataHelper input(get_param_value(args, 1));

    // an environment and an error handle of the Oracle client, without a connection
    QoreOracleEnvironment env;
    if (env.init()) {
        xsink->raiseException("ORACLE-DEBUG-ERROR", "cannot create an Oracle client environment");
        return QoreValue();
    }
    OCIError* errhp = nullptr;
    if (OCIHandleAlloc(*env, (dvoid**)&errhp, OCI_HTYPE_ERROR, 0, 0) != OCI_SUCCESS) {
        xsink->raiseException("ORACLE-DEBUG-ERROR", "cannot allocate an Oracle client error handle");
        return QoreValue();
    }
    ON_BLOCK_EXIT(OCIHandleFree, errhp, OCI_HTYPE_ERROR);

    // a real diagnostic record of the client, whose message repeats the input: "OCI-22062: invalid input string
    // [<input>]"
    OCINumber number;
    sword status = OCINumberFromText(errhp, (const oratext*)input.c_str(), (ub4)input.size(), (const oratext*)"9",
        1, nullptr, 0, &number);
    if (status != OCI_ERROR) {
        xsink->raiseException("ORACLE-DEBUG-ERROR", "the Oracle client accepted the input as a number (status %d)",
            (int)status);
        return QoreValue();
    }
    return ora_dbg_warning_events([errhp] (ub4 ix, sb4* code, text* buf, ub4 size) -> sword {
        return OCIErrorGet(errhp, ix, (text*)nullptr, code, buf, size, OCI_HTYPE_ERROR);
    }, ora_dbg_secrets(conn), xsink);
}
#endif
