"""Test disconnect after a failed OCI rollback on a disposable Oracle schema.

Requires Linux, the Instant Client SDK, a compiler and QORE_DB_CONNSTR_ORACLE.
Only the child process running this test substitutes the rollback call.
Copyright (C) 2026 Qore Technologies, s.r.o.
"""

import os
from pathlib import Path
import secrets
import subprocess
import sys
import tempfile
import unittest


@unittest.skipUnless(sys.platform.startswith("linux") and os.getenv("QORE_DB_CONNSTR_ORACLE"),
                     "requires Linux and an Oracle test database")
class FailedRollbackTest(unittest.TestCase):
    def test_disconnect(self):
        with tempfile.TemporaryDirectory(prefix="oracle-rollback-") as directory:
            shim = Path(directory) / "rollback.so"
            includes = os.getenv("ORACLE_INCLUDES") or str(Path(os.getenv("ORACLE_HOME", "")) / "sdk/include")
            subprocess.run([os.getenv("CC", "cc"), "-shared", "-fPIC", "-I" + includes, "-x", "c",
                            "-", "-o", str(shim)], input="""
#include <oci.h>
sword OCITransRollback(OCISvcCtx *svc, OCIError *err, ub4 flags) {
    return OCI_INVALID_HANDLE;
}
""", text=True, check=True, timeout=30)
            worker = Path(__file__).with_name("failed-rollback.q")
            env = dict(os.environ, LD_PRELOAD=str(shim))
            result = subprocess.run([os.getenv("QORE_BIN", "qore"), str(worker), "q_rb_" + secrets.token_hex(8)],
                                    env=env, capture_output=True, text=True, timeout=90)
            self.assertEqual(result.returncode, 0, result.stdout)
            self.assertEqual(result.stdout.strip(), "OK")


if __name__ == "__main__":
    unittest.main()
