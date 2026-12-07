import importlib.util
from pathlib import Path
import struct
import tempfile
import unittest
import wave

spec = importlib.util.spec_from_file_location(
    "render_parity", Path(__file__).resolve().parents[1] / "qualify_autopitch_render_parity.py")
parity = importlib.util.module_from_spec(spec)
spec.loader.exec_module(parity)


class RenderParityTests(unittest.TestCase):
    def compare(self, left, right, rate=48000):
        with tempfile.TemporaryDirectory() as directory:
            files = [Path(directory) / "left.wav", Path(directory) / "right.wav"]
            for path, samples, sr in zip(files, (left, right), (48000, rate)):
                with wave.open(str(path), "wb") as output:
                    output.setnchannels(1)
                    output.setsampwidth(2)
                    output.setframerate(sr)
                    output.writeframes(struct.pack("<" + "h" * len(samples), *samples))
            return parity.compare(*files, -60)

    def test_identical_non_silent(self):
        result = self.compare([1000, -1000], [1000, -1000])
        self.assertTrue(result["passed"] and result["sampleIdentical"] and result["nonSilent"])
        self.assertIsNone(result["differenceRmsDbfs"])

    def test_quantization_tolerance(self):
        self.assertTrue(self.compare([1000, -1000], [1001, -999])["passed"])
        self.assertFalse(self.compare([1000, -1000], [-1000, 1000])["passed"])

    def test_layout_and_length_mismatch_fail(self):
        self.assertFalse(self.compare([1], [1], 44100)["passed"])
        self.assertFalse(self.compare([1], [1, 2])["passed"])
        self.assertFalse(self.compare([], [])["passed"])

    def test_silence_is_not_valid_render_evidence(self):
        self.assertFalse(self.compare([0, 0], [0, 0])["nonSilent"])


if __name__ == "__main__":
    unittest.main()
