// WS2812 strip (up to 500 LEDs) + Waveshare RP2040-Zero + 433 MHz remote, 149 smooth effects.
// Wiring, controls, settings and the effect list are described in README.md.

#include <Adafruit_NeoPixel.h>
#include <RCSwitch.h>
#include <EEPROM.h>
#include <math.h>

#define STRIP_PIN   0
#define STRIP_COUNT 64
#define MAX_LEDS    500
#define BRIGHTNESS  10
#define DITHER      0
#define MIN_LEVEL   0.35f

#define FRAME_US    5000
#define XFADE_MS    1500
#define AUTO_MS     30000
#define LONG_MS     1000
#define SETUP_MS    5000
#define DOUBLE_MS   400
#define SETUP_LEVEL 40      // independent of the user brightness
#define MIN_LEDS    8       // effects divide by N-1, N/8 etc.; fewer LEDs are not supported

#define FADE_MS     500

#define ONBOARD_PIN 16      // on-board WS2812

// 433 MHz remote button codes
#define RF_PIN        2
#define RF_GAP_MS     200
#define RF_REPEAT_MS  150
#define RF_ONOFF      0xD1001
#define RF_LIGHT      0xD1004
#define RF_BRIGHT_UP  0xD1005
#define RF_BRIGHT_DN  0xD1006
#define RF_COLOR      0xD1007   // 100% button
#define RF_SHADE      0xD1008   // 50% button
#define RF_STEADY     0xD1009   // 25% button
#define RF_MODE_UP    0xD100B
#define RF_SPEED_DN   0xD100D
#define RF_SPEED_UP   0xD100F
#define RF_MODE_DN    0xD1011

int N = STRIP_COUNT;        // actual strip length; buffers are sized for MAX_LEDS

Adafruit_NeoPixel strip(N, STRIP_PIN, NEO_GRB + NEO_KHZ800);
Adafruit_NeoPixel onboard(1, ONBOARD_PIN, NEO_GRB + NEO_KHZ800);
RCSwitch rf;

// ---------- color and helpers ----------

struct RGB { float r, g, b; };

// Particle: life < 0 means the slot is free
struct Particle { float pos, vel, life; RGB c; };

// Fire simulation state
struct FireState { float heat[MAX_LEDS], old[MAX_LEDS], acc; };

// Settings stored in flash. Declared here rather than next to the save functions: the Arduino IDE
// inserts function prototypes at the top of the file, so the type must be declared earlier
struct Settings {
  uint32_t magic;
  uint8_t mode;
  bool autoMode;
  float brightness, speed;
  uint32_t autoMs;
  uint16_t numLeds;  // added later: older records hold 0xFFFF here, STRIP_COUNT is used then
  // single-color mode (added later; out-of-range values fall back to defaults)
  uint8_t colorOn, colorIdx, shadeIdx, colorFx;
};

RGB bufA[MAX_LEDS], bufB[MAX_LEDS], mixBuf[MAX_LEDS];
RGB *cur = bufA;   // frame of the current effect
RGB *prv = bufB;   // frame of the previous effect (for crossfades)

float frac(float x) { return x - floorf(x); }
float clamp01(float x) { return x < 0 ? 0 : (x > 1 ? 1 : x); }
float smooth(float x) { x = clamp01(x); return x * x * (3 - 2 * x); }
float rnd() { return random(10000) / 10000.0f; }

RGB lerp(RGB a, RGB b, float t) {
  return {a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t};
}

RGB mul(RGB c, float k) { return {c.r * k, c.g * k, c.b * k}; }

void addTo(RGB &a, RGB c) { a.r += c.r; a.g += c.g; a.b += c.b; }

void fill(RGB *b, RGB c) {
  for (int i = 0; i < N; i++) b[i] = c;
}

// h: hue in turns (0..1); s, v: 0..1
RGB hsv(float h, float s = 1, float v = 1) {
  h = frac(h) * 6;
  int i = (int)h;
  float f = h - i;
  float p = v * (1 - s), q = v * (1 - s * f), t = v * (1 - s * (1 - f));
  switch (i) {
    case 0:  return {v, t, p};
    case 1:  return {q, v, p};
    case 2:  return {p, v, t};
    case 3:  return {p, q, v};
    case 4:  return {t, p, v};
    default: return {v, p, q};
  }
}

// Palette color with smooth blending between key colors
RGB palette(const RGB *p, int n, float pos, bool wrap = true) {
  if (wrap) pos = frac(pos) * n;
  else      pos = clamp01(pos) * (n - 1);
  int i = (int)pos;
  float f = pos - i;
  int j = wrap ? (i + 1) % n : min(i + 1, n - 1);
  return lerp(p[i % n], p[j], f);
}

// Smooth 1D noise, 0..1
float hash1(int32_t i) {
  uint32_t n = (uint32_t)i * 374761393u;
  n = (n ^ (n >> 13)) * 1274126177u;
  n ^= n >> 16;
  return (n & 0xFFFFFF) / 16777215.0f;
}

float noise1(float x) {
  float fl = floorf(x);
  int i = (int)fl;
  float f = smooth(x - fl);
  return hash1(i) + (hash1(i + 1) - hash1(i)) * f;
}

void fadeAll(RGB *b, float k) {
  for (int i = 0; i < N; i++) { b[i].r *= k; b[i].g *= k; b[i].b *= k; }
}

// Soft spot at a fractional position: light is spread over neighboring LEDs
void drawSpot(RGB *b, float pos, float radius, RGB c) {
  int from = max((int)ceilf(pos - radius), 0);
  int to = min((int)floorf(pos + radius), N - 1);
  for (int i = from; i <= to; i++) {
    float d = fabsf(i - pos) / radius;
    if (d >= 1) continue;
    float w = 0.5f + 0.5f * cosf(PI * d);
    b[i].r = max(b[i].r, c.r * w);
    b[i].g = max(b[i].g, c.g * w);
    b[i].b = max(b[i].b, c.b * w);
  }
}

float gT;  // time of the effect being rendered (used by sparkle color functions)

// Sparkles: fade in smoothly (attack is the fraction of life) and fade out
void sparkles(RGB *b, Particle *s, int m, float dt, float rate, float durMin, float durMax,
              float attack, RGB (*color)(), bool init) {
  if (init) { for (int k = 0; k < m; k++) s[k].life = -1; return; }
  if (rnd() < rate * dt) {
    for (int k = 0; k < m; k++) {
      if (s[k].life < 0) {
        s[k] = {(float)random(N), 1 / (durMin + rnd() * (durMax - durMin)), 0, color()};
        break;
      }
    }
  }
  for (int k = 0; k < m; k++) {
    if (s[k].life < 0) continue;
    s[k].life += dt * s[k].vel;  // vel is the aging rate here
    if (s[k].life >= 1) { s[k].life = -1; continue; }
    float l = s[k].life;
    float e = smooth(l < attack ? l / attack : 1 - (l - attack) / (1 - attack));
    drawSpot(b, s[k].pos, 1, mul(s[k].c, e));
  }
}

// ---------- effects ----------
// b: frame buffer, t: effect time in seconds (speed applied), dt: frame time,
// init: first call (reset internal state)

void fxRainbow(RGB *b, float t, float dt, bool init) {
  for (int i = 0; i < N; i++) b[i] = hsv(i / (float)N - t * 0.05f);
}

void fxSoftWipe(RGB *b, float t, float dt, bool init) {
  static const RGB colors[] = {{1, 0, 0}, {1, 0.45f, 0}, {0, 1, 0.2f}, {0, 0.6f, 1}, {0.3f, 0, 1}, {1, 0, 0.6f}};
  const int n = sizeof(colors) / sizeof(colors[0]);
  const float PERIOD = 4, EDGE = 12;  // EDGE: soft edge width in LEDs
  float ph = t / PERIOD;
  int k = (int)ph;
  float front = min(frac(ph) / 0.7f, 1.0f) * (N - 1 + EDGE);
  for (int i = 0; i < N; i++) {
    b[i] = lerp(colors[k % n], colors[(k + 1) % n], smooth((front - i) / EDGE));
  }
}

void fxBreathe(RGB *b, float t, float dt, bool init) {
  float v = 0.15f + 0.85f * (0.5f - 0.5f * cosf(TWO_PI * t / 5));
  for (int i = 0; i < N; i++) b[i] = hsv(t * 0.03f + i * 0.003f, 1, v);
}

// The comet is computed analytically from its position, with no frame-to-frame fading:
// a pixel's brightness is a continuous function of the head position, so it cannot step.
// The head has a flat top one LED wide, so at any position at least one LED sits at full
// brightness: the peak does not pulse as the head moves between LEDs.
void fxComet(RGB *b, float t, float dt, bool init) {
  const float SPAN = N + 20;                  // head path length, LEDs
  const float VEL = 0.25f * SPAN;             // LEDs per second
  const float TAIL = 0.35f * VEL;             // tail decay length, LEDs
  float pos = frac(t * 0.25f) * SPAN - 10;
  for (int i = 0; i < N; i++) {
    float v = 0, hueAge = 0;
    // k = 1: the previous lap's comet running past the end, so the tail does not vanish at the wrap
    for (int k = 0; k < 2; k++) {
      float d = pos + k * SPAN - i;           // > 0: LED is behind the head
      float e = d + 0.5f;                     // flat top covers e = 0..1, centered on the head
      float w = e < 0 ? expf(-sq(e / 2.0f)) : (e <= 1 ? 1.0f : expf(-(e - 1) / TAIL));
      if (w > v) { v = w; hueAge = d > 0 ? d / VEL : 0; }
    }
    b[i] = hsv((t - hueAge) * 0.1f, 1, v);    // the tail keeps the color the head had when it passed
  }
}

void fxScanner(RGB *b, float t, float dt, bool init) {
  fadeAll(b, expf(-dt / 0.2f));
  float pos = (N - 1) * (0.5f - 0.5f * cosf(TWO_PI * t / 3));
  drawSpot(b, pos, 2.5f, hsv(t * 0.02f));
}

void fxTwinkle(RGB *b, float t, float dt, bool init) {
  static float life[MAX_LEDS], speed[MAX_LEDS], hue[MAX_LEDS];
  if (init) for (int i = 0; i < N; i++) life[i] = -1;
  if (rnd() < 8 * dt) {
    int i = random(N);
    if (life[i] < 0) { life[i] = 0; speed[i] = 1 / (0.7f + 1.5f * rnd()); hue[i] = rnd(); }
  }
  for (int i = 0; i < N; i++) {
    if (life[i] >= 0) {
      life[i] += dt * speed[i];
      if (life[i] >= 1) life[i] = -1;
    }
    b[i] = hsv(hue[i], 0.7f, life[i] >= 0 ? sinf(PI * life[i]) : 0);
  }
}

// Fire (after Fire2012) on a segment of length len:
// simulated at 60 Hz, smoothly interpolated between steps
const float FIRE_STEP = 1 / 60.0f;
const RGB firePal[] = {{0, 0, 0}, {0.8f, 0, 0}, {1, 0.45f, 0}, {1, 0.85f, 0.3f}};

void fireStep(FireState &f, int len, float dt, bool init) {
  if (init) { memset(&f, 0, sizeof(f)); return; }
  const float cooling = (550.0f / len + 2) / 255;
  f.acc += dt;
  while (f.acc >= FIRE_STEP) {
    f.acc -= FIRE_STEP;
    memcpy(f.old, f.heat, sizeof(f.heat));
    for (int i = 0; i < len; i++) f.heat[i] = max(0.0f, f.heat[i] - rnd() * cooling);
    for (int k = len - 1; k >= 2; k--) f.heat[k] = (f.heat[k - 1] + 2 * f.heat[k - 2]) / 3;
    if (rnd() < 0.47f) {
      int y = random(min(7, len));
      f.heat[y] = min(1.0f, f.heat[y] + 0.63f + 0.37f * rnd());
    }
  }
}

float fireHeat(const FireState &f, int i) {
  return f.old[i] + (f.heat[i] - f.old[i]) * (f.acc / FIRE_STEP);
}

void fxFire(RGB *b, float t, float dt, bool init) {
  static FireState f;
  fireStep(f, N, dt, init);
  for (int i = 0; i < N; i++) b[i] = palette(firePal, 4, fireHeat(f, i), false);
}

void fxOcean(RGB *b, float t, float dt, bool init) {
  static const RGB pal[] = {{0, 0.02f, 0.15f}, {0, 0.15f, 0.5f}, {0, 0.45f, 0.7f}, {0.2f, 0.8f, 0.9f}, {0, 0.3f, 0.6f}, {0.5f, 0.9f, 1}};
  for (int i = 0; i < N; i++) {
    float pos = 0.5f + 0.25f * sinf(i * 0.15f + t * 0.7f) + 0.25f * sinf(i * 0.07f - t * 0.4f);
    b[i] = palette(pal, 6, pos);
  }
}

void fxPlasma(RGB *b, float t, float dt, bool init) {
  for (int i = 0; i < N; i++) {
    float v = sinf(i * 0.17f + t * 0.9f) + sinf(i * 0.11f - t * 0.6f) + sinf(i * 0.09f + t * 0.45f);
    float val = 0.55f + 0.45f * sinf(i * 0.09f + t * 0.5f + v);
    b[i] = hsv(v * 0.12f + t * 0.02f, 0.9f, val);
  }
}

void fxLava(RGB *b, float t, float dt, bool init) {
  static const RGB pal[] = {{0.05f, 0, 0}, {0.5f, 0, 0}, {1, 0.25f, 0}, {1, 0.6f, 0.05f}, {0.6f, 0.05f, 0}, {0.2f, 0, 0}};
  for (int i = 0; i < N; i++) {
    float pos = i * 0.7f / N + t * 0.04f + 0.15f * sinf(i * 0.1f + t * 0.5f);
    b[i] = palette(pal, 6, pos);
  }
}

void fxDualComets(RGB *b, float t, float dt, bool init) {
  fadeAll(b, expf(-dt / 0.3f));
  float pos = (N - 1) * (0.5f - 0.5f * cosf(TWO_PI * t / 5));
  float hue = t * 0.05f;
  drawSpot(b, pos, 2, hsv(hue));
  drawSpot(b, N - 1 - pos, 2, hsv(hue + 0.5f));  // colors mix where the comets meet
}

void fxTheater(RGB *b, float t, float dt, bool init) {
  for (int i = 0; i < N; i++) {
    float w = 0.5f + 0.5f * cosf(TWO_PI * (i / 4.0f - t * 0.8f));
    b[i] = hsv(i / (float)N + t * 0.05f, 1, w * w * w);
  }
}

void fxColorCycle(RGB *b, float t, float dt, bool init) {
  fill(b, hsv(t * 0.05f));
}

void fxRainbowWave(RGB *b, float t, float dt, bool init) {
  for (int i = 0; i < N; i++) b[i] = hsv(i * 0.5f / N + 0.25f * sinf(t * 0.8f + i * 0.05f) + t * 0.02f);
}

void fxDoubleRainbow(RGB *b, float t, float dt, bool init) {
  for (int i = 0; i < N; i++) {
    float v = 0.6f + 0.4f * sinf(i * 0.2f - t * 1.5f);
    b[i] = hsv(i * 2.0f / N - t * 0.08f, 1, v);
  }
}

void fxCenterRainbow(RGB *b, float t, float dt, bool init) {
  for (int i = 0; i < N; i++) {
    float d = fabsf(i - (N - 1) / 2.0f) / (N / 2.0f);
    b[i] = hsv(d * 0.5f - t * 0.1f);
  }
}

