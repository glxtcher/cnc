"""The example pages (examples/*.md) are built from examples/src/ by running
every command on them; this fails when a page no longer shows what confctl
prints.  After a change that is meant: python3 examples/build.py"""
import os
import shutil
import subprocess
import sys
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


@unittest.skipUnless(shutil.which("bash") and shutil.which("jq"), "needs bash and jq")
class Examples(unittest.TestCase):
    def test_pages_are_up_to_date(self):
        p = subprocess.run([sys.executable, os.path.join(ROOT, "examples", "build.py"), "--check"],
                           capture_output=True, text=True)
        self.assertEqual(p.returncode, 0, p.stdout + p.stderr)


if __name__ == "__main__":
    unittest.main()
