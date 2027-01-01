/* -*- mode: c++; indent-tabs-mode: nil -*- */
/*
    QorePreparedStatement.h

    Qore Programming Language

    Copyright (C) 2006 - 2026 Qore Technologies, s.r.o.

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

#ifndef _QOREPREPAREDSTATEMENT_H
#define _QOREPREPAREDSTATEMENT_H

#include <memory>

class QoreColumnarResult;

union ora_tmp_u {
   QoreString* tstr;    // temporary string to be deleted
   BinaryNode* bin;
};

#define OB_PH     0
#define OB_BIND   1

#define OBT_NONE  0
#define OBT_STR   1
#define OBT_BIN   2

struct ora_bind {
protected:
    DLLLOCAL void resetTmp() {
        if (tmp_type == OBT_NONE)
            return;

        switch (tmp_type) {
            case OBT_STR:
                assert(tmp.tstr);
                delete tmp.tstr;
                break;

            case OBT_BIN:
                assert(tmp.bin);
                tmp.bin->deref();
                break;

            default:
                assert(false);
        }

        tmp_type = OBT_NONE;
    }

public:
    unsigned char type;

    // placeholder: output name
    char* ph_name;          // name for output hash
    int ph_maxsize;         // maximum size, -1 = default for type
    char* ph_type;          // qore datatype for column

    unsigned char tmp_type;
    ora_tmp_u tmp;

    DLLLOCAL ora_bind() : type(OB_BIND), ph_name(0), ph_maxsize(0), ph_type(0), tmp_type(OBT_NONE) {
    }

    DLLLOCAL ora_bind(char* name, int size, const char* typ, unsigned char t = OB_PH)
        : type(t), ph_name(name),
            ph_maxsize(size), ph_type(typ ? strdup(typ) : 0), tmp_type(OBT_NONE) {
        assert(name);
    }

    DLLLOCAL ~ora_bind() {
        assert(!ph_name);
        assert(!ph_type);
        assert(tmp_type == OBT_NONE);
    }

#ifdef DEBUG
    DLLLOCAL void dbg() {
        printd(5, "ob: type: %d ph_name: %p (%s) ph_maxsize: %d ph_type: %p (%s) tmp_type: %d\n", (int)type, ph_name, ph_name ? ph_name : "n/a", ph_maxsize, ph_type, ph_type ? ph_type : "n/a", (int)tmp_type);
    }
#endif

    DLLLOCAL const char* getName() const {
        assert(ph_name);
        return ph_name;
    }

    DLLLOCAL void resetBind() {
        resetTmp();
    }

    DLLLOCAL void setMaxSize(int ms) {
        assert(type == OB_PH);
        ph_maxsize = ms;
    }

    DLLLOCAL void setType(const char* typ) {
        assert(type == OB_PH);
        if (ph_type)
            free(ph_type);
        ph_type = strdup(typ);
    }

    DLLLOCAL void resetPlaceholder(bool free_name = true) {
        assert(type == OB_PH);

        if (free_name && ph_name) {
            free(ph_name);
            ph_name = 0;
        }

        if (ph_type) {
            free(ph_type);
            ph_type = 0;
        }

        resetTmp();
    }

    DLLLOCAL void save(QoreString* nstr) {
        assert(tmp_type == OBT_NONE);
        tmp_type = OBT_STR;
        tmp.tstr = nstr;
    }

    DLLLOCAL void save(BinaryNode* tb) {
        assert(tmp_type == OBT_NONE);
        tmp_type = OBT_BIN;
        tmp.bin = tb;
    }

    DLLLOCAL bool isType(const char* t) const {
        assert(type == OB_PH);
        return !strcmp(ph_type, t);
    }

    DLLLOCAL bool isValue() const {
        return type == OB_BIND;
    }

    DLLLOCAL bool isPlaceholder() const {
        return type == OB_PH;
    }
};

class QorePreparedStatement;

class OraBindNode : public OraColumnValue {
protected:
    DLLLOCAL void resetPlaceholder(ExceptionSink* xsink, bool free_name = true);
    DLLLOCAL void resetValue(ExceptionSink* xsink);

    DLLLOCAL void clearPlaceholder(ExceptionSink* xsink);

    //! frees the Oracle bind of the node (buffers, descriptors, temporary LOBs), but not its value
    DLLLOCAL void freeBind(ExceptionSink* xsink);

    DLLLOCAL void setValue(QoreValue v, ExceptionSink* xsink) {
        value.discard(xsink);
        value = v.refSelf();
    }

    DLLLOCAL void setPlaceholderIntern(int size, const char* typ, ExceptionSink* xsink) {
        assert(!array);
        data.setMaxSize(size);
        data.setType(typ);
    }

    /*
    DLLLOCAL void setType(const char* typ) {
        data.setType(typ);
    }
    */

    DLLLOCAL void bindListValue(ExceptionSink* xsink, int pos, QoreValue v, bool in_only);

    DLLLOCAL void bindValue(ExceptionSink* xsink, int pos, QoreValue v, bool in_only = true);
    DLLLOCAL void bindPlaceholder(int pos, ExceptionSink* xsink);
    //! binds a binary placeholder (with its input value, if any) in an OCIRaw buffer
    DLLLOCAL void bindBinaryPlaceholder(int pos, ExceptionSink* xsink);
    DLLLOCAL int bindDate(int pos, ExceptionSink* xsink);

