/*
 * Arduino Uno + parallel TFT (MCUFRIEND_kbv)  --  FULL-SCREEN DASHBOARD
 *
 * Screen ke size (tft.width() x tft.height()) ke hisaab se layout khud banta hai,
 * to 320x240 aur 480x320 dono par poori screen bharti hai.
 *
 * Dikhata hai:
 *   - Header: title, uptime, LIVE/WAIT link status
 *   - Bulb icon + bada ON / OFF
 *   - Class probabilities (ON / OFF / NOISE / UNKNOWN) bars ke saath
 *   - Scrolling SPECTROGRAM (12 frequency bands) + MIC level meter
 *   - Event log (last commands with time)
 *   - Footer: last heard, frames, ON/OFF counters
 *
 * Libraries : "Adafruit GFX Library", "MCUFRIEND_kbv"
 * Wiring    : ESP32-S3 GPIO17 -> Uno D0 (RX),  GND -> GND
 *             (upload karte waqt D0 wali wire nikaal do)
 * Serial    : 57600 baud (ESP32 sketch me bhi 57600 hai)
 *
 * Data format jo ESP32 bhejta hai (ek line):
 *   label,pct,level,b0..b11,cls1:p1,cls2:p2,cls3:p3,cls4:p4
 */

#include <Adafruit_GFX.h>
#include <MCUFRIEND_kbv.h>
#include <avr/pgmspace.h>
#include <string.h>
#include <stdlib.h>
#include <ctype.h>

MCUFRIEND_kbv tft;

// ---------------- Settings ----------------
#define FORCE_ID        0       // 0 = auto. Blank rahe to 0x9341 / 0x9486 / 0x9488 try karo
#define CONF_THRESHOLD  70      // isse kam confidence par ON/OFF change nahi hoga
#define LINK_TIMEOUT_MS 3000
#define SERIAL_BAUD     57600
#define NB     12               // spectrogram bands (ESP32 sketch me bhi 12)
#define MAXC   4                // kitni classes dikhani hain
#define MAXEV  5                // event log entries

// ---------------- Colours (RGB565) ----------------
#define RGB(r,g,b) ((uint16_t)((((uint16_t)(r)&0xF8)<<8)|(((uint16_t)(g)&0xFC)<<3)|((uint16_t)(b)>>3)))
#define C_BG      RGB(10,12,20)
#define C_CARD    RGB(24,30,44)
#define C_EDGE    RGB(50,60,85)
#define C_HEADER  RGB(20,70,140)
#define C_FOOT    RGB(16,20,32)
#define C_BARBG   RGB(40,46,62)
#define C_PLOT    RGB(4,6,14)
#define C_GREEN   RGB(46,204,113)
#define C_RED     RGB(231,76,60)
#define C_YELLOW  RGB(250,200,40)
#define C_BLUE    RGB(80,140,255)
#define C_GRAY    RGB(130,140,155)
#define C_LIGHT   RGB(210,215,225)
#define C_WHITE   RGB(255,255,255)
#define C_OFFBODY RGB(45,52,72)

// ---------------- Layout (setup me compute hota hai) ----------------
int W, H, tsS, tsM, hdrH, ftrH, gap, bodyY, topH, botY, botH;
int cardX, cardW, clsX, clsW;
int bulbAreaW, bulbR, bulbCX, bulbCY;
int stX, stW, stY, bigTs, stTs;
int clsRowH, nameW, pctW, clsBarX, clsBarW, clsBarH;
int spX, spW, spTitleH, plotX, plotY, plotW, plotH, bandH, colW, cols;
int lgX, lgW, lgRowH, lgRows;
int vuX, vuW, vuY, upX;

// ---------------- State ----------------
byte state = 0;                    // 0 = unknown, 1 = ON, 2 = OFF
bool linkOk = false;
unsigned long lastRx = 0;
unsigned long lastSec = 0xFFFFFFFFUL;

char cName[MAXC][6];
byte cPct[MAXC];
bool clsInit = false;
int winnerIdx = -1;

int specCol = 0;
byte vuLast = 255;
char heardShown[9] = "";
unsigned int cntOn = 0, cntOff = 0, frames = 0;

