// Timbient native: small DSP building blocks. Everything here runs on the audio thread:
// no allocation, no locks, no system calls inside process functions.
#pragma once
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <algorithm>
#include <vector>

namespace tb {

constexpr float PI = 3.14159265358979f;
constexpr float TAU = 6.28318530717959f;
constexpr int BLOCK = 64;   // samples per processing block

inline float clampf(float v, float a, float b) { return v < a ? a : (v > b ? b : v); }
inline float mtof(float m) { return 440.f * std::pow(2.f, (m - 69.f) / 12.f); }
inline float dbToGain(float db) { return std::pow(10.f, db / 20.f); }
// a value that is not a number (or infinite) would poison everything after it: replace with silence
inline float sane(float v) { return std::isfinite(v) ? v : 0.f; }

// fast, decent random numbers (one per voice or module, never shared across threads)
struct Rng {
  uint32_t s = 0x9e3779b9u;
  explicit Rng(uint32_t seed = 0x9e3779b9u) : s(seed ? seed : 1u) {}
  uint32_t next() { s ^= s << 13; s ^= s >> 17; s ^= s << 5; return s; }
  float uni() { return (next() >> 8) * (1.0f / 16777216.0f); }            // 0..1
  float bi() { return uni() * 2.f - 1.f; }                                  // -1..1
  float range(float a, float b) { return a + (b - a) * uni(); }
};

// a smoothed parameter: moves towards its target over a time constant (like setTargetAtTime)
struct Smooth {
  float v = 0, t = 0, k = 1;
  void setTime(float seconds, float sr) { k = seconds <= 0 ? 1.f : 1.f - std::exp(-1.f / (seconds * sr)); }
  void snap(float x) { v = t = x; }
  inline float tick() { v += (t - v) * k; return v; }
};

// RBJ biquad filter (double precision inside: narrow, low filters stay clean and stable)
struct Biquad {
  enum Type { LP, HP, BP, AP, PEAK, NOTCH };
  double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0;
  double z1[2] = {0, 0}, z2[2] = {0, 0};
  void set(Type type, float f, float q, float sr, float gainDb = 0) {
    const double F = clampf(f, 10.f, sr * 0.49f), Q = std::max(q, 0.0001f);
    const double w = 6.283185307179586 * F / sr, cw = std::cos(w), sw = std::sin(w), al = sw / (2 * Q), A = std::pow(10.0, gainDb / 40.0);
    double B0, B1, B2, A0, A1, A2;
    switch (type) {
      case LP: B0 = (1 - cw) / 2; B1 = 1 - cw; B2 = (1 - cw) / 2; A0 = 1 + al; A1 = -2 * cw; A2 = 1 - al; break;
      case HP: B0 = (1 + cw) / 2; B1 = -(1 + cw); B2 = (1 + cw) / 2; A0 = 1 + al; A1 = -2 * cw; A2 = 1 - al; break;
      case BP: B0 = al; B1 = 0; B2 = -al; A0 = 1 + al; A1 = -2 * cw; A2 = 1 - al; break;
      case AP: B0 = 1 - al; B1 = -2 * cw; B2 = 1 + al; A0 = 1 + al; A1 = -2 * cw; A2 = 1 - al; break;
      case NOTCH: B0 = 1; B1 = -2 * cw; B2 = 1; A0 = 1 + al; A1 = -2 * cw; A2 = 1 - al; break;
      default: B0 = 1 + al * A; B1 = -2 * cw; B2 = 1 - al * A; A0 = 1 + al / A; A1 = -2 * cw; A2 = 1 - al / A; break;
    }
    b0 = B0 / A0; b1 = B1 / A0; b2 = B2 / A0; a1 = A1 / A0; a2 = A2 / A0;
  }
  void setShelf(bool high, float f, float gainDb, float sr) {   // RBJ shelving filters, slope 1
    const double A = std::pow(10.0, gainDb / 40.0), w = 6.283185307179586 * clampf(f, 10.f, sr * 0.49f) / sr, cw = std::cos(w), sw = std::sin(w), al = sw / 2 * std::sqrt(2.0), sA = 2 * std::sqrt(A) * al;
    double B0, B1, B2, A0, A1, A2;
    if (!high) { B0 = A * ((A + 1) - (A - 1) * cw + sA); B1 = 2 * A * ((A - 1) - (A + 1) * cw); B2 = A * ((A + 1) - (A - 1) * cw - sA); A0 = (A + 1) + (A - 1) * cw + sA; A1 = -2 * ((A - 1) + (A + 1) * cw); A2 = (A + 1) + (A - 1) * cw - sA; }
    else { B0 = A * ((A + 1) + (A - 1) * cw + sA); B1 = -2 * A * ((A - 1) + (A + 1) * cw); B2 = A * ((A + 1) + (A - 1) * cw - sA); A0 = (A + 1) - (A - 1) * cw + sA; A1 = 2 * ((A - 1) - (A + 1) * cw); A2 = (A + 1) - (A - 1) * cw - sA; }
    b0 = B0 / A0; b1 = B1 / A0; b2 = B2 / A0; a1 = A1 / A0; a2 = A2 / A0;
  }
  inline float run(float x, int ch = 0) {   // transposed direct form II
    const double y = b0 * x + z1[ch];
    z1[ch] = b1 * x - a1 * y + z2[ch];
    z2[ch] = b2 * x - a2 * y;
    if (!std::isfinite(y)) { reset(); return 0.f; }   // never let a blow-up jam the chain
    return (float)y;
  }
  void reset() { z1[0] = z1[1] = z2[0] = z2[1] = 0; }
};

// a delay line with fractional (linear-interpolated) reads
// where to read in a ring of sound: back into it if it's off the start. Once round is nearly always enough; and however absurd the delay asked for, this ends
// (it was a loop that went round until it fitted, which for a huge number is for ever: a phone's sound stopped dead). The absurd ones are kept, to be reported
inline std::atomic<float> gOddDelay{0};
inline float ringPos(float rp, float size) {
  if (rp < 0) { rp += size; if (rp < 0) { if (!(rp > -1e7f)) gOddDelay.store(rp, std::memory_order_relaxed); rp -= size * std::floor(rp / size); } }
  return rp >= 0 && rp < 1e9f ? rp : 0.f; }
struct DelayLine {
  std::vector<float> buf; int w = 0, mask = 0;
  void init(float maxSeconds, float sr) {
    int n = 1; while (n < (int)(maxSeconds * sr) + 4) n <<= 1;
    buf.assign(n, 0.f); mask = n - 1; w = 0;
  }
  inline void write(float x) { buf[w] = x; w = (w + 1) & mask; }
  inline float read(float delaySamples) const {
    const float rp = ringPos((float)w - delaySamples - 1.f, (float)(mask + 1));
    int i = (int)rp; float f = rp - i;
    return buf[i & mask] + (buf[(i + 1) & mask] - buf[i & mask]) * f;
  }
  void clear() { std::fill(buf.begin(), buf.end(), 0.f); }
};

// the shared note envelope: attack, decay to sustain, hold, release (the same shape as the web version)
struct NoteEnv {
  enum Stage { OFF, ATK, DEC, REL };
  Stage st = OFF; float v = 0, t = 0;
  float atk = 0.003f, dec = 0.3f, sus = 1, hold = 4, rel = 2, sr = 48000;
  float kd = 0, kr = 0, ka = 0, tEnd = 0;
  void start() { st = ATK; t = 0; const float dt = 1.f / sr; ka = atk <= 0.00015f ? 2.f : dt / std::max(0.0005f, atk);   /* (ATTACK 0: full at the first sample) */ kd = 1.f - std::exp(-dt * 3.f / std::max(0.01f, dec)); kr = 1.f - std::exp(-dt * 3.f / std::max(0.01f, rel)); tEnd = std::max(atk, hold); }
  inline float tick() {
    t += 1.f / sr;
    switch (st) {
      case ATK: v += ka; if (v >= 1) { v = 1; st = DEC; } if (t >= tEnd) st = REL; break;
      case DEC: v += (sus - v) * kd; if (t >= tEnd) st = REL; break;
      case REL: v -= v * kr; if (v < 1e-4f) { v = 0; st = OFF; } break;
      default: break;
    }
    return v;
  }
  bool active() const { return st != OFF; }
  void fadeOut() { st = REL; kr = 1.f - std::exp(-3.f / (0.03f * sr)); }   // a stolen note fades quickly
};

// band-limited oscillators (polyBLEP)
inline float polyblep(float t, float dt) {
  if (t < dt) { t /= dt; return t + t - t * t - 1.f; }
  if (t > 1.f - dt) { t = (t - 1.f) / dt; return t * t + t + t + 1.f; }
  return 0.f;
}
struct Osc {
  enum Wave { SINE, SAW, SQUARE, TRI };
  float ph = 0, tri = 0;
  inline float tick(Wave w, float freq, float sr) {
    const float dt = clampf(freq / sr, 0.f, 0.49f);
    float y;
    switch (w) {
      case SINE: y = std::sin(TAU * ph); break;
      case SAW: y = 2.f * ph - 1.f - polyblep(ph, dt); break;
      case SQUARE: { y = ph < 0.5f ? 1.f : -1.f; y += polyblep(ph, dt); float t2 = ph + 0.5f; if (t2 >= 1) t2 -= 1; y -= polyblep(t2, dt); break; }
      default: { float sq = ph < 0.5f ? 1.f : -1.f; sq += polyblep(ph, dt); float t2 = ph + 0.5f; if (t2 >= 1) t2 -= 1; sq -= polyblep(t2, dt);
        tri = dt * 4.f * sq + (1.f - dt * 4.f * 0.25f) * tri; y = tri; break; }
    }
    ph += dt; if (ph >= 1.f) ph -= 1.f;
    return y;
  }
};

// equal-power pan: p in -1..1
inline void panGains(float p, float& l, float& r) { const float a = (clampf(p, -1, 1) + 1.f) * PI / 4.f; l = std::cos(a); r = std::sin(a); }

// a gentle master compressor (like the web version's -18 dB / 3:1), with a soft safety limit after it
// The master's safety limiter: leaves the sound alone until a peak would pass the ceiling (-1 dBFS), then turns just that down.
// It looks 1.5 ms ahead (the sound waits that long), so the turning down is smooth and done by the time the peak arrives; it lets go
// over about 150 ms. (Before 0.61.2 this was a compressor from -18 dBFS at 3:1 with nothing to make the level up again: a steady sound
// could hardly pass -8 dBFS however far up OUTPUT went)
struct Compressor {
  enum { LA = 160 };   // room for the look-ahead (72 samples at 48 kHz, 144 at 96 kHz)
  float ceil = 0.891f;   // -1 dBFS (OUTPUT's MASTER has its own, with a CEILING)
  float sr = 48000, gainRed = 1, g = 1, env = 0;   // env: unused, kept so an engine's state can be copied as before
  float dl[LA] = {}, dr[LA] = {}, req[LA], mins[LA]; double sum = 0; int pos = 0, win = 0;
  void prime(int w) { win = w; for (int i = 0; i < LA; i++) { req[i] = 1; mins[i] = 1; } sum = win; g = 1; }
  void process(float* L, float* R, int n) {
    const int w = std::max(8, std::min((int)LA - 2, (int)std::lround(0.0015f * sr))); if (w != win) prime(w);
    const float kr = 1.f - std::exp(-1.f / (0.15f * sr));   // letting go over ~150 ms
    for (int i = 0; i < n; i++) {
      const float xl = sane(L[i]), xr = sane(R[i]), a = std::max(std::fabs(xl), std::fabs(xr));
      req[pos] = a > ceil ? ceil / a : 1.f;   // what this sample needs
      float mn = 1.f; for (int k = 0; k <= win; k++) mn = std::min(mn, req[(pos + LA - k) % LA]);   // the least needed over the last win+1 samples
      const int old = (pos + LA - win) % LA; sum += mn - mins[old]; mins[pos] = mn;   // smoothed over win samples: down to it when the sample comes out
      const float t = std::min(1.f, (float)(sum / win)); g = t < g ? t : g + (t - g) * kr; gainRed = g;
      const float ol = dl[old], orr = dr[old]; dl[pos] = xl; dr[pos] = xr; pos = (pos + 1) % LA;   // the sound, win samples late
      L[i] = std::max(-1.f, std::min(1.f, ol * g)); R[i] = std::max(-1.f, std::min(1.f, orr * g)); } }   // (and never past full scale)
};

}  // namespace tb
