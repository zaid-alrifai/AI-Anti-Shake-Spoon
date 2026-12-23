"""Offline regression checks for sampling, prediction targets and model fitting."""
from pathlib import Path
from tempfile import TemporaryDirectory
import unittest

import numpy as np

import demo
import train


class PredictorTests(unittest.TestCase):
    def test_input_is_relative_to_latest_and_label_is_next_change(self):
        pitch = np.arange(14, dtype=float)
        features, targets = train.make_examples(pitch)
        self.assertEqual(features.shape, (4, 10))
        np.testing.assert_allclose(features[0], np.arange(-9, 1))
        np.testing.assert_allclose(targets, 1.0)
        moved, shifted = train.make_examples(pitch + 15)
        np.testing.assert_allclose(features, moved)
        np.testing.assert_allclose(targets, shifted)

    def test_resampling_fills_gap(self):
        with TemporaryDirectory() as folder:
            path = Path(folder) / "gap.csv"
            path.write_text("time_s,hand_pitch\n0,1\n0.2,5\n0.4,9\n", encoding="ascii")
            np.testing.assert_allclose(train.load_pitch(path), [1, 3, 5, 7])

    def test_short_sample_is_rejected(self):
        with TemporaryDirectory() as folder:
            path = Path(folder) / "short.csv"
            np.savetxt(path, demo.simulate(3), delimiter=",", comments="",
                       header="time_s,hand_pitch")
            with self.assertRaisesRegex(ValueError, "recording too short"):
                train.train(path, path.with_suffix(".joblib"))

    def test_demo_trains(self):
        error, baseline = demo.run()
        self.assertGreater(baseline, 0)
        self.assertGreaterEqual(error, 0)


if __name__ == "__main__":
    unittest.main()
