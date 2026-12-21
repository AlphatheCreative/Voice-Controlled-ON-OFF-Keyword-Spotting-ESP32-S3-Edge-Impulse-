# Voice-Controlled ON/OFF Keyword Spotting (ESP32-S3 + Edge Impulse)

An offline voice-control system that recognises the spoken words **"on"** and **"off"** on an ESP32-S3 microcontroller. The recognised command switches the board's RGB LED, and a live dashboard on an Arduino Uno TFT display shows class probabilities, a scrolling spectrogram and an event log.

The model is trained in Edge Impulse (MFCC features + a compact 1D CNN) and runs on the device with no cloud connection.

**Edge Impulse project:** https://studio.edgeimpulse.com/public/760297/live

## Results

| Dataset    | Model            | Accuracy | ROC AUC | F1   |
|------------|------------------|----------|---------|------|
| Validation | int8 (quantised) | 86.3%    | 0.97    | 0.86 |
| Test       | float32          | 83.42%   | 0.98    | 0.88 |

Four classes: `on`, `off`, `_noise`, `_unknown`. Noise is recognised about 99% of the time, so background sound rarely triggers a command. "off" is the strongest command class (87.7% on the test set); "on" is the weakest and is sometimes confused with "off".

## How it works

```
Laptop mic -> Python script -> ESP32-S3 (MFCC + CNN) -> RGB LED
                (USB serial)          |
                                      +-> UART -> Arduino Uno + TFT dashboard
```

1. The Python script captures the laptop microphone and sends one audio slice each time the ESP32-S3 requests it (USB serial, 921600 baud).
2. The ESP32-S3 extracts MFCC features and runs the CNN with `run_classifier_continuous()`.
3. If the top class is "on" or "off" with confidence of at least **70%**, the RGB LED switches. Noise and unknown results leave the state unchanged.
4. After each inference the ESP32-S3 sends one status line to the Uno (UART1, 57600 baud): label, confidence, mic level, 12 spectrum bands and the first four class scores.
5. The Uno draws the dashboard.

### Model

- **Input:** 1-second audio samples
- **Features (MFCC):** 13 coefficients, 0.02 s frame length and stride, 32 filters, 256 FFT, pre-emphasis 0.98
- **Classifier:** Conv1D (8, kernel 3) -> Conv1D (16, kernel 3) -> Flatten -> Dense softmax (4 classes)
- **Training:** Adam, learning rate 0.005, batch size 32, up to 200 epochs. The deployed model is int8-quantised.

### Dashboard (Arduino Uno + TFT)

- Bulb icon with a large ON / OFF state and a LIVE / WAIT link indicator
- Class probability bars (on, off, noise, unknown)
- Scrolling 12-band spectrogram with a mic-level meter
- Event log of the last five commands with timestamps, plus ON / OFF counters

Built with Adafruit GFX and MCUFRIEND_kbv. The layout scales to 320x240 or 480x320 displays.

## Hardware

- ESP32-S3 development board (onboard RGB LED)
- Arduino Uno with a TFT display shield
- Laptop with a microphone and a USB cable

**Wiring:** ESP32-S3 GPIO17 (TX1) -> Uno D0 (RX), GND -> GND

## Repository structure

```
esp32s3_on_off_to_uno/                      ESP32-S3 firmware (inference, LED, spectrum, UART output)
uno_tft_display/                            Arduino Uno TFT dashboard
Python script for sending audio to esp32/   Laptop microphone streaming script
results/                                    MFCC extraction, classification and test result screenshots
Voice-controlled ... report.pdf             Full project report
Voice-Controlled ... .pptx                  Presentation slides
project link.txt                            Edge Impulse project link
```

## Getting started

1. **Model:** Export the Arduino library from the Edge Impulse project and install it in the Arduino IDE. In `esp32s3_on_off_to_uno.ino`, change the `#include <..._inferencing.h>` line to match your library name.
2. **ESP32-S3:** Select **ESP32S3 Dev Module** with **USB CDC On Boot: Enabled**, then upload `esp32s3_on_off_to_uno.ino`.
3. **Uno:** Install Adafruit GFX and MCUFRIEND_kbv, then upload `uno_tft_display.ino`. Disconnect the wire from D0 while uploading.
4. **Laptop:** Install the dependencies and run the script with the ESP32's port. Close the Arduino Serial Monitor first.

   ```bash
   python -m pip install sounddevice pyserial numpy
   python laptop_mic_to_esp32_v2.py COM9      # use your ESP32 port
   python laptop_mic_to_esp32_v2.py --ports   # list serial ports
   python laptop_mic_to_esp32_v2.py --mics    # list microphones
   ```

## Future work

- Add more "on" and "unknown" training samples to reduce on/off confusion
- Replace the laptop microphone with an I2S microphone for standalone use
- Add more commands and drive real loads through a relay
