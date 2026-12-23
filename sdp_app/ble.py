import asyncio
import struct
import threading

from bleak import BleakClient, BleakScanner

DEVICE_NAME = "SDP Spoon"
TELEMETRY_UUID = "12345678-1234-5678-1234-56789abcdef1"  # notify, 20 bytes: 5 x float32
CONTROL_UUID = "12345678-1234-5678-1234-56789abcdef2"    # write, 5 bytes: uint8 mode + float32 target pitch
FIELDS = ("battery_v", "spoon_pitch", "spoon_roll", "hand_pitch", "hand_roll")


class SpoonBLE:
    """BLE link to the Pico. bleak runs in a background thread, so the GUI can call these methods directly.

    on_telemetry(dict) and on_status(str) are called from the BLE thread.
    """

    def __init__(self, on_telemetry, on_status):
        self.on_telemetry = on_telemetry
        self.on_status = on_status
        self.client = None
        self.loop = asyncio.new_event_loop()
        threading.Thread(target=self.loop.run_forever, daemon=True).start()

    @property
    def connected(self):
        return self.client is not None and self.client.is_connected

    def connect(self):
        if not self.connected:
            asyncio.run_coroutine_threadsafe(self._connect(), self.loop)

    def send(self, mode, target_pitch=0.0):
        if self.connected:
            asyncio.run_coroutine_threadsafe(self._send(mode, target_pitch), self.loop)

    def disconnect(self):
        if self.connected:
            asyncio.run_coroutine_threadsafe(self.client.disconnect(), self.loop).result(timeout=5)

    async def _connect(self):
        try:
            self.on_status("Scanning...")
            device = await BleakScanner.find_device_by_name(DEVICE_NAME, timeout=10)
            if device is None:
                self.on_status("Spoon not found")
                return
            self.client = BleakClient(device, disconnected_callback=lambda _: self.on_status("Disconnected"))
            await self.client.connect()
            await self.client.start_notify(TELEMETRY_UUID, self._on_notify)
            self.on_status("Connected")
        except Exception as e:
            self.on_status(f"Connection failed: {e}")

    async def _send(self, mode, target_pitch):
        try:
            await self.client.write_gatt_char(CONTROL_UUID, struct.pack("<Bf", mode, target_pitch), response=True)
        except Exception as e:
            self.on_status(f"Send failed: {e}")

    def _on_notify(self, _, data):
        if len(data) == 20:
            self.on_telemetry(dict(zip(FIELDS, struct.unpack("<5f", data))))
