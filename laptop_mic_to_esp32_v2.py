"""
Laptop mic -> ESP32-S3 (USB serial)  -- COMPLETE VERSION

Install (ek baar):   python -m pip install sounddevice pyserial numpy

Chalane ka tareeqa:
    python laptop_mic_to_esp32_v2.py COM9        <- ESP32 ka port
    python laptop_mic_to_esp32_v2.py --ports     <- available COM ports ki list
    python laptop_mic_to_esp32_v2.py --mics      <- available mics ki list

Arduino ke Serial Monitor band rakho. Rokne ke liye Ctrl+C.
"""
import sys
import time
import threading

import numpy as np
import serial
import serial.tools.list_ports
import sounddevice as sd

BAUD = 921600       # native USB par ye ignore hota hai, phir bhi theek hai
GAIN = 1.0          # awaaz halki ho to 2.0 ya 4.0 karo
MIC_DEVICE = None   # None = default mic. Doosra mic ho to --mics se number dekh kar yahan likho

buf = np.zeros(0, dtype=np.int16)
lock = threading.Lock()
last_level = 0


def mic_callback(indata, frames, t, status):
    global buf, last_level
    x = indata[:, 0]
    if GAIN != 1.0:
        x = np.clip(x.astype(np.int32) * GAIN, -32768, 32767).astype(np.int16)
    with lock:
        buf = np.concatenate((buf, x))
        last_level = int(np.abs(x).max()) if len(x) else 0


def list_ports():
    ports = list(serial.tools.list_ports.comports())
    if not ports:
        print("no port detected.")
    for p in ports:
        print(f"{p.device}  -  {p.description}")


def open_serial(port):
    ser = serial.Serial()
    ser.port = port
    ser.baudrate = BAUD
    ser.timeout = 1
    ser.dtr = False      # ESP32-S3 ko reset/boot mode me jaane se rokta hai
    ser.rts = False
    ser.open()
    return ser


def main():
    global buf

    if len(sys.argv) < 2:
        print(__doc__)
        print("Available ports:")
        list_ports()
        return

    if sys.argv[1] == "--ports":
        list_ports()
        return
    if sys.argv[1] == "--mics":
        print(sd.query_devices())
        return

    port = sys.argv[1]
    try:
        ser = open_serial(port)
    except serial.SerialException as e:
        print(f"Port {port} nahi khula: {e}")
        print("Serial Monitor band karo, ya sahi COM port likho. Ports ki list:")
        list_ports()
        return

    time.sleep(1)
    ser.reset_input_buffer()
    print(f"Connected to {port}. Waiting for ESP32... (Ctrl+C to close)")

    stream = None
    try:
        while True:
            line = ser.readline().decode(errors="ignore").strip()
            if not line:
                continue

            if not line.startswith("R "):
                # ESP32 ka result, saath me mic level (0..32767)
                print(f"{line}    [mic level: {last_level}]")
                continue

            try:
                _, n, rate = line.split()
                n, rate = int(n), int(rate)
            except ValueError:
                continue

            if stream is None:
                stream = sd.InputStream(samplerate=rate, channels=1, dtype="int16",
                                        blocksize=rate // 10, device=MIC_DEVICE,
                                        callback=mic_callback)
                stream.start()
                print(f"Mic started at {rate} Hz, slice = {n} samples. Ab 'on' / 'off' bolo.")

            # n samples ka intezar; purani audio hatao taake delay na bane
            while True:
                with lock:
                    if len(buf) >= n:
                        if len(buf) > 3 * n:
                            buf = buf[-n:]
                        chunk = buf[:n].copy()
                        buf = buf[n:]
                        break
                time.sleep(0.005)

            ser.write(chunk.tobytes())
    except KeyboardInterrupt:
        print("\nTurning off...")
    finally:
        if stream is not None:
            stream.stop()
            stream.close()
        ser.close()


if __name__ == "__main__":
    main()