public:
    // value to be bound, if any
    QoreValue value;
    ora_bind data;
    OCILobLocator* strlob = nullptr;
    OCIBind* bndp = nullptr;

    bool lob_allocated = false;
    //! the service context of the session that made the temporary LOB (\a strlob)
    const OCISvcCtx* lob_svchp = nullptr;

    // Variable indicator is used as a holder for QoreOracleStatement::bindByPos() indp argument
    // which holds information about NULLs in the bound/placeholder-ed value. See:
    //
    // Pointer to an indicator variable or array. For all data types, this is a pointer to sb2 or an array of sb2s
    // The only exception is SQLT_NTY, when this pointer is ignored and the actual pointer to the indicator structure
    //or an array of indicator structures is initialized by OCIBindObject(). Ignored for dynamic binds.
    //
    // It prevents (for example) ORA-01405: fetched column value is NULL errors
    // when is the Type::Date bound to OUT argument of PL/SQL procedure.
    // See: OraBindNode::getValue() code.
    sb2 indicator = 0;
    dvoid* pIndicator;

    //! the output value read since the last execution (output values are read by copying them, except the statement
    //! handle of a result set, so a value read again must be this value); the statement of a \c "resultset"
    //! placeholder is not kept here: it belongs to the caller, and a second read raises an exception
    QoreValue output;
    //! true if the output value was read since the last execution
    bool output_read = false;
    //! true if reading the output value failed since the last execution (ex: a result set's statement handle was
    //! taken and fetching it failed): it is not read again until the next execution
    bool output_failed = false;
    //! the form of a result set in \a output: true = list of rows, false = hash of columns
    bool output_horizontal = false;
    //! the nested cursors of the result set in \a output, for converting it to the other form
    OraCursorShape output_shape;

    // for value nodes
    DLLLOCAL OraBindNode(QoreOracleStatement& stmt, QoreValue v) :
        OraColumnValue(stmt),
        value(v.refSelf()) {
        pIndicator = (dvoid*)&indicator;
    }

    // for placeholder nodes
    DLLLOCAL OraBindNode(QoreOracleStatement& stmt, char* name, int size, const char* typ, QoreValue v = QoreValue()) :
        OraColumnValue(stmt),
        value(v.refSelf()), data(name, size, typ) {
        pIndicator = (dvoid*)&indicator;
    }

    DLLLOCAL ~OraBindNode() {
        assert(!value);
        assert(!output_read);
    }

#ifdef DEBUG
    DLLLOCAL void dbg() {
        printd(5, "OBN: value: %s strlob: %p bndp: %p lob_allocated: %d indicator: %d\n", value.getTypeName(), strlob, bndp, lob_allocated, indicator);
        data.dbg();
    }