byte evS[MAXEV];
unsigned int evT[MAXEV];
byte evN = 0;

char line[136];
byte n = 0;
bool ovf = false;

// ---------------- Helpers ----------------
void printAt(int x, int y, uint8_t size, uint16_t fg, uint16_t bg, const char *s) {
  tft.setTextSize(size);
  tft.setTextColor(fg, bg);
  tft.setCursor(x, y);
  tft.print(s);
}

void printAtF(int x, int y, uint8_t size, uint16_t fg, uint16_t bg, const __FlashStringHelper *s) {
  tft.setTextSize(size);
  tft.setTextColor(fg, bg);
  tft.setCursor(x, y);
  tft.print(s);
}

void printCenteredF(int x0, int w, int y, uint8_t size, uint16_t fg, uint16_t bg, const __FlashStringHelper *s) {
  int len = strlen_P((PGM_P)s);
  printAtF(x0 + (w - len * 6 * size) / 2, y, size, fg, bg, s);
}

void fmtMS(unsigned long s, char *o) {
  unsigned int m = (s / 60) % 100, ss = s % 60;
  o[0] = '0' + m / 10; o[1] = '0' + m % 10; o[2] = ':';
  o[3] = '0' + ss / 10; o[4] = '0' + ss % 10; o[5] = 0;
}

void fmtHMS(unsigned long s, char *o) {
  unsigned int h = (s / 3600) % 100, m = (s / 60) % 60, ss = s % 60;
  o[0] = '0' + h / 10; o[1] = '0' + h % 10; o[2] = ':';
  o[3] = '0' + m / 10; o[4] = '0' + m % 10; o[5] = ':';
  o[6] = '0' + ss / 10; o[7] = '0' + ss % 10; o[8] = 0;
}

// number ko fixed width (right aligned) me print karne ke liye
void padNum(unsigned int v, byte width, char *out) {
  char num[7];
  itoa(v, num, 10);
  byte len = strlen(num), pos = 0;
  for (byte i = len; i < width; i++) out[pos++] = ' ';
  strcpy(out + pos, num);
}

// 0..100 -> heat colour (black -> blue -> cyan -> yellow -> red)
uint16_t heat(byte v) {
  int t = (int)((long)v * 255 / 100);
  int r, g, b;
  if (t < 64)       { r = 0;               g = 0;               b = t * 4; }
  else if (t < 128) { r = 0;               g = (t - 64) * 4;    b = 255; }
  else if (t < 192) { r = (t - 128) * 4;   g = 255;             b = 255 - (t - 128) * 4; }
  else              { r = 255;             g = 255 - (t - 192) * 4; b = 0; }
  return RGB(r, g, b);
}

uint16_t classColor(const char *name) {
  if (strcasecmp(name, "on") == 0) return C_GREEN;
  if (strcasecmp(name, "off") == 0) return C_RED;
  return C_BLUE;
}

void panel(int x, int y, int w, int h) {
  tft.fillRoundRect(x, y, w, h, 8, C_CARD);
  tft.drawRoundRect(x, y, w, h, 8, C_EDGE);
}