void fxGradient(RGB *b, float t, float dt, bool init) {
  RGB c1 = hsv(t * 0.03f), c2 = hsv(t * 0.03f + 0.35f);
  for (int i = 0; i < N; i++) {
    b[i] = lerp(c1, c2, smooth(0.5f + 0.5f * sinf(i * TWO_PI / N + t * 0.5f)));
  }
}

void fxSunset(RGB *b, float t, float dt, bool init) {
  static const RGB pal[] = {{0.1f, 0, 0.15f}, {0.6f, 0, 0.3f}, {1, 0.2f, 0.05f}, {1, 0.55f, 0}, {1, 0.85f, 0.3f}, {0.4f, 0.05f, 0.25f}};
  for (int i = 0; i < N; i++) {
    b[i] = palette(pal, 6, i * 0.8f / N + t * 0.03f + 0.1f * sinf(i * 0.12f + t * 0.4f));
  }
}

void fxForest(RGB *b, float t, float dt, bool init) {
  static const RGB pal[] = {{0, 0.15f, 0}, {0.1f, 0.4f, 0}, {0.3f, 0.6f, 0.05f}, {0, 0.3f, 0.1f}, {0.5f, 0.5f, 0}, {0.05f, 0.25f, 0.05f}};
  for (int i = 0; i < N; i++) {
    b[i] = palette(pal, 6, i * 0.6f / N + t * 0.025f + 0.15f * noise1(i * 0.1f + t * 0.3f));
  }
}

void fxAurora(RGB *b, float t, float dt, bool init) {
  for (int i = 0; i < N; i++) {
    float g = sq(noise1(i * 0.08f + t * 0.3f));
    float p = sq(noise1(i * 0.05f - t * 0.2f + 100));
    float v = 0.4f + 0.6f * noise1(i * 0.15f + t * 0.5f + 50);
    b[i] = mul({0.5f * p, 0.9f * g, 0.4f * g + 0.7f * p}, v);
  }
}

void fxIce(RGB *b, float t, float dt, bool init) {
  static const RGB pal[] = {{0, 0.05f, 0.2f}, {0, 0.3f, 0.6f}, {0.5f, 0.8f, 1}, {1, 1, 1}, {0.2f, 0.5f, 0.9f}};
  for (int i = 0; i < N; i++) {
    b[i] = palette(pal, 5, i * 0.5f / N - t * 0.04f + 0.1f * sinf(i * 0.2f + t * 0.7f));
  }
}

void fxPastel(RGB *b, float t, float dt, bool init) {
  for (int i = 0; i < N; i++) b[i] = hsv(i / (float)N + t * 0.04f, 0.45f, 1);
}

void fxWarmCool(RGB *b, float t, float dt, bool init) {
  const RGB warm = {1, 0.55f, 0.2f}, cool = {0.7f, 0.85f, 1};
  for (int i = 0; i < N; i++) b[i] = lerp(warm, cool, 0.5f + 0.5f * sinf(i * 0.08f + t * 0.4f));
}

void fxPolice(RGB *b, float t, float dt, bool init) {
  float s = sinf(TWO_PI * t * 1.2f);
  float left = max(0.0f, s), right = max(0.0f, -s);
  for (int i = 0; i < N; i++) {
    float x = smooth((i - (N / 2 - 3)) / 6.0f);  // soft border between the halves
    b[i] = {left * (1 - x), 0, right * x};
  }
}

void fxHeartbeat(RGB *b, float t, float dt, bool init) {
  float ph = fmodf(t, 1.2f);
  float e = expf(-sq((ph - 0.08f) / 0.06f)) + 0.6f * expf(-sq((ph - 0.33f) / 0.07f));
  for (int i = 0; i < N; i++) {
    float d = fabsf(i - (N - 1) / 2.0f) / (N / 2.0f);
    float v = e * (1 - 0.7f * d) + 0.08f;
    b[i] = {v, 0, 0.1f * v};
  }
}

void fxCandle(RGB *b, float t, float dt, bool init) {
  for (int i = 0; i < N; i++) {
    float v = 0.6f + 0.4f * (0.7f * noise1(t * 3 + i * 0.05f) + 0.3f * noise1(t * 7 + i * 0.1f + 30));
    b[i] = mul({1, 0.45f, 0.08f}, v);
  }
}

void fxMeteorRain(RGB *b, float t, float dt, bool init) {
  static float tau[MAX_LEDS];  // each LED has its own decay rate for a sparkling tail
  if (init) for (int i = 0; i < N; i++) tau[i] = 0.1f + rnd() * 0.6f;
  for (int i = 0; i < N; i++) {
    float k = expf(-dt / tau[i]);
    b[i] = mul(b[i], k);
  }
  float pos = N + 5 - frac(t * 0.35f) * (N + 25);
  drawSpot(b, pos, 1.5f, {0.8f, 0.85f, 1});
}

void fxBalls(RGB *b, float t, float dt, bool init) {
  static float h[3], v[3];
  static const RGB colors[3] = {{1, 0, 0}, {0, 1, 0.1f}, {0, 0.3f, 1}};
  const float G = 1.5f, V0 = sqrtf(2 * G), damp[3] = {0.9f, 0.85f, 0.8f};
  if (init) for (int k = 0; k < 3; k++) { h[k] = 0; v[k] = V0 * (0.8f + 0.1f * k); }
  fadeAll(b, expf(-dt / 0.08f));
  for (int k = 0; k < 3; k++) {
    v[k] -= G * dt;
    h[k] += v[k] * dt;
    if (h[k] < 0) {
      h[k] = 0;
      v[k] = -v[k] * damp[k];
      if (v[k] < 0.25f) v[k] = V0;
    }
    drawSpot(b, h[k] * (N - 1), 1.5f, colors[k]);
  }
}

void fxSinelon(RGB *b, float t, float dt, bool init) {
  fadeAll(b, expf(-dt / 0.3f));
  for (int k = 0; k < 3; k++) {
    float pos = (N - 1) * (0.5f + 0.5f * sinf(t * (0.9f + 0.4f * k)));
    drawSpot(b, pos, 1.5f, hsv(t * 0.05f + k / 3.0f));
  }
}

void fxJuggle(RGB *b, float t, float dt, bool init) {
  fadeAll(b, expf(-dt / 0.2f));
  for (int k = 0; k < 8; k++) {
    float pos = (N - 1) * (0.5f + 0.5f * sinf(t * (0.5f + 0.15f * k) + k));
    drawSpot(b, pos, 1.2f, hsv(k / 8.0f));
  }
}

RGB confettiColor() { return hsv(gT * 0.05f + rnd() * 0.3f); }

void fxConfetti(RGB *b, float t, float dt, bool init) {
  static Particle s[32];
  fill(b, {0, 0, 0});
  sparkles(b, s, 32, dt, 30, 0.4f, 1.0f, 0.2f, confettiColor, init);
}

RGB starColor() { return hsv(0.55f + rnd() * 0.15f, rnd() * 0.35f, 1); }

void fxStarrySky(RGB *b, float t, float dt, bool init) {
  static Particle s[24];
  fill(b, {0, 0.03f, 0.2f});
  sparkles(b, s, 24, dt, 8, 1.5f, 4, 0.5f, starColor, init);
}

RGB whiteColor() { return {1, 1, 1}; }

void fxSnow(RGB *b, float t, float dt, bool init) {
  static Particle s[32];
  fill(b, {0.15f, 0.15f, 0.2f});
  sparkles(b, s, 32, dt, 20, 0.3f, 0.8f, 0.15f, whiteColor, init);
}

void fxStorm(RGB *b, float t, float dt, bool init) {
  static float age, center, width;
  if (init) { age = 99; return; }
  for (int i = 0; i < N; i++) {
    float n = noise1(i * 0.08f + t * 0.2f);
    b[i] = {0.06f + 0.06f * n, 0.03f, 0.18f + 0.12f * n};
  }
  age += dt;
  if (age > 1.5f && rnd() < 0.4f * dt) { age = 0; center = random(N); width = 8 + rnd() * 20; }
  // lightning: several quickly decaying flashes
  static const float at[] = {0, 0.12f, 0.3f}, amp[] = {1, 0.6f, 0.9f};
  float e = 0;
  for (int k = 0; k < 3; k++) if (age >= at[k]) e += amp[k] * expf(-(age - at[k]) / 0.07f);
  if (e < 0.003f) return;
  for (int i = 0; i < N; i++) {
    float w = smooth(1 - fabsf(i - center) / width);
    addTo(b[i], mul({0.8f, 0.85f, 1}, e * w));
  }
}

void fxRunningWaves(RGB *b, float t, float dt, bool init) {
  RGB c = hsv(t * 0.03f);
  for (int i = 0; i < N; i++) b[i] = mul(c, sq(0.5f + 0.5f * sinf(i * 0.3f - t * 3)));
}

void fxInterference(RGB *b, float t, float dt, bool init) {
  RGB c1 = hsv(t * 0.02f), c2 = hsv(t * 0.02f + 0.5f);
  for (int i = 0; i < N; i++) {
    b[i] = mul(c1, 0.5f + 0.5f * sinf(i * 0.25f - t * 2));
    addTo(b[i], mul(c2, 0.5f + 0.5f * sinf(i * 0.18f + t * 1.5f)));
  }
}

void fxRaindrops(RGB *b, float t, float dt, bool init) {
  static Particle d[8];  // pos: drop center, life: age in seconds
  if (init) { for (int k = 0; k < 8; k++) d[k].life = -1; return; }
  fill(b, {0, 0.04f, 0.1f});
  if (rnd() < 1.5f * dt) {
    for (int k = 0; k < 8; k++) {
      if (d[k].life < 0) { d[k] = {(float)random(N), 0, 0, hsv(0.5f + rnd() * 0.15f, 0.6f, 1)}; break; }
    }
  }
  for (int k = 0; k < 8; k++) {
    if (d[k].life < 0) continue;
    d[k].life += dt;
    if (d[k].life > 2) { d[k].life = -1; continue; }
    float r = d[k].life * 12, e = sq(1 - d[k].life / 2);
    drawSpot(b, d[k].pos - r, 1.5f, mul(d[k].c, e));
    drawSpot(b, d[k].pos + r, 1.5f, mul(d[k].c, e));
    if (d[k].life < 0.3f) drawSpot(b, d[k].pos, 1.5f, mul(d[k].c, 1 - d[k].life / 0.3f));
  }
}

void fxFireworks(RGB *b, float t, float dt, bool init) {
  static Particle rocket[2], sp[40];
  const float G = 40;  // "gravity", LEDs/s²
  if (init) {
    for (int k = 0; k < 2; k++) rocket[k].life = -1;
    for (int k = 0; k < 40; k++) sp[k].life = -1;
    return;
  }
  fadeAll(b, expf(-dt / 0.15f));
  if (rnd() < 0.8f * dt) {
    for (int k = 0; k < 2; k++) {
      if (rocket[k].life < 0) {
        float h = N * (0.45f + 0.5f * rnd());
        rocket[k] = {0, sqrtf(2 * G * h), 0, hsv(rnd())};
        break;
      }
    }
  }
  for (int k = 0; k < 2; k++) {
    Particle &r = rocket[k];
    if (r.life < 0) continue;
    r.vel -= G * dt;
    r.pos += r.vel * dt;
    drawSpot(b, r.pos, 1.2f, {0.6f, 0.4f, 0.15f});
    if (r.vel > 2) continue;
    r.life = -1;  // burst
    int made = 0;
    for (int j = 0; j < 40 && made < 12; j++) {
      if (sp[j].life >= 0) continue;
      sp[j] = {r.pos, (rnd() * 2 - 1) * 18, 0, lerp(r.c, {1, 1, 1}, rnd() * 0.3f)};
      made++;
    }
  }
  for (int j = 0; j < 40; j++) {
    Particle &s = sp[j];
    if (s.life < 0) continue;
    s.vel = s.vel * expf(-dt * 1.5f) - 3 * dt;
    s.pos += s.vel * dt;
    s.life += dt / 1.4f;
    if (s.life >= 1) { s.life = -1; continue; }
    drawSpot(b, s.pos, 1.2f, mul(s.c, sq(1 - s.life)));
  }
}

void fxPendulums(RGB *b, float t, float dt, bool init) {
  fadeAll(b, expf(-dt / 0.12f));
  for (int k = 0; k < 6; k++) {
    float pos = (N - 1) * (0.5f + 0.45f * sinf(TWO_PI * t * (0.3f + k * 0.02f)));
    drawSpot(b, pos, 1.5f, hsv(k / 6.0f));
  }
}

void fxTide(RGB *b, float t, float dt, bool init) {
  float level = N * (0.5f - 0.5f * cosf(TWO_PI * t / 8));
  for (int i = 0; i < N; i++) {
    RGB c = lerp({0, 0.1f, 0.6f}, {0.1f, 0.8f, 0.9f}, i / (float)N);
    b[i] = mul(c, smooth((level - i) / 5 + 0.5f));
  }
}

void fxCaterpillar(RGB *b, float t, float dt, bool init) {
  float c = frac(t * 0.08f) * (N + 30) - 15;
  float len = 3 + 6 * (0.5f + 0.5f * sinf(t * 4));
  for (int i = 0; i < N; i++) {
    float w = smooth((len - fabsf(i - c)) / 2 + 0.5f);
    b[i] = hsv(0.3f + (i - c) / 40, 1, w);
  }
}

void fxBreathWave(RGB *b, float t, float dt, bool init) {
  for (int i = 0; i < N; i++) {
    float v = 0.5f + 0.5f * sinf(TWO_PI * (t * 0.2f + i / (float)N));
    b[i] = hsv(0.75f + 0.15f * sinf(t * 0.3f + i * 0.05f), 0.9f, 0.1f + 0.9f * v * v);
  }
}

void fxSegments(RGB *b, float t, float dt, bool init) {
  static const RGB colors[] = {{1, 0, 0}, {1, 0.7f, 0}, {0, 0.8f, 0.2f}, {0, 0.3f, 1}};
  for (int i = 0; i < N; i++) {
    float pos = (i + t * 6) / 8;
    int k = (int)floorf(pos);
    b[i] = lerp(colors[k & 3], colors[(k + 1) & 3], smooth((frac(pos) - 0.75f) / 0.25f));
  }
}

void fxKaleidoscope(RGB *b, float t, float dt, bool init) {
  for (int i = 0; i < N; i++) {
    float x = fabsf(i - (N - 1) / 2.0f);  // mirrored around the center
    float v = sinf(x * 0.25f + t) + sinf(x * 0.13f - t * 1.3f);
    b[i] = hsv(v * 0.15f + t * 0.03f, 1, 0.6f + 0.4f * sinf(x * 0.3f - t * 2));
  }
}

void fxMatrix(RGB *b, float t, float dt, bool init) {
  static Particle d[10];
  if (init) { for (int k = 0; k < 10; k++) d[k].life = -1; return; }
  fadeAll(b, expf(-dt / 0.25f));
  if (rnd() < 3 * dt) {
    for (int k = 0; k < 10; k++) {
      if (d[k].life < 0) { d[k] = {(float)N, -(8 + rnd() * 14), 0, {0.1f, 1, 0.2f}}; break; }
    }
  }
  for (int k = 0; k < 10; k++) {
    if (d[k].life < 0) continue;
    d[k].pos += d[k].vel * dt;
    if (d[k].pos < -3) { d[k].life = -1; continue; }
    drawSpot(b, d[k].pos, 1.2f, d[k].c);
    drawSpot(b, d[k].pos, 0.8f, {0.6f, 1, 0.6f});
  }
}

