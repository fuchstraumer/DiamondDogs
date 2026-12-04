"""Tests for cpu_store against a small cpu.db in uProf's schema (version 2), made by hand."""

import re
import sqlite3
import tempfile
import unittest
from pathlib import Path

try:
    from .cpu_store import WatchGroup, init_cpu_db, read_report_header, read_session, store_profile
except ImportError:
    from cpu_store import WatchGroup, init_cpu_db, read_report_header, read_session, store_profile

EVENT = "event#0x200000000e000"
PID = 100
OTHER_PID = 200

# Function ids: 1 main, 2 loom::Graph::Tick, 3 loom::WriteDescriptors, 4 vkUpdateDescriptorSets, 5 noise.
FUNCTIONS = [
    (1, 1, "main"),
    (2, 1, "loom::Graph::Tick(double)"),
    (3, 1, "loom::`anonymous namespace'::WriteDescriptors(int)"),
    (4, 2, "vkUpdateDescriptorSets"),
    (5, 1, "Noise3D(double)"),
]

# Call stacks: frames from the leaf's caller (depth 1) out to the root.
STACKS = {
    10: [3, 2, 1],      # leaf vkUpdateDescriptorSets <- WriteDescriptors <- Tick <- main
    11: [2, 1],         # leaf WriteDescriptors <- Tick <- main
    12: [1],            # leaf Noise3D <- main
    13: [99, 2, 1],     # leaf in the driver <- unnamed frame <- Tick <- main
}

# (thread, module, function, callsite, samples)
SAMPLES = [
    (1, 2, 4, 10, 6.0),
    (1, 1, 3, 11, 4.0),
    (2, 1, 5, 12, 8.0),
    (1, 3, 77, 13, 2.0),
]


def make_uprof_db(path: Path) -> None:
    conn = sqlite3.connect(str(path))
    conn.executescript(
        f"""
        CREATE TABLE UserInfo (dbVersion UINTEGER PRIMARY KEY);
        CREATE TABLE Module (id UINTEGER, path TEXT, isSystemModule BOOLEAN, is32Bit BOOLEAN, type INTEGER,
                             size UINTEGER, foundDebugInfo BOOLEAN, checksum UBIGINT, isGuestModule BOOLEAN);
        CREATE TABLE Function (id UBIGINT, moduleId UINTEGER, name TEXT, startOffset UINTEGER, size UINTEGER,
                               srcfileId UINTEGER);
        CREATE TABLE ProcessThread (id UBIGINT, processId UINTEGER, threadId UINTEGER, threadName TEXT);
        CREATE TABLE CallstackFrame (callstackId UBIGINT, processId UINTEGER, functionId UBIGINT, offset UBIGINT,
                                     depth UINTEGER);
        CREATE TABLE UnifiedSampleSeries (windowId UBIGINT, processId UINTEGER, threadId UINTEGER,
                                          moduleId UINTEGER, functionId UBIGINT, moduleRVA UINTEGER,
                                          coreId UINTEGER, callsiteId UBIGINT, cgNodeId UBIGINT,
                                          isResolved BOOLEAN, "{EVENT}" DOUBLE DEFAULT 0);
        INSERT INTO UserInfo VALUES (2);
        INSERT INTO Module VALUES (1, 'c:\\build\\app.exe', 0, 0, 1, 0, 1, 0, 0);
        INSERT INTO Module VALUES (2, 'c:\\windows\\system32\\vulkan-1.dll', 1, 0, 1, 0, 0, 0, 0);
        INSERT INTO Module VALUES (3, 'c:\\windows\\system32\\nvoglv64.dll', 1, 0, 1, 0, 0, 0, 0);
        INSERT INTO ProcessThread VALUES (1, {PID}, 1, 'Main');
        INSERT INTO ProcessThread VALUES (2, {PID}, 2, '');
        """
    )
    conn.executemany("INSERT INTO Function VALUES (?, ?, ?, 0, 0, 0);", FUNCTIONS)

    for callstack_id, frames in STACKS.items():
        for depth, function_id in enumerate(frames, 1):
            conn.execute(
                "INSERT INTO CallstackFrame VALUES (?, ?, ?, 0, ?);", (callstack_id, PID, function_id, depth)
            )

    for window, (thread, module, function, callsite, samples) in enumerate(SAMPLES):
        conn.execute(
            f'INSERT INTO UnifiedSampleSeries VALUES (?, ?, ?, ?, ?, 0, 0, ?, 0, 1, ?);',
            (window, PID, thread, module, function, callsite, samples),
        )

    # Another process with fewer samples: the reader must take the busiest one.
    conn.execute(
        f'INSERT INTO UnifiedSampleSeries VALUES (0, {OTHER_PID}, 9, 1, 5, 0, 0, 0, 0, 1, 3.0);'
    )
    conn.commit()
    conn.close()


GROUPS = [
    WatchGroup("loom.tick", re.compile(r"loom::.*\bTick\b"), None),
    WatchGroup("loom.write_descriptors", re.compile(r"loom::.*WriteDescriptors"), None),
    WatchGroup("vk.descriptor_calls", re.compile(r"vkUpdateDescriptorSets"), None),
    WatchGroup("driver.nvidia", None, re.compile(r"^nvoglv64\.dll$", re.IGNORECASE)),
]


