// Timbient native: E-PIANO. ELECTRIC: tines swinging past magnets. FELT: a real upright, measured (piano_data.h), with felt over its hammers. PREPARED: those strings with things on them
#include "piano_data.h"
#include "voice.h"

namespace tb {
namespace {
inline float softTanh(float x) { x = std::max(-3.f, std::min(3.f, x)); const float x2 = x * x; return x * (27 + x2) / (27 + 9 * x2); }
inline float sinT(float p) { p -= (float)(int)(p + (p < 0 ? -0.5f : 0.5f)); float x = p * 2; const float a = std::fabs(x); x = 4 * x * (1 - a); return x * (0.775f + 0.225f * std::fabs(x)); }
// something about key n that never changes (0 to 1): so each key is its own, as on a real one
float ofKey(int n, int what) { uint32_t h = (uint32_t)n * 2654435761u ^ (uint32_t)(what + 7) * 40503u; h ^= h >> 13; h *= 0x5bd1e995u; h ^= h >> 15; return (h & 0xffff) / 65535.f; }
}
struct PianoV : VoiceBase { static constexpr int MM = 72; int kn = 60, n = 0, ty = 0, prep = 0; float t = 0, vol = 1;
  // ELECTRIC
  float p = 0, pb = 0, p2 = 0, p3 = 0, e1 = 1, e2 = 1, e3 = 1, e4 = 1, k1 = 1, k2 = 1, k3 = 1, k4 = 1, r2 = 7, r3 = 18, swing = 1, off = 0.36f, hi2 = 0, hi3 = 0, pv = 0, hp = 0, lp = 0, th = 0, th2 = 0, ta = 0, tk = 1, det = 1, wph = 0, wob = 1, grit = 0, on = 0, dc = 0, near = 0.4f; int cnt = 0;
  // strings: every partial its own little wheel, turning and slowing (re, im), with its own loudness left and right
  float re[MM], im[MM], cr[MM], ci[MM], gl[MM], gr[MM], w0[MM], dk[MM]; float f0 = 220, tuned = 1, ok = 0.1f; float bz = 0, bh = 0, ba = 0, am = 0;
  const PianoKey* key = nullptr; float kpos = 0, kinc = 0, kamp = 0, klp = 0, kk = 1; bool up = false; };   // the knock of the hammer
struct Piano : Poly<PianoV> { enum { PITCHK, TONEK, BARK, BELL, FELT, OBJ, AMT, KEYS, SHUF, WEAR, TREM, TRATE, HOLDK, RELK }; int iType = -1; float tph = 0; int ty = 0; float lpk = 0.4f, onk = 0.01f, hpk = 0.001f; Piano() { gainScale = 0.45f; }
 