void fxXmas(RGB *b, float t, float dt, bool init) {
  static const RGB colors[] = {{1, 0, 0}, {0, 0.8f, 0}, {1, 0.6f, 0.1f}, {0, 0.2f, 1}};
  for (int i = 0; i < N; i++) {
    b[i] = mul(colors[i & 3], 0.3f + 0.7f * noise1(t * 0.8f + i * 7.3f));
  }
}

void fxLavaLamp(RGB *b, float t, float dt, bool init) {
  static const RGB colors[] = {{1, 0.3f, 0}, {1, 0, 0.1f}, {0.8f, 0, 0.6f}, {1, 0.7f, 0}};
  fill(b, {0.15f, 0, 0.08f});
  for (int k = 0; k < 4; k++) {
    float c = (N - 1) * (0.5f + 0.45f * sinf(t * (0.13f + 0.05f * k) + k * 1.7f));
    float r = 5 + 2 * sinf(t * 0.3f + k);
    for (int i = 0; i < N; i++) addTo(b[i], mul(colors[k], expf(-sq((i - c) / r))));
  }
}

void fxNoise(RGB *b, float t, float dt, bool init) {
  for (int i = 0; i < N; i++) {
    float h = noise1(i * 0.06f + t * 0.25f) * 1.5f + t * 0.02f;
    b[i] = hsv(h, 1, 0.3f + 0.7f * noise1(i * 0.1f - t * 0.4f + 50));
  }
}

void fxCenterPulses(RGB *b, float t, float dt, bool init) {
  static Particle p[6];  // life: pulse age in seconds
  static float last;
  if (init) { for (int k = 0; k < 6; k++) p[k].life = -1; last = -99; return; }
  fadeAll(b, expf(-dt / 0.12f));
  if (t - last >= 0.9f || t < last) {
    last = t;
    for (int k = 0; k < 6; k++) {
      if (p[k].life < 0) { p[k] = {0, 0, 0, hsv(t * 0.07f)}; break; }
    }
  }
  for (int k = 0; k < 6; k++) {
    if (p[k].life < 0) continue;
    p[k].life += dt;
    float r = p[k].life * 18;
    if (r > N / 2 + 3) { p[k].life = -1; continue; }
    RGB c = mul(p[k].c, expf(-p[k].life * 0.8f));
    drawSpot(b, (N - 1) / 2.0f - r, 2.5f, c);
    drawSpot(b, (N - 1) / 2.0f + r, 2.5f, c);
  }
}

void fxGlitter(RGB *b, float t, float dt, bool init) {
  static Particle s[16];
  for (int i = 0; i < N; i++) b[i] = hsv(i / (float)N - t * 0.04f, 1, 0.75f);
  sparkles(b, s, 16, dt, 12, 0.3f, 0.6f, 0.2f, whiteColor, init);
}

// ---------- effects 51-99 ----------

float tri(float x) { return 1 - fabsf(2 * frac(x) - 1); }  // triangle wave 0..1..0

Particle *freeSlot(Particle *p, int m) {
  for (int k = 0; k < m; k++) if (p[k].life < 0) return &p[k];
  return nullptr;
}

void fxRainbowComet(RGB *b, float t, float dt, bool init) {
  fadeAll(b, expf(-dt / 0.5f));
  float pos = frac(t * 0.2f) * (N + 20) - 10;
  drawSpot(b, pos, 1.6f, hsv(pos / N));  // each tail LED keeps the color of its position
}

// Tail that changes color as it cools: h is the "temperature" of each LED
void heatTrail(RGB *b, float *h, const RGB *pal, int n, float pos, float dt, float tau) {
  float k = expf(-dt / tau);
  for (int i = 0; i < N; i++) {
    h[i] *= k;
    float d = fabsf(i - pos) / 1.6f;
    if (d < 1) h[i] = max(h[i], 0.5f + 0.5f * cosf(PI * d));
    b[i] = palette(pal, n, h[i], false);
  }
}

void fxFireComet(RGB *b, float t, float dt, bool init) {
  static const RGB pal[] = {{0, 0, 0}, {0.5f, 0, 0}, {1, 0.3f, 0}, {1, 0.75f, 0.2f}, {1, 1, 0.8f}};
  static float h[MAX_LEDS];
  if (init) memset(h, 0, sizeof(h));
  heatTrail(b, h, pal, 5, frac(t * 0.22f) * (N + 25) - 5, dt, 0.6f);
}

void fxIceComet(RGB *b, float t, float dt, bool init) {
  static const RGB pal[] = {{0, 0, 0}, {0, 0.05f, 0.4f}, {0, 0.4f, 0.9f}, {0.5f, 0.85f, 1}, {1, 1, 1}};
  static float h[MAX_LEDS];
  if (init) memset(h, 0, sizeof(h));
  heatTrail(b, h, pal, 5, N + 5 - frac(t * 0.22f) * (N + 25), dt, 0.6f);
}

void fxRoundDance(RGB *b, float t, float dt, bool init) {
  fadeAll(b, expf(-dt / 0.25f));
  for (int k = 0; k < 4; k++) {
    float pos = fmodf(t * 12 + k * (N + 4) / 4.0f, N + 4) - 2;
    drawSpot(b, pos, 1.5f, hsv(k / 4.0f + t * 0.03f));
  }
}

void fxChase(RGB *b, float t, float dt, bool init) {
  fadeAll(b, expf(-dt / 0.35f));
  drawSpot(b, frac(t * 0.2f) * (N + 20) - 10, 1.6f, hsv(t * 0.05f));
  drawSpot(b, frac(t * 0.27f + 0.5f) * (N + 20) - 10, 1.6f, hsv(t * 0.05f + 0.5f));
}

void fxConverge(RGB *b, float t, float dt, bool init) {
  fadeAll(b, expf(-dt / 0.2f));
  float ph = frac(t / 2.5f), c = (N - 1) / 2.0f;
  RGB col = hsv((int)(t / 2.5f) * 0.13f);
  if (ph < 0.8f) {
    float d = c * (1 - ph / 0.8f);
    drawSpot(b, c - d, 1.5f, col);
    drawSpot(b, c + d, 1.5f, col);
  } else {
    float f = (ph - 0.8f) / 0.2f;  // flash when they meet
    drawSpot(b, c, 2 + 10 * f, mul(lerp({1, 1, 1}, col, f), sq(1 - f)));
  }
}

void fxFireflies(RGB *b, float t, float dt, bool init) {
  static float pos[12], vel[12], ph[12], rate[12];
  if (init) {
    for (int k = 0; k < 12; k++) { pos[k] = rnd() * (N - 1); vel[k] = 0; ph[k] = rnd() * TWO_PI; rate[k] = 1.5f + rnd() * 2; }
  }
  fill(b, {0, 0, 0});
  for (int k = 0; k < 12; k++) {
    vel[k] = constrain((vel[k] + (rnd() - 0.5f) * 20 * dt) * expf(-dt * 0.5f), -3.0f, 3.0f);
    pos[k] += vel[k] * dt;
    if (pos[k] < 0)     { pos[k] = 0;     vel[k] = fabsf(vel[k]); }
    if (pos[k] > N - 1) { pos[k] = N - 1; vel[k] = -fabsf(vel[k]); }
    ph[k] = fmodf(ph[k] + rate[k] * dt, TWO_PI);
    float e = max(0.0f, sinf(ph[k]));
    drawSpot(b, pos[k], 1.5f, mul({0.7f, 1, 0.1f}, e * e * e));
  }
}

void fxBubbles(RGB *b, float t, float dt, bool init) {
  static Particle p[8];  // life: phase of the size wobble
  if (init) { for (int k = 0; k < 8; k++) p[k].life = -1; return; }
  fill(b, {0, 0.05f, 0.15f});
  if (rnd() < 1.5f * dt) {
    if (Particle *q = freeSlot(p, 8)) *q = {-2, 4 + rnd() * 6, 0, hsv(0.5f + rnd() * 0.1f, 0.5f, 1)};
  }
  for (int k = 0; k < 8; k++) {
    Particle &q = p[k];
    if (q.life < 0) continue;
    q.pos += q.vel * dt;
    q.life += dt;
    if (q.pos > N + 3) { q.life = -1; continue; }
    drawSpot(b, q.pos, 1.2f + 0.6f * (0.5f + 0.5f * sinf(q.life * 5)), q.c);
  }
}

void fxSparkler(RGB *b, float t, float dt, bool init) {
  static Particle s[48];
  static float acc;
  if (init) { for (int k = 0; k < 48; k++) s[k].life = -1; acc = 0; return; }
  fadeAll(b, expf(-dt / 0.05f));
  float src = (N - 1) * (0.5f + 0.35f * sinf(t * 0.4f));
  for (acc += dt * 120; acc >= 1; acc -= 1) {
    if (Particle *q = freeSlot(s, 48)) *q = {src, (rnd() * 2 - 1) * (5 + rnd() * 20), 0, {0, 0, 0}};
  }
  for (int k = 0; k < 48; k++) {
    Particle &q = s[k];
    if (q.life < 0) continue;
    q.pos += q.vel * dt;
    q.vel *= expf(-dt * 2);
    q.life += dt / 0.45f;
    if (q.life >= 1) { q.life = -1; continue; }
    drawSpot(b, q.pos, 1, mul(lerp({1, 1, 0.8f}, {1, 0.35f, 0}, q.life), 1 - q.life));
  }
  drawSpot(b, src, 1.5f, {1, 0.9f, 0.6f});
}

void fxCollision(RGB *b, float t, float dt, bool init) {
  fadeAll(b, expf(-dt / 0.15f));
  float ph = frac(t / 3), c = (N - 1) / 2.0f, h = (int)(t / 3) * 0.17f;
  if (ph < 0.6f) {
    float d = c * (1 - sq(ph / 0.6f));  // accelerating toward the center
    drawSpot(b, c - d, 2, hsv(h));
    drawSpot(b, c + d, 2, hsv(h + 0.5f));
  } else {
    float f = (ph - 0.6f) / 0.4f;
    drawSpot(b, c, 2 + f * N / 2, mul(lerp({1, 1, 1}, hsv(h + 0.25f), f), sq(1 - f)));
  }
}

void fxStack(RGB *b, float t, float dt, bool init) {
  static int filled;
  static float p, v, hold;
  if (init) { filled = 0; p = N + 1; v = 0; hold = 0; }
  float fade = 1;
  if (filled < N) {
    v += 150 * dt;
    p -= v * dt;
    if (p <= filled) { filled++; p = N + 1; v = 0; }
  } else {
    hold += dt;
    fade = 1 - smooth((hold - 1) / 1.5f);
    if (hold > 2.5f) { filled = 0; hold = 0; }
  }
  fill(b, {0, 0, 0});
  for (int i = 0; i < filled; i++) b[i] = hsv(i / (float)N, 1, fade);
  if (filled < N) drawSpot(b, p, 1, hsv(filled / (float)N));
}

void fxPingPong(RGB *b, float t, float dt, bool init) {
  fadeAll(b, expf(-dt / 0.08f));
  float pos = (N - 1) * tri(t * 0.4f);
  float e0 = expf(-pos / 3), e1 = expf(-(N - 1 - pos) / 3);  // paddles flash on impact
  for (int j = 0; j < 3; j++) {
    b[j] = mul({0, 0.4f, 1}, 0.3f + 0.7f * e0);
    b[N - 1 - j] = mul({1, 0.2f, 0}, 0.3f + 0.7f * e1);
  }
  drawSpot(b, pos, 1.3f, {1, 1, 1});
}

float win(float x, float from, float to) { return smooth((x - from) / 0.3f) * smooth((to - x) / 0.3f); }

void fxTrafficLight(RGB *b, float t, float dt, bool init) {
  float ph = fmodf(t, 8);
  float r = win(ph, -1, 3) + win(ph, 8, 12), y = win(ph, 3, 4) + win(ph, 7, 8), g = win(ph, 4, 7);
  for (int i = 0; i < N; i++) {
    float wr = smooth((N / 3.0f - i) / 2 + 0.5f), wg = smooth((i - 2 * N / 3.0f) / 2 + 0.5f);
    float wy = clamp01(1 - wr - wg);
    b[i] = mul({1, 0, 0}, r * wr);
    addTo(b[i], mul({1, 0.6f, 0}, y * wy));
    addTo(b[i], mul({0, 1, 0.1f}, g * wg));
  }
}

void fxLighthouse(RGB *b, float t, float dt, bool init) {
  float pos = frac(t / 4) * (N + 24) - 12;
  for (int i = 0; i < N; i++) b[i] = mul({1, 0.85f, 0.5f}, expf(-sq((i - pos) / 5)) + 0.03f);
}

void fxDNA(RGB *b, float t, float dt, bool init) {
  RGB c1 = hsv(t * 0.03f), c2 = hsv(t * 0.03f + 0.5f);
  for (int i = 0; i < N; i++) {
    b[i] = mul(c1, powf(0.5f + 0.5f * sinf(i * 0.35f + t * 2), 4));
    addTo(b[i], mul(c2, powf(0.5f + 0.5f * sinf(i * 0.35f - t * 2), 4)));
  }
}

void fxRadar(RGB *b, float t, float dt, bool init) {
  static float tp[3], te[3], last;
  if (init) { for (int k = 0; k < 3; k++) { tp[k] = random(N); te[k] = 0; } last = 0; }
  fadeAll(b, expf(-dt / 1.0f));
  float pos = frac(t / 3) * N;
  if (pos < last) tp[random(3)] = random(N);  // new lap: one target moves
  last = pos;
  drawSpot(b, pos, 1.5f, {0.1f, 1, 0.2f});
  for (int k = 0; k < 3; k++) {
    if (fabsf(pos - tp[k]) < 0.6f) te[k] = 1;
    te[k] *= expf(-dt / 1.5f);
    drawSpot(b, tp[k], 1.2f, mul({1, 0.9f, 0.3f}, te[k]));
  }
}

void fxCenterWaves(RGB *b, float t, float dt, bool init) {
  for (int i = 0; i < N; i++) {
    float d = fabsf(i - (N - 1) / 2.0f);
    b[i] = hsv(t * 0.04f + d * 0.01f, 1, sq(0.5f + 0.5f * sinf(d * 0.4f - t * 3)));
  }
}

void fxWaterfall(RGB *b, float t, float dt, bool init) {
  for (int i = 0; i < N; i++) {
    float v = sq(0.6f * noise1(i * 0.3f + t * 6) + 0.4f * noise1(i * 0.9f + t * 11 + 40));
    b[i] = mul(lerp({0, 0.2f, 0.6f}, {0.8f, 0.9f, 1}, v), 0.3f + 0.7f * v);
  }
}

void fxColorRain(RGB *b, float t, float dt, bool init) {
  static Particle d[12];
  if (init) { for (int k = 0; k < 12; k++) d[k].life = -1; return; }
  fadeAll(b, expf(-dt / 0.15f));
  if (rnd() < 5 * dt) {
    if (Particle *q = freeSlot(d, 12)) *q = {(float)N, -(15 + rnd() * 15), 0, hsv(rnd())};
  }
  for (int k = 0; k < 12; k++) {
    if (d[k].life < 0) continue;
    d[k].pos += d[k].vel * dt;
    if (d[k].pos < -3) { d[k].life = -1; continue; }
    drawSpot(b, d[k].pos, 1.2f, d[k].c);
  }
}