// ---------------- Layout ----------------
void computeLayout() {
  W = tft.width();
  H = tft.height();
  bool big = (W >= 400);
  tsS = big ? 2 : 1;
  tsM = big ? 3 : 2;
  hdrH = 8 * tsM + 18;
  ftrH = 26;
  gap = big ? 8 : 6;

  bodyY = hdrH + gap;
  int bodyH = H - hdrH - ftrH - 2 * gap;
  topH = (int)((long)bodyH * 52 / 100);
  botY = bodyY + topH + gap;
  botH = bodyH - topH - gap;

  // top row: state card (left) + class panel (right)
  cardX = gap;
  cardW = (int)((long)(W - 3 * gap) * 42 / 100);
  clsX = cardX + cardW + gap;
  clsW = W - gap - clsX;

  // bulb
  bulbAreaW = cardW * 45 / 100;
  bulbR = bulbAreaW * 35 / 100;
  bulbCX = cardX + bulbAreaW / 2 + 2;
  int totalH = bulbR * 255 / 100;
  bulbCY = bodyY + (topH - totalH) / 2 + bulbR;

  // big ON/OFF text
  stX = cardX + bulbAreaW + 4;
  stW = cardW - bulbAreaW - 8;
  bigTs = stW / 18; if (bigTs < 1) bigTs = 1; if (bigTs > 6) bigTs = 6;
  stTs = stW / 54;  if (stTs < 1) stTs = 1;  if (stTs > 2) stTs = 2;
  stY = bodyY + (topH - (8 * bigTs + 6 + 8 * stTs)) / 2;

  // class rows
  clsRowH = (topH - 12) / MAXC;
  nameW = 5 * 6 * tsS;
  pctW = 4 * 6 * tsS;
  clsBarX = clsX + 8 + nameW + 6;
  clsBarW = clsW - 8 - nameW - 6 - pctW - 14;
  clsBarH = clsRowH * 55 / 100; if (clsBarH < 4) clsBarH = 4;

  // spectrogram
  spX = gap;
  spW = (int)((long)(W - 3 * gap) * 66 / 100);
  spTitleH = 8 * tsS + 6;
  int axisW = 2 * 6 * tsS + 2;
  plotX = spX + 4 + axisW;
  plotW = spW - 8 - axisW;
  plotY = botY + spTitleH + 2;
  bandH = (botH - spTitleH - 8) / NB; if (bandH < 2) bandH = 2;
  plotH = bandH * NB;
  colW = 3 * tsS;
  cols = plotW / colW;
  vuW = spW * 28 / 100;
  vuX = spX + spW - vuW - 8;
  vuY = botY + (spTitleH - 6) / 2 + 1;

  // event log
  lgX = spX + spW + gap;
  lgW = W - gap - lgX;
  lgRowH = 8 * tsS + 4;
  lgRows = (botH - spTitleH - 6) / lgRowH;
  if (lgRows > MAXEV) lgRows = MAXEV;
  if (lgRows < 1) lgRows = 1;

  // header
  upX = (W - 26 - 4 * 6 * tsS) - 8 - 8 * 6 * tsS;
}

// ---------------- Header ----------------
void drawLink() {
  int lx = W - 26 - 4 * 6 * tsS;
  tft.fillRect(lx - 4, 0, W - lx + 4, hdrH, C_HEADER);
  tft.fillCircle(W - 16, hdrH / 2, 6, linkOk ? C_GREEN : C_RED);
  int ty = (hdrH - 8 * tsS) / 2;
  if (linkOk) printAtF(lx, ty, tsS, C_WHITE, C_HEADER, F("LIVE"));
  else        printAtF(lx, ty, tsS, C_WHITE, C_HEADER, F("WAIT"));
}

void drawUptime() {
  unsigned long s = millis() / 1000;
  if (s == lastSec) return;
  lastSec = s;
  char b[9];
  fmtHMS(s, b);
  printAt(upX, (hdrH - 8 * tsS) / 2, tsS, C_LIGHT, C_HEADER, b);
}

void drawHeader() {
  tft.fillRect(0, 0, W, hdrH, C_HEADER);
  printAtF(12, (hdrH - 8 * tsM) / 2, tsM, C_WHITE, C_HEADER, F("VOICE CONTROL"));
  drawLink();
  lastSec = 0xFFFFFFFFUL;
  drawUptime();
}

// ---------------- State card ----------------
void drawBulb(byte s) {
  tft.fillRect(cardX + 4, bodyY + 4, bulbAreaW, topH - 8, C_CARD);
  uint16_t body = (s == 1) ? C_YELLOW : C_OFFBODY;
  uint16_t edge = (s == 1) ? RGB(255,235,130) : C_GRAY;
  int R = bulbR, cx = bulbCX, cy = bulbCY;

  tft.fillCircle(cx, cy, R, body);
  tft.drawCircle(cx, cy, R, edge);
  tft.drawCircle(cx, cy, R - 1, edge);

  int b1w = R * 86 / 100, b1h = R * 29 / 100; if (b1h < 3) b1h = 3;
  int b1y = cy + R - 2;
  tft.fillRoundRect(cx - b1w / 2, b1y, b1w, b1h, 2, C_GRAY);
  int b2w = R * 57 / 100, b2h = R * 21 / 100; if (b2h < 3) b2h = 3;
  tft.fillRoundRect(cx - b2w / 2, b1y + b1h + 2, b2w, b2h, 2, C_GRAY);

  int sr = R * 2 / 10; if (sr < 2) sr = 2;
  if (s == 1) {
    const int8_t ux[7] = { 10,  7,   0, -7, -10, -7, 7 };
    const int8_t uy[7] = {  0, -7, -10, -7,   0,  7, 7 };
    int rIn = R * 12 / 10, rOut = R * 14 / 10;
    for (byte i = 0; i < 7; i++) {
      tft.drawLine(cx + ux[i] * rIn / 10,  cy + uy[i] * rIn / 10,
                   cx + ux[i] * rOut / 10, cy + uy[i] * rOut / 10, C_YELLOW);
    }
    tft.fillCircle(cx - R * 3 / 10, cy - R * 3 / 10, sr, RGB(255,245,180));
  } else {
    tft.fillCircle(cx - R * 3 / 10, cy - R * 3 / 10, sr, RGB(70,80,105));
  }
}

