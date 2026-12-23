"""Trains the tremor model: last 1 s of handle pitch -> change in pitch 100 ms later."""
import numpy as np
from joblib import dump
from sklearn.neural_network import MLPRegressor
from sklearn.pipeline import make_pipeline
from sklearn.preprocessing import StandardScaler

WINDOW = 10   # input samples (1 s at 10 Hz)
DT = 0.1      # 10 Hz grid, so one step ahead = 100 ms


def load_pitch(csv_path):
    """Handle pitch resampled onto an even 10 Hz grid (BLE gives ~8.6 Hz with gaps)."""
    data = np.genfromtxt(csv_path, delimiter=",", names=True)
    t, pitch = data["time_s"], data["hand_pitch"]
    return np.interp(np.arange(t[0], t[-1], DT), t, pitch)


def make_examples(pitch):
    """X: last WINDOW values relative to the newest one. y: change at the next step."""
    windows = np.array([pitch[i - WINDOW:i] for i in range(WINDOW, len(pitch))])
    last = windows[:, -1]
    return windows - last[:, None], pitch[WINDOW:] - last


def train(csv_path, model_path):
    X, y = make_examples(load_pitch(csv_path))
    if len(y) < 50:
        raise ValueError("recording too short")

    split = int(len(y) * 0.8)   # first 80% to train, last 20% to test (time order kept)
    model = make_pipeline(StandardScaler(),
                          MLPRegressor(hidden_layer_sizes=(32, 32), max_iter=2000, random_state=0))
    model.fit(X[:split], y[:split])

    rms = lambda e: float(np.sqrt(np.mean(e ** 2)))
    error = rms(model.predict(X[split:]) - y[split:])
    no_ai_error = rms(y[split:])   # error if we assume the pitch doesn't change

    dump({"model": model, "window": WINDOW}, model_path)
    return error, no_ai_error
