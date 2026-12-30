// Preload shim for test/oracle-cancel-callback.qtest: deterministically triggers a sandbox interrupt at an exact
// point in an Oracle call without sleeps.
//
// Environment variables:
//   W_FIFO     - named pipe; shim writes "x\n" when the target point is reached
//   W_ACK_FIFO - named pipe; shim reads one line so it resumes only after requestInterrupt() has run
//   W_ARM      - path to a marker file; shim does nothing until it exists
//   W_MODE     - "piece": before the registerCancelCallback() following OCI_FIRST_PIECE of OCILobWrite2()
//                "before": before registerCancelCallback() of the armed call
//                "commit": inside OCITransCommit() before calling the real OCI function
//                "bulk_finish": inside OCIDirPathFinish() before calling the real OCI function
//                "sql_commit": inside OCIStmtExecute() before calling the real OCI function
//   W_BREAK_FILE - optional path; created if OCIBreak() is called while W_ARM exists
#include <dlfcn.h>
#include <fcntl.h>
#include <functional>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static bool piece_seen = false;
static bool done = false;

static void trigger_interrupt() {
    done = true;
    const char* fifo = getenv("W_FIFO");
    const char* ack_fifo = getenv("W_ACK_FIFO");
    if (fifo) {
        int fd = open(fifo, O_WRONLY);
        if (fd >= 0) {
            if (write(fd, "x\n", 2) < 0) {}
            close(fd);
        }
    }
    if (ack_fifo) {
        int fd = open(ack_fifo, O_RDONLY);
        if (fd >= 0) {
            char buf[16];
            if (read(fd, buf, sizeof(buf)) < 0) {}
            close(fd);
        }
    }
}

extern "C" int OCIBreak(void* hndlp, void* errhp) {
    using fn_t = int (*)(void*, void*);
    static fn_t real = reinterpret_cast<fn_t>(dlsym(RTLD_NEXT, "OCIBreak"));
    const char* break_file = getenv("W_BREAK_FILE");
    const char* arm = getenv("W_ARM");
    if (break_file && arm && !access(arm, F_OK)) {
        int fd = open(break_file, O_CREAT | O_WRONLY | O_TRUNC, 0600);
        if (fd >= 0) {
            if (write(fd, "break\n", 6) < 0) {}
            close(fd);
        }
    }
    return real(hndlp, errhp);
}

extern "C" int OCITransCommit(void* svchp, void* errhp, unsigned int flags) {
    using fn_t = int (*)(void*, void*, unsigned int);
    static fn_t real = reinterpret_cast<fn_t>(dlsym(RTLD_NEXT, "OCITransCommit"));
    const char* mode = getenv("W_MODE");
    const char* arm = getenv("W_ARM");
    if (!done && mode && arm && !strcmp(mode, "commit") && !access(arm, F_OK)) {
        trigger_interrupt();
    }
    return real(svchp, errhp, flags);
}

extern "C" int OCIDirPathFinish(void* dpctx, void* errhp) {
    using fn_t = int (*)(void*, void*);
    static fn_t real = reinterpret_cast<fn_t>(dlsym(RTLD_NEXT, "OCIDirPathFinish"));
    const char* mode = getenv("W_MODE");
    const char* arm = getenv("W_ARM");
    if (!done && mode && arm && !strcmp(mode, "bulk_finish") && !access(arm, F_OK)) {
        trigger_interrupt();
    }
    return real(dpctx, errhp);
}

extern "C" int OCIStmtExecute(void* svchp, void* stmtp, void* errhp, unsigned int iters, unsigned int rowoff,
        const void* snap_in, void* snap_out, unsigned int mode_flags) {
    using fn_t = int (*)(void*, void*, void*, unsigned int, unsigned int, const void*, void*, unsigned int);
    static fn_t real = reinterpret_cast<fn_t>(dlsym(RTLD_NEXT, "OCIStmtExecute"));
    const char* mode = getenv("W_MODE");
    const char* arm = getenv("W_ARM");
    if (!done && mode && arm && !strcmp(mode, "sql_commit") && !access(arm, F_OK)) {
        trigger_interrupt();
    }
    return real(svchp, stmtp, errhp, iters, rowoff, snap_in, snap_out, mode_flags);
}

extern "C" int OCILobWrite2(void* a, void* b, void* c, void* d, void* e, unsigned char f, void* g,
        unsigned long h, unsigned char piece, void* i, void* j, unsigned short k, unsigned char l) {
    using fn_t = int (*)(void*, void*, void*, void*, void*, unsigned char, void*, unsigned long,
        unsigned char, void*, void*, unsigned short, unsigned char);
    static fn_t real = reinterpret_cast<fn_t>(dlsym(RTLD_NEXT, "OCILobWrite2"));
    int rc = real(a, b, c, d, e, f, g, h, piece, i, j, k, l);
    if (piece == 1) { // OCI_FIRST_PIECE
        piece_seen = true;
    }
    return rc;
}

extern "C" void _ZN18QoreSandboxManager22registerCancelCallbackEPvSt8functionIFbvEE(
        void* self, void* ctx, std::function<bool()>* cb) {
    using fn_t = void (*)(void*, void*, std::function<bool()>*);
    static fn_t real = reinterpret_cast<fn_t>(
        dlsym(RTLD_NEXT, "_ZN18QoreSandboxManager22registerCancelCallbackEPvSt8functionIFbvEE"));
    const char* mode = getenv("W_MODE");
    const char* arm = getenv("W_ARM");
    bool armed = !done && mode && arm && !access(arm, F_OK);
    if (armed && !strcmp(mode, "before")) {
        trigger_interrupt();
    } else if (armed && !strcmp(mode, "piece") && piece_seen) {
        trigger_interrupt();
    }
    real(self, ctx, cb);
}