void fxBlooms(RGB *b, float t, float dt, bool init) {
  static Particle p[6];  // vel: aging rate, life: 0..1
  if (init) { for (int k = 0; k < 6; k++) p[k].life = -1; return; }
  fill(b, {0, 0, 0.03f});
  if (rnd() < 1.2f * dt) {
    if (Particle *q = freeSlot(p, 6)) *q = {(float)random(N), 1 / (2 + rnd() * 2), 0, hsv(rnd(), 0.8f)};
  }
  for (int k = 0; k < 6; k++) {
    Particle &q = p[k];
    if (q.life < 0) continue;
    q.life += dt * q.vel;
    if (q.life >= 1) { q.life = -1; continue; }
    float r = 1 + 5 * q.life, e = sinf(PI * q.life);
    for (int i = 0; i < N; i++) addTo(b[i], mul(q.c, e * expf(-sq((i - q.pos) / r))));
  }
}

void fxShimmer(RGB *b, float t, float dt, bool init) {
  static const RGB warm[] = {{1, 0.2f, 0}, {1, 0.6f, 0}, {0.8f, 0, 0.3f}};
  static const RGB cool[] = {{0, 0.3f, 1}, {0, 0.8f, 0.7f}, {0.4f, 0, 1}};
  float f = smooth(0.5f + 0.5f * sinf(t * 0.2f));
  for (int i = 0; i < N; i++) {
    float pos = i / (float)N + t * 0.03f;
    b[i] = lerp(palette(warm, 3, pos), palette(cool, 3, pos + 0.3f), f);
  }
}

void fxSun(RGB *b, float t, float dt, bool init) {
  float c = (N - 1) / 2.0f, pulse = 0.85f + 0.15f * sinf(t * 0.8f);
  for (int i = 0; i < N; i++) {
    float d = fabsf(i - c);
    float core = expf(-sq(d / 6));
    float corona = expf(-d / 14) * (0.6f + 0.4f * noise1(d * 0.3f - t * 1.5f + (i < c ? 0 : 50)));
    b[i] = mul(lerp({1, 0.35f, 0}, {1, 0.9f, 0.5f}, core), (core + 0.7f * corona) * pulse);
  }
}

void fxMoon(RGB *b, float t, float dt, bool init) {
  static Particle s[12];
  fill(b, {0, 0.01f, 0.06f});
  sparkles(b, s, 12, dt, 3, 1.5f, 4, 0.5f, starColor, init);
  float pos = frac(t * 0.02f) * (N + 16) - 8;
  for (int i = 0; i < N; i++) {
    float d = fabsf(i - pos);
    addTo(b[i], mul({0.8f, 0.85f, 1}, expf(-sq(d / 2.5f)) + 0.15f * expf(-d / 6)));
  }
}

void fxDawn(RGB *b, float t, float dt, bool init) {
  static const RGB pal[] = {{0, 0, 0.08f}, {0.3f, 0, 0.3f}, {1, 0.3f, 0}, {1, 0.8f, 0.4f}, {0.6f, 0.8f, 1}, {0.2f, 0.2f, 0.5f}};
  for (int i = 0; i < N; i++) {
    float x = i / (float)N;
    b[i] = mul(palette(pal, 6, t / 40 - x * 0.08f), 0.6f + 0.4f * (1 - x));
  }
}

void fxChameleon(RGB *b, float t, float dt, bool init) {
  float h = noise1(t * 0.15f) * 2;
  for (int i = 0; i < N; i++) {
    b[i] = hsv(h + 0.08f * noise1(i * 0.2f + t * 0.5f),
               0.6f + 0.4f * noise1(i * 0.15f - t * 0.3f + 20),
               0.5f + 0.5f * noise1(i * 0.1f + t * 0.7f + 60));
  }
}

void fxJellyfish(RGB *b, float t, float dt, bool init) {
  fill(b, {0, 0, 0.05f});
  float c = (N - 1) * (0.5f + 0.4f * sinf(t * 0.15f));
  float v = cosf(t * 0.15f);  // direction of motion: tentacles smoothly flow back
  float r = 4 + 3 * (0.5f + 0.5f * sinf(t * 1.5f));
  for (int i = 0; i < N; i++) {
    float d = i - c, behind = fabsf(d);
    float side = clamp01(0.5f + 2 * v * (d < 0 ? 1 : -1));
    float tail = side * expf(-behind / 12) * sq(0.5f + 0.5f * sinf(behind * 1.2f - t * 4)) * 0.6f;
    addTo(b[i], mul({0.8f, 0.2f, 1}, expf(-sq(d / r))));
    addTo(b[i], mul({0.3f, 0.5f, 1}, tail));
  }
}

void fxElectric(RGB *b, float t, float dt, bool init) {
  for (int i = 0; i < N; i++) {
    float v = clamp01(sq(noise1(i * 0.8f + t * 20) * noise1(i * 0.3f - t * 7 + 30)) * 8);
    b[i] = lerp({0.02f + 0.3f * v, 0.4f * v, 0.08f + v}, {1, 1, 1}, clamp01((v - 0.7f) / 0.3f));
  }
}

void fxTrain(RGB *b, float t, float dt, bool init) {
  float front = frac(t * 0.12f) * (N + 40) - 5;
  for (int i = 0; i < N; i++) {
    float rel = front - i;  // 0 is the train head
    float body = smooth(rel + 0.5f) * smooth(14 - rel);
    float window = sq(0.5f + 0.5f * cosf(TWO_PI * rel / 3));
    b[i] = mul({1, 0.7f, 0.25f}, body * (0.15f + 0.85f * window));
  }
  drawSpot(b, front + 0.5f, 1.5f, {1, 1, 0.9f});  // headlight
}

void fxEqualizer(RGB *b, float t, float dt, bool init) {
  static const RGB pal[] = {{0, 1, 0}, {1, 1, 0}, {1, 0, 0}};
  static float peak;
  if (init) peak = 0;
  float lvl = N * (0.15f + 0.85f * (0.7f * noise1(t * 2) + 0.3f * noise1(t * 6 + 10)));
  peak = lvl > peak ? lvl : max(lvl, peak - 12 * dt);
  for (int i = 0; i < N; i++) b[i] = mul(palette(pal, 3, i / (float)(N - 1), false), smooth(lvl - i + 0.5f));
  drawSpot(b, peak, 1, {1, 1, 1});
}

void fxBorder(RGB *b, float t, float dt, bool init) {
  RGB c1 = hsv(t * 0.02f), c2 = hsv(t * 0.02f + 0.45f);
  float x = N / 2.0f + N * 0.4f * sinf(t * 0.5f) + 3 * sinf(t * 1.7f);
  for (int i = 0; i < N; i++) b[i] = lerp(c1, c2, smooth((i - x) / 4 + 0.5f));
}

void fxChecker(RGB *b, float t, float dt, bool init) {
  RGB c1 = hsv(t * 0.02f), c2 = hsv(t * 0.02f + 0.5f);
  float f = 0.5f + 0.5f * sinf(t * 1.2f);
  for (int i = 0; i < N; i++) {
    float m = clamp01(0.5f + 2 * sinf(PI * (i + 0.5f) / 8));  // blocks of 8 with soft edges
    b[i] = lerp(c1, c2, m + (1 - 2 * m) * f);
  }
}

void fxSurf(RGB *b, float t, float dt, bool init) {
  float crest = frac(t / 6) * (N + 45) - 5;
  for (int i = 0; i < N; i++) {
    float d = i - crest;
    float h = d < 0 ? expf(d / 10) : expf(-sq(d / 2));  // steep front, gentle back
    b[i] = lerp({0, 0.15f, 0.4f}, {0, 0.6f, 0.8f}, h);
    addTo(b[i], mul({1, 1, 1}, 0.9f * powf(h, 6)));  // foam on the crest
  }
}

void fxEmbers(RGB *b, float t, float dt, bool init) {
  static const RGB pal[] = {{0.05f, 0, 0}, {0.5f, 0.02f, 0}, {1, 0.25f, 0}, {1, 0.55f, 0.1f}};
  for (int i = 0; i < N; i++) {
    float v = sq(0.7f * noise1(i * 0.25f + t * 0.4f) + 0.3f * noise1(i * 0.6f - t * 0.9f + 20));
    b[i] = palette(pal, 4, v, false);
  }
}

void fxDisco(RGB *b, float t, float dt, bool init) {
  const int SEG = N / 8 + 2;
  static float hueNow[MAX_LEDS / 8 + 2], huePrev[MAX_LEDS / 8 + 2];
  static int lastBeat;
  if (init) { for (int k = 0; k < SEG; k++) hueNow[k] = huePrev[k] = rnd(); lastBeat = -1; }
  int beat = (int)(t / 0.5f);
  if (beat != lastBeat) {
    lastBeat = beat;
    for (int k = 0; k < SEG; k++) { huePrev[k] = hueNow[k]; hueNow[k] = rnd(); }
  }
  float ph = frac(t / 0.5f), f = smooth(ph / 0.4f);
  float pulse = 0.6f + 0.4f * sq(0.5f + 0.5f * cosf(TWO_PI * ph));
  for (int i = 0; i < N; i++) {
    float pos = i / 8.0f;
    int k = (int)pos;
    RGB ca = lerp(hsv(huePrev[k]), hsv(hueNow[k]), f);
    RGB cb = lerp(hsv(huePrev[k + 1]), hsv(hueNow[k + 1]), f);
    b[i] = mul(lerp(ca, cb, smooth((frac(pos) - 0.8f) / 0.2f)), pulse);
  }
}

void fxBeacon(RGB *b, float t, float dt, bool init) {
  for (int i = 0; i < N; i++) {
    float v = 0.05f;
    for (int k = 0; k < 2; k++) v += expf(-sq((i - (frac(t * 0.8f + k * 0.5f) * (N + 16) - 8)) / 5));
    b[i] = mul({1, 0.45f, 0}, v);
  }
}

void fxRunningLight(RGB *b, float t, float dt, bool init) {
  fill(b, {0, 0, 0});
  drawSpot(b, (N - 1) * smooth(tri(t * 0.25f)), 1.3f, {1, 1, 1});
}

void fxRainbowFill(RGB *b, float t, float dt, bool init) {
  float level = (N + 6) * smooth(tri(t / 8)) - 3;
  for (int i = 0; i < N; i++) b[i] = hsv(i / (float)N + t * 0.02f, 1, smooth((level - i) / 3 + 0.5f));
}

void fxStarfall(RGB *b, float t, float dt, bool init) {
  static Particle stars[16], met[2];
  if (init) for (int k = 0; k < 2; k++) met[k].life = -1;
  fill(b, {0, 0.02f, 0.12f});
  sparkles(b, stars, 16, dt, 4, 1.5f, 4, 0.5f, starColor, init);
  if (init) return;
  if (rnd() < 0.5f * dt) {
    if (Particle *q = freeSlot(met, 2)) *q = {(float)random(N), (random(2) ? 1 : -1) * (25 + rnd() * 15), 0, {0.9f, 0.95f, 1}};
  }
  for (int k = 0; k < 2; k++) {
    Particle &q = met[k];
    if (q.life < 0) continue;
    q.pos += q.vel * dt;
    q.life += dt / 0.8f;
    if (q.life >= 1) { q.life = -1; continue; }
    float e = sinf(PI * q.life), dir = q.vel > 0 ? 1 : -1;
    for (int j = 0; j < 10; j++) drawSpot(b, q.pos - dir * j * 0.8f, 1.2f, mul(q.c, e * sq(1 - j / 10.0f)));
  }
}

// Palette flowing along the strip with a slight sway
void flow(RGB *b, const RGB *p, int n, float t, float scale, float speed) {
  for (int i = 0; i < N; i++) b[i] = palette(p, n, i * scale / N + t * speed + 0.08f * sinf(i * 0.15f + t * 0.6f));
}

void fxTropics(RGB *b, float t, float dt, bool init) {
  static const RGB pal[] = {{0, 0.8f, 0.6f}, {0.6f, 1, 0}, {1, 0.2f, 0.5f}, {1, 0.5f, 0}};
  flow(b, pal, 4, t, 1, 0.05f);
}

void fxNeon(RGB *b, float t, float dt, bool init) {
  static const RGB pal[] = {{1, 0, 0.8f}, {0, 1, 1}, {0.5f, 0, 1}, {0, 0.3f, 1}};
  flow(b, pal, 4, t, 1.2f, 0.07f);
}

void fxAutumn(RGB *b, float t, float dt, bool init) {
  static const RGB pal[] = {{1, 0.35f, 0}, {0.7f, 0.05f, 0}, {0.35f, 0.12f, 0.02f}, {1, 0.7f, 0}};
  flow(b, pal, 4, t, 0.8f, 0.03f);
}

void fxSpring(RGB *b, float t, float dt, bool init) {
  static const RGB pal[] = {{1, 0.4f, 0.6f}, {0.5f, 1, 0.3f}, {1, 1, 0.6f}, {0.6f, 0.8f, 1}};
  flow(b, pal, 4, t, 0.8f, 0.03f);
}

void fxCandy(RGB *b, float t, float dt, bool init) {
  static const RGB pal[] = {{1, 0, 0}, {1, 0, 0}, {1, 1, 1}, {1, 1, 1}};
  for (int i = 0; i < N; i++) b[i] = palette(pal, 4, (i + t * 4) / 12);
}

void fxCyberpunk(RGB *b, float t, float dt, bool init) {
  static const RGB pal[] = {{1, 0, 0.5f}, {0.4f, 0, 1}, {0, 0.8f, 1}, {0.1f, 0, 0.3f}};
  flow(b, pal, 4, t, 1, 0.06f);
}

void fxDesert(RGB *b, float t, float dt, bool init) {
  static const RGB pal[] = {{1, 0.75f, 0.4f}, {1, 0.45f, 0.1f}, {0.6f, 0.2f, 0.05f}, {0.1f, 0.2f, 0.6f}};
  flow(b, pal, 4, t, 0.7f, 0.02f);
}

RGB deepColor() { return hsv(0.45f + rnd() * 0.1f, 0.8f, 1); }

void fxDeep(RGB *b, float t, float dt, bool init) {
  static Particle s[16];
  for (int i = 0; i < N; i++) {
    float n = noise1(i * 0.1f + t * 0.2f);
    b[i] = {0, 0.05f + 0.08f * n, 0.15f + 0.1f * n};
  }
  sparkles(b, s, 16, dt, 3, 1.5f, 3, 0.3f, deepColor, init);
}

void fxBlueFire(RGB *b, float t, float dt, bool init) {
  static const RGB pal[] = {{0, 0, 0}, {0, 0, 0.6f}, {0.1f, 0.4f, 1}, {0.7f, 0.9f, 1}};
  static FireState f;
  fireStep(f, N, dt, init);
  for (int i = 0; i < N; i++) b[i] = palette(pal, 4, fireHeat(f, i), false);
}

void fxTwinFire(RGB *b, float t, float dt, bool init) {
  static FireState l, r;
  const int half = N / 2;
  fireStep(l, half, dt, init);
  fireStep(r, N - half, dt, init);
  for (int i = 0; i < half; i++) b[i] = palette(firePal, 4, fireHeat(l, i), false);
  for (int i = half; i < N; i++) b[i] = palette(firePal, 4, fireHeat(r, N - 1 - i), false);
}

void fxTwinkleRainbow(RGB *b, float t, float dt, bool init) {
  for (int i = 0; i < N; i++) b[i] = hsv(i / (float)N - t * 0.03f, 1, 0.35f + 0.65f * noise1(t * 1.5f + i * 5.7f));
}

// ---------- effects 100-149 ----------

const RGB WHITE = {1, 1, 1};

void fxRainbowComets(RGB *b, float t, float dt, bool init) {
  fadeAll(b, expf(-dt * 3));
  for (int k = 0; k < 4; k++) {
    float p = frac(t * (0.12f + 0.05f * k) + k * 0.25f) * (N + 20) - 10;
    drawSpot(b, p, 2, hsv(k * 0.25f + t * 0.05f));
  }
}

