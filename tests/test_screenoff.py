"""Host tests of the pure parts of tools/devtest/screenoff.py.

    python tests/test_screenoff.py
"""
import io
import os
import sys
import unittest
import wave

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "tools", "devtest"))
import screenoff  # noqa: E402


class Search(unittest.TestCase):
    def run_search(self, min_khz, min_cores, start_khz, start_cores):
        return screenoff.search(lambda k, c: k >= min_khz and c >= min_cores, start_khz, start_cores)

    def test_goes_down_then_drops_cores(self):
        self.assertEqual(self.run_search(816000, 3, 1416000, 4), (816000, 3))

    def test_goes_up_when_the_table_is_too_low(self):
        self.assertEqual(self.run_search(1200000, 2, 816000, 2), (1200000, 2))

    def test_stops_at_the_floors(self):
        self.assertEqual(self.run_search(0, 0, 600000, 4), (408000, 2))

    def test_nothing_passes(self):
        self.assertIsNone(self.run_search(3000000, 2, 2000000, 4))


class Parts(unittest.TestCase):
    def test_underrun_count(self):
        log = "[ 1 s] underruns=0  late_callbacks=2\n[ 2 s] underruns=3  late_callbacks=0\n"
        self.assertEqual(screenoff.underruns(log), 3)

    def test_tone(self):
        with wave.open(io.BytesIO(screenoff.tone(192000, 24, 1))) as w:
            self.assertEqual((w.getframerate(), w.getsampwidth(), w.getnframes()), (192000, 3, 192000))


if __name__ == "__main__":
    unittest.main()