#endif

    DLLLOCAL bool isValue() const {
        return data.isValue();
    }

    DLLLOCAL bool isPlaceholder() const {
        return data.isPlaceholder();
    }

    // returns -1 = ERROR, 0 = OK
    DLLLOCAL int set(QoreValue v, ExceptionSink* xsink);
    DLLLOCAL void reset(ExceptionSink* xsink, bool free_name = true);
    DLLLOCAL void clear(ExceptionSink* xsink, bool free_name = true);

    DLLLOCAL void bind(int pos, ExceptionSink* xsink);

    //! returns the output value of the placeholder; a value that is read again is the same value
    /** @param horizontal the form of a result set: true = list of rows, false = hash of columns; a result set that is
        read again in the other form is converted, as its cursor can be fetched only once
        @param xsink Qore-language exceptions are raised here
    */
    DLLLOCAL QoreValue getValue(bool horizontal, ExceptionSink* xsink);

    //! releases the output value that was read since the last execution
    DLLLOCAL void clearOutput(ExceptionSink* xsink) {
        if (output_read) {
            output.discard(xsink);
            output = QoreValue();
            output_read = false;
            output_failed = false;
            output_shape.cursors.clear();
        }
    }

    //! returns true if the node is a result set placeholder whose statement handle was taken by a read output value
    DLLLOCAL bool needsHandle() const {
        return !array && dtype == SQLT_RSET && !buf.ptr && isPlaceholder();
    }

    DLLLOCAL int setupDateDescriptor(ExceptionSink* xsink);

    DLLLOCAL int setPlaceholder(QoreValue v, ExceptionSink* xsink);
};

typedef std::vector<OraBindNode*> node_list_t;

class QorePreparedStatement : public QoreOracleStatement {
protected:
    node_list_t node_list;
    QoreString* str = nullptr;
    OraResultSet* columns = nullptr;
    QoreListNode* args_copy = nullptr;
    bool hasOutput = false;
    bool defined = false;
    //! true while the last bind of the values failed: the statement is not executed until they are bound again
    /** set when a bind of the values starts or when binding a value node fails, cleared when all value nodes are set
        by bind() or bindValues()
    */
    bool values_bind_failed = false;
    //! true while the last bind of the placeholders failed: the statement is not executed until they are bound again
    /** set when a bind of the placeholders starts or when binding a placeholder node fails, cleared when all
        placeholder nodes are set by bind() or bindPlaceholders()
    */
    bool placeholders_bind_failed = false;

    //! true if the output values can be read: set by a successful execution, cleared by each bind and execution and
    //! when the statement is cleared or reset
    bool output_ready = false;

    //! returns true if the statement is not executed until it is bound again
    DLLLOCAL bool bindFailed() const {
        return values_bind_failed || placeholders_bind_failed;
    }

    DLLLOCAL void parseQuery(const QoreListNode* args, ExceptionSink* xsink);

    DLLLOCAL void add(OraBindNode* c) {
        node_list.push_back(c);
    }

    DLLLOCAL int bindOracle(ExceptionSink* xsink);

    DLLLOCAL void resetIntern(ExceptionSink* xsink);

public:
    //DLLLOCAL QorePreparedStatement(Datasource* ods, const QoreString* ostr, const QoreListNode* args, ExceptionSink* n_xsink, bool doBinding = true);

    DLLLOCAL QorePreparedStatement(Datasource* ods, OCIStmt* stmthp = nullptr,
            std::shared_ptr<uint64_t> n_counter = nullptr)
            : QoreOracleStatement(ods, stmthp, std::move(n_counter)) {
    }

    DLLLOCAL ~QorePreparedStatement() {
        assert(!str);
        assert(!stmthp);
        assert(!columns);
        assert(!args_copy);
        assert(node_list.empty());
    }

#ifdef DEBUG
    DLLLOCAL void dbg() {
        for (unsigned i = 0, end = node_list.size(); i < end; ++i) {
            node_list[i]->dbg();
        }
    }
#endif

    // this function is called when the DB connection is lost while executing SQL so that
    // the current state can be freed while the driver-specific context data is still present
    // reset the query but does not clear the SQL string or saved args
    DLLLOCAL void clear(ExceptionSink* xsink);

    //! returns true if a lost connection freed the statement handle and the new session has not prepared it
    /** The handles of all statements of the connection are freed with it (clear()); a statement that was not
        executed in the session (only prepared or bound) is prepared again before it is bound or executed
    */
    DLLLOCAL bool freedByLostConnection() const {
        return !stmthp && str;
    }

