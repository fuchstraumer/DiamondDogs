"""Tests for vtune_hw against two small hw-events reports in VTune's CSV format, made by hand."""

import tempfile
import unittest
from pathlib import Path

try:
    from .cpu_store import init_cpu_db
    from .vtune_hw import CYCLES, INSTRUCTIONS, load_table, read_event_report, ratio, store_reports, total_of
except ImportError:
    from cpu_store import init_cpu_db
    from vtune_hw import CYCLES, INSTRUCTIONS, load_table, read_event_report, ratio, store_reports, total_of

COUNTS = f"Hardware Event Count:{INSTRUCTIONS}\tHardware Event Count:{CYCLES}"
FUNCTION_REPORT = (
    f"Function\t{COUNTS}\tModule\tFunction (Full)\tSource File\tStart Address\n"
    "Flood\t400\t200\ta.exe\tFlood(int, int)\tFlood.cpp\t0x10\n"
    "Flood\t100\t50\ta.exe\tFlood(float)\tFlood.cpp\t0x20\n"
    "Idle\t0\t0\ta.exe\tIdle\tIdle.cpp\t0x30\n"
    "Reference\t90\t10\ta.exe\tReference\tRef.cpp\t0x40\n"
)
LINE_REPORT = (
    f"Source File\tSource Line\t{COUNTS}\n"
    "Flood.cpp\t12\t300\t150\n"
    "[Unknown]\t[Unknown]\t5\t5\n"
)


class VtuneHwTest(unittest.TestCase):
    def setUp(self) -> None:
        self.folder = tempfile.TemporaryDirectory()
        path = Path(self.folder.name)
        (path / "ev_fn.csv").write_text(FUNCTION_REPORT, encoding="utf-8")
        (path / "ev_line.csv").write_text(LINE_REPORT, encoding="utf-8")
        self.conn = init_cpu_db(path / "test.db")
        self.run_id = store_reports(self.conn, path, {"label": "test"})

    def tearDown(self) -> None:
        self.conn.close()
        self.folder.cleanup()

    def test_equal_names_add_up_and_zero_counts_are_dropped(self) -> None:
        table = load_table(self.conn, self.run_id, "function", None)
        self.assertEqual(set(table), {"Flood", "Reference"})
        self.assertEqual(table["Flood"], {INSTRUCTIONS: 500.0, CYCLES: 250.0})
        self.assertEqual(ratio(table["Flood"], INSTRUCTIONS, CYCLES, 1.0), 2.0)

    def test_exclude_leaves_the_total(self) -> None:
        table = load_table(self.conn, self.run_id, "function", "Ref")
        self.assertEqual(total_of(table)[CYCLES], 250.0)

    def test_lines_keep_their_number(self) -> None:
        table = load_table(self.conn, self.run_id, "line", None)
        self.assertEqual(set(table), {"Flood.cpp:12", "[Unknown]:None"})

    def test_a_report_of_another_kind_is_refused(self) -> None:
        path = Path(self.folder.name) / "hotspots.csv"
        path.write_text("Function\tCPU Time\nFlood\t1.0\n", encoding="utf-8")

        with self.assertRaises(ValueError):
            read_event_report(path, "function")


if __name__ == "__main__":
    unittest.main()