void drawStateText(byte s) {
  tft.fillRect(stX, bodyY + 4, stW, topH - 8, C_CARD);
  int ty = stY + 8 * bigTs + 6;
  if (s == 1) {
    printCenteredF(stX, stW, stY, bigTs, C_GREEN, C_CARD, F("ON"));
    printCenteredF(stX, stW, ty, stTs, C_GRAY, C_CARD, F("LIGHT ON"));
  } else if (s == 2) {
    printCenteredF(stX, stW, stY, bigTs, C_RED, C_CARD, F("OFF"));
    printCenteredF(stX, stW, ty, stTs, C_GRAY, C_CARD, F("LIGHT OFF"));
  } else {
    printCenteredF(stX, stW, stY, bigTs, C_GRAY, C_CARD, F("--"));
    printCenteredF(stX, stW, ty, stTs, C_GRAY, C_CARD, F("LISTENING"));
  }
}

void setState(byte s) {
  state = s;
  drawBulb(s);
  drawStateText(s);
}

// ---------------- Class panel ----------------
int clsRowTop(byte i) { return bodyY + 6 + i * clsRowH; }

void drawClassName(byte i) {
  char b[6];
  byte k = 0;
  for (; cName[i][k] && k < 5; k++) b[k] = toupper(cName[i][k]);
  for (; k < 5; k++) b[k] = ' ';
  b[5] = 0;
  printAt(clsX + 8, clsRowTop(i) + (clsRowH - 8 * tsS) / 2, tsS,
          (i == winnerIdx) ? C_WHITE : C_GRAY, C_CARD, b);
}

void drawClassValue(byte i) {
  int w = (int)((long)cPct[i] * clsBarW / 100);
  int y = clsRowTop(i) + (clsRowH - clsBarH) / 2;
  uint16_t col = classColor(cName[i]);
  if (w > 0) tft.fillRect(clsBarX, y, w, clsBarH, col);
  if (w < clsBarW) tft.fillRect(clsBarX + w, y, clsBarW - w, clsBarH, C_BARBG);
  char t[6], p[6];
  padNum(cPct[i], 3, p);
  strcpy(t, p);
  strcat(t, "%");
  printAt(clsBarX + clsBarW + 6, clsRowTop(i) + (clsRowH - 8 * tsS) / 2, tsS, C_WHITE, C_CARD, t);
}

void updateClasses(char nm[][6], byte *np, byte nc, int win) {
  if (!clsInit) {
    tft.fillRect(clsX + 4, bodyY + 4, clsW - 8, topH - 8, C_CARD);
    clsInit = true;
    for (byte i = 0; i < MAXC; i++) { cName[i][0] = 0; cPct[i] = 255; }
  }
  int oldWin = winnerIdx;
  winnerIdx = win;
  for (byte i = 0; i < nc; i++) {
    bool nameCh = (strcmp(cName[i], nm[i]) != 0);
    if (nameCh) strcpy(cName[i], nm[i]);
    if (nameCh || i == win || i == oldWin) drawClassName(i);
    if (nameCh || cPct[i] != np[i]) {
      cPct[i] = np[i];
      drawClassValue(i);
    }
  }
}