class CpuStoreTest(unittest.TestCase):
    def setUp(self) -> None:
        self.temp = tempfile.TemporaryDirectory()
        self.folder = Path(self.temp.name)
        make_uprof_db(self.folder / "cpu.db")
        self.profile = read_session(self.folder / "cpu.db", GROUPS, None, 100, 2)

    def tearDown(self) -> None:
        self.temp.cleanup()

    def function(self, name: str):
        return next(f for f in self.profile.functions if f["function"] == name)

    def group(self, name: str):
        return next(g for g in self.profile.groups if g["group_name"] == name)

    def test_takes_the_busiest_process(self) -> None:
        self.assertEqual(self.profile.process_id, PID)
        self.assertEqual(self.profile.process_samples, 20.0)
        self.assertTrue(self.profile.has_call_stacks)

    def test_self_counts_the_leaf_and_inclusive_counts_the_stack(self) -> None:
        tick = self.function("loom::Graph::Tick(double)")
        self.assertEqual(tick["self_samples"], 0.0)
        self.assertEqual(tick["incl_samples"], 12.0)
        write = self.function("loom::`anonymous namespace'::WriteDescriptors(int)")
        self.assertEqual(write["self_samples"], 4.0)
        self.assertEqual(write["incl_samples"], 10.0)
        self.assertEqual(self.function("main")["incl_pct"], 100.0)

    def test_unnamed_functions_use_their_module(self) -> None:
        driver = self.function("[nvoglv64.dll]")
        self.assertEqual(driver["self_samples"], 2.0)
        self.assertEqual(self.function("[unresolved caller]")["incl_samples"], 2.0)

    def test_groups(self) -> None:
        self.assertEqual(self.group("loom.tick")["incl_samples"], 12.0)
        self.assertEqual(self.group("loom.write_descriptors")["self_samples"], 4.0)
        self.assertEqual(self.group("loom.write_descriptors")["incl_samples"], 10.0)
        self.assertEqual(self.group("vk.descriptor_calls")["self_samples"], 6.0)
        self.assertEqual(self.group("driver.nvidia")["self_samples"], 2.0)

    def test_milestones_and_timeline(self) -> None:
        # windowId is milliseconds; the rows are at 0, 1, 2 and 3 ms, and buckets are 2 ms wide
        self.assertEqual((self.profile.first_sample_ms, self.profile.last_sample_ms), (0, 3))
        self.assertEqual((self.group("loom.tick")["first_ms"], self.group("loom.tick")["last_ms"]), (0, 3))
        self.assertEqual((self.group("driver.nvidia")["first_ms"], self.group("driver.nvidia")["last_ms"]), (3, 3))
        timeline = {(p["bucket_start_ms"], p["group_name"]): p["samples"] for p in self.profile.timeline}
        self.assertEqual(timeline[(0, "_process")], 10.0)
        self.assertEqual(timeline[(2, "_process")], 10.0)
        self.assertEqual(timeline[(0, "loom.tick")], 10.0)
        self.assertEqual(timeline[(2, "loom.tick")], 2.0)
        self.assertNotIn((2, "vk.descriptor_calls"), timeline)

    def test_threads_and_modules(self) -> None:
        main_thread = next(t for t in self.profile.threads if t["thread_id"] == 1)
        self.assertEqual(main_thread["thread_name"], "Main")
        self.assertEqual(main_thread["samples"], 12.0)
        self.assertEqual(main_thread["top_function"], "vkUpdateDescriptorSets")
        modules = {m["module"]: m["self_samples"] for m in self.profile.modules}
        self.assertEqual(modules, {"app.exe": 12.0, "vulkan-1.dll": 6.0, "nvoglv64.dll": 2.0})

    def test_folded_stacks_run_root_to_leaf(self) -> None:
        key = "main;loom::Graph::Tick(double);loom::`anonymous namespace'::WriteDescriptors(int);vkUpdateDescriptorSets"
        self.assertEqual(self.profile.folded_stacks[key], 6.0)

    def test_store_derives_times(self) -> None:
        conn = init_cpu_db(self.folder / "ours.db")
        run_id = store_profile(conn, {"interval_ms": 1.0, "duration_s": 0.1, "work_units": 10}, self.profile)
        run = conn.execute("SELECT * FROM cpu_runs WHERE run_id = ?;", (run_id,)).fetchone()
        self.assertAlmostEqual(run["process_cpu_s"], 0.02)
        self.assertAlmostEqual(run["avg_busy_cores"], 0.2)
        self.assertAlmostEqual(run["cpu_ms_per_unit"], 2.0)
        tick = conn.execute(
            "SELECT ms_per_unit FROM cpu_groups WHERE run_id = ? AND group_name = 'loom.tick';", (run_id,)
        ).fetchone()
        self.assertAlmostEqual(tick[0], 1.2)
        conn.close()

    def test_report_header(self) -> None:
        csv = self.folder / "report.csv"
        csv.write_text(
            '"AMD uProf (Version:6.0.1520.0)"\nPERFORMANCE ANALYSIS REPORT\n'
            'Profile Duration:,"2.006 seconds"\nProfile Session Type:,"Time-based Sampling"\n',
            encoding="utf-8",
        )
        header = read_report_header(csv)
        self.assertEqual(header["uProf Version"], "6.0.1520.0")
        self.assertEqual(header["Profile Duration"], "2.006 seconds")
        self.assertEqual(header["Profile Session Type"], "Time-based Sampling")


if __name__ == "__main__":
    unittest.main()
