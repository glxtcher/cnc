"""The golden regression run (tests/golden/run.py) as a unit test: thousands
of read-only commands over tests/golden/fixtures must print exactly
tests/golden/expected.txt.  After a change that is meant, look at the diff
(python3 tests/golden/run.py) and then: python3 tests/golden/run.py --update"""
import difflib
import importlib.util
import os
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
spec = importlib.util.spec_from_file_location("golden_run", os.path.join(HERE, "golden", "run.py"))
golden_run = importlib.util.module_from_spec(spec)
spec.loader.exec_module(golden_run)


class Golden(unittest.TestCase):
    def test_same_output(self):
        with open(os.path.join(HERE, "golden", "expected.txt"), newline="") as f:
            want = f.read()
        got = golden_run.golden()
        if got != want:
            diff = "".join(list(difflib.unified_diff(
                want.splitlines(True), got.splitlines(True), "expected.txt", "this run"))[:200])
            self.fail("golden output differs (python3 tests/golden/run.py shows all; "
                      "--update accepts it):\n" + diff)


if __name__ == "__main__":
    unittest.main()