// ---------------- Spectrogram + VU ----------------
void drawSpecStatic() {
  panel(spX, botY, spW, botH);
  printAtF(spX + 8, botY + 3, tsS, C_LIGHT, C_CARD, F("SPECTROGRAM"));
  printAtF(vuX - 3 * 6 * tsS - 4, botY + 3, tsS, C_GRAY, C_CARD, F("MIC"));
  tft.fillRect(vuX, vuY, vuW, 6, C_BARBG);
  tft.fillRect(plotX, plotY, plotW, plotH, C_PLOT);
  printAtF(spX + 4, plotY, tsS, C_GRAY, C_CARD, F("7k"));
  printAtF(spX + 4, plotY + plotH - 8 * tsS, tsS, C_GRAY, C_CARD, F("0"));
}

void drawVU(byte level) {
  if (level == vuLast) return;
  vuLast = level;
  int w = (int)((long)level * vuW / 100);
  uint16_t col = (level < 60) ? C_GREEN : (level < 85 ? C_YELLOW : C_RED);
  if (w > 0) tft.fillRect(vuX, vuY, w, 6, col);
  if (w < vuW) tft.fillRect(vuX + w, vuY, vuW - w, 6, C_BARBG);
}

void drawSpecColumn(byte *b) {
  int x = plotX + specCol * colW;
  for (byte i = 0; i < NB; i++) {
    tft.fillRect(x, plotY + (NB - 1 - i) * bandH, colW, bandH, heat(b[i]));
  }
  specCol++;
  if (specCol >= cols) specCol = 0;
  tft.drawFastVLine(plotX + specCol * colW, plotY, plotH, C_WHITE);   // sweep cursor
}

// ---------------- Event log ----------------
void drawLogStatic() {
  panel(lgX, botY, lgW, botH);
  printAtF(lgX + 8, botY + 3, tsS, C_LIGHT, C_CARD, F("EVENT LOG"));
}

void drawLog() {
  int y0 = botY + spTitleH + 2;
  tft.fillRect(lgX + 4, y0, lgW - 8, lgRows * lgRowH, C_CARD);
  for (byte i = 0; i < evN && i < lgRows; i++) {
    int y = y0 + i * lgRowH + 2;
    bool on = (evS[i] == 1);
    printAtF(lgX + 8, y, tsS, on ? C_GREEN : C_RED, C_CARD, on ? F("ON ") : F("OFF"));
    char b[6];
    fmtMS(evT[i], b);
    printAt(lgX + 8 + 4 * 6 * tsS, y, tsS, C_GRAY, C_CARD, b);
  }
}

void pushEvent(byte s) {
  for (byte i = MAXEV - 1; i > 0; i--) { evS[i] = evS[i - 1]; evT[i] = evT[i - 1]; }
  evS[0] = s;
  evT[0] = (unsigned int)(millis() / 1000);
  if (evN < MAXEV) evN++;
  drawLog();
}

// ---------------- Footer ----------------
void drawCounts() {
  int fy = H - ftrH;
  char b[8];
  tft.setTextSize(1);
  tft.setTextColor(C_GREEN, C_FOOT);
  tft.setCursor(W - 64, fy + 5);
  tft.print(F("ON  "));
  padNum(cntOn, 4, b);
  tft.print(b);
  tft.setTextColor(C_RED, C_FOOT);
  tft.setCursor(W - 64, fy + 15);
  tft.print(F("OFF "));
  padNum(cntOff, 4, b);
  tft.print(b);
}

void drawFrames() {
  char b[8];
  padNum(frames, 5, b);
  printAtF(200, H - ftrH + 9, 1, C_GRAY, C_FOOT, F("FRM"));
  printAt(224, H - ftrH + 9, 1, C_LIGHT, C_FOOT, b);
}

void drawFooter() {
  int fy = H - ftrH;
  tft.fillRect(0, fy, W, ftrH, C_FOOT);
  printAtF(10, fy + 5, 2, C_GRAY, C_FOOT, F("Heard:"));
  heardShown[0] = 0;
  drawFrames();
  drawCounts();
}