  void prepare() override { Poly<PianoV>::prepare(); iType = pi("type"); onk = 1 - std::exp(-1 / (0.0016f * sr)); hpk = 0.0012f * 48000 / sr; }
  void voicePrep() override { ty = std::max(0, std::min(2, (int)std::lround(e[iType]))); lpk = 1 - std::exp(-(600 * std::pow(40.f, e[TONEK])) / sr * TAU * 0.98f);
    for (auto& x : v) { x.env.atk = 0.0001f; x.env.dec = 0.1f; x.env.sus = 1; x.env.hold = e[HOLDK]; x.env.rel = e[RELK]; } }
  void start(PianoV& x) override { const float hz = x.f, wear = e[WEAR]; x.kn = (int)std::lround(69 + 12 * std::log2(std::max(8.f, hz) / 440)); x.ty = ty; x.t = 0; x.cnt = 0; x.on = 0; x.wph = rng.uni(); x.wob = 1; x.grit = x.dc = 0; const int kn = x.kn;
    x.det = std::exp2(((ofKey(kn, 1) - 0.5f) * (0.03f + 0.62f * wear)) / 12); x.vol = 1 - wear * 0.45f * ofKey(kn, 8); x.th = x.th2 = 0; x.ta = 0.8f * x.vel * (1 + 1.6f * wear); x.tk = std::exp(-1 / ((0.012f + 0.01f * wear) * sr)); x.hp = x.lp = 0; const float dull = 1 - wear * 0.75f * std::pow(ofKey(kn, 9), 2.f);   // WEAR: out of tune with its neighbours, some quieter, a few nearly dead
    if (ty == 0) electric(x, hz, dull); else { strings(x, hz, dull); panGains(0, x.pl, x.pr); } }   // (the real one has its own left and right)
  void electric(PianoV& x, float f, float dull) { const int kn = x.kn; const float v = x.vel * (0.92f + 0.16f * ofKey(kn, 3)), dec = 4.2f * std::pow(196 / f, 0.42f) * (0.85f + 0.3f * ofKey(kn, 2)) * dull; auto k = [&](float s) { return std::exp(-1 / (std::max(0.01f, s) * sr)); };
    x.p = x.pb = x.p2 = x.p3 = 0; x.e1 = 0.86f; x.e2 = 0.14f; x.k1 = k(dec); x.k2 = k(dec * 1.7f); x.k3 = k(0.5f * std::sqrt(196 / f)); x.k4 = k(0.09f); x.r2 = 6.7f + 0.7f * ofKey(kn, 5); x.r3 = 17.9f + 1.5f * ofKey(kn, 6); const float bl = e[BELL] * 2.4f * v; x.e3 = f * x.r2 < 0.25f * sr ? 0.03f * bl : 0; x.e4 = f * x.r3 < 0.25f * sr ? 0.016f * bl : 0;
    x.swing = (0.16f + 0.95f * std::pow(v, 1.4f)) * std::pow(196 / f, 0.22f); x.off = 0.36f * (0.85f + 0.3f * ofKey(kn, 4)); x.pv = 99; x.near = 0.5f - 0.36f * e[BARK]; }
  void add(PianoV& x, float f, float al, float ar, float ph, float dec) { if (x.n >= PianoV::MM || f > 0.42f * sr || f < 8 || std::max(al, ar) < 2e-5f) return; const int j = x.n++;
    x.dk[j] = std::exp(-1 / (std::max(0.004f, dec) * sr)); x.w0[j] = TAU * f / sr; x.re[j] = std::cos(ph); x.im[j] = std::sin(ph); x.cr[j] = x.dk[j] * std::cos(x.w0[j]); x.ci[j] = x.dk[j] * std::sin(x.w0[j]); x.gl[j] = al; x.gr[j] = ar; }
  void retune(PianoV& x, float ratio) { x.tuned = ratio; for (int j = 0; j < x.n; j++) { const float w = std::min(3.f, x.w0[j] * ratio); x.cr[j] = x.dk[j] * std::cos(w); x.ci[j] = x.dk[j] * std::sin(w); } }   // GLIDE, and WEAR's wobble
  void strings(PianoV& x, float hz, float dull) { x.n = 0; x.f0 = hz; x.tuned = 1; const int kn = x.kn, sh = std::max(1, (int)std::lround(e[SHUF])) * 131; const float felt = e[FELT], wear = e[WEAR], v = x.vel;
    x.prep = 0; float dep = 0, pos = 0.13f + 0.3f * ofKey(kn, 9 + sh); if (ty == 2 && ofKey(kn, 20 + sh) < e[KEYS]) { const int o = (int)std::lround(e[OBJ]); x.prep = o < 3 ? o + 1 : 1 + (int)(ofKey(kn, 21 + sh) * 2.99f); dep = e[AMT] * (o < 3 ? 1.f : 0.6f + 0.4f * ofKey(kn, 22 + sh)); if (dep < 0.01f) x.prep = 0; }   // PREPARED: whether this key has something on it, what, and where along the string
    const PianoKey* K = &PIANO_KEYS[0]; for (int k = 1; k < PIANO_NKEYS; k++) if (std::abs(PIANO_KEYS[k].note - kn) < std::abs(K->note - kn)) K = &PIANO_KEYS[k];   // the measured key nearest this one
    const float shift = std::exp2((kn - K->note) / 12.f), slow = std::pow(shift, -0.6f); float f0 = hz * x.det; if (x.prep == 1) f0 *= std::exp2((ofKey(kn, 1 + sh) - 0.5f) * 0.09f * dep);
    // the felt: it takes off the highs (more on soft notes), and makes the start of the note rounder
    const float open = 8000 * std::pow(0.04f, felt) * std::exp2((kn - 60) / 30.f) * (0.45f + 0.9f * v) * (0.35f + 1.1f * e[TONEK]), amp = (0.35f + 0.65f * v) * (1.9f + 1.2f * felt) * (x.prep ? 0.75f : 1.f); x.ok = 1 - std::exp(-1 / ((0.0006f + 0.0045f * felt * (1.3f - 0.6f * v)) * sr));
    for (int j = 0; j < K->n; j++) { const PianoMode& m = K->m[j]; float f = f0 * m.r, dec = m.t * slow * dull; const float nn = std::max(1.f, std::round(m.r)), s = std::sin(PI * nn * pos), touch = s * s, t = f / open; float g = amp / (1 + t * t);
      if (x.prep == 1) { f *= 1 + dep * touch * (0.035f + 0.11f * ofKey(kn * 41 + (int)nn, 2 + sh)); dec *= 1 - 0.55f * touch * dep; g *= 0.5f + 1.5f * touch; } if (x.prep == 2) { dec /= 1 + 26 * dep * touch + 5 * dep; g *= 1 - 0.3f * touch; }
      if (wear > 0) f *= 1 + (ofKey(kn * 7 + j, 5) - 0.5f) * 0.006f * wear; add(x, f, m.l * g, m.rr * g, m.p, dec); }
    if (x.prep == 1) for (int k = 0; k < 6; k++) { const float f = f0 * (2.3f + k * 1.9f + 1.7f * ofKey(kn * 13 + k, 3 + sh)), g = 0.05f * v * dep / (1 + 0.4f * k); if (f < 9000) add(x, f, g * (0.4f + ofKey(kn + k, 30)), g * (0.4f + ofKey(kn + k, 31)), 0, 0.35f + 0.9f * ofKey(kn * 17 + k, 4 + sh)); }   // the bolt's own ring
    if (x.prep == 2) add(x, 95 + 0.3f * kn, 0.07f * v, 0.07f * v, 0, 0.05f);
    x.key = K; x.kpos = 0; x.kinc = 11025 / sr * (0.94f + 0.12f * ofKey(kn, 12)); x.kamp = K->knockScale / 45 * 1.9f * (0.25f + 0.75f * v) * (0.75f + 0.5f * felt) * (1 + wear) * (x.prep == 2 ? 1.6f : 1); x.kk = 1 - std::exp(-TAU * (4500 * std::pow(0.2f, felt)) / sr); x.klp = 0; x.up = false; x.ta = 0; x.am = dep; x.bz = x.bh = x.ba = 0; }
  void voice(PianoV& x, float& l, float& r) override { const float wear = e[WEAR]; x.on += (1 - x.on) * onk; if ((x.cnt++ & 63) == 0) { x.wph += 64 * 0.9f / sr; x.wob = 1 + wear * 0.0045f * (sinT(x.wph) + 0.6f * sinT(x.wph * 2.71f)); if (x.ty == 0 && x.e1 + x.e2 < 2e-4f && x.env.st != NoteEnv::REL) x.env.fadeOut(); }
    if (x.ta > 1e-5f) { x.th += (rng.bi() - x.th) * (0.018f + 0.03f * (1 - e[FELT])); x.th2 += (x.th - x.th2) * 0.03f; x.ta *= x.tk; }   // the hammer, and the key itself
    const float knock = x.ta > 1e-5f ? (x.th - x.th2) * x.ta * x.on : 0; float a, b;
    if (x.ty == 0) { const float i = x.f * x.det * x.wob / sr; x.p += i; x.pb += i * 1.0016f; x.p2 += i * x.r2; x.p3 += i * x.r3; x.p -= (int)x.p; x.pb -= (int)x.pb; x.p2 -= (int)x.p2; x.p3 -= (int)x.p3; x.e1 *= x.k1; x.e2 *= x.k2; x.e3 *= x.k3; x.e4 *= x.k4;
      x.near += (0.5f - 0.36f * e[BARK] - x.near) * 0.002f; const float near = x.near, z = (sinT(x.p) * x.e1 + sinT(x.pb) * x.e2) * x.swing * x.on - x.off + (sinT(x.p2) * x.e3 + sinT(x.p3) * x.e4) * x.on, fl = 1 / (near + z * z), was = x.pv > 90 ? fl : 1 / (near + x.pv * x.pv); float y = (fl - was) / (TAU * i) * near; x.pv = z;   /* (before and after with the magnet in the same place: BARK moving it is not itself a sound) */ x.hp += (y - x.hp) * hpk; y -= x.hp; a = b = y * 1.15f + knock; }
    else { float sa = 0, sb = 0; const int n = x.n; if ((x.cnt & 31) == 1) { const float r = x.f / x.f0 * x.wob; if (std::fabs(r - x.tuned) > 1e-6f) retune(x, r); }
      for (int j = 0; j < n; j++) { const float q = x.re[j] * x.cr[j] - x.im[j] * x.ci[j]; x.im[j] = x.re[j] * x.ci[j] + x.im[j] * x.cr[j]; x.re[j] = q; } for (int j = 0; j < n; j++) sa += x.re[j] * x.gl[j]; for (int j = 0; j < n; j++) sb += x.re[j] * x.gr[j];
      if ((x.cnt & 511) == 0) { for (int j = 0; j < x.n;) { if ((x.re[j] * x.re[j] + x.im[j] * x.im[j]) * std::max(x.gl[j], x.gr[j]) * std::max(x.gl[j], x.gr[j]) < 1e-10f) { const int z = --x.n; x.re[j] = x.re[z]; x.im[j] = x.im[z]; x.cr[j] = x.cr[z]; x.ci[j] = x.ci[z]; x.gl[j] = x.gl[z]; x.gr[j] = x.gr[z]; x.w0[j] = x.w0[z]; x.dk[j] = x.dk[z]; } else j++; } if (!x.n && x.env.st != NoteEnv::REL) x.env.fadeOut(); }   // partials that have died away cost nothing more
      x.t += (1 - x.t) * x.ok; sa *= x.t; sb *= x.t;
      if (!x.up && x.env.st == NoteEnv::REL) { x.up = true; x.kpos = 0; x.kamp *= 0.35f; }   // the key coming up again
      if (x.key && x.kpos < 4400) { const int k = (int)x.kpos; const float fr = x.kpos - k, kv = (x.key->knock[k] - 80) * (1 - fr) + (x.key->knock[k + 1] - 80) * fr; x.kpos += x.kinc; x.klp += (kv * x.kamp - x.klp) * x.kk; sa += x.klp * 0.7f; sb += x.klp * 0.7f; }   // the hammer landing, as it was recorded
      if (x.prep == 3) { const float s = sa + sb, th = 0.11f * (1.1f - x.am); if (s > th && rng.uni() > 0.4f) x.bz += (s - th) * 0.55f * (1 + 0.5f * rng.bi()); x.bz *= 0.86f; const float y = x.bz * (0.6f + 0.6f * rng.bi()); x.bh += (y - x.bh) * 0.25f; x.ba += ((y - x.bh) * 0.9f * x.am - x.ba) * 0.35f; sa += x.ba * 0.4f; sb += x.ba * 0.4f; }   // something loose: it buzzes while the string swings far enough to hit it
      const float mid = 0.5f * (sa + sb), sd = 0.5f * (sa - sb) * 2 * e[iWidth]; a = (mid + sd) * 1.25f; b = (mid - sd) * 1.25f; }
    if (wear > 0.001f) { x.grit += (rng.bi() - x.grit) * 0.2f; const float dr = 1 + 2.6f * wear, m = 1 + x.grit * wear * 0.55f; auto amp = [&](float y) { return (softTanh(y * dr * m + 0.22f * wear) - softTanh(0.22f * wear)) / (0.45f + 0.55f * dr) * (1 + 0.3f * wear); }; a = amp(a); b = amp(b); x.dc += (0.5f * (a + b) - x.dc) * 0.0015f; a -= x.dc; b -= x.dc; }   // a tired amplifier, and contacts that crackle with the note
    if (x.ty == 0) { x.lp += (a - x.lp) * lpk; a = b = x.lp; } l = a * x.vol; r = b * x.vol; if (x.age == stamp) { if (x.cnt == 1) sc.turn(x.f, sr); sc.put(*this, (l + r) * 0.8f); } }
  void render(int a, int b) override { Poly<PianoV>::render(a, b); const float d = e[TREM] * 0.5f; if (d > 0.001f) for (int i = a; i < b; i++) { tph += e[TRATE] / sr; if (tph >= 1) tph -= 1; const float s = sinT(tph) * d, m = 0.5f * (out[0][0][i] + out[0][1][i]); out[0][0][i] = out[0][0][i] * (1 - d) + m * d + m * s * 1.4f; out[0][1][i] = out[0][1][i] * (1 - d) + m * d - m * s * 1.4f; } }   // from side to side
  struct Scope { int at = 60, wait = 0, skip = 1, n = 0; void put(Module& m, float x) { if (at >= 60) { if (--wait <= 0) { at = 0; n = 0; } return; } if (++n >= skip) { n = 0; m.disp[at++].store(x, std::memory_order_relaxed); if (at >= 60) wait = (int)(m.sr * 0.05f); } } void turn(float f, float sr) { skip = std::max(1, (int)(2 * sr / std::max(20.f, f) / 60)); } } sc;
};
static Reg rPiano(new ModuleDef{"epiano", "E-PIANO", Cat::Voice, {{"TRIG", PType::Trig}}, {{"OUT", PType::Audio}},
  {PITCH(), pct("tone", "TONE", 0.6f), only(pct("bark", "BARK", 0.3f), "v:0"), only(pct("bell", "BELL", 0.45f), "v:0"), only(pct("felt", "SOFTNESS", 0.65f), "v:1,2"), only(noMod(OP("obj", "OBJECT", {"BOLTS", "RUBBER", "LOOSE", "MIXED"}, 3)), "v:2"), only(pct("amt", "AMOUNT", 0.8f), "v:2"), only(pct("keys", "KEYS", 0.75f), "v:2"), only(ST("shuf", "SHUFFLE", 1, 99, 1), "v:2"),
   pct("wear", "WEAR", 0), pct("trem", "TREMOLO", 0), prHz("trate", "TREM RATE", 0.1f, 12, 3.2f), T("hold", "HOLD", 0.05f, 30, 3), T("rel", "RELEASE", 0.03f, 10, 0.35f), pct("vsens", "VEL SENS", 1), pct("width", "WIDTH", 0.4f), LEVEL(), noMod(OP("type", "TYPE", {"ELECTRIC", "FELT", "PREPARED"}, 0))},
  16, 68, false, [] { return new Piano(); }});
}  // namespace tb
