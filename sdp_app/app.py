import collections
import csv
import threading
import time
from datetime import datetime
import tkinter as tk
from pathlib import Path
from tkinter import ttk

import numpy as np
from joblib import load
import matplotlib
matplotlib.use("TkAgg")
from matplotlib.backends.backend_tkagg import FigureCanvasTkAgg
from matplotlib.figure import Figure

import train
from ble import SpoonBLE

APP_DIR = Path(__file__).parent
REC_DIR = APP_DIR / "recordings"
MODEL_DIR = APP_DIR / "models"

WINDOW_S = 10          # seconds of history shown in the graphs
RATE_HZ = 10           # telemetry rate from the Pico
N = WINDOW_S * RATE_HZ
REC_SECONDS = 60       # length of one recording
HAND_COLOR = "#2F5D8A"
SPOON_COLOR = "#C0504D"


class SpoonApp:
    def __init__(self, root):
        self.root = root
        root.title("SDP Spoon")

        self.rec_file = None   # open CSV while recording, else None
        self.ai = None         # loaded model while in AI mode, else None
        self.history = collections.deque(maxlen=30)   # (time, hand pitch) for the AI input

        # Rolling buffers for the graphs (filled later from BLE telemetry)
        self.buf = {k: collections.deque([0.0] * N, maxlen=N)
                    for k in ("hand_pitch", "spoon_pitch", "hand_roll", "spoon_roll")}

        # --- Top bar: connection and status ---
        top = ttk.Frame(root, padding=8)
        top.pack(fill="x")
        self.connect_btn = ttk.Button(top, text="Connect", command=self.on_connect)
        self.connect_btn.pack(side="left")
        self.status_var = tk.StringVar(value="Disconnected")
        ttk.Label(top, textvariable=self.status_var, width=18).pack(side="left", padx=10)
        self.battery_var = tk.StringVar(value="Battery: -- V")
        ttk.Label(top, textvariable=self.battery_var).pack(side="right")

        # --- Row 1: mode, recording, performance ---
        row1 = ttk.Frame(root, padding=(8, 0, 8, 6))
        row1.pack(fill="x")

        mode_box = ttk.LabelFrame(row1, text="Mode", padding=6)
        mode_box.pack(side="left")
        self.mode_var = tk.IntVar(value=1)
        ttk.Radiobutton(mode_box, text="Normal", variable=self.mode_var, value=1,
                        command=self.on_mode).pack(side="left", padx=4)
        ttk.Radiobutton(mode_box, text="AI", variable=self.mode_var, value=2,
                        command=self.on_mode).pack(side="left", padx=4)

        rec_box = ttk.LabelFrame(row1, text="Recording", padding=6)
        rec_box.pack(side="left", padx=10)
        self.rec_btn = ttk.Button(rec_box, text="Start recording", command=self.on_record)
        self.rec_btn.pack(side="left")
        self.rec_var = tk.StringVar(value="")
        ttk.Label(rec_box, textvariable=self.rec_var, width=16).pack(side="left", padx=6)

        perf_box = ttk.LabelFrame(row1, text="Performance", padding=6)
        perf_box.pack(side="right")
        self.reduction_var = tk.StringVar(value="Pitch reduction: -- %")
        ttk.Label(perf_box, textvariable=self.reduction_var).pack()

        # --- Row 2: AI model (train from a recording, choose the model to use) ---
        ai_box = ttk.LabelFrame(root, text="AI model", padding=6)
        ai_box.pack(fill="x", padx=8, pady=(0, 6))

        ttk.Label(ai_box, text="Train on:").grid(row=0, column=0, sticky="w")
        self.train_rec_var = tk.StringVar()
        self.train_rec_combo = ttk.Combobox(ai_box, textvariable=self.train_rec_var, width=32,
                                            state="readonly", postcommand=self.refresh_recordings)
        self.train_rec_combo.grid(row=0, column=1, padx=6, pady=2)
        self.train_btn = ttk.Button(ai_box, text="Train model", command=self.on_train)
        self.train_btn.grid(row=0, column=2, padx=6)
        self.train_var = tk.StringVar(value="")
        ttk.Label(ai_box, textvariable=self.train_var, width=30).grid(row=0, column=3, sticky="w")

        ttk.Label(ai_box, text="Use model:").grid(row=1, column=0, sticky="w")
        self.model_var = tk.StringVar()
        self.model_combo = ttk.Combobox(ai_box, textvariable=self.model_var, width=32,
                                        state="readonly", postcommand=self.refresh_models)
        self.model_combo.grid(row=1, column=1, padx=6, pady=2)
        self.model_combo.bind("<<ComboboxSelected>>", lambda _: self.on_mode())

        # --- Wave visualizer: pitch on top, roll below; hand and spoon on the same axes ---
        fig = Figure(figsize=(8, 5), dpi=100)
        self.ax_pitch = fig.add_subplot(2, 1, 1)
        self.ax_roll = fig.add_subplot(2, 1, 2, sharex=self.ax_pitch)
        t = [i / RATE_HZ - WINDOW_S for i in range(N)]
        self.lines = {
            "hand_pitch": self.ax_pitch.plot(t, list(self.buf["hand_pitch"]), color=HAND_COLOR, label="Handle")[0],
            "spoon_pitch": self.ax_pitch.plot(t, list(self.buf["spoon_pitch"]), color=SPOON_COLOR, label="Spoon head")[0],
            "hand_roll": self.ax_roll.plot(t, list(self.buf["hand_roll"]), color=HAND_COLOR, label="Handle")[0],
            "spoon_roll": self.ax_roll.plot(t, list(self.buf["spoon_roll"]), color=SPOON_COLOR, label="Spoon head")[0],
        }
        self.ax_pitch.set_title("Pitch")
        self.ax_roll.set_title("Roll")
        for ax in (self.ax_pitch, self.ax_roll):
            ax.set_ylabel("Angle (°)")
            ax.set_ylim(-30, 30)
            ax.grid(True, alpha=0.3)
            ax.legend(loc="upper left", fontsize=8)
        self.ax_roll.set_xlabel("Time (s)")
        fig.tight_layout()
        self.canvas = FigureCanvasTkAgg(fig, master=root)
        self.canvas.get_tk_widget().pack(fill="both", expand=True, padx=8, pady=(0, 8))

        self.ble = SpoonBLE(on_telemetry=self._from_ble_telemetry, on_status=self._from_ble_status)
        root.protocol("WM_DELETE_WINDOW", self.on_close)

        self.refresh_graphs()

    # --- BLE callbacks run on the BLE thread: hand them to tkinter ---
    def _from_ble_telemetry(self, data):
        ai = self.ai
        if ai and not self.rec_file:
            self.send_prediction(ai, data["hand_pitch"])   # right away, not behind the graph redraw
        self.root.after(0, self.on_telemetry, data)

    def _from_ble_status(self, text):
        self.root.after(0, self.on_status, text)

    def on_status(self, text):
        self.status_var.set(text)
        self.connect_btn.config(text="Disconnect" if self.ble.connected else "Connect")
        if not self.ble.connected:
            if self.rec_file:
                self.stop_recording()
            self.mode_var.set(1)   # the Pico falls back to Normal on disconnect
            self.ai = None

    def on_telemetry(self, d):
        self.battery_var.set(f"Battery: {d['battery_v']:.2f} V")
        self.add_sample(d["hand_pitch"], d["spoon_pitch"], d["hand_roll"], d["spoon_roll"])
        self.update_reduction()
        if self.rec_file:
            self.write_sample(d)

    def update_reduction(self):
        # Reduction (%) = (1 - RMS spoon-head pitch / RMS handle pitch) x 100, over the graph window
        rms = lambda q: (sum(v * v for v in q) / len(q)) ** 0.5
        hand = rms(self.buf["hand_pitch"])
        if hand > 0.01:
            self.reduction_var.set(f"Pitch reduction: {(1 - rms(self.buf['spoon_pitch']) / hand) * 100:.0f} %")

    # --- Lists for the drop-downs ---
    def refresh_recordings(self):
        self.train_rec_combo["values"] = sorted((p.name for p in REC_DIR.glob("*.csv")), reverse=True) if REC_DIR.exists() else []

    def refresh_models(self):
        self.model_combo["values"] = sorted((p.name for p in MODEL_DIR.glob("*.joblib")), reverse=True) if MODEL_DIR.exists() else []

    # --- Button handlers (to be made functional later) ---
    def on_connect(self):
        if self.ble.connected:
            self.ble.disconnect()
            self.on_status("Disconnected")
        else:
            self.ble.connect()

    def on_mode(self):
        self.ai = None
        if self.mode_var.get() == 2:
            if not self.model_var.get():
                self.mode_var.set(1)
                self.train_var.set("Pick a model first")
            else:
                self.ai = load(MODEL_DIR / self.model_var.get())
                self.history.clear()
                self.train_var.set(f"AI: {self.model_var.get()}")
                return   # targets are sent with each telemetry sample
        self.ble.send(1, 0.0)

    # --- AI mode: predict handle pitch 100 ms ahead and send it (negated) as the target ---
    def send_prediction(self, ai, hand_pitch):
        # Runs on the BLE thread as soon as a sample arrives
        now = time.monotonic()
        self.history.append((now, hand_pitch))
        t, p = np.array(self.history).T
        w = ai["window"]
        if now - t[0] < (w - 1) * train.DT:
            return   # not enough history yet (first second)
        # Resample to the same 10 Hz grid used in training
        window = np.interp(now - train.DT * np.arange(w - 1, -1, -1), t, p)
        predicted = window[-1] + ai["model"].predict((window - window[-1])[None])[0]
        self.ble.send(2, -predicted)   # firmware uses the target directly, so negate here

    def on_record(self):
        if self.rec_file:
            self.stop_recording()
        elif self.ble.connected:
            self.start_recording()
        else:
            self.rec_var.set("Connect first")

    # --- Recording: hand and spoon angles to recordings/rec_<date>_<time>.csv ---
    def start_recording(self):
        REC_DIR.mkdir(exist_ok=True)
        self.rec_path = REC_DIR / datetime.now().strftime("rec_%Y-%m-%d_%H-%M-%S.csv")
        self.rec_file = open(self.rec_path, "w", newline="")
        self.rec_writer = csv.writer(self.rec_file)
        self.rec_writer.writerow(["time_s", "hand_pitch", "hand_roll", "spoon_pitch", "spoon_roll"])
        self.rec_start = time.monotonic()
        self.ble.send(3, 0.0)   # mode 3: servos held at the centre while recording
        self.rec_btn.config(text="Stop recording")
        self.rec_var.set(f"Recording {REC_SECONDS} s")

    def write_sample(self, d):
        t = time.monotonic() - self.rec_start
        self.rec_writer.writerow([f"{t:.3f}"] + [f"{d[k]:.3f}" for k in
                                 ("hand_pitch", "hand_roll", "spoon_pitch", "spoon_roll")])
        if t >= REC_SECONDS:
            self.stop_recording()
        else:
            self.rec_var.set(f"Recording {REC_SECONDS - int(t)} s")

    def stop_recording(self):
        self.rec_file.close()
        self.rec_file = None
        self.mode_var.set(1)    # back to Normal mode
        self.on_mode()
        self.rec_btn.config(text="Start recording")
        self.rec_var.set(f"Saved {self.rec_path.name}")

    def on_train(self):
        name = self.train_rec_var.get()
        if not name:
            self.train_var.set("Pick a recording first")
            return
        self.train_btn.config(state="disabled")
        self.train_var.set("Training...")
        threading.Thread(target=self._train_worker, args=(name,), daemon=True).start()

    def _train_worker(self, name):
        # Runs in the background so the GUI doesn't freeze; model is named after the recording
        try:
            MODEL_DIR.mkdir(exist_ok=True)
            error, no_ai = train.train(REC_DIR / name, MODEL_DIR / (Path(name).stem + ".joblib"))
            msg = f"Error {error:.2f}° (no-AI {no_ai:.2f}°)"
        except Exception as e:
            msg = f"Failed: {e}"
        self.root.after(0, self._train_done, msg)

    def _train_done(self, msg):
        self.train_btn.config(state="normal")
        self.train_var.set(msg)

    def on_close(self):
        if self.rec_file:
            self.rec_file.close()
        try:
            self.ble.disconnect()
        except Exception:
            pass
        self.root.destroy()

    # --- Called for each telemetry sample once BLE is wired in ---
    def add_sample(self, hand_pitch, spoon_pitch, hand_roll, spoon_roll):
        for k, v in (("hand_pitch", hand_pitch), ("spoon_pitch", spoon_pitch),
                     ("hand_roll", hand_roll), ("spoon_roll", spoon_roll)):
            self.buf[k].append(v)

    def refresh_graphs(self):
        for k, line in self.lines.items():
            line.set_ydata(list(self.buf[k]))
        self.canvas.draw_idle()
        self.root.after(100, self.refresh_graphs)   # 10 Hz, same as the telemetry


if __name__ == "__main__":
    root = tk.Tk()
    SpoonApp(root)
    root.mainloop()