void updateHeard(const char *label) {
  char b[9];
  byte i = 0;
  for (; label[i] && i < 8; i++) b[i] = toupper(label[i]);
  for (; i < 8; i++) b[i] = ' ';
  b[8] = 0;
  if (strcmp(b, heardShown) == 0) return;
  strcpy(heardShown, b);
  printAt(94, H - ftrH + 5, 2, C_WHITE, C_FOOT, b);
}

// ---------------- Full UI ----------------
void drawSplash() {
  tft.fillScreen(C_BG);
  printCenteredF(0, W, H / 2 - 30, tsM, C_WHITE, C_BG, F("VOICE CONTROL"));
  printCenteredF(0, W, H / 2 + 6, tsS + (tsS == 1 ? 1 : 0), C_GRAY, C_BG, F("ESP32-S3 + Edge Impulse"));
  tft.fillRoundRect(W / 2 - 50, H / 2 + 44, 100, 6, 3, C_HEADER);
  delay(1500);
}

void drawUI() {
  tft.fillScreen(C_BG);
  drawHeader();

  panel(cardX, bodyY, cardW, topH);
  drawBulb(0);
  drawStateText(0);

  panel(clsX, bodyY, clsW, topH);
  printCenteredF(clsX, clsW, bodyY + topH / 2 - 4 * tsS, tsS, C_GRAY, C_CARD, F("WAITING FOR DATA"));

  drawSpecStatic();
  drawLogStatic();
  drawFooter();
}

// ---------------- Data handling ----------------
byte clampPct(int v) { return (v < 0) ? 0 : (v > 100 ? 100 : v); }

void handleLine(char *s) {
  char *label = strtok(s, ",");
  if (!label) return;
  char *t = strtok(NULL, ",");
  if (!t) return;
  int pct = clampPct(atoi(t));
  t = strtok(NULL, ",");
  if (!t) return;
  byte level = clampPct(atoi(t));

  byte nb[NB];
  for (byte i = 0; i < NB; i++) {
    t = strtok(NULL, ",");
    if (!t) return;
    nb[i] = clampPct(atoi(t));
  }

  char nm[MAXC][6];
  byte np[MAXC];
  byte nc = 0;
  while (nc < MAXC && (t = strtok(NULL, ","))) {
    char *c = strchr(t, ':');
    if (!c) break;
    *c = 0;
    strncpy(nm[nc], t, 5);
    nm[nc][5] = 0;
    np[nc] = clampPct(atoi(c + 1));
    nc++;
  }

  // ---- valid message ----
  lastRx = millis();
  if (!linkOk) { linkOk = true; drawLink(); }
  frames++;

  drawVU(level);
  drawSpecColumn(nb);

  int win = -1;
  for (byte i = 0; i < nc; i++) {
    if (strncasecmp(label, nm[i], 5) == 0) { win = i; break; }
  }
  updateClasses(nm, np, nc, win);
  updateHeard(label);
  drawFrames();

  if (pct < CONF_THRESHOLD) return;

  byte newState = 0;
  if (strcasecmp(label, "on") == 0) newState = 1;
  else if (strcasecmp(label, "off") == 0) newState = 2;

  if (newState != 0 && newState != state) {
    if (newState == 1) cntOn++; else cntOff++;
    setState(newState);
    pushEvent(newState);
    drawCounts();
  }
  // noise / unknown: state jaisi hai waisi rehne do
}

// ---------------- Arduino ----------------
void setup() {
  Serial.begin(SERIAL_BAUD);

  uint16_t id = tft.readID();
  if (FORCE_ID != 0) id = FORCE_ID;
  else if (id == 0xD3D3 || id == 0x0000 || id == 0xFFFF) id = 0x9341;

  tft.begin(id);
  tft.setRotation(1);          // landscape. Ulta dikhe to 3 karo.
  computeLayout();

  drawSplash();
  drawUI();
}

void loop() {
  while (Serial.available()) {
    char c = Serial.read();
    if (c == '\n') {
      if (!ovf) {
        line[n] = 0;
        handleLine(line);
      }
      n = 0;
      ovf = false;
    } else if (c != '\r') {
      if (n < sizeof(line) - 1) line[n++] = c;
      else ovf = true;
    }
  }

  drawUptime();

  if (linkOk && millis() - lastRx > LINK_TIMEOUT_MS) {
    linkOk = false;
    drawLink();
  }
}