# Anti-Shake Spoon

**Can predicting a hand movement 100 ms ahead keep a spoon steadier?** We built a two-axis prototype and tested two control modes. Our neural network improved the offline prediction, but the faster local controller kept the spoon steadier on the bench.

University of Sharjah · Computer Engineering · Senior Design Project · Fall 2026

| Assembled prototype and Raspberry Pi 5 | Live test with hand-simulated motion |
| :---: | :---: |
| ![Spoon, servos and Raspberry Pi 5 on a workbench](media/prototype.jpg) | ![A hand moves the handle while the dashboard plots the angles](media/demo.gif) |

[15-second demo · MP4, silent](media/demo.mp4) · [Dashboard screenshot](media/dashboard.png) · [System diagram](media/system.png) · [Neural network](media/model.png)

## My contribution

I’m [Zaid Al-Rifai](https://github.com/zaid-alrifai). I developed the Python dashboard for comparing handle and spoon-head motion, worked on Bluetooth Low Energy (BLE) communication, and contributed to recording sensor data and training the pitch predictor. The full prototype was a team project.

## Try the predictor without hardware

Run these commands from the repository root with Python 3 in a virtual environment.

```bash
python -m pip install numpy scikit-learn joblib
python sdp_app/demo.py
python -m unittest discover -s sdp_app -v
```

The demo generates 60 seconds of synthetic motion, trains the project's model and prints two errors in degrees. The baseline assumes the angle stays constant over the next 100 ms. Lower error means a closer prediction. The temporary recording and fitted model are removed on exit.

The demo and tests were added for this portfolio. They exercise the prediction code without a Bluetooth adapter and do not reproduce the physical tests below.

## Bench results

We moved the handle by hand at approximately 3 Hz and ±15° of pitch, using USB power. We recorded one trial per mode. Each reading compares root-mean-square (RMS) tilt at the spoon head with tilt at the handle over 100 samples, nominally 10 seconds.

| Mode | Pitch control | Reduction in RMS pitch |
| --- | --- | ---: |
| Normal | Pico W uses the current handle angle locally | **41%** |
| AI | Raspberry Pi 5 sends a predicted target over BLE | **19%** |

Reduction = 100 × (1 − RMS spoon-head pitch / RMS handle pitch). The dashboard screenshot shows a separate rolling window. Its live value changes as the handle moves.

**What the tests taught us.** On held-out recorded data, pitch prediction RMSE fell from 5.87° with the baseline to 2.55° with the neural network. On the hardware, the local controller updates every 20 ms, while the predictive path receives new data about every 100 ms and adds a Bluetooth round trip. We suspect that delay consumed much of the prediction window. The next experiment would measure end-to-end latency and test on-device prediction at the same update rate as local control.

These figures come from our final project report, Table 3 and the accompanying discussion. They describe an engineering prototype tested with simulated motion. We did not measure patient outcomes.

## How the prototype works

1. Two MPU-6050 sensors measure motion at the handle and spoon head. The Pico W combines gyroscope and accelerometer readings to estimate pitch and roll.
2. The Pico W controls two servos and streams the four angles and battery voltage over BLE. The dashboard plots handle and spoon-head motion together.
3. During recording, the servos stay centered. The dashboard saves 60 seconds of timestamped motion.
4. The predictor resamples handle pitch at 10 Hz. It uses the ten most recent readings relative to the latest angle to predict the next change. Training uses the first 80% of examples and evaluation uses the last 20%.
5. In AI mode the Pi 5 sends the negated predicted pitch to the Pico W. Roll control remains local in both active modes.

## Explore the code

| File | What to look for |
| --- | --- |
| [Dashboard](sdp_app/app.py) | Tkinter controls, live Matplotlib traces and the RMS calculation |
| [BLE client](sdp_app/ble.py) | Telemetry decoding and control messages |
| [Training](sdp_app/train.py) | Feature windows, scaling and a neural network with two 32-unit hidden layers |
| [Offline demo](sdp_app/demo.py) · [Tests](sdp_app/test_predictor.py) | Synthetic input, model fitting and regression checks |
| [Firmware](sdp_pico/sdp_pico.c) | The two cores, control modes and BLE timing |
| [Sensors](sdp_pico/imu.c) · [Servos](sdp_pico/servos.c) · [GATT](sdp_pico/spoon.gatt) | Angle estimation, PWM and the Bluetooth service |

## Run the hardware version

The desktop application requires a graphical session, Python with Tk, Bluetooth and the matching prototype for live data. On the Raspberry Pi 5, run the following from the repository root in an active virtual environment.

```bash
python -m pip install -r sdp_app/requirements.txt
python sdp_app/app.py
```

For firmware, import `sdp_pico/` in the Raspberry Pi Pico VS Code extension. The project configuration targets `pico_w` and Pico SDK 2.3.1. Build for the matching hardware. The prototype reset intermittently on battery power, so our bench tests used USB power.

In the dashboard, select **Connect** to find **SDP Spoon**. Start in **Normal** mode. Use **Start recording**, select the recorded CSV under **Train on**, then choose **Train model**. Select the locally trained model under **Use model** before switching to **AI**. Only load models you trained yourself. The repository excludes original recordings and serialized models.

## Credits

**Project team** · Zaid Al-Rifai, Hassan Al Wahash and Baha-Uddin Numan  
**Supervisor** · Dr. Sohaib Majzoub, University of Sharjah  
**3D modeling assistance** · Eng. Ali Arsiwala

The Raspberry Pi SDK import helper retains its original copyright notice and terms in [pico_sdk_import.cmake](sdp_pico/pico_sdk_import.cmake).
