/*
 * ESP32-S3: Edge Impulse audio ON/OFF  +  data for Uno dashboard
 *
 *   Audio in : laptop mic via USB (laptop_mic_to_esp32_v2.py)
 *   "on"     -> onboard RGB LED GREEN,  "off" -> LED band
 *   Uno ko   : ek line har inference par (57600 baud, UART1, GPIO17 TX):
 *              label,pct,level,b0..b11,cls1:p1,cls2:p2,cls3:p3,cls4:p4
 *                label = sabse zyada score wali class
 *                pct   = uska confidence (0..100)
 *                level = mic loudness (0..100)
 *                b0..b11 = 12 frequency bands ki taqat (0..100) -> spectrogram
 *                clsN:pN = pehli 4 classes ke scores (0..100)
 *
 * Wiring: ESP32-S3 GPIO17 (TX1) -> Uno D0 (RX),  GND -> GND
 *
 * Arduino IDE settings:
 *   Board : ESP32S3 Dev Module,  USB CDC On Boot : Enabled
 *
 * IMPORTANT: neeche wali #include line apni Edge Impulse library ke naam se badlo.
 */

#include <audio-classification-on-off-01_inferencing.h>   // <-- apne project ke naam se badlo
#include <math.h>

// ---------------- Settings ----------------
#define UNO_TX_PIN 17
#define UNO_RX_PIN 18        // use nahi hota
#define UNO_BAUD   57600     // Uno sketch me bhi 57600

// Onboard RGB LED (zyada tar boards par 48, kuch par 38). Dono par signal jata hai.
#define RGB_PIN_A 48
#define RGB_PIN_B 38         // -1 karo agar sirf ek pin chahiye
#define LED_R 0
#define LED_G 60
#define LED_B 0

#define CONF_THRESHOLD 0.70f

// Spectrogram scaling (dB). Spectrogram bahut halka/tez dikhe to inhe badlo.
#define NUM_BANDS    12
#define SPEC_DB_MIN  40.0f   // isse kam = kala
#define SPEC_DB_MAX  90.0f   // isse zyada = laal
#define LEVEL_DB_MIN 30.0f   // mic meter 0%
#define LEVEL_DB_MAX 80.0f   // mic meter 100%
#define BAND_LOW_HZ  100.0f
#define BAND_HIGH_HZ 7500.0f

// ---------------- Globals ----------------
static int16_t sliceBuf[EI_CLASSIFIER_SLICE_SIZE];
static uint8_t bandVal[NUM_BANDS];

static int get_audio_data(size_t offset, size_t length, float *out_ptr) {
  numpy::int16_to_float(&sliceBuf[offset], out_ptr, length);
  return 0;
}

// ---------------- LED ----------------
void setLed(bool on) {
  uint8_t r = on ? LED_R : 0;
  uint8_t g = on ? LED_G : 0;
  uint8_t b = on ? LED_B : 0;
  neopixelWrite(RGB_PIN_A, r, g, b);
  if (RGB_PIN_B >= 0) neopixelWrite(RGB_PIN_B, r, g, b);
}

// ---------------- Spectrum (FFT + Hann window) ----------------
#define FFT_MAX 1024
static float fftRe[FFT_MAX], fftIm[FFT_MAX], hannW[FFT_MAX], pAvg[FFT_MAX / 2];
static int fftN = 1024;
static int binLo[NUM_BANDS], binHi[NUM_BANDS];

static void fftInPlace(float *re, float *im, int n) {
  for (int i = 1, j = 0; i < n; i++) {                 // bit reversal
    int bit = n >> 1;
    for (; j & bit; bit >>= 1) j ^= bit;
    j ^= bit;
    if (i < j) {
      float t = re[i]; re[i] = re[j]; re[j] = t;
      t = im[i]; im[i] = im[j]; im[j] = t;
    }
  }
  for (int len = 2; len <= n; len <<= 1) {
    float ang = -2.0f * (float)M_PI / len;
    float wr = cosf(ang), wi = sinf(ang);
    for (int i = 0; i < n; i += len) {
      float cr = 1.0f, ci = 0.0f;
      for (int j = 0; j < len / 2; j++) {
        int a = i + j, b = i + j + len / 2;
        float tr = re[b] * cr - im[b] * ci;
        float ti = re[b] * ci + im[b] * cr;
        re[b] = re[a] - tr;  im[b] = im[a] - ti;
        re[a] += tr;         im[a] += ti;
        float ncr = cr * wr - ci * wi;
        ci = cr * wi + ci * wr;
        cr = ncr;
      }
    }
  }
}

void initBands() {
  const int n = EI_CLASSIFIER_SLICE_SIZE;
  fftN = (n >= 1024) ? 1024 : (n >= 512 ? 512 : 256);
  for (int i = 0; i < fftN; i++) {
    hannW[i] = 0.5f - 0.5f * cosf(2.0f * (float)M_PI * i / (fftN - 1));
  }
  float fs = (float)EI_CLASSIFIER_FREQUENCY;
  float hi = BAND_HIGH_HZ;
  if (hi > fs * 0.47f) hi = fs * 0.47f;
  float lo = BAND_LOW_HZ;
  for (int b = 0; b < NUM_BANDS; b++) {
    float e0 = lo * powf(hi / lo, (float)b / NUM_BANDS);
    float e1 = lo * powf(hi / lo, (float)(b + 1) / NUM_BANDS);
    int k0 = (int)ceilf(e0 * fftN / fs);
    int k1 = (int)floorf(e1 * fftN / fs);
    if (k0 < 1) k0 = 1;
    if (k1 < k0) k1 = k0;
    if (k1 > fftN / 2 - 1) k1 = fftN / 2 - 1;
    binLo[b] = k0;
    binHi[b] = k1;
  }
}

