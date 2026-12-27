// Timbient native: voices that play themselves. DRONE never stops; CHAOS finds its own patterns
#include "params.h"

namespace tb {
namespace {
inline float softTanh(float x) { x = std::max(-3.f, std::min(3.f, x)); const float x2 = x * x; return x * (27 + x2) / (27 + 9 * x2); }
struct Svf { float s1 = 0, s2 = 0, g = 0, k = 1, d = 1; void set(float f, float q, float sr) { g = std::tan(PI * clampf(f, 15, 0.45f * sr) / sr); k = 1 / q; d = 1 / (1 + g * (g + k)); }
  float lp = 0, bp = 0; inline void run(float x) { bp = d * (s1 + g * (x - s2)); lp = s2 + g * bp; s1 = sane(2 * bp - s1); s2 = sane(2 * lp - s2); } };
}

// ---------------- DRONE: up to eight oscillators that never stop, bending each other out of shape ----------------
struct Drone : Module {
  static constexpr int N = 8; enum { PITCHK, TUNING, VOICES, DETUNE, PUSH, EDGE, TONE, SWELL, ECHO, GLIDE, WIDTH, LEVELK, OCT };
  float ph[N], fb[N] = {}, lp[N] = {}, f[N], fTo[N], dr[N] = {}, drTo[N] = {}, sw[N], swTo[N], swT[N], on[N] = {}, gl[N], gr[N], shown[N] = {}; Smooth push, edge, tone, echo, lev; std::vector<float> d1, d2; int p1 = 0, p2 = 0, cnt = 0; float t1 = 0, t2 = 0, at = -1; double dc[2] = {};
  void prepare() override { for (int k = 0; k < N; k++) { ph[k] = rng.uni(); sw[k] = swTo[k] = 1; swT[k] = rng.range(0, 6); drTo[k] = rng.bi(); }
    d1.assign((size_t)(0.61f * sr), 0); d2.assign((size_t)(0.83f * sr), 0); for (Smooth* s : {&push, &edge, &tone, &echo, &lev}) s->setTime(0.05f, sr); push.snap(e[PUSH]); edge.snap(e[EDGE]); tone.snap(e[TONE]); echo.snap(e[ECHO]); lev.snap(e[LEVELK]); retune(); for (int k = 0; k < N; k++) f[k] = fTo[k]; }
  void trig(int, const Event& ev) override { if (ev.vel > 0) at = ev.note; }   // a note: it moves there (GLIDE says how slowly), and stays
  void retune() { const int oct = (int)e[OCT]; if (!patched(0)) at = -1;   // (unplugged: back to the key's own note)
    const float root = note(oct, 0), base = (at >= 0 ? at : root) + e[PITCHK]; const int tn = (int)std::lround(e[TUNING]);
    static const float ST[4][N] = {{0, 0, 12, 0, -12, 12, 0, 12}, {0, 12, -12, 24, 0, 12, 24, -12}, {0, 12, 7, 19, -12, 24, 31, 12}, {0, 0.5f, 1, 12, 12.5f, -0.5f, 11.5f, 2}}; static const int DEG[N] = {0, 4, 2, 7, 6, 9, 11, 14};
    for (int k = 0; k < N; k++) { const float st = tn == 3 ? note(oct, DEG[k]) - root : ST[tn > 3 ? 3 : std::max(0, tn)][k]; fTo[k] = mtof(clampf(base + st + dr[k] * e[DETUNE] * 0.6f, 4, 120)); } }
  void render(int a, int b) override {
    const int nv = std::max(1, std::min((int)N, (int)std::lround(e[VOICES]))); const float dt = (b - a) / sr; push.t = e[PUSH]; edge.t = e[EDGE]; tone.t = e[TONE]; echo.t = e[ECHO]; lev.t = e[LEVELK];
    for (int k = 0; k < N; k++) { if ((swT[k] -= dt) <= 0) { swT[k] = rng.range(3, 9); swTo[k] = rng.uni() < 0.35f ? 0.f : rng.range(0.3f, 1.2f); drTo[k] = rng.bi(); } sw[k] += (swTo[k] - sw[k]) * (1 - std::exp(-dt / 2.2f)); dr[k] += (drTo[k] - dr[k]) * (1 - std::exp(-dt / 3.f)); }
    retune(); const float gk = e[GLIDE] < 0.0015f ? 1.f : 1 - std::exp(-dt * 3 / e[GLIDE]); for (int k = 0; k < N; k++) { f[k] *= std::pow(fTo[k] / f[k], gk); panGains(clampf(std::sin(k * 2.4f + 0.4f) * e[WIDTH], -1, 1), gl[k], gr[k]); }
    const float onK = 1 - std::exp(-1.f / (0.6f * sr)), sl = e[SWELL], norm = 1.f / std::sqrt(0.6f * nv + 0.4f); float lv[N]; for (int k = 0; k < N; k++) lv[k] = 1 - sl + sl * sw[k];
    for (int i = a; i < b; i++) { const float pu = push.tick(), ed = edge.tick(), to = tone.tick(), ec = echo.tick(), sh = 1 + ed * ed * 9, mk = 1 / softTanh(std::min(3.f, sh)), co = 0.015f + to * to * 0.7f, amt = pu * pu * 2.2f; float nw[N], l = 0, r = 0;
      for (int k = 0; k < N; k++) { const float want = k < nv ? 1.f : 0.f; on[k] += (want - on[k]) * onK; if (on[k] < 1e-4f) { nw[k] = 0; continue; }
        const float bend = amt * (0.75f * fb[k ^ 1] + 0.35f * fb[(k + 2) & 7]); ph[k] += std::min(0.3f, f[k] * (amt > 1e-5f ? std::exp2(bend) : 1.f) / sr); ph[k] -= (int)ph[k];
        nw[k] = softTanh((1 - 4 * std::fabs(ph[k] - 0.5f)) * sh) * mk; lp[k] += (nw[k] - lp[k]) * co; const float s = lp[k] * lv[k] * on[k]; l += s * gl[k]; r += s * gr[k]; }
      for (int k = 0; k < N; k++) fb[k] += (nw[k] - fb[k]) * 0.15f;
      const float e1 = d1[p1], e2 = d2[p2]; t1 += (e1 - t1) * 0.2f; t2 += (e2 - t2) * 0.2f; l *= norm; r *= norm;   // ECHO: two long delays into each other, a little darker each time round
      d1[p1] = sane(softTanh(l * 0.6f + t2 * ec * 0.92f)); d2[p2] = sane(softTanh(r * 0.6f + t1 * ec * 0.92f)); if (++p1 >= (int)d1.size()) p1 = 0; if (++p2 >= (int)d2.size()) p2 = 0;
      const float g = lev.tick() * 0.42f; const float ol = softTanh((l + t1 * ec) * 0.8f), or_ = softTanh((r + t2 * ec) * 0.8f); dc[0] += (ol - dc[0]) * 0.0008; dc[1] += (or_ - dc[1]) * 0.0008; out[0][0][i] = (ol - (float)dc[0]) * g; out[0][1][i] = (or_ - (float)dc[1]) * g; }   // (PUSH leans the waves to one side: that lean taken out)
    for (int k = 0; k < N; k++) { disp[k].store(on[k] * lv[k], std::memory_order_relaxed); disp[k + 8].store(fb[k], std::memory_order_relaxed); }
  }
};
static Reg rDrone(new ModuleDef{"drone", "DRONE", Cat::Voice, {{"TRIG", PType::Trig}}, {{"OUT", PType::Audio}},
  {PITCH(), OP("tuning", "TUNING", {"UNISON", "OCTAVES", "FIFTHS", "CHORD", "CLUSTER"}, 2), ST("voices", "OSCS", 1, 8, 6), pct("detune", "DETUNE", 0.2f), pct("push", "PUSH", 0.15f), pct("edge", "EDGE", 0.2f), pct("tone", "TONE", 0.45f), pct("swell", "SWELL", 0.4f),
   pct("echo", "ECHO", 0.4f), fmt(T("glide", "GLIDE", 0.001f, 20, 3), [](float v) { return v < 0.0015f ? std::string("OFF") : fmtSecs(v); }), pct("width", "WIDTH", 0.8f), LEVEL(), OCTP("oct", 0, 6, 2)},
  20, 68, false, [] { return new Drone(); }});

// ---------------- CHAOS: two oscillators and a shift register, each steering the others ----------------
// B's every turn moves the register on a place and lets in one new bit: whether A was high just then (mixed with the bit falling
// out of the far end). The register's bits, read as numbers, bend A, B and the filter: so what comes next hangs on what just happened
struct Chaos : Module {
  enum { FA, FB, BA, BB, LOOP, CUT, RES, SWEEP, WIDTH, LEVELK, OCT, MDEPTH, MDIR, RANGE, CHANCE }; float pa = 0, pb = 0, r1 = 0, r2 = 0, s1 = 0, s2 = 0, gap = 0; int reg = 0xb2; Svf f1, f2; Smooth lev, cut, res, swp; bool was = false; int cnt = 0; float moved = 0; double dc[2] = {};
  void prepare() override { modPorts = true; reg = 1 + (int)(rng.uni() * 254); for (Smooth* s : {&lev, &cut, &res, &swp}) s->setTime(0.02f, sr); lev.snap(e[LEVELK]); cut.snap(std::log(e[CUT])); res.snap(e[RES]); swp.snap(e[SWEEP]); read(); }