    // this function is called after the connection has been lost and reconnected to recreate the statement
    DLLLOCAL int rebindAbortedConnection(ExceptionSink* xsink) {
        assert(str);
        // prepare() takes a copy of the SQL string
        std::unique_ptr<QoreString> ns(str);
        str = nullptr;

        if (prepare(*ns, nullptr, false, xsink)) {
            // a handle that holds no prepared and bound statement is freed with the bind handles of its nodes, and
            // the SQL text and the values are kept, so that the next call prepares the statement again
            clear(xsink);
            if (!str) {
                str = ns.release();
            }
            return -1;
        }
        return 0;
    }

    // this function is called when the DB connection has been lost to free all the statement's data
    DLLLOCAL void reset(ExceptionSink* xsink);

    DLLLOCAL int prepare(const QoreString& sql, const QoreListNode* args, bool parse, ExceptionSink* xsink);

    DLLLOCAL OraBindNode* add(QoreValue v) {
        OraBindNode* c = new OraBindNode(*this, v);
        add(c);
        //printd(5, "QorePreparedStatement::add()\n");
        return c;
    }

    DLLLOCAL OraBindNode* add(char* name, int size = -1, const char* type = 0, QoreValue val = QoreValue()) {
        OraBindNode* c = new OraBindNode(*this, name, size, type, val);
        add(c);
        //printd(5, "QorePreparedStatement::add()\n");
        hasOutput = true;
        return c;
    }

    DLLLOCAL int execute(ExceptionSink* xsink, const char* who, int oci_flags = 0);

    //! executes the statement; sets in \a call if it can have committed although the answer was lost
    DLLLOCAL int executeIntern(ExceptionSink* xsink, const char* who, int oci_flags, OracleCommitCall& call);

    DLLLOCAL int bind(const QoreListNode* args, ExceptionSink* xsink);
    DLLLOCAL int bindPlaceholders(const QoreListNode* args, ExceptionSink* xsink);
    DLLLOCAL int bindValues(const QoreListNode* args, ExceptionSink* xsink);

    DLLLOCAL int exec(ExceptionSink* xsink);

    DLLLOCAL int execDescribe(ExceptionSink* xsink);

    DLLLOCAL int define(ExceptionSink* xsink);

    DLLLOCAL int affectedRows(ExceptionSink* xsink);

    DLLLOCAL QoreHashNode* getOutput(ExceptionSink* xsink) {
        return getOutputHash(false, xsink);
    }

    DLLLOCAL QoreHashNode* getOutputRows(ExceptionSink* xsink) {
        return getOutputHash(true, xsink);
    }

    DLLLOCAL QoreHashNode* fetchRow(ExceptionSink* xsink);
    DLLLOCAL QoreListNode* fetchRows(int rows, ExceptionSink* xsink);
    DLLLOCAL QoreHashNode* fetchColumns(int rows, ExceptionSink* xsink);
#ifdef QDBI_METHOD_STMT_FETCH_COLUMNAR
    DLLLOCAL QoreColumnarResult* fetchColumnar(int rows, ExceptionSink* xsink);
#endif

    DLLLOCAL QoreHashNode* describe(ExceptionSink* xsink);

    DLLLOCAL QoreValue execWithPrologue(ExceptionSink* xsink, bool rows, bool cols = false);
#ifdef QDBI_METHOD_SELECT_TYPED
    DLLLOCAL QoreValue execWithPrologueTyped(ExceptionSink* xsink, bool rows);
#endif
#ifdef QDBI_METHOD_SELECT_COLUMNAR
    DLLLOCAL QoreColumnarResult* execWithPrologueColumnar(ExceptionSink* xsink);
#endif

    DLLLOCAL QoreHashNode* selectRow(ExceptionSink* xsink);

    // rows = true means get a list of hashes, otherwise the default is a hash of lists
    DLLLOCAL QoreHashNode* getOutputHash(bool rows, ExceptionSink* xsink);
};

class QorePreparedStatementHelper : public QorePreparedStatement {
protected:
    ExceptionSink* xsink;

public:
    DLLLOCAL QorePreparedStatementHelper(Datasource* ds, ExceptionSink* n_xsink) : QorePreparedStatement(ds),
        xsink(n_xsink) {
    }