void fxWatercolor(RGB *b, float t, float dt, bool init) {
  for (int i = 0; i < N; i++) {
    float v = noise1(i * 0.07f - t * 0.2f + 30);
    b[i] = hsv(noise1(i * 0.03f + t * 0.1f) * 0.8f + t * 0.02f, 0.55f + 0.3f * v, 0.4f + 0.6f * v);
  }
}

void fxOilFilm(RGB *b, float t, float dt, bool init) {
  for (int i = 0; i < N; i++) {
    float th = noise1(i * 0.04f + t * 0.15f) + 0.5f * noise1(i * 0.11f - t * 0.1f + 9);  // "film thickness"
    b[i] = hsv(th * 1.5f, 0.7f, 0.25f + 0.75f * sq(0.5f + 0.5f * sinf(th * 9)));
  }
}

void fxPeacock(RGB *b, float t, float dt, bool init) {
  static const RGB pal[] = {{0, 0.2f, 0.5f}, {0, 0.6f, 0.5f}, {0.1f, 0.8f, 0.2f}, {0.6f, 0.5f, 0}, {0, 0.1f, 0.6f}};
  flow(b, pal, 5, t, 1.5f, 0.04f);
}

void fxFlamingo(RGB *b, float t, float dt, bool init) {
  static const RGB pal[] = {{1, 0.2f, 0.4f}, {1, 0.5f, 0.6f}, {0.9f, 0.1f, 0.3f}, {1, 0.7f, 0.6f}};
  flow(b, pal, 4, t, 1, 0.05f);
}

void fxMirage(RGB *b, float t, float dt, bool init) {
  static const RGB sand[] = {{0.6f, 0.3f, 0.05f}, {1, 0.65f, 0.25f}, {0.5f, 0.7f, 1}};
  for (int i = 0; i < N; i++) {
    RGB c = palette(sand, 3, i * 0.7f / N + 0.3f * noise1(t * 0.3f + i * 0.05f), false);
    b[i] = mul(c, 0.7f + 0.3f * noise1(i * 0.4f + t * 3));  // hot air shimmer
  }
}

RGB volcanoColor() { return {1, 0.6f + 0.4f * rnd(), 0.2f * rnd()}; }

void fxVolcano(RGB *b, float t, float dt, bool init) {
  static FireState f;
  static Particle s[24];
  fireStep(f, N, dt, init);
  for (int i = 0; i < N; i++) b[i] = palette(firePal, 4, fireHeat(f, i), false);
  sparkles(b, s, 24, dt, 6, 0.3f, 0.8f, 0.1f, volcanoColor, init);
}

void fxRainbowScanner(RGB *b, float t, float dt, bool init) {
  fadeAll(b, expf(-dt * 5));
  drawSpot(b, (0.5f - 0.5f * cosf(t * 1.3f)) * (N - 1), 3, hsv(t * 0.1f));
}

void fxPrism(RGB *b, float t, float dt, bool init) {
  static float h[MAX_LEDS];
  if (init) memset(h, 0, sizeof(h));
  float pos = frac(t * 0.2f) * (N + 30) - 5;
  float k = expf(-dt / 0.8f);
  for (int i = 0; i < N; i++) {
    h[i] *= k;
    if (fabsf(i - pos) < 1.6f) h[i] = 1;
    // white head, the tail spreads into a rainbow
    b[i] = lerp(hsv(h[i] * 0.8f, 1, h[i]), mul(WHITE, h[i]), sq(sq(h[i])));
  }
}

void fxStainedGlass(RGB *b, float t, float dt, bool init) {
  for (int i = 0; i < N; i++) {
    int s = i / 10;
    float f = (i % 10) / 10.0f;
    float lead = smooth(f * 5) * smooth((1 - f) * 5);  // dark "lead" cames
    b[i] = hsv(hash1(s) + 0.08f * sinf(t * 0.3f + s), 0.9f, 0.15f + 0.85f * lead);
  }
}

void fxMosaic(RGB *b, float t, float dt, bool init) {
  static float hue[MAX_LEDS], tgt[MAX_LEDS];
  if (init) for (int i = 0; i < MAX_LEDS; i++) hue[i] = tgt[i] = rnd();
  for (int i = 0; i < N; i++) {
    if (rnd() < dt * 0.3f) tgt[i] = rnd();
    hue[i] += (tgt[i] - hue[i]) * min(dt * 2, 1.0f);
    b[i] = hsv(hue[i], 0.85f, 0.8f);
  }
}

void fxBerries(RGB *b, float t, float dt, bool init) {
  static const RGB pal[] = {{0.5f, 0, 0.3f}, {0.9f, 0, 0.2f}, {0.3f, 0, 0.6f}, {0.8f, 0.1f, 0.5f}};
  flow(b, pal, 4, t, 1, 0.04f);
}

void fxLagoon(RGB *b, float t, float dt, bool init) {
  static const RGB pal[] = {{0, 0.5f, 0.6f}, {0, 0.9f, 0.7f}, {0.3f, 1, 0.9f}, {0, 0.3f, 0.7f}};
  flow(b, pal, 4, t, 1.2f, 0.05f);
}

void fxDusk(RGB *b, float t, float dt, bool init) {
  static const RGB pal[] = {{0.1f, 0, 0.3f}, {0.5f, 0, 0.4f}, {1, 0.3f, 0.2f}, {0.2f, 0, 0.5f}};
  flow(b, pal, 4, t, 0.8f, 0.03f);
}

void fxGalaxy(RGB *b, float t, float dt, bool init) {
  static Particle s[24];
  for (int i = 0; i < N; i++) {
    float arm = 0.5f + 0.5f * sinf(i * 0.15f - t * 0.8f);  // spiral arms
    b[i] = mul(lerp({0.1f, 0, 0.3f}, {0.6f, 0.3f, 1}, arm), 0.05f + 0.6f * sq(arm) * noise1(i * 0.1f + t * 0.2f));
  }
  sparkles(b, s, 24, dt, 0.1f * N, 0.5f, 1.5f, 0.3f, whiteColor, init);
}

void fxNebula(RGB *b, float t, float dt, bool init) {
  static const RGB pal[] = {{0.6f, 0, 0.6f}, {0, 0.2f, 0.8f}, {0.9f, 0.2f, 0.4f}, {0.1f, 0.6f, 0.8f}};
  for (int i = 0; i < N; i++) {
    float n2 = noise1(i * 0.09f - t * 0.11f + 20);
    b[i] = mul(palette(pal, 4, noise1(i * 0.04f + t * 0.07f)), 0.2f + 0.8f * sq(n2));
  }
}

RGB gemColor() {
  static const RGB g[] = {{1, 0, 0.1f}, {0, 1, 0.3f}, {0, 0.2f, 1}, {0.6f, 0, 1}, {1, 0.6f, 0}};  // ruby, emerald, sapphire, amethyst, topaz
  return g[random(5)];
}

void fxGems(RGB *b, float t, float dt, bool init) {
  static Particle s[32];
  fill(b, {0.01f, 0.01f, 0.02f});
  sparkles(b, s, 32, dt, 0.2f * N, 0.4f, 1.2f, 0.2f, gemColor, init);
}

void fxCaramel(RGB *b, float t, float dt, bool init) {
  static const RGB pal[] = {{0.6f, 0.25f, 0}, {1, 0.6f, 0.2f}, {0.8f, 0.4f, 0.05f}, {1, 0.85f, 0.5f}};
  flow(b, pal, 4, t, 1, 0.03f);
}

void fxJelly(RGB *b, float t, float dt, bool init) {
  static const RGB pal[] = {{1, 0, 0.2f}, {1, 0.6f, 0}, {0.4f, 1, 0}, {1, 0, 0.6f}, {1, 0.9f, 0}};
  flow(b, pal, 5, t, 2, 0.06f);
}

void fxRainbowPulse(RGB *b, float t, float dt, bool init) {
  float x = t * 0.4f, p = frac(x), r = p * N * 0.6f, c = (N - 1) / 2.0f;
  RGB col = hsv(hash1((int)floorf(x)));  // each pulse has its own color
  for (int i = 0; i < N; i++) b[i] = mul(col, 0.03f + (1 - p) * expf(-sq((fabsf(i - c) - r) / 3)));
}

void fxRainbowStripes(RGB *b, float t, float dt, bool init) {
  for (int i = 0; i < N; i++) {
    float x = (i + t * 6) / 6, band = floorf(x), f = x - band;
    b[i] = hsv(band * 0.13f + t * 0.01f, 1, 0.1f + 0.9f * smooth(f * 4) * smooth((1 - f) * 4));
  }
}

void fxZebra(RGB *b, float t, float dt, bool init) {
  RGB c1 = hsv(t * 0.02f), c2 = hsv(t * 0.02f + 0.5f);
  for (int i = 0; i < N; i++) b[i] = lerp(c1, c2, smooth(sinf((i - t * 4) / 5 * PI) * 3 + 0.5f));
}

void fxContrast(RGB *b, float t, float dt, bool init) {
  RGB c1 = hsv(t * 0.03f), c2 = hsv(t * 0.03f + 0.5f);  // complementary colors
  for (int i = 0; i < N; i++) b[i] = lerp(c1, c2, smooth(sinf(i * 0.1f + t * 0.7f) + 0.5f));
}

void fxRollerCoaster(RGB *b, float t, float dt, bool init) {
  fadeAll(b, expf(-dt * 4));
  float pos = (0.5f - 0.5f * cosf(t * 0.6f + 0.8f * sinf(t * 1.3f))) * (N - 1);  // speed rises and falls
  drawSpot(b, pos, 2.5f, hsv(pos / N));
}

void fxSwing(RGB *b, float t, float dt, bool init) {
  float off = sinf(t * 0.9f) * 0.5f;
  for (int i = 0; i < N; i++) b[i] = hsv(i * 0.5f / N + off * 0.5f + 0.6f, 0.9f, 0.7f + 0.3f * sinf(i * 0.2f + off * 6));
}

void fxMetronome(RGB *b, float t, float dt, bool init) {
  fadeAll(b, expf(-dt * 8));
  float a = sinf(t * 2);
  drawSpot(b, (0.5f + 0.45f * a) * (N - 1), 2, hsv(0));
  drawSpot(b, (0.5f - 0.45f * a) * (N - 1), 2, hsv(0.55f));
}

void fxNewtonCradle(RGB *b, float t, float dt, bool init) {
  fill(b, {0, 0, 0});
  float x = sinf(frac(t / 1.2f) * TWO_PI);  // < 0: left ball swings out, > 0: right ball
  float c = (N - 1) / 2.0f, swing = N * 0.3f;
  for (int k = 0; k < 5; k++) {
    float pos = c + (k - 2) * 4;
    if (k == 0 && x < 0) pos += x * swing;
    if (k == 4 && x > 0) pos += x * swing;
    drawSpot(b, pos, 1.8f, hsv(k * 0.2f + t * 0.02f));
  }
}

void fxChainReaction(RGB *b, float t, float dt, bool init) {
  static Particle f[16];  // fronts; c.r: hue, life: lifetime
  static float e[MAX_LEDS], hu[MAX_LEDS];
  if (init) {
    for (int k = 0; k < 16; k++) f[k].life = -1;
    memset(e, 0, sizeof(e));
    return;
  }
  if (rnd() < dt * 1.2f) {
    float p = random(N), h = rnd();
    for (int dir = -1, k = 0; dir <= 1 && k < 16; k++) {
      if (f[k].life < 0) { f[k] = {p, dir * 25.0f, 0, {h, 0, 0}}; dir += 2; }
    }
  }
  for (int k = 0; k < 16; k++) {
    if (f[k].life < 0) continue;
    f[k].pos += f[k].vel * dt;
    f[k].life += dt;
    int i = (int)f[k].pos;
    if (f[k].life > 0.6f || i < 0 || i >= N) { f[k].life = -1; continue; }
    e[i] = 1;
    hu[i] = f[k].c.r;
  }
  float k = expf(-dt * 1.5f);
  for (int i = 0; i < N; i++) { e[i] *= k; b[i] = hsv(hu[i], 1, e[i]); }
}

void fxPuzzle(RGB *b, float t, float dt, bool init) {
  static float on[MAX_LEDS / 8 + 2], lvl[MAX_LEDS / 8 + 2], hue[MAX_LEDS / 8 + 2], timer;
  static int filled;
  const int n = (N + 7) / 8;
  if (init) { memset(on, 0, sizeof(on)); memset(lvl, 0, sizeof(lvl)); timer = 0; filled = 0; return; }
  timer += dt;
  if (filled < n && timer > 0.25f) {
    timer = 0;
    int s;
    do s = random(n); while (on[s] > 0);
    on[s] = 1;
    hue[s] = rnd();
    filled++;
  } else if (filled >= n && timer > 2) {  // puzzle complete: pause and restart
    memset(on, 0, sizeof(on));
    filled = 0;
    timer = 0;
  }
  for (int s = 0; s < n; s++) lvl[s] += (on[s] - lvl[s]) * min(dt * 4, 1.0f);
  for (int i = 0; i < N; i++) b[i] = hsv(hue[i / 8], 0.9f, lvl[i / 8]);
}

void fxColorFronts(RGB *b, float t, float dt, bool init) {
  float x = t * 0.15f, pos = frac(x) * (N + 10) - 5;
  int cycle = (int)floorf(x);
  RGB nc = hsv(hash1(cycle)), oc = hsv(hash1(cycle - 1));
  for (int i = 0; i < N; i++) b[i] = lerp(nc, oc, smooth((i - pos) / 4 + 0.5f));
}

void fxPulsar(RGB *b, float t, float dt, bool init) {
  float p = frac(t * 0.8f), c = (N - 1) / 2.0f;
  for (int i = 0; i < N; i++) {
    float d = fabsf(i - c);
    b[i] = hsv(t * 0.05f + d * 0.01f, 1, 0.02f + (1 - p) * expf(-d / (2 + p * N * 0.3f)));
  }
}

void fxSupernova(RGB *b, float t, float dt, bool init) {
  static Particle s[4];  // life: age 0..1
  if (init) { for (int k = 0; k < 4; k++) s[k].life = -1; return; }
  fill(b, {0.01f, 0, 0.02f});
  if (rnd() < dt * 0.7f) {
    for (int k = 0; k < 4; k++) if (s[k].life < 0) { s[k] = {(float)random(N), 0, 0, hsv(rnd())}; break; }
  }
  for (int k = 0; k < 4; k++) {
    if (s[k].life < 0) continue;
    s[k].life += dt * 0.5f;
    if (s[k].life >= 1) { s[k].life = -1; continue; }
    float r = s[k].life * N * 0.4f;
    RGB c = mul(s[k].c, 1 - s[k].life);
    drawSpot(b, s[k].pos - r, 3, c);
    drawSpot(b, s[k].pos + r, 3, c);
    drawSpot(b, s[k].pos, 2, mul(WHITE, max(0.0f, 1 - s[k].life * 4)));  // flash at the center
  }
}

void fxBioluminescence(RGB *b, float t, float dt, bool init) {
  static float g[MAX_LEDS];
  if (init) memset(g, 0, sizeof(g));
  for (int n = (int)(0.15f * N * dt + rnd()); n > 0; n--) g[random(N)] = 1;
  float k = expf(-dt * 1.2f);
  for (int i = 0; i < N; i++) { g[i] *= k; b[i] = lerp({0, 0.01f, 0.06f}, {0.1f, 1, 0.8f}, g[i]); }
}

