"""Performance evidence must reject changed baselines and any audio difference."""
import importlib.util
import json
from pathlib import Path
import struct
import tempfile
import unittest

SPEC = importlib.util.spec_from_file_location("poly_performance", Path(__file__).resolve().parents[1] / "qualify_poly_performance.py")
perf = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(perf)


class PolyPerformanceTests(unittest.TestCase):
    def test_exact_audio_and_numerical_residual(self):
        with tempfile.TemporaryDirectory() as directory:
            a, b = Path(directory) / "a.raw", Path(directory) / "b.raw"
            a.write_bytes(struct.pack("<3f", 0, 0.25, -0.5)); b.write_bytes(a.read_bytes())
            self.assertTrue(perf.compare_audio(a, b)["bitExact"])
            b.write_bytes(struct.pack("<3f", 0, 0.5, -0.5))
            result = perf.compare_audio(a, b)
            self.assertFalse(result["bitExact"])
            self.assertEqual(result["firstUnequal"], 1)
            self.assertEqual(result["unequalSamples"], 1)
            self.assertEqual(result["maxAbs"], 0.25)
            self.assertAlmostEqual(result["rms"], (0.25 ** 2 / 3) ** 0.5)

    def test_different_signed_zero_is_not_bit_exact_and_lengths_must_match(self):
        with tempfile.TemporaryDirectory() as directory:
            a, b = Path(directory) / "a.raw", Path(directory) / "b.raw"
            a.write_bytes(struct.pack("<f", 0.0)); b.write_bytes(struct.pack("<f", -0.0))
            result = perf.compare_audio(a, b)
            self.assertFalse(result["bitExact"])
            self.assertEqual(result["maxAbs"], 0)
            b.write_bytes(b.read_bytes() * 2)
            self.assertFalse(perf.compare_audio(a, b)["bitExact"])

    def test_manifest_rejects_wrong_candidate_changed_or_extra_bundle_files(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory); bundle = root / "AU/POLY.component"
            bundle.mkdir(parents=True); binary = bundle / "binary"; binary.write_bytes(b"original")
            manifest = {"candidate": "20261126.1", "files": {
                "AU/POLY.component/" + k: v for k, v in perf.inventory(bundle).items()}}
            path = root / "manifest.json"; path.write_text(json.dumps(manifest))
            perf.validate_baseline(root)
            binary.write_bytes(b"changed")
            with self.assertRaises(ValueError): perf.validate_baseline(root)
            binary.write_bytes(b"original"); (bundle / "extra").write_text("extra")
            with self.assertRaises(ValueError): perf.validate_baseline(root)
            (bundle / "extra").unlink(); manifest["candidate"] = "20261126.2"
            path.write_text(json.dumps(manifest))
            with self.assertRaises(ValueError): perf.validate_baseline(root)

    def test_full_matrix_covers_rates_small_buffers_profiles_and_irregular_stereo(self):
        rows = perf.configurations("full")
        self.assertEqual(len(rows), len(set(rows)))
        for rate in (44100, 48000, 96000):
            for profile in ("default", "full", "automation", "harmony"):
                for auto in (0, 1):
                    for block in (0, 64, 128):
                        self.assertIn((rate, block, 2, profile, auto), rows)
            for channel in (1, 2):
                self.assertIn((rate, 64, channel, "full", 1), rows)

    def test_performance_matrix_scopes_active_poly_fixed_buffers_explicitly(self):
        rows = perf.configurations("performance")
        self.assertEqual(len(rows), 48)
        self.assertTrue(all(row[1] in (64, 128) and row[3] in ("default", "full") for row in rows))
        restricted = perf.configurations("performance", [44100, 48000])
        self.assertEqual(len(restricted), 32)
        self.assertEqual({row[0] for row in restricted}, {44100, 48000})


if __name__ == "__main__": unittest.main()