    DLLLOCAL ~QorePreparedStatementHelper() {
        reset(xsink);
    }
};

class AbstractDynamicArrayBindData {
protected:
    typedef std::vector<sb2> sb2_list_t;
    sb2_list_t ind_list;

    const QoreListNode* l;

public:
    DLLLOCAL AbstractDynamicArrayBindData(const QoreListNode* n_l) : l(n_l) {
    }

    DLLLOCAL virtual ~AbstractDynamicArrayBindData() {
    }

    DLLLOCAL int setupBind(OraBindNode& bn, int pos, bool in_only, ExceptionSink* xsink) {
        assert(!l || l->size());
        ind_list.resize(l ? l->size() : 1);

        return setupBindImpl(bn, pos, in_only, xsink);
    }

    DLLLOCAL virtual int setupBindImpl(OraBindNode& bn, int pos, bool in_only, ExceptionSink* xsink) = 0;

    DLLLOCAL void bindNoDataCallback(OCIBind* bindp, ub4 iter, void** bufpp, ub4* alenp, ub1* piecep, void** indp) {
        assert((ind_list.size() + 1) >= iter);
        *bufpp = (void*)0;
        *alenp = 0;
        *piecep = OCI_ONE_PIECE;
        ind_list[iter] = -1;
        *indp = (void*)&ind_list[iter];
        //printd(5, "AbstractDynamicArrayBindData::bindNoDataCallback() iter: %d alen: %d ind: %d\n", iter,
        //  alen_list[iter], ind_list[iter]);
    }

    DLLLOCAL void bindCallback(OCIBind* bindp, ub4 iter, void** bufpp, ub4* alenp, ub1* piecep, void** indp) {
        assert(!ind_list.empty());
        assert(!l || (ind_list.size() + 1) >= iter);
        *piecep = OCI_ONE_PIECE;
        *indp = (void*)&ind_list[l ? iter : 0];
        //printd(5, "AbstractDynamicArrayBindData::bindCallback() iter: %d alen: %d ind: %d\n", iter, alen_list[iter],
        //  ind_list[iter]);

        bindCallbackImpl(bindp, iter, bufpp, alenp);
    }

    DLLLOCAL virtual void bindCallbackImpl(OCIBind* bindp, ub4 iter, void** bufpp, ub4* alenp) = 0;

    DLLLOCAL int setupOutputBind(OraBindNode& bn, int pos, ExceptionSink* xsink) {
        ind_list.resize(bn.stmt.getArraySize());
        return setupOutputBindImpl(bn, pos, xsink);
    }

    DLLLOCAL virtual int setupOutputBindImpl(OraBindNode& bn, int pos, ExceptionSink* xsink) = 0;

    DLLLOCAL void bindPlaceholderCallback(OCIBind* bindp, ub4 iter, void** bufpp, ub4** alenp, ub1* piecep,
            void** indp, ub2** rcodepp) {
        *piecep = OCI_ONE_PIECE;
        *indp = (void*)&ind_list[iter];
        *rcodepp = 0;
        //printd(5, "AbstractDynamicArrayBindData::bindCallback() iter: %d alen: %d ind: %d\n", iter, alen_list[iter],
        //  ind_list[iter]);

        bindPlaceholderCallbackImpl(bindp, iter, bufpp, alenp);
    }

    DLLLOCAL virtual void bindPlaceholderCallbackImpl(OCIBind* bindp, ub4 iter, void** bufpp, ub4** alenp) = 0;

    DLLLOCAL AbstractQoreNode* getOutputValue(ExceptionSink* xsink, OraBindNode& bn, bool destructive) {
        return getOutputValueImpl(xsink, bn, destructive);
    }

    DLLLOCAL virtual AbstractQoreNode* getOutputValueImpl(ExceptionSink* xsink, OraBindNode& bn,
            bool destructive) = 0;

    DLLLOCAL int reset(ExceptionSink* xsink) {
        return resetImpl(xsink);
    }

    DLLLOCAL virtual int resetImpl(ExceptionSink* xsink) = 0;
};

#endif