void fxPhosphor(RGB *b, float t, float dt, bool init) {
  static float h[MAX_LEDS];
  if (init) memset(h, 0, sizeof(h));
  float pos = frac(t * 0.3f) * (N + 10) - 5, k = expf(-dt / 1.5f);
  for (int i = 0; i < N; i++) {
    h[i] *= k;
    if (fabsf(i - pos) < 1.5f) h[i] = 1;
    b[i] = {h[i] * h[i] * h[i], h[i], h[i] * h[i] * 0.3f};  // slowly fading green trail
  }
}

// Snake: head at head, a body of length len trails backward (dir = +1) or forward (dir = -1)
void drawSnake(RGB *b, float head, float len, int dir, float hue) {
  for (int i = 0; i < N; i++) {
    float d = dir > 0 ? head - i : i - head;
    if (d < 0) d += N;
    if (d < len) addTo(b[i], hsv(hue + d / len * 0.7f, 1, smooth(1 - d / len)));
  }
}

void fxSnake(RGB *b, float t, float dt, bool init) {
  fill(b, {0, 0, 0});
  drawSnake(b, frac(t * 0.15f) * N, max(N / 6, 6), 1, t * 0.05f);
}

void fxTwoSnakes(RGB *b, float t, float dt, bool init) {
  fill(b, {0, 0, 0});
  float len = max(N / 8, 5);
  drawSnake(b, frac(t * 0.15f) * N, len, 1, t * 0.05f);
  drawSnake(b, frac(-t * 0.12f) * N, len, -1, t * 0.05f + 0.5f);
}

void fxRibbons(RGB *b, float t, float dt, bool init) {
  RGB c1 = hsv(t * 0.02f), c2 = hsv(t * 0.02f + 0.4f);
  for (int i = 0; i < N; i++) {
    float a1 = sq(0.5f + 0.5f * sinf(i * 0.09f + t * 1.2f)), a2 = sq(0.5f + 0.5f * sinf(i * 0.13f - t * 0.9f + 2));
    b[i] = mul(c1, a1 * a1);
    addTo(b[i], mul(c2, a2 * a2));
  }
}

void fxMoire(RGB *b, float t, float dt, bool init) {
  for (int i = 0; i < N; i++) {
    float g1 = 0.5f + 0.5f * sinf(i * 0.5f + t * 2), g2 = 0.5f + 0.5f * sinf(i * 0.55f - t * 1.7f);
    b[i] = hsv(t * 0.03f + i * 0.003f, 1, g1 * g2);
  }
}

void fxRetro(RGB *b, float t, float dt, bool init) {
  static const RGB pal[] = {{0.8f, 0.3f, 0}, {1, 0.7f, 0.1f}, {0.5f, 0.2f, 0.05f}, {0.9f, 0.45f, 0.1f}, {0.3f, 0.4f, 0.05f}};
  flow(b, pal, 5, t, 1.5f, 0.04f);
}

void fxLanterns(RGB *b, float t, float dt, bool init) {
  for (int i = 0; i < N; i++) {
    int k = i / 12;
    float d = fabsf(i - (k * 12 + 6.0f)) / 5;
    float w = d < 1 ? 0.5f + 0.5f * cosf(PI * d) : 0;
    b[i] = hsv(0.02f + 0.08f * hash1(k), 0.9f, w * (0.6f + 0.4f * noise1(t * 3 + k * 7)));
  }
}

void fxCelebration(RGB *b, float t, float dt, bool init) {
  static float lvl[MAX_LEDS / 6 + 2], hue[MAX_LEDS / 6 + 2];
  if (init) memset(lvl, 0, sizeof(lvl));
  const int n = (N + 5) / 6;
  float k = expf(-dt * 3);
  for (int s = 0; s < n; s++) {
    lvl[s] *= k;
    if (rnd() < dt * 0.6f) { lvl[s] = 1; hue[s] = rnd(); }
  }
  for (int i = 0; i < N; i++) b[i] = hsv(hue[i / 6], 1, lvl[i / 6]);
}

void fxAcid(RGB *b, float t, float dt, bool init) {
  static const RGB pal[] = {{0.6f, 1, 0}, {1, 0, 0.8f}, {0, 1, 0.5f}, {0.8f, 0, 1}};
  flow(b, pal, 4, t, 3, 0.12f);
}

void fxLaserShow(RGB *b, float t, float dt, bool init) {
  static Particle s[8];
  if (init) { for (int k = 0; k < 8; k++) s[k].life = -1; return; }
  fadeAll(b, expf(-dt * 12));
  if (rnd() < dt * 3) {
    for (int k = 0; k < 8; k++) {
      if (s[k].life >= 0) continue;
      bool left = rnd() < 0.5f;
      s[k] = {left ? -2.0f : N + 1.0f, (left ? 1 : -1) * (60 + rnd() * 60), 0, hsv(rnd())};
      break;
    }
  }
  for (int k = 0; k < 8; k++) {
    if (s[k].life < 0) continue;
    s[k].pos += s[k].vel * dt;
    if (s[k].pos < -3 || s[k].pos > N + 2) { s[k].life = -1; continue; }
    drawSpot(b, s[k].pos, 1, s[k].c);
  }
}

void fxRainbowBreath(RGB *b, float t, float dt, bool init) {
  float v = 0.15f + 0.85f * smooth(0.5f + 0.5f * sinf(t * 1.2f));
  for (int i = 0; i < N; i++) b[i] = hsv(i / (float)N + t * 0.03f, 1, v);
}

void fxCityLights(RGB *b, float t, float dt, bool init) {
  static float lvl[MAX_LEDS / 3 + 2], tgt[MAX_LEDS / 3 + 2];
  const int n = (N + 2) / 3;
  if (init) for (int w = 0; w < MAX_LEDS / 3 + 2; w++) { tgt[w] = rnd() < 0.5f; lvl[w] = tgt[w]; }
  for (int w = 0; w < n; w++) {
    if (rnd() < dt * 0.05f) tgt[w] = 1 - tgt[w];
    lvl[w] += (tgt[w] - lvl[w]) * min(dt * 3, 1.0f);
  }
  for (int i = 0; i < N; i++) {
    int w = i / 3;
    RGB c = hash1(w) < 0.7f ? RGB{1, 0.7f, 0.35f} : RGB{0.7f, 0.8f, 1};  // warm and cool windows
    b[i] = i % 3 == 2 ? RGB{0, 0, 0} : mul(c, 0.8f * lvl[w]);
  }
}

void fxMercury(RGB *b, float t, float dt, bool init) {
  float p[4], w = 2 + N * 0.02f;
  for (int k = 0; k < 4; k++) p[k] = (0.5f + 0.45f * sinf(t * (0.3f + 0.13f * k) + k * 2)) * (N - 1);
  for (int i = 0; i < N; i++) {
    float field = 0;
    for (int k = 0; k < 4; k++) field += 1 / (1 + sq((i - p[k]) / w));
    float v = smooth((field - 0.6f) * 3);  // blobs merge where the fields add up
    b[i] = mul(lerp({0.25f, 0.28f, 0.35f}, WHITE, v), 0.1f + 0.9f * v);
  }
}

void fxCottonCandy(RGB *b, float t, float dt, bool init) {
  static const RGB pal[] = {{1, 0.6f, 0.8f}, {0.6f, 0.8f, 1}, {0.9f, 0.7f, 1}, {1, 0.8f, 0.9f}};
  for (int i = 0; i < N; i++) b[i] = palette(pal, 4, noise1(i * 0.05f + t * 0.1f) * 1.5f + t * 0.02f);
}

void fxWitchFire(RGB *b, float t, float dt, bool init) {
  static const RGB pal[] = {{0, 0, 0}, {0.3f, 0, 0.5f}, {0.2f, 0.8f, 0.1f}, {0.8f, 1, 0.6f}};
  static FireState f;
  fireStep(f, N, dt, init);
  for (int i = 0; i < N; i++) b[i] = palette(pal, 4, fireHeat(f, i), false);
}

void fxSpinningTop(RGB *b, float t, float dt, bool init) {
  static float ph;
  if (init) ph = 0;
  ph += dt * (2 + 6 * (0.5f + 0.5f * sinf(t * 0.4f)));  // the top speeds up and slows down
  for (int i = 0; i < N; i++) {
    float v = 0.5f + 0.5f * sinf(i * TWO_PI * 6 / N - ph * 4);
    b[i] = hsv(i * 3.0f / N + ph * 0.5f, 1, 0.2f + 0.8f * v);
  }
}

void fxBeat(RGB *b, float t, float dt, bool init) {
  RGB c1 = hsv(t * 0.02f), c2 = hsv(t * 0.02f + 0.33f);
  for (int i = 0; i < N; i++) {
    float v = 0.5f + 0.5f * sinf(i * 0.3f - t * 3), w = 0.5f + 0.5f * sinf(i * 0.33f - t * 3.3f);
    b[i] = mul(lerp(c1, c2, w), sq((v + w) / 2));
  }
}

// ---------- single-color mode: colors, shades and effects ----------

struct BaseColor { const char *name; float h, s; };

const BaseColor baseColors[] = {
  {"red",       0.00f, 1},     {"orange",    0.06f, 1},     {"amber",     0.10f, 1},
  {"yellow",    0.15f, 1},     {"lime",      0.22f, 1},     {"green",     0.33f, 1},
  {"mint",      0.42f, 0.8f},  {"turquoise", 0.48f, 1},     {"cyan",      0.53f, 1},
  {"sky blue",  0.58f, 0.85f}, {"blue",      0.66f, 1},     {"violet",    0.75f, 1},
  {"purple",    0.83f, 1},     {"crimson",   0.92f, 1},     {"pink",      0.95f, 0.55f},
  {"white",     0.00f, 0},
};
const uint8_t COLOR_COUNT = sizeof(baseColors) / sizeof(baseColors[0]);
#define SHADE_COUNT 10

uint8_t colorIdx = 0, shadeIdx = 0, colorFx = 0;  // color, shade, single-color effect (0 = steady)
RGB targetColor = {1, 0, 0};  // selected shade
RGB gColor = {1, 0, 0};       // effects draw with this; it smoothly follows targetColor

// Shade k (0..9) of base color c: from saturated to pastel;
// for white, color temperature from warm to cool
RGB shadeColor(int c, int k) {
  float f = k / (float)(SHADE_COUNT - 1);
  if (baseColors[c].s == 0) {
    static const RGB temp[] = {{1, 0.55f, 0.2f}, {1, 0.85f, 0.65f}, {1, 1, 1}, {0.7f, 0.82f, 1}};
    return palette(temp, 4, f, false);
  }
  return hsv(baseColors[c].h + 0.03f * (f - 0.5f), baseColors[c].s * (1 - 0.75f * f));
}

RGB cfColor() { return gColor; }
RGB cfSparkColor() { return lerp(gColor, WHITE, 0.6f); }

void cfSteady(RGB *b, float t, float dt, bool init) { fill(b, gColor); }

void cfBreathe(RGB *b, float t, float dt, bool init) {
  fill(b, mul(gColor, 0.12f + 0.88f * smooth(0.5f + 0.5f * sinf(t * 1.6f))));
}

void cfBlink(RGB *b, float t, float dt, bool init) {
  float v = smooth(sinf(t * TWO_PI * 0.7f) * 4 + 0.5f);  // soft square wave
  fill(b, mul(gColor, 0.03f + 0.97f * v));
}

void cfWave(RGB *b, float t, float dt, bool init) {
  for (int i = 0; i < N; i++) b[i] = mul(gColor, 0.08f + 0.92f * sq(0.5f + 0.5f * sinf(i * 0.25f - t * 3)));
}

void cfComet(RGB *b, float t, float dt, bool init) {
  fadeAll(b, expf(-dt * 4));
  drawSpot(b, frac(t * 0.25f) * (N + 20) - 10, 2, lerp(gColor, WHITE, 0.3f));
}

void cfDualComets(RGB *b, float t, float dt, bool init) {
  fadeAll(b, expf(-dt * 5));
  float p = tri(t * 0.15f) * (N - 1);
  drawSpot(b, p, 2, gColor);
  drawSpot(b, N - 1 - p, 2, gColor);
}

void cfScanner(RGB *b, float t, float dt, bool init) {
  fadeAll(b, expf(-dt * 6));
  drawSpot(b, (0.5f - 0.5f * cosf(t * 1.2f)) * (N - 1), 3, gColor);
}

void cfGlow(RGB *b, float t, float dt, bool init) {
  for (int i = 0; i < N; i++) {
    float v = 0.15f + 0.85f * sq(0.6f * noise1(i * 0.08f + t * 0.3f) + 0.4f * noise1(i * 0.21f - t * 0.5f + 50));
    b[i] = lerp(mul(gColor, v), mul(WHITE, v), 0.25f * v * v);  // lighter in the brightest spots
  }
}

void cfStars(RGB *b, float t, float dt, bool init) {
  static Particle s[48];
  fill(b, mul(gColor, 0.06f));
  sparkles(b, s, 48, dt, 0.25f * N, 0.8f, 2, 0.4f, cfColor, init);
}

void cfSparks(RGB *b, float t, float dt, bool init) {
  static Particle s[48];
  fill(b, mul(gColor, 0.25f));
  sparkles(b, s, 48, dt, 0.3f * N, 0.15f, 0.4f, 0.1f, cfSparkColor, init);
}

void cfFill(RGB *b, float t, float dt, bool init) {
  float x = tri(t * 0.12f) * (N + 2);
  for (int i = 0; i < N; i++) b[i] = mul(gColor, smooth(x - i));
}

void cfChase(RGB *b, float t, float dt, bool init) {
  for (int i = 0; i < N; i++) b[i] = mul(gColor, 0.04f + 0.96f * sq(0.5f + 0.5f * sinf((i - t * 6) * TWO_PI / 4)));
}

void cfCenterPulse(RGB *b, float t, float dt, bool init) {
  float p = frac(t * 0.5f), r = p * N / 2, c = (N - 1) / 2.0f;
  for (int i = 0; i < N; i++) b[i] = mul(gColor, 0.05f + (1 - p) * expf(-sq((fabsf(i - c) - r) / 2.5f)));
}

void cfCandle(RGB *b, float t, float dt, bool init) {
  float whole = 0.3f * noise1(t * 4);
  for (int i = 0; i < N; i++) b[i] = mul(gColor, clamp01(0.5f + whole + 0.2f * noise1(t * 9 + i * 0.7f)));
}

void cfMeteorRain(RGB *b, float t, float dt, bool init) {
  static Particle m[6];
  if (init) { for (int k = 0; k < 6; k++) m[k].life = -1; return; }
  for (int i = 0; i < N; i++) b[i] = mul(b[i], max(1 - dt * (2 + 4 * rnd()), 0.0f));  // uneven, sparkling tail
  for (int k = 0; k < 6; k++) {
    if (m[k].life < 0) {
      if (rnd() < dt * 0.8f) m[k] = {(float)N + 2, 15 + rnd() * 15, 0, gColor};
      continue;
    }
    m[k].pos -= m[k].vel * dt;
    if (m[k].pos < -5) { m[k].life = -1; continue; }
    drawSpot(b, m[k].pos, 1.5f, lerp(gColor, WHITE, 0.4f));
  }
}

void cfHeartbeat(RGB *b, float t, float dt, bool init) {
  float p = frac(t / 1.2f);
  float v = expf(-sq((p - 0.1f) / 0.04f)) + 0.6f * expf(-sq((p - 0.28f) / 0.05f));
  fill(b, mul(gColor, 0.08f + 0.92f * clamp01(v)));
}

void cfShimmer(RGB *b, float t, float dt, bool init) {
  for (int i = 0; i < N; i++) {
    float v = 0.35f + 0.65f * (0.5f + 0.5f * sinf(i * 0.12f + t * 1.1f));
    float w = 0.35f * sq(0.5f + 0.5f * sinf(i * 0.05f - t * 0.7f));  // light stripes
    b[i] = lerp(mul(gColor, v), mul(WHITE, v), w);
  }
}