static uint8_t dbToPct(float db, float dbMin, float dbMax) {
  float v = (db - dbMin) * 100.0f / (dbMax - dbMin);
  if (v < 0) v = 0;
  if (v > 100) v = 100;
  return (uint8_t)(v + 0.5f);
}

void computeBands() {
  const int n = EI_CLASSIFIER_SLICE_SIZE;
  const float fs = (float)EI_CLASSIFIER_FREQUENCY;
  const int half = fftN / 2;

  for (int k = 0; k < half; k++) pAvg[k] = 0;
  int frames = 0;
  for (int start = 0; start + fftN <= n; start += half) {
    for (int i = 0; i < fftN; i++) {
      fftRe[i] = (float)sliceBuf[start + i] * hannW[i];
      fftIm[i] = 0.0f;
    }
    fftInPlace(fftRe, fftIm, fftN);
    for (int k = 0; k < half; k++) pAvg[k] += fftRe[k] * fftRe[k] + fftIm[k] * fftIm[k];
    frames++;
  }
  if (frames == 0) {
    for (int b = 0; b < NUM_BANDS; b++) bandVal[b] = 0;
    return;
  }

  for (int b = 0; b < NUM_BANDS; b++) {
    float sum = 0;
    for (int k = binLo[b]; k <= binHi[b]; k++) sum += pAvg[k] / frames;
    // Hann window + one-sided spectrum -> band variance
    float var = 16.0f * sum / (3.0f * (float)fftN * (float)fftN);
    float bw = (float)(binHi[b] - binLo[b] + 1) * fs / fftN;
    float dens = var / bw * (fs * 0.5f);            // PSD-style: white noise = flat
    float a = sqrtf(dens);                           // amplitude-equivalent
    float db = 20.0f * log10f(a + 1.0f);
    bandVal[b] = dbToPct(db, SPEC_DB_MIN, SPEC_DB_MAX);
  }
}

uint8_t computeLevel() {
  const int n = EI_CLASSIFIER_SLICE_SIZE;
  double sum = 0;
  for (int i = 0; i < n; i++) sum += (double)sliceBuf[i] * (double)sliceBuf[i];
  float rms = sqrtf((float)(sum / n));
  float db = 20.0f * log10f(rms + 1.0f);
  return dbToPct(db, LEVEL_DB_MIN, LEVEL_DB_MAX);
}

// ---------------- Setup / loop ----------------
void setup() {
  Serial.setRxBufferSize(32768);          // laptop se audio (USB)
  Serial.begin(921600);
  Serial.setTimeout(3000);

  Serial1.begin(UNO_BAUD, SERIAL_8N1, UNO_RX_PIN, UNO_TX_PIN);   // Uno ki taraf

  initBands();
  setLed(false);
  run_classifier_init();
}

void loop() {
  // 1) Laptop se ek slice maango
  Serial.printf("R %d %d\n", EI_CLASSIFIER_SLICE_SIZE, EI_CLASSIFIER_FREQUENCY);

  const size_t need = EI_CLASSIFIER_SLICE_SIZE * sizeof(int16_t);
  size_t got = Serial.readBytes((char *)sliceBuf, need);
  if (got != need) {                       // timeout: script chal nahi rahi
    while (Serial.available()) Serial.read();
    return;
  }

  // 2) Model chalao
  signal_t signal;
  signal.total_length = EI_CLASSIFIER_SLICE_SIZE;
  signal.get_data = &get_audio_data;

  ei_impulse_result_t result = {0};
  EI_IMPULSE_ERROR err = run_classifier_continuous(&signal, &result, false);
  if (err != EI_IMPULSE_OK) {
    Serial.printf("classifier error %d\n", err);
    return;
  }

  // 3) Best label
  size_t best = 0;
  for (size_t i = 1; i < EI_CLASSIFIER_LABEL_COUNT; i++) {
    if (result.classification[i].value > result.classification[best].value) best = i;
  }
  const char *label = result.classification[best].label;
  float conf = result.classification[best].value;
  int pct = (int)(conf * 100.0f);

  // 4) LED control
  if (conf >= CONF_THRESHOLD) {
    String l = String(label);
    l.toLowerCase();
    if (l == "on")  setLed(true);
    if (l == "off") setLed(false);
  }

  // 5) Spectrum + mic level
  computeBands();
  uint8_t level = computeLevel();

  // 6) Uno ke liye ek line banao
  char out[200];
  int len = snprintf(out, sizeof(out), "%.8s,%d,%d", label, pct, (int)level);
  for (int b = 0; b < NUM_BANDS; b++) {
    len += snprintf(out + len, sizeof(out) - len, ",%d", (int)bandVal[b]);
  }
  size_t nc = EI_CLASSIFIER_LABEL_COUNT < 4 ? EI_CLASSIFIER_LABEL_COUNT : 4;
  for (size_t c = 0; c < nc; c++) {
    len += snprintf(out + len, sizeof(out) - len, ",%.5s:%d",
                    result.classification[c].label,
                    (int)(result.classification[c].value * 100.0f));
  }
  Serial1.print(out);
  Serial1.print('\n');

  // laptop terminal ke liye bhi print
  Serial.printf("%s  %d%%   level %d\n", label, pct, (int)level);
}