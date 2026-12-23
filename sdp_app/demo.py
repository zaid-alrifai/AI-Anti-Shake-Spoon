"""Try the pitch predictor on generated motion without a spoon or BLE adapter."""
from pathlib import Path
from tempfile import TemporaryDirectory

import numpy as np

import train


def simulate(seconds=60):
    """A frequency-modulated bench-like motion, not patient or device data."""
    rng = np.random.default_rng(42)
    t = np.arange(0.0, seconds, train.DT)
    phase = 2 * np.pi * 2.8 * t + 0.5 * np.sin(2 * np.pi * 0.34 * t)
    amplitude = 12 + 3 * np.cos(2 * np.pi * 0.13 * t)
    pitch = amplitude * np.sin(phase) + rng.normal(0, 0.7, len(t))
    return np.column_stack((t, pitch))


def run():
    with TemporaryDirectory() as directory:
        csv_path = Path(directory) / "synthetic.csv"
        model_path = Path(directory) / "demo.joblib"
        np.savetxt(csv_path, simulate(), delimiter=",", header="time_s,hand_pitch",
                   comments="", fmt="%.6f")
        error, baseline = train.train(csv_path, model_path)
        if not np.isfinite([error, baseline]).all() or not model_path.is_file():
            raise RuntimeError("Training did not produce valid metrics and a model.")
        print("Synthetic motion | 100 ms ahead | test RMSE in degrees")
        print(f"Neural network: {error:.2f}   Hold last value: {baseline:.2f}")
        print("This checks the prediction pipeline only. No motor response is simulated.")
        return error, baseline


if __name__ == "__main__":
    run()