void cfLava(RGB *b, float t, float dt, bool init) {
  for (int i = 0; i < N; i++) b[i] = mul(gColor, 0.15f + 0.85f * smooth(noise1(i * 0.05f + t * 0.15f) * 1.4f - 0.2f));
}

void cfDrops(RGB *b, float t, float dt, bool init) {
  static Particle d[8];  // life: ring age 0..1
  if (init) { for (int k = 0; k < 8; k++) d[k].life = -1; return; }
  fill(b, mul(gColor, 0.04f));
  if (rnd() < dt * 1.2f) {
    for (int k = 0; k < 8; k++) if (d[k].life < 0) { d[k] = {(float)random(N), 0, 0, gColor}; break; }
  }
  for (int k = 0; k < 8; k++) {
    if (d[k].life < 0) continue;
    d[k].life += dt * 0.6f;
    if (d[k].life >= 1) { d[k].life = -1; continue; }
    float r = d[k].life * 12;
    RGB c = mul(gColor, 1 - d[k].life);
    drawSpot(b, d[k].pos - r, 2, c);
    drawSpot(b, d[k].pos + r, 2, c);
  }
}

void cfStripes(RGB *b, float t, float dt, bool init) {
  for (int i = 0; i < N; i++) b[i] = mul(gColor, 0.05f + 0.95f * smooth((tri((i + t * 5) / 8) - 0.35f) * 4));
}

void cfFlashes(RGB *b, float t, float dt, bool init) {
  static float e;
  if (init) e = 0;
  if (rnd() < dt * 1.5f) e = 1;
  e *= expf(-dt * 8);
  fill(b, mul(lerp(gColor, WHITE, 0.3f * e), 0.1f + 0.9f * e));
}

struct Effect {
  const char *name;
  void (*fn)(RGB *b, float t, float dt, bool init);
};

const Effect effects[] = {
  {"rainbow",                 fxRainbow},
  {"soft wipe",               fxSoftWipe},
  {"breathing",               fxBreathe},
  {"comet",                   fxComet},
  {"scanner",                 fxScanner},
  {"twinkle",                 fxTwinkle},
  {"fire",                    fxFire},
  {"ocean",                   fxOcean},
  {"plasma",                  fxPlasma},
  {"lava",                    fxLava},
  {"dual comets",             fxDualComets},
  {"theater chase",           fxTheater},
  {"color cycle",             fxColorCycle},
  {"rainbow wave",            fxRainbowWave},
  {"double rainbow",          fxDoubleRainbow},
  {"rainbow from center",     fxCenterRainbow},
  {"gradient",                fxGradient},
  {"sunset",                  fxSunset},
  {"forest",                  fxForest},
  {"aurora",                  fxAurora},
  {"ice",                     fxIce},
  {"pastel",                  fxPastel},
  {"warm & cool white",       fxWarmCool},
  {"police",                  fxPolice},
  {"heartbeat",               fxHeartbeat},
  {"candle",                  fxCandle},
  {"meteor rain",             fxMeteorRain},
  {"bouncing balls",          fxBalls},
  {"sinelon",                 fxSinelon},
  {"juggle",                  fxJuggle},
  {"confetti",                fxConfetti},
  {"starry sky",              fxStarrySky},
  {"snow",                    fxSnow},
  {"thunderstorm",            fxStorm},
  {"running waves",           fxRunningWaves},
  {"interference",            fxInterference},
  {"raindrops",               fxRaindrops},
  {"fireworks",               fxFireworks},
  {"pendulums",               fxPendulums},
  {"tide",                    fxTide},
  {"caterpillar",             fxCaterpillar},
  {"breathing wave",          fxBreathWave},
  {"color segments",          fxSegments},
  {"kaleidoscope",            fxKaleidoscope},
  {"matrix",                  fxMatrix},
  {"christmas lights",        fxXmas},
  {"lava lamp",               fxLavaLamp},
  {"color noise",             fxNoise},
  {"center pulses",           fxCenterPulses},
  {"rainbow with glitter",    fxGlitter},
  {"rainbow comet",           fxRainbowComet},
  {"fire comet",              fxFireComet},
  {"ice comet",               fxIceComet},
  {"round dance",             fxRoundDance},
  {"chase",                   fxChase},
  {"converging comets",       fxConverge},
  {"fireflies",               fxFireflies},
  {"bubbles",                 fxBubbles},
  {"sparkler",                fxSparkler},
  {"collision",               fxCollision},
  {"stack",                   fxStack},
  {"ping-pong",               fxPingPong},
  {"traffic light",           fxTrafficLight},
  {"lighthouse",              fxLighthouse},
  {"dna helix",               fxDNA},
  {"radar",                   fxRadar},
  {"waves from center",       fxCenterWaves},
  {"waterfall",               fxWaterfall},
  {"color rain",              fxColorRain},
  {"blooms",                  fxBlooms},
  {"shimmer",                 fxShimmer},
  {"sun",                     fxSun},
  {"moon",                    fxMoon},
  {"dawn",                    fxDawn},
  {"chameleon",               fxChameleon},
  {"jellyfish",               fxJellyfish},
  {"electricity",             fxElectric},
  {"train",                   fxTrain},
  {"equalizer",               fxEqualizer},
  {"border",                  fxBorder},
  {"checkerboard",            fxChecker},
  {"surf",                    fxSurf},
  {"embers",                  fxEmbers},
  {"disco",                   fxDisco},
  {"beacon",                  fxBeacon},
  {"running light",           fxRunningLight},
  {"rainbow fill",            fxRainbowFill},
  {"starfall",                fxStarfall},
  {"tropics",                 fxTropics},
  {"neon",                    fxNeon},
  {"autumn",                  fxAutumn},
  {"spring",                  fxSpring},
  {"candy",                   fxCandy},
  {"cyberpunk",               fxCyberpunk},
  {"desert",                  fxDesert},
  {"deep sea",                fxDeep},
  {"blue fire",               fxBlueFire},
  {"twin fire",               fxTwinFire},
  {"twinkling rainbow",       fxTwinkleRainbow},
  {"rainbow comets",          fxRainbowComets},
  {"watercolor",              fxWatercolor},
  {"oil film",                fxOilFilm},
  {"peacock",                 fxPeacock},
  {"flamingo",                fxFlamingo},
  {"mirage",                  fxMirage},
  {"volcano",                 fxVolcano},
  {"rainbow scanner",         fxRainbowScanner},
  {"prism",                   fxPrism},
  {"stained glass",           fxStainedGlass},
  {"mosaic",                  fxMosaic},
  {"berries",                 fxBerries},
  {"lagoon",                  fxLagoon},
  {"dusk",                    fxDusk},
  {"galaxy",                  fxGalaxy},
  {"nebula",                  fxNebula},
  {"gems",                    fxGems},
  {"caramel",                 fxCaramel},
  {"jelly",                   fxJelly},
  {"rainbow pulse",           fxRainbowPulse},
  {"rainbow stripes",         fxRainbowStripes},
  {"zebra",                   fxZebra},
  {"contrast",                fxContrast},
  {"roller coaster",          fxRollerCoaster},
  {"swing",                   fxSwing},
  {"metronome",               fxMetronome},
  {"newton's cradle",         fxNewtonCradle},
  {"chain reaction",          fxChainReaction},
  {"puzzle",                  fxPuzzle},
  {"color fronts",            fxColorFronts},
  {"pulsar",                  fxPulsar},
  {"supernova",               fxSupernova},
  {"bioluminescence",         fxBioluminescence},
  {"phosphor",                fxPhosphor},
  {"snake",                   fxSnake},
  {"two snakes",              fxTwoSnakes},
  {"ribbons",                 fxRibbons},
  {"moire",                   fxMoire},
  {"retro",                   fxRetro},
  {"lanterns",                fxLanterns},
  {"celebration",             fxCelebration},
  {"acid",                    fxAcid},
  {"laser show",              fxLaserShow},
  {"rainbow breath",          fxRainbowBreath},
  {"city lights",             fxCityLights},
  {"mercury",                 fxMercury},
  {"cotton candy",            fxCottonCandy},
  {"witch fire",              fxWitchFire},
  {"spinning top",            fxSpinningTop},
  {"beat",                    fxBeat},
};
const uint8_t MODE_COUNT = sizeof(effects) / sizeof(effects[0]);

// Single-color effects: mode numbers are MODE_COUNT + k; k = 0 is steady light
const Effect colorEffects[] = {
  {"steady light",         cfSteady},
  {"breathing",            cfBreathe},
  {"blink",                cfBlink},
  {"wave",                 cfWave},
  {"comet",                cfComet},
  {"dual comets",          cfDualComets},
  {"scanner",              cfScanner},
  {"glow",                 cfGlow},
  {"twinkling stars",      cfStars},
  {"sparks",               cfSparks},
  {"fill",                 cfFill},
  {"chase",                cfChase},
  {"center pulse",         cfCenterPulse},
  {"candle",               cfCandle},
  {"meteor rain",          cfMeteorRain},
  {"heartbeat",            cfHeartbeat},
  {"shimmer",              cfShimmer},
  {"lava",                 cfLava},
  {"drops",                cfDrops},
  {"stripes",              cfStripes},
  {"flashes",              cfFlashes},
};
const uint8_t COLOR_FX_COUNT = sizeof(colorEffects) / sizeof(colorEffects[0]);

// ---------- switching and output ----------

uint8_t mode = 0, prevMode = 0;
float curT = 0, prvT = 0;          // effect time in seconds, speed applied
uint32_t modeStart = 0, xfadeStart = 0;
bool xfading = false;
bool autoMode = false;
uint32_t autoMs = AUTO_MS;
float speed = 1;
float brightness = BRIGHTNESS / 255.0f;
bool powerOn = true;
float power = 1;                   // smooth on/off multiplier, 0..1
uint8_t generalMode = 0;           // last general effect; Light returns to it

bool inColorMode() { return mode >= MODE_COUNT; }

void callEffect(uint8_t m, RGB *b, float t, float dt, bool init) {
  if (m < MODE_COUNT) effects[m].fn(b, t, dt, init);
  else colorEffects[m - MODE_COUNT].fn(b, t, dt, init);
}

#define BLINK_MS 100        // on-board LED goes dark this long when a remote command arrives

bool blinking = false;
uint32_t blinkStart = 0;

void showOnboard() {
  if (blinking) return;     // the blink ends by restoring the LED through this function
  if (inColorMode()) {
    onboard.setPixelColor(0, targetColor.r * 255, targetColor.g * 255, targetColor.b * 255);
  } else {
    onboard.setPixelColor(0, onboard.ColorHSV(mode * 65536L / MODE_COUNT));
  }
  onboard.show();
}

void printColor() {
  Serial.printf("Color: %s, shade %d/%d\n", baseColors[colorIdx].name, shadeIdx + 1, SHADE_COUNT);
}

void setColor(uint8_t c, uint8_t k) {
  colorIdx = c;
  shadeIdx = k;
  targetColor = shadeColor(c, k);
  showOnboard();
  printColor();
}

void switchTo(uint8_t m) {
  if (m < MODE_COUNT) generalMode = m;
  else colorFx = m - MODE_COUNT;
  RGB *tmp = prv; prv = cur; cur = tmp;
  prevMode = mode;
  prvT = curT;
  mode = m;
  curT = 0;
  modeStart = millis();
  xfadeStart = modeStart;
  xfading = true;
  memset(cur, 0, sizeof(RGB) * N);
  gT = 0;
  callEffect(mode, cur, 0, 0, true);
  showOnboard();
  if (inColorMode()) {
    if (colorFx == 0) Serial.println("Single color: steady light");
    else Serial.printf("Single-color effect %d/%d: %s\n", colorFx, COLOR_FX_COUNT - 1, colorEffects[colorFx].name);
  } else {
    Serial.printf("Effect %d: %s\n", mode + 1, effects[mode].name);
  }
}

// Single-color effect fx (0 = steady); from general effects, enters single-color mode
void enterColorFx(uint8_t fx) {
  bool entering = !inColorMode();
  if (mode != MODE_COUNT + fx) switchTo(MODE_COUNT + fx);
  if (entering) printColor();
}

// Mode± / BOOT / n, p: next or previous effect within the current mode
void stepMode(int dir) {
  if (inColorMode()) {
    int n = COLOR_FX_COUNT - 1;  // cycle 1..n; steady light (0) is not part of the cycle
    int fx = colorFx + dir;
    if (fx < 1) fx = n;
    if (fx > n) fx = 1;
    enterColorFx(fx);
  } else {
    switchTo((mode + MODE_COUNT + dir) % MODE_COUNT);
  }
}

void runEffect(uint8_t m, RGB *b, float &t, float dt) {
  t += dt;
  if (t > 3600) t -= 3600;  // wrap hourly so the float keeps its precision
  gT = t;
  callEffect(m, b, t, dt, false);
}

void output(const RGB *b) {
  const float k = 255.0f * brightness * power;
#if DITHER
  // The dither threshold is shared by all channels of a pixel: channels with close values
  // turn on together, so dim pixels keep their hue (no stray blue/green dots).
  // A golden-ratio sequence spreads the threshold evenly over time.
  static float base = 0;
  base = frac(base + 0.618034f);
#endif
  for (int i = 0; i < N; i++) {
    float v[3] = {clamp01(b[i].r), clamp01(b[i].g), clamp01(b[i].b)};
    for (int j = 0; j < 3; j++) v[j] = v[j] * v[j] * k;  // gamma ≈ 2 plus brightness
    if (max(v[0], max(v[1], v[2])) < MIN_LEVEL) {
      strip.setPixelColor(i, 0, 0, 0);
      continue;
    }
#if DITHER
    float th = frac(base + i * 0.381966f);
#else
    float th = 0.5f;
#endif
    uint8_t o[3];
    for (int j = 0; j < 3; j++) o[j] = constrain((int)(v[j] + th), 0, 255);
    strip.setPixelColor(i, o[0], o[1], o[2]);
  }
  strip.show();
}

// ---------- strip length setup mode ----------

#define SETUP_NONE  0
#define SETUP_INTRO 1   // entry flashes
#define SETUP_EDIT  2   // length editing
#define SETUP_DONE  3   // confirmation flashes

uint8_t setupState = SETUP_NONE;
uint32_t setupStart = 0;
int setupCount = 1;

void enterSetup() {
  setupState = SETUP_INTRO;
  setupStart = millis();
  setupCount = 1;
  powerOn = true;
  power = 1;
  strip.updateLength(MAX_LEDS);  // real length is unknown yet: drive the maximum
  onboard.setPixelColor(0, 255, 255, 255);
  onboard.show();
  Serial.println("Strip length setup: BOOT press = +1, double press = -1, hold 5 s = save");
}

void setupStep(int d) {
  setupCount = constrain(setupCount + d, 1, MAX_LEDS);
  Serial.printf("LEDs: %d\n", setupCount);
}

void finishSetup() {
  if (setupCount < MIN_LEDS) Serial.printf("Effects do not support fewer than %d LEDs, length set to %d\n", MIN_LEDS, MIN_LEDS);
  N = max(setupCount, MIN_LEDS);
  strip.clear();
  strip.show();  // clear all MAX_LEDS, including those past the end of the strip
  strip.updateLength(N);
  setupState = SETUP_NONE;
  saveSettings();
  // effect state was computed for the old length: restart the current effect
  xfading = false;
  curT = 0;
  gT = 0;
  memset(cur, 0, sizeof(RGB) * N);
  callEffect(mode, cur, 0, 0, true);
  modeStart = millis();
  showOnboard();
  Serial.printf("Strip length: %d\n", N);
}

