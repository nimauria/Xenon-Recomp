#!/usr/bin/env python3
"""tools/development/build_accountability.py: a test program counts as
registered when CTest runs it, whatever the entries are called."""
from __future__ import annotations

import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "development"))
import build_accountability as audit  # noqa: E402

LISTING = """# CMake generated Testfile
add_test([=[per_case_tests_drop]=] "/build/tests/per_case_tests" "drop")
add_test([=[per_case_tests_wait]=] "/build/tests/per_case_tests" "wait")
if(CTEST_CONFIGURATION_TYPE MATCHES "^([Rr]elease)$")
  add_test(renamed "C:/build/tests/Release/windows_tests.exe")
endif()
add_test([=[script]=] "/usr/bin/python3" "check.py" "/build/tools/helper_tool")
"""


class RegisteredProgramTests(unittest.TestCase):
    def setUp(self) -> None:
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        listing = Path(temp.name) / "tests" / "CTestTestfile.cmake"
        listing.parent.mkdir()
        listing.write_text(LISTING, encoding="utf-8")
        self.programs = audit.ctest_programs(Path(temp.name))

    def test_programs_are_read_from_ctest_files(self) -> None:
        self.assertEqual(self.programs, {"per_case_tests", "windows_tests", "python3"})

    def test_a_target_run_under_other_names_is_registered(self) -> None:
        targets = {
            "per_case_tests": {"nameOnDisk": "per_case_tests"},
            "windows": {"nameOnDisk": "windows_tests.exe"},
            "helper_tool": {"nameOnDisk": "helper_tool"},
            "forgotten_tests": {"nameOnDisk": "forgotten_tests"},
        }
        registered = {"per_case_tests_drop", "per_case_tests_wait", "renamed", "script"}
        run = lambda name: audit.runs_as_test({name}, targets, registered, self.programs)
        self.assertTrue(run("per_case_tests"))
        self.assertTrue(run("windows"))
        # Passed to a test as an argument is not being run by it.
        self.assertFalse(run("helper_tool"))
        self.assertFalse(run("forgotten_tests"))


if __name__ == "__main__":
    unittest.main()