  void read() { auto b = [&](int k) { return (reg >> k) & 1; }; r1 = (b(7) * 4 + b(5) * 2 + b(2)) / 3.5f - 1; r2 = (b(6) * 4 + b(4) * 2 + b(1)) / 3.5f - 1; }
  void step(int i) { const int far = (reg >> 7) & 1; int bit = far ^ (pa < 0.5f); if (rng.uni() < e[LOOP]) bit = far;   // LOOP: the bit that fell out comes straight back, so the pattern goes round unchanged
    reg = ((reg << 1) | bit) & 255; if ((reg == 0 || reg == 255) && e[LOOP] < 0.999f) reg ^= 1; read(); moved += 1;
    if (gap <= 0 && rng.uni() < e[CHANCE]) { gap = 0.045f; const int v = (int)std::lround((r1 + 1) * 3.5f) * 8 + (int)std::lround((r2 + 1) * 3.5f), s = v * std::max(1, (int)std::lround(e[RANGE])) / 64;   // (RANGE 8: the same eight levels as STEPS; wider, the other bits fill in between)
      Event ev; ev.note = note((int)e[OCT], s); ev.vel = 0.55f + 0.45f * ((reg >> 3) & 1); disp[2].store(ev.note, std::memory_order_relaxed); eng->pos = i; emit(1, ev); } }   // (at audio speeds: no more than about 20 notes a second)
  void trig(int, const Event& ev) override { if (ev.vel > 0) step(eng->pos); }
  void render(int a, int b) override { const bool ck = patched(0); lev.t = e[LEVELK]; cut.t = std::log(std::max(20.f, e[CUT])); res.t = e[RES]; swp.t = e[SWEEP]; const float w = e[WIDTH]; const int OS = 4; gap = std::max(0.f, gap - (b - a) / sr);
    float ia = 0, ib = 0; auto inc = [&] { ia = std::min(0.24f, e[FA] * std::exp2(e[BA] * 4.5f * r1) / (sr * OS)); ib = std::min(0.24f, e[FB] * std::exp2(e[BB] * 3.5f * r2) / (sr * OS)); }; inc(); const float k0 = 1 - std::exp(-1.f / (0.006f * sr));
    for (int i = a; i < b; i++) { float l = 0, r = 0;
      for (int o = 0; o < OS; o++) { pa += ia; pb += ib; if (pa >= 1) pa -= (int)pa; if (pb >= 1) pb -= (int)pb; const bool hi = pb < 0.5f; if (hi && !was && !ck) { step(i); inc(); } was = hi;
        const float ta = 1 - 4 * std::fabs(pa - 0.5f), tb = 1 - 4 * std::fabs(pb - 0.5f); l += ta > tb ? 0.25f : -0.25f; r += tb > ta * 0.5f ? 0.25f : -0.25f; }   // the sound: whichever of the two is higher, a pulse whose width never settles
      s1 += (r1 - s1) * k0; s2 += (r2 - s2) * k0; const float c = cut.tick(), q = res.tick(), sw = swp.tick();
      if ((cnt++ & 7) == 0) { const float fc = std::exp(c), Q = 0.7f + q * q * 22; f1.set(fc * std::exp2(s1 * sw * 3), Q, sr); f2.set(fc * 1.5f * std::exp2(s2 * sw * 3), Q, sr); }
      f1.run(l * 0.4f); f2.run(r * 0.4f); const float x = softTanh(f1.bp * (0.4f + 0.7f * q) + f1.lp * (1 - 0.65f * q)), y = softTanh(f2.bp * (0.4f + 0.7f * q) + f2.lp * (1 - 0.65f * q)), m = 0.5f - 0.5f * w * 0.7f, g = lev.tick() * 0.55f; float o0 = x * (1 - m) + y * m, o1 = y * (1 - m) + x * m;
      dc[0] += (o0 - dc[0]) * 0.0008; dc[1] += (o1 - dc[1]) * 0.0008; out[0][0][i] = (o0 - (float)dc[0]) * g; out[0][1][i] = (o1 - (float)dc[1]) * g; }
    modOut[2] = r1; disp[0].store((float)reg, std::memory_order_relaxed); disp[1].store(r1, std::memory_order_relaxed);
  }
};
static std::string hzText(float v) { char b[16]; std::snprintf(b, 16, v < 10 ? "%.2fHZ" : v < 1000 ? "%.0fHZ" : "%.1fK", v < 1000 ? v : v / 1000); return b; }
static Reg rChaos(new ModuleDef{"chaos", "CHAOS", Cat::Voice, {{"CLOCK", PType::Trig}}, {{"OUT", PType::Audio}, {"NOTES", PType::Trig}, {"STEPS", PType::Mod}},
  {fmt(prExp("fa", "SPEED A", 0.1f, 2000, 3), hzText), fmt(prExp("fb", "SPEED B", 0.1f, 2000, 6), hzText), pct("ba", "BEND A", 0.6f), pct("bb", "BEND B", 0.4f), pct("loop", "LOOP", 0), prHz("cut", "CUTOFF", 40, 20000, 700), pct("res", "RES", 0.7f), pct("sweep", "SWEEP", 0.6f),
   pct("width", "WIDTH", 0.6f), LEVEL(), OCTP("oct", 1, 8, 4), pct("moddepth", "MOD DEPTH", 0.5f), OP("moddir", "MOD WAY", {"BOTH", "UP", "DOWN"}, 0), ST("range", "RANGE", 1, 16, 8), pct("chance", "CHANCE", 1)},
  18, 68, false, [] { return new Chaos(); }});

}  // namespace tb