void renderSetup() {
  uint32_t t = millis() - setupStart;
  if (setupState == SETUP_INTRO && t >= 1500) setupState = SETUP_EDIT;
  if (setupState == SETUP_DONE && t >= 1000) { finishSetup(); return; }
  bool flashOn = (t / 250) % 2 == 0;
  const uint8_t L = SETUP_LEVEL;
  strip.clear();
  if (setupState == SETUP_INTRO) {
    if (flashOn) for (int i = 0; i < MAX_LEDS; i++) strip.setPixelColor(i, 0, 0, L);
  } else if (setupState == SETUP_DONE) {
    if (flashOn) for (int i = 0; i < setupCount; i++) strip.setPixelColor(i, 0, L, 0);
  } else {
    for (int i = 0; i < setupCount; i++) {
      if (i == setupCount - 1) strip.setPixelColor(i, 0, L, 0);
      else if (i % 10 == 9) strip.setPixelColor(i, L, L * 2 / 3, 0);
      else strip.setPixelColor(i, L / 3, L / 3, L / 3);
    }
  }
  strip.show();
}

// One blink per received remote command: the LED goes dark for BLINK_MS, then returns to its color
void blinkOnboard() {
  blinking = true;
  blinkStart = millis();
  onboard.setPixelColor(0, 0, 0, 0);
  onboard.show();
}

void updateOnboardBlink() {
  if (!blinking || millis() - blinkStart < BLINK_MS) return;
  blinking = false;
  if (setupState == SETUP_NONE) {
    showOnboard();
  } else {
    onboard.setPixelColor(0, 255, 255, 255);  // white in setup mode
    onboard.show();
  }
}

void handleButton() {
  static bool wasPressed = false, longDone = false, clickPending = false;
  static uint32_t pressStart = 0, lastPoll = 0, lastClick = 0;
  // reading BOOTSEL disables interrupts and pauses the second core (remote reception),
  // so poll at most once every 20 ms
  uint32_t now = millis();
  if (now - lastPoll < 20) return;
  lastPoll = now;
  bool pressed = BOOTSEL;
  if (pressed && !wasPressed) { pressStart = now; longDone = false; }
  uint32_t held = now - pressStart;

  // the 5 s hold fires without waiting for release; the strip signals when to let go
  if (pressed && !longDone && held > SETUP_MS) {
    longDone = true;
    clickPending = false;
    if (setupState == SETUP_NONE) {
      enterSetup();
    } else if (setupState == SETUP_EDIT) {
      setupState = SETUP_DONE;
      setupStart = now;
    }
  }

  if (!pressed && wasPressed && !longDone && held > 30) {
    if (setupState == SETUP_NONE) {
      if (held < LONG_MS) {
        stepMode(1);
      } else {
        autoMode = !autoMode;
        Serial.printf("Auto-cycle: %s\n", autoMode ? "on" : "off");
      }
    } else if (setupState == SETUP_EDIT && held < LONG_MS) {
      // second press started soon after the first: double press
      if (clickPending && pressStart - lastClick < DOUBLE_MS) {
        clickPending = false;
        setupStep(-1);
      } else {
        clickPending = true;
        lastClick = now;
      }
    }
  }

  // a single press counts once it is clear no second press follows
  if (clickPending && !pressed && now - lastClick >= DOUBLE_MS) {
    clickPending = false;
    if (setupState == SETUP_EDIT) setupStep(+1);
  }
  wasPressed = pressed;
}

// ---------- 433 MHz remote ----------

void handleRemote() {
  static uint32_t lastCode = 0, lastRx = 0, lastAct = 0;
  if (!rf.available()) return;
  uint32_t code = rf.getReceivedValue();
  bool ok = rf.getReceivedBitlength() == 24;
  rf.resetAvailable();
  if (!ok) return;

  // while a button is held the remote sends packet after packet; a gap > RF_GAP_MS means a new press
  uint32_t now = millis();
  bool fresh = code != lastCode || now - lastRx > RF_GAP_MS;
  lastCode = code;
  lastRx = now;
  bool repeatable = code == RF_BRIGHT_UP || code == RF_BRIGHT_DN || code == RF_SPEED_UP || code == RF_SPEED_DN;
  if (!fresh && !(repeatable && now - lastAct >= RF_REPEAT_MS)) return;
  lastAct = now;
  blinkOnboard();

  if (setupState != SETUP_NONE) {
    if (setupState == SETUP_EDIT && code == RF_SPEED_UP) setupStep(+1);
    if (setupState == SETUP_EDIT && code == RF_SPEED_DN) setupStep(-1);
    return;
  }

  switch (code) {
    case RF_ONOFF:
      powerOn = !powerOn;
      Serial.printf("Strip: %s\n", powerOn ? "on" : "off");
      return;
    case RF_LIGHT:
      if (inColorMode()) {
        switchTo(generalMode);
      } else {
        autoMode = !autoMode;
        modeStart = millis();
        Serial.printf("Auto-cycle: %s\n", autoMode ? "on" : "off");
      }
      break;
    case RF_MODE_UP: stepMode(1); break;
    case RF_MODE_DN: stepMode(-1); break;
    case RF_COLOR:
      if (inColorMode()) setColor((colorIdx + 1) % COLOR_COUNT, 0);
      else enterColorFx(colorFx);
      break;
    case RF_SHADE:
      if (inColorMode()) setColor(colorIdx, (shadeIdx + 1) % SHADE_COUNT);
      else enterColorFx(colorFx);
      break;
    case RF_STEADY: enterColorFx(0); break;
    // brightness changes by a factor: the eye perceives it logarithmically
    case RF_BRIGHT_UP:  brightness = min(max(brightness, 1 / 255.0f) * 1.2f, 1.0f); break;
    case RF_BRIGHT_DN:  brightness = max(brightness / 1.2f, 1 / 255.0f); break;
    case RF_SPEED_UP:   speed = min(speed * 1.15f, 10.0f); break;
    case RF_SPEED_DN:   speed = max(speed / 1.15f, 0.05f); break;
    default:
      Serial.printf("Remote: unknown code 0x%lX\n", (unsigned long)code);
      return;
  }
  if (code == RF_BRIGHT_UP || code == RF_BRIGHT_DN) {
    Serial.printf("Brightness: %d\n", (int)roundf(brightness * 255));
  } else if (code == RF_SPEED_UP || code == RF_SPEED_DN) {
    Serial.print("Speed: ");
    Serial.println(speed, 2);
  }
  if (!powerOn) {
    powerOn = true;
    Serial.println("Strip: on");
  }
}

// ---------- settings in flash ----------

#define SETTINGS_MAGIC 0x4C454431  // "LED1"; change it when Settings changes

Settings saved;  // what is currently stored in flash

Settings currentSettings() {
  Settings s;
  memset(&s, 0, sizeof(s));  // zero the padding so memcmp compares fairly
  s.magic = SETTINGS_MAGIC;
  s.mode = generalMode;  // last general effect, even in single-color mode
  s.autoMode = autoMode;
  s.brightness = brightness;
  s.speed = speed;
  s.autoMs = autoMs;
  s.numLeds = N;
  s.colorOn = inColorMode();
  s.colorIdx = colorIdx;
  s.shadeIdx = shadeIdx;
  s.colorFx = colorFx;
  return s;
}

void loadSettings() {
  EEPROM.begin(sizeof(Settings));
  Settings s;
  EEPROM.get(0, s);
  if (s.magic == SETTINGS_MAGIC && s.mode < MODE_COUNT) {
    mode = s.mode;
    autoMode = s.autoMode;
    brightness = constrain(s.brightness, 0.0f, 1.0f);
    speed = constrain(s.speed, 0.05f, 10.0f);
    autoMs = constrain(s.autoMs, 1000UL, 3600000UL);
    if (s.numLeds >= MIN_LEDS && s.numLeds <= MAX_LEDS) N = s.numLeds;
    if (s.colorIdx < COLOR_COUNT && s.shadeIdx < SHADE_COUNT) { colorIdx = s.colorIdx; shadeIdx = s.shadeIdx; }
    if (s.colorFx < COLOR_FX_COUNT) colorFx = s.colorFx;
    generalMode = mode;
    if (s.colorOn == 1) mode = MODE_COUNT + colorFx;
  }
  targetColor = gColor = shadeColor(colorIdx, shadeIdx);
  saved = currentSettings();
}

void saveSettings() {
  Settings s = currentSettings();
  if (memcmp(&s, &saved, sizeof(s)) == 0) return;
  // the write takes ~50 ms and halts both cores
  EEPROM.put(0, s);
  EEPROM.commit();
  saved = s;
  Serial.println("Settings saved");
}

// ---------- Serial control ----------

void printHelp() {
  Serial.println();
  Serial.println("Commands:");
  Serial.printf("  1..%d      - select effect by number\n", MODE_COUNT);
  Serial.println("  fire       - select effect by part of its name");
  Serial.println("  n / p      - next / previous effect");
  Serial.println("  s 1.5      - speed (0.05..10, 1 = normal)");
  Serial.println("  b 40       - brightness (0..255)");
  Serial.println("  a          - toggle auto-cycle");
  Serial.println("  a 20       - auto-cycle every 20 s");
  Serial.println("  l          - list effects");
  Serial.println("  i          - current settings");
  Serial.println("  h          - this help");
}

void printList() {
  for (int k = 0; k < MODE_COUNT; k++) {
    Serial.printf("%s%2d. %s\n", k == mode ? "> " : "  ", k + 1, effects[k].name);
  }
}

void printStatus() {
  if (inColorMode()) {
    Serial.printf("Single color: %s, shade %d/%d, %s | speed ", baseColors[colorIdx].name,
                  shadeIdx + 1, SHADE_COUNT, colorEffects[colorFx].name);
  } else {
    Serial.printf("Effect %d/%d: %s | speed ", mode + 1, MODE_COUNT, effects[mode].name);
  }
  Serial.print(speed, 2);
  Serial.printf(" | brightness %d | auto-cycle %s, %lu s | strip %s, %d LEDs\n",
                (int)roundf(brightness * 255), autoMode ? "on" : "off", (unsigned long)(autoMs / 1000),
                powerOn ? "on" : "off", N);
}

void handleCommand(char *s) {
  while (*s == ' ') s++;
  int len = strlen(s);
  while (len > 0 && s[len - 1] == ' ') s[--len] = 0;
  if (!len) return;

  if (isdigit((unsigned char)s[0])) {
    int n = atoi(s);
    if (n >= 1 && n <= MODE_COUNT) switchTo(n - 1);
    else Serial.printf("No effect %d (valid: 1..%d)\n", n, MODE_COUNT);
    return;
  }

  // one-letter Latin command, optionally with a number: "s 1.5", "b40"
  char c = tolower((unsigned char)s[0]);
  if (isalpha((unsigned char)c) && (s[1] == 0 || s[1] == ' ' || isdigit((unsigned char)s[1]) || s[1] == '.')) {
    char *arg = s + 1;
    bool hasArg = strpbrk(arg, "0123456789") != nullptr;
    float val = atof(arg);
    switch (c) {
      case 'h': printHelp(); return;
      case 'l': printList(); return;
      case 'i': printStatus(); return;
      case 'n': stepMode(1); return;
      case 'p': stepMode(-1); return;
      case 's':
        if (hasArg) speed = constrain(val, 0.05f, 10.0f);
        Serial.print("Speed: ");
        Serial.println(speed, 2);
        return;
      case 'b':
        if (hasArg) brightness = constrain(val, 0.0f, 255.0f) / 255.0f;
        Serial.printf("Brightness: %d\n", (int)roundf(brightness * 255));
        return;
      case 'a':
        if (hasArg) {
          autoMs = (uint32_t)(constrain(val, 1.0f, 3600.0f) * 1000);
          autoMode = true;
          modeStart = millis();
        } else {
          autoMode = !autoMode;
        }
        Serial.printf("Auto-cycle: %s, every %lu s\n", autoMode ? "on" : "off", (unsigned long)(autoMs / 1000));
        return;
    }
  }
  if (s[0] == '?') { printHelp(); return; }

  // search by part of the name
  for (int k = 0; k < MODE_COUNT; k++) {
    if (strstr(effects[k].name, s)) { switchTo(k); return; }
  }
  Serial.printf("Unknown command \"%s\". h for help\n", s);
}

void handleSerial() {
  static char buf[64];
  static uint8_t len = 0;
  static uint32_t lastChar = 0;
  while (Serial.available()) {
    char ch = Serial.read();
    lastChar = millis();
    if (ch == '\n' || ch == '\r') {
      if (len) { buf[len] = 0; handleCommand(buf); len = 0; }
    } else if (len < sizeof(buf) - 1) {
      buf[len++] = ch;
    }
  }
  // with "No line ending" in the Serial Monitor, run the command after a pause
  if (len && millis() - lastChar > 100) { buf[len] = 0; handleCommand(buf); len = 0; }
}

void setup() {
  Serial.begin(115200);
  loadSettings();

  onboard.begin();
  onboard.setBrightness(20);
  showOnboard();

  strip.updateLength(N);  // length from flash
  strip.begin();
  strip.clear();
  strip.show();

  callEffect(mode, cur, 0, 0, true);
  modeStart = millis();

  Serial.printf("WS2812 strip, %d LEDs, %d effects. BOOT: next effect, hold 1..5 s: auto-cycle, hold 5 s: length setup. 433 MHz remote on GP%d.\n",
                N, MODE_COUNT, RF_PIN);
  printHelp();
}

// Remote reception runs on core 1 (see README). enableReceive attaches the GPIO
// interrupt on the core that calls it, so it is called here; handleRemote()
// reads the codes on core 0.
void setup1() {
  pinMode(RF_PIN, INPUT);
  rf.enableReceive(digitalPinToInterrupt(RF_PIN));
}

void loop1() {}

void loop() {
  updateOnboardBlink();
  handleButton();
  handleRemote();
  handleSerial();

  static uint32_t lastUs = 0;
  uint32_t nowUs = micros();
  if (nowUs - lastUs < FRAME_US) return;
  float dt = min((nowUs - lastUs) * 1e-6f, 0.1f);
  lastUs = nowUs;
  float sdt = dt * speed;

  if (setupState != SETUP_NONE) {
    renderSetup();
    modeStart = millis();  // auto-cycle does not accumulate time in setup mode
    return;
  }

  // smooth on/off; effects are not computed while the strip is dark
  float step = dt * 1000 / FADE_MS;
  power = powerOn ? min(power + step, 1.0f) : max(power - step, 0.0f);
  static bool blank = false;
  if (power == 0) {
    if (!blank) {
      strip.clear();
      strip.show();
      blank = true;
      saveSettings();  // the strip is already dark, so the flash write pause is invisible
    }
    modeStart = millis();  // auto-cycle does not accumulate time while the strip is off
    return;
  }
  blank = false;

  gColor = lerp(gColor, targetColor, 1 - expf(-dt / 0.12f));  // smooth color/shade transition

  if (autoMode && !inColorMode() && millis() - modeStart > autoMs) switchTo((mode + 1) % MODE_COUNT);

  runEffect(mode, cur, curT, sdt);
  const RGB *out = cur;

  if (xfading) {
    float f = (millis() - xfadeStart) / (float)XFADE_MS;
    if (f >= 1) {
      xfading = false;
    } else {
      runEffect(prevMode, prv, prvT, sdt);
      f = smooth(f);
      for (int i = 0; i < N; i++) mixBuf[i] = lerp(prv[i], cur[i], f);
      out = mixBuf;
    }
  }

  output(out);
}
