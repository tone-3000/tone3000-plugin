"""Regression tests for the stage profiler's CSV report."""
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path


def report(csv):
    with tempfile.TemporaryDirectory() as directory:
        path = Path(directory) / "recording.csv"
        path.write_text(csv, encoding="ascii")
        script = Path(__file__).with_name("profile-report.py")
        return subprocess.check_output([sys.executable, "-B", script, path], text=True)


class ProfileReportTest(unittest.TestCase):
    def test_sample_rate_change_splits_blocks_and_stages(self):
        # 64 frames at 48 and 96 kHz. Worker records can arrive out of order.
        output = report(
            "S,1,Chain,0,200000\n"
            "B,1,1333333,64,1333333\n"
            "B,2,900000,64,666666\n"
            "S,2,NamModel,-1,300000\n"
            "S,1,Chain,0,100000\n"
            "B,3,1000000,64,1333333\n"
            "S,3,Chain,0,500000\n"
        )
        fast, slow = output.strip().split("\n\n")
        self.assertIn("64 frames, deadline 666.7 us, 1 blocks, 1 misses (100.00%)", fast)
        self.assertIn("max 900.0", fast)
        self.assertEqual(fast.splitlines()[-1].split(), ["NamModel", "1", "300.0", "300.0", "300.0"])
        self.assertNotIn("Chain", fast)
        self.assertIn("64 frames, deadline 1333.3 us, 2 blocks, 0 misses (0.00%)", slow)
        self.assertIn("max 1333.3", slow)
        self.assertEqual(slow.splitlines()[-1].split(), ["Chain#0", "2", "400.0", "500.0", "500.0"])
        self.assertNotIn("NamModel", slow)

    def test_equal_deadlines_keep_different_frame_counts_separate(self):
        output = report("B,1,1000000,128,1333333\nB,2,800000,64,1333333\n")
        small, large = output.strip().split("\n\n")
        self.assertIn("64 frames, deadline 1333.3 us, 1 blocks", small)
        self.assertIn("128 frames, deadline 1333.3 us, 1 blocks", large)

    def test_group_before_rounding_deadlines_for_display(self):
        output = report("B,1,1333333,64,1333333\nB,2,1333333,64,1333332\n")
        self.assertEqual(output.count("64 frames, deadline 1333.3 us, 1 blocks"), 2)


if __name__ == "__main__":
    unittest.main()
