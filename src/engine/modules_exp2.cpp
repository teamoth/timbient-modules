// Timbient native: PULSAR, COMPLEX, RADIO and BOW
#include "voice.h"

namespace tb {
namespace {
inline float softTanh(float x) { x = std::max(-3.f, std::min(3.f, x)); const float x2 = x * x; return x * (27 + x2) / (27 + 9 * x2); }
// a sine from its phase in turns (any number): quick, and as good as true (within 0.0002)
inline float sinT(float p) { p -= (float)(int)(p + (p < 0 ? -0.5f : 0.5f)); float x = p * 2; const float a = std::fabs(x); x = 4 * x * (1 - a); return x * (0.775f + 0.225f * std::fabs(x)); }
struct Svf { float s1 = 0, s2 = 0, g = 0, k = 1, d = 1; void set(float f, float q, float sr) { g = std::tan(PI * clampf(f, 15, 0.45f * sr) / sr); k = 1 / q; d = 1 / (1 + g * (g + k)); }
  float lp = 0, bp = 0; inline void run(float x) { bp = d * (s1 + g * (x - s2)); lp = s2 + g * bp; s1 = sane(2 * bp - s1); s2 = sane(2 * lp - s2); } };
std::vector<ParamDef> with(std::vector<ParamDef> p, std::vector<ParamDef> env, float width) { for (auto& q : env) p.push_back(q); p.push_back(pct("vsens", "VEL SENS", 1)); p.push_back(pct("width", "WIDTH", width)); p.push_back(LEVEL()); return p; }
// the sound as it is, for the display: 60 points across about two turns of the newest note, taken a few times a second
struct Scope { int at = 60, wait = 0, skip = 1, n = 0; inline void put(Module& m, float x) { if (at >= 60) { if (--wait <= 0) { at = 0; n = 0; } return; } if (++n >= skip) { n = 0; m.disp[at++].store(x, std::memory_order_relaxed); if (at >= 60) wait = (int)(m.sr * 0.05f); } }
  void turn(float f, float sr) { skip = std::max(1, (int)(2 * sr / std::max(20.f, f) / 60)); } };
}

// ---------------- PULSAR: streams of tiny tuned bursts. How often they come is the note; the pitch inside each is FORMANT ----------------
struct PulsarV : VoiceBase { struct St { float ph = 0, pan[2] = {}, t[2] = {9, 9}, fr[2] = {}, am[2] = {}, len[2] = {1, 1}, gl[2] = {}, gr[2] = {}; int k = 0; } s[3]; bool own = false; float inc = 0, form = 500; int cnt = 0; };
struct Pulsar : Poly<PulsarV> { enum { PITCHK, SLOW, FORM, FOLLOW, LEN, STREAMS, GAPS, SCAT }; Scope sc; Pulsar() { gainScale = 0.7f; selfPan = true; }
  void start(PulsarV& x) override { for (auto& s : x.s) { s = PulsarV::St(); s.ph = 0.9999f; } x.s[1].ph = 0.62f; x.s[2].ph = 0.31f; x.own = false; x.cnt = 0; }
  void voicePrep() override { const bool in = patched(0); bool own = false; for (auto& x : v) if (x.env.active() && x.own) { own = true; if (in) { if (x.fadeK == 0) x.fadeK = 1.f / (0.3f * sr); } }
    if (!in && !own) { Event ev; ev.note = note(3, 0); ev.vel = 1; ev.len = 1e9f; trig(0, ev); PulsarV* nw = &v[0]; for (auto& x : v) if (x.age > nw->age) nw = &x; nw->own = true; nw->glLen = 0; }   // nothing in TRIG: it runs by itself, on the key's note
    if (!in) for (auto& x : v) if (x.own) x.f = mtof(note(3, 0) + e[PITCHK]); }
  void voice(PulsarV& x, float& l, float& r) override {
    if ((x.cnt++ & 31) == 0) { x.inc = x.f * std::exp2(-8 * e[SLOW]) / sr; x.form = clampf(e[FORM] * std::pow(x.f / 220.f, e[FOLLOW]), 30, 0.4f * sr); sc.turn(x.inc * sr, sr); }
    static const float RT[3] = {1, 1.5f, 2}, LV[3] = {1, 0.75f, 0.6f}; const int ns = (int)e[STREAMS]; float L = 0, R = 0;
    for (int q = 0; q < ns; q++) { auto& s = x.s[q]; const float inc = x.inc * RT[q]; s.ph += inc; if (s.ph >= 1) { s.ph -= (int)s.ph; const int k = s.k ^= 1; s.t[k] = s.ph / inc / sr; s.fr[k] = x.form * (1 + 0.33f * q) * std::exp2(rng.bi() * e[SCAT] * 0.8f); s.am[k] = rng.uni() < e[GAPS] ? 0 : LV[q];
        s.len[k] = std::min(e[LEN] / s.fr[k], 1.9f / (inc * sr)); panGains(clampf(rng.bi() * e[SCAT] * 1.5f, -1, 1) * e[iWidth] + (q == 1 ? 0.5f : q == 2 ? -0.5f : 0) * e[iWidth], s.gl[k], s.gr[k]); }
      for (int k = 0; k < 2; k++) if (s.t[k] < s.len[k] && s.am[k] > 0) { const float u = s.t[k] / s.len[k], w = std::min(1.f, s.t[k] * 3000) * std::exp(-3.5f * u) * std::min(1.f, (1 - u) * 5), y = sinT(s.fr[k] * s.t[k]) * w * s.am[k]; L += y * s.gl[k]; R += y * s.gr[k]; s.t[k] += 1 / sr; } }
    l = L; r = R; if (x.age == stamp) sc.put(*this, L + R); }
};
static Reg rPulsar(new ModuleDef{"pulsar", "PULSAR", Cat::Voice, {{"TRIG", PType::Trig}}, {{"OUT", PType::Audio}},
  with({PITCH(), pct("slow", "SLOW DOWN", 0.42f), prHz("form", "FORMANT", 60, 8000, 900), pct("follow", "FOLLOW", 0), fmt(prExp("len", "LENGTH", 0.5f, 24, 5), [](float v) { char b[16]; std::snprintf(b, 16, "%.1f", v); return std::string(b); }), ST("streams", "STREAMS", 1, 3, 2), pct("gaps", "GAPS", 0.1f), pct("scat", "SCATTER", 0.25f)},
    envP(0.01f, 0.5f, 1, 2, 2), 0.7f), 16, 68, false, [] { return new Pulsar(); }});

// ---------------- COMPLEX: one oscillator bends another, the result folded over on itself, through a gate that shuts slowly ----------------
struct ComplexV : VoiceBase { float p = 0, m = 0, g = 1, l1 = 0, l2 = 0, sl = 0; int cnt = 0, os = 4; float kc = 0.5f; };
struct Complex : Poly<ComplexV> { enum { PITCHK, RATIO, BEND, FOLD, AMK, LEAN, GATE, CLOSE }; Scope sc; float dk = 0; Complex() { gainScale = 0.22f; }
  void voicePrep() override { dk = std::exp(-1.f / (std::max(0.01f, e[CLOSE]) * 0.35f * sr)); }
  void start(ComplexV& x) override { x.p = x.m = 0; x.g = 1; x.l1 = x.l2 = 0; x.cnt = 0; }
  void voice(ComplexV& x, float& l, float& r) override { x.g *= dk; const float op = 1 - e[GATE] + e[GATE] * x.g * (0.4f + 0.6f * x.vel);
    if ((x.cnt++ & 15) == 0) { x.kc = 1 - std::exp(-TAU * std::min(0.4f * sr, 70 + 15000 * op * op) / sr); sc.turn(x.f, sr); }
    const float bend = e[BEND] * e[BEND] * 0.9f * (0.25f + 0.75f * op), fold = 0.25f + e[FOLD] * 1.1f * (0.15f + 0.85f * op), am = e[AMK], lean = e[LEAN] * 0.25f;
    if ((x.cnt & 15) == 1) { const float top = (TAU * fold + 1.5f) * (x.f + TAU * bend * x.f * e[RATIO]) + x.f * e[RATIO]; x.os = top < 0.1f * sr ? 1 : top < 0.25f * sr ? 2 : 4; }   // how high it reaches: a plain or low note needs no extra care, a bright one is worked out at four times the rate, so FOLD stays clean
    const int os = x.os; const float ip = x.f / (sr * os), im = std::min(0.48f / os, ip * e[RATIO]); float s = 0;
    for (int o = 0; o < os; o++) { x.m += im; if (x.m >= 1) x.m -= 1; x.p += ip; if (x.p >= 1) x.p -= 1; const float m = sinT(x.m); s += sinT(fold * sinT(x.p + bend * m) + lean) * (1 - am * 0.5f + am * 0.5f * m); }
    s /= (float)os; x.l1 += (s - x.l1) * x.kc; x.l2 += (x.l1 - x.l2) * x.kc; x.sl += (x.l2 - x.sl) * 0.0012f; l = r = (x.l2 - x.sl) * std::min(1.f, op * 1.5f); if (x.age == stamp) sc.put(*this, l); }
};
static Reg rComplex(new ModuleDef{"complex", "COMPLEX", Cat::Voice, {{"TRIG", PType::Trig}}, {{"OUT", PType::Audio}},
  with({PITCH(), fmt(prExp("ratio", "RATIO", 0.25f, 8, 1.5f), [](float v) { char b[16]; std::snprintf(b, 16, "%.2f", v); return std::string(b); }), pct("bend", "BEND", 0.25f), pct("fold", "FOLD", 0.4f), pct("am", "TREMBLE", 0), pct("lean", "LEAN", 0.2f), pct("gate", "GATE", 0.85f), T("close", "CLOSE", 0.03f, 12, 1.2f)},
    envP(0.002f, 0.5f, 1, 4, 1.5f), 0.4f), 16, 68, false, [] { return new Complex(); }});

// ---------------- RADIO: a dial over eight made-up stations, with everything in between ----------------
struct Radio : Module { enum { DIAL, SEEK, DRIFT, STAT, WHIS, CRACK, HUM, SIG, FADEK, WIDTH, LEVELK }; static constexpr int NS = 8; static float at(int k) { return 0.06f + k * 0.126f; }
  float pos = -1, want = -1, dialWas = -1, wob = 0, wobT = 0, wobW = 0, fade = 0.8f, fadeT = 0.8f, fadeW = 0, wp[NS] = {}, mp[4] = {}, cp[5] = {}, hum = 0, crk = 0, pc = 0, md = 0, bell = 0, bph = 0, bf = 440, mt = 0, tnow = 0; int iSign = -1, sign = -1, boxAt = 0, tine = 0, orgRoot = 0; float boxT = 0, tp[4] = {}, tf[4] = {}, ta[4] = {}, op[4] = {}, oi[4] = {}, orgT = 0, orgLv = 0, orgLen = 9; int tuneN[8] = {}; int mstep = 0, deg = 0, hop = 0; Svf n1, n2, o1, o2, tn; Smooth lev, ds; int cnt = 0;
  // the music box's tune: eight steps made up from this radio's own number (kept with the session), beginning and ending on the key's note; 99: a rest
  void makeTune(int s) { sign = s; uint32_t h = (uint32_t)s * 2654435761u + 12345u; auto r = [&](int n) { h ^= h << 13; h ^= h >> 17; h ^= h << 5; return (int)((h >> 8) % (uint32_t)n); }; int d = r(3) * 2; for (int k = 0; k < 8; k++) { tuneN[k] = k && k < 7 && r(5) == 0 ? 99 : d; d += r(5) - 2 + (d < 1) - (d > 6); d = std::max(-1, std::min(8, d)); } tuneN[7] = 0; }
  void prepare() override { iSign = pi("sign"); lev.setTime(0.02f, sr); lev.snap(e[LEVELK]); pos = want = dialWas = e[DIAL]; tn.set(1700, 0.7f, sr); o1.set(3800, 0.75f, sr); o2.set(3800, 0.75f, sr); }
  void trig(int port, const Event& ev) override { if (port != 0 || ev.vel <= 0) return; int k = 0; float b = 9; for (int j = 0; j < NS; j++) if (std::fabs(at(j) - want) < b) { b = std::fabs(at(j) - want); k = j; } want = at((k + 1) % NS); }   // NEXT: on to the next station
  // one station's sound: a music box, two tunes in the key, pips, a wavering choir, an organ, Morse and a bell; or what's patched into IN
  float station(int k, float x, bool in) { const int kind = in && (k == 2 || k == 5) ? 8 : k;
    switch (kind) {
      case 0: { float s = 0; for (int q = 0; q < 4; q++) if (ta[q] > 0.001f) s += (sinT(tp[q]) + 0.3f * ta[q] * sinT(tp[q] * 2) + 0.22f * ta[q] * ta[q] * sinT(tp[q] * 5.4f)) * ta[q]; return s * 0.42f; }
      case 4: { float s = 0; for (int q = 0; q < 4; q++) s += (q ? 0.75f : 1.f) * (sinT(op[q]) + 0.55f * sinT(op[q] * 2) + 0.3f * sinT(op[q] * 3) + 0.2f * sinT(op[q] * 4)); return s * 0.15f * orgLv * (0.88f + 0.12f * sinT(tnow * 5.6f)); }
      case 1: case 6: { float s = 0; for (int q = 0; q < 3; q++) s += (q ? 0.3f : 0.55f) * (kind == 1 ? sinT(mp[q]) : softTanh(3 * sinT(mp[q])) * 0.5f); return s * std::min(1.f, mt * 30) * std::exp(-mt * (kind == 1 ? 0.8f : 1.6f)) * 0.9f; }
      case 2: return std::fmod(tnow, 1.f) < 0.1f && std::fmod(tnow, 8.f) < 5 ? sinT(mp[3]) * 0.35f : 0;
      case 3: { float s = 0; for (int q = 0; q < 5; q++) s += sinT(cp[q] + 0.02f * sinT(tnow * (0.6f + q * 0.17f))); return s * 0.2f * (0.75f + 0.25f * sinT(tnow * 0.13f)); }
      case 5: { static const char* M = "=.===...=.=.=...===.=.=...=.===.=......."; return M[(int)(tnow * 11) % 40] == '=' ? sinT(mp[3] * 0.77f) * 0.35f : 0; }
      case 7: return (sinT(bph) + 0.4f * sinT(bph * 2.76f) * std::exp(-bell * 3)) * std::exp(-bell * 1.1f) * 0.6f;
      default: return softTanh(x * 2.2f); } }
  void render(int a, int b) override { const float dt = (b - a) / sr; if (std::fabs(e[DIAL] - dialWas) > 1e-6f) { want = dialWas = e[DIAL]; } lev.t = e[LEVELK]; tnow += dt; if (tnow > 4000) tnow -= 4000;
    if ((wobW -= dt) <= 0) { wobW = rng.range(1, 4); wobT = rng.bi(); } wob += (wobT - wob) * (1 - std::exp(-dt / 1.5f)); if ((fadeW -= dt) <= 0) { fadeW = rng.range(0.2f, 1.2f); fadeT = rng.uni(); } fade += (fadeT - fade) * (1 - std::exp(-dt / 0.35f));
    pos += clampf(want - pos, -dt / std::max(0.02f, e[SEEK]), dt / std::max(0.02f, e[SEEK])); const float dial = clampf(pos + wob * e[DRIFT] * 0.05f, 0, 1);   // SEEK: the time from one end to the other
    float nr[NS], best = 0, wi[NS]; bool in = patched(1); int bk = 0; for (int k = 0; k < NS; k++) { const float d = std::fabs(dial - at(k)); nr[k] = std::exp(-d * d * 5200); if (nr[k] > best) { best = nr[k]; bk = k; } wi[k] = (50 + d * 62000) / sr; }
    mt += dt; if (mt > (bk == 6 ? 0.42f : 1.15f)) { mt = 0; deg += (int)(rng.uni() * 5) - 2; if (deg < -3 || deg > 7) deg = 0; } bell += dt; if (bell > 2.4f) { static const int B[4] = {4, 2, 0, -3}; bell = 0; bf = mtof(note(5, B[mstep++ & 3])); bph = 0; }
    const float mf = mtof(note(bk == 6 ? 5 : 4, deg)) * (1 + 0.006f * sinT(tnow * 0.7f)), mi[3] = {mf / sr, mtof(note(bk == 6 ? 4 : 3, deg)) / sr, mtof(note(3, deg - 3)) / sr}; float ci[5]; static const int CD[5] = {0, 2, 4, 7, 9}; for (int q = 0; q < 5; q++) ci[q] = mtof(note(4, CD[q])) / sr;
    { int sg = (int)std::lround(p[iSign].load(std::memory_order_relaxed)); if (sg < 1) { sg = 1 + (int)((uint32_t)(id * 7919 + 4243) % 9998u); p[iSign].store((float)sg); } if (sg != sign) makeTune(sg); }
    boxT += dt; if (boxT > 0.34f) { boxT = 0; const int k = boxAt++ % 14; if (k < 8 && tuneN[k] != 99) { tine = (tine + 1) & 3; tp[tine] = 0; ta[tine] = 1; tf[tine] = mtof(note(6, tuneN[k])) / sr; } } for (float& q : ta) q *= std::exp(-dt / 0.55f);   // eight steps, then a pause of six
    orgT += dt; const bool rest = orgT > orgLen - 1.6f; orgLv += ((rest ? 0.f : 1.f) - orgLv) * (1 - std::exp(-dt / (rest ? 0.45f : 0.8f))); if (orgT > orgLen || oi[0] == 0) { static const int RT[6] = {0, 3, 4, 5, -2, 1}; if (orgT > orgLen) { int nx = orgRoot; while (nx == orgRoot) nx = RT[(int)(rng.uni() * 5.99f)]; orgRoot = nx; } orgT = 0; orgLen = rng.range(7, 13); }   // a chord for ten seconds or so, a breath, and another
    { static const int V[4] = {0, 0, 2, 4}; for (int q = 0; q < 4; q++) oi[q] = mtof(note(q ? 4 : 3, orgRoot + V[q])) / sr; }
    n1.set(1500 + 700 * sinT(tnow * 0.11f), 0.6f, sr); n2.set(1600 + 700 * sinT(tnow * 0.09f + 0.3f), 0.6f, sr);
    const float st = e[STAT], wh = e[WHIS], sg = e[SIG] * (1 - e[FADEK] * (1 - fade)), hm = e[HUM] * e[HUM] * 0.5f, ns = st * (1 - 0.72f * best) * (0.75f + 0.25f * sinT(tnow * 0.37f) * sinT(tnow * 0.15f)), cr = e[CRACK] * e[CRACK] * 0.0012f, wd = e[WIDTH];
    for (int i = a; i < b; i++) { for (int q = 0; q < 4; q++) { tp[q] += tf[q]; if (tp[q] >= 100) tp[q] -= 100; op[q] += oi[q]; if (op[q] >= 1) op[q] -= 1; } for (int q = 0; q < 3; q++) { mp[q] += mi[q]; if (mp[q] >= 1) mp[q] -= 1; } mp[3] += 1000 / sr; if (mp[3] >= 100) mp[3] -= 100; for (int q = 0; q < 5; q++) { cp[q] += ci[q]; if (cp[q] >= 1) cp[q] -= 1; } bph += bf / sr; if (bph >= 100) bph -= 100;
      const float x = in ? 0.5f * (this->in[1][0][i] + this->in[1][1][i]) : 0; float s = 0, w = 0; for (int k = 0; k < NS; k++) { if (nr[k] > 0.002f) s += station(k, x, in) * nr[k]; if (wi[k] < 6000 / sr) { wp[k] += wi[k]; if (wp[k] >= 1) wp[k] -= 1; const float d = (wi[k] * sr - 50) / 62000; w += sinT(wp[k]) * std::exp(-d * 40) * clampf(d * 300, 0, 1) * (1 - nr[k] * 0.6f); } }
      if (rng.uni() < cr) crk = rng.bi() * 3; crk *= 0.92f; const float na = rng.bi(), nb = rng.bi(); n1.run(na); n2.run((1 - wd) * na + wd * nb); hum += 50 / sr; if (hum >= 1) hum -= 1; const float mid = softTanh(s * sg * 2.2f) + w * wh * 0.35f + crk;
      o1.run(mid + n1.bp * ns * 0.95f); o2.run(mid + n2.bp * ns * 0.95f); const float h = (sinT(hum) * 0.6f + softTanh(3 * sinT(hum * 2)) * 0.2f) * hm, g = lev.tick() * 0.4f; out[0][0][i] = softTanh(o1.lp + h) * g; out[0][1][i] = softTanh(o2.lp + h) * g; }
    disp[0].store(dial, std::memory_order_relaxed); disp[1].store(best, std::memory_order_relaxed); disp[2].store((float)bk, std::memory_order_relaxed); }
};
static Reg rRadio(new ModuleDef{"radio", "RADIO", Cat::Voice, {{"NEXT", PType::Trig}, {"IN", PType::Audio}}, {{"OUT", PType::Audio}},
  {pct("dial", "DIAL", 0.19f), fmt(T("seek", "SEEK", 0.05f, 300, 8), [](float v) { return fmtSecs(v); }), pct("drift", "DRIFT", 0.25f), pct("stat", "STATIC", 0.4f), pct("whis", "WHISTLES", 0.4f), pct("crack", "CRACKLE", 0.3f), pct("hum", "HUM", 0.25f), pct("sig", "SIGNAL", 0.8f), pct("fading", "FADING", 0.5f), pct("width", "WIDTH", 0.7f), LEVEL(), noMod(only(pr("sign", "CALL SIGN", 0, 9999, 0), "never"))},   /* (the number its music box tune is made from) */
  16, 68, false, [] { return new Radio(); }});

// ---------------- BOW: something rubbed until it sings: a string, a metal bar, or the rim of a glass ----------------
struct BowV : VoiceBase { float pn = 0.13f; static constexpr int M = 8192; std::vector<float> br, nk; int w = 0, cnt = 0, vc = 0; float lp = 0, t = 0, wob = 0, vph = 0, per = 200, y1[5] = {}, y2[5] = {}, x1[5] = {}, x2[5] = {}, g[5] = {}, rr[5] = {}, c[5] = {}, am[5] = {}, r2[5] = {}, dcv = 0; int mask = M - 1; Svf b1, b2, b3; };
struct BowM : Poly<BowV> { enum { PITCHK, PRESS, SPEED, POS, RUB, VIB, BODY }; int iType = -1; Scope sc; BowM() { gainScale = 0.5f; }
  int ty = 0; float vbS = 0, rubW = 0, rubN = 0, frK = 0, ps = 0, dry = 0, wet = 0, sOut = 0, vm = 0, vI = 0, Fk = 0, dr = 1, mOut = 0;   // what's the same for every note, worked out once a block
  void voicePrep() override { ty = type(); const float pr = e[PRESS], sp = e[SPEED], rb = e[RUB], bd = e[BODY]; ps = 0.04f + e[POS] * 0.3f; frK = 5 - 4 * pr; dry = 1 - 0.6f * bd; wet = bd * 1.4f; sOut = 0.75f * (0.35f + 0.75f * sp) / (0.35f + sp); vm = 0.16f + 0.3f * sp; vI = -1.5f / (vm * vm); Fk = 3.2f + 8 * pr; dr = 1 + (ty == 1 ? 5 : 1.5f) * pr;
    vbS = ty == 0 ? 0.05f + 0.25f * sp : vm; rubW = (ty == 0 ? 0.4f : 0.5f) * rb; rubN = (ty == 0 ? 0.012f : 0.09f) * rb; mOut = (0.3f + 0.7f * sp) * (ty == 1 ? 1.25f : 1.05f) / std::sqrt(dr); }
  void prepare() override { Poly<BowV>::prepare(); iType = pi("type"); for (auto& x : v) { x.br.assign(BowV::M, 0); x.nk.assign(BowV::M, 0); } }
  int type() const { return std::max(0, std::min(2, (int)std::lround(e[iType]))); }
  // the string's two halves, in as little memory as its pitch needs (so the notes don't push each other out of the fast part)
  int need(float hz) const { int n = 256; while (n < BowV::M && n < sr / std::max(14.f, hz) * 1.1f + 8) n *= 2; return n; }
  void grow(BowV& x, int n) { const int m = x.mask + 1; if (n <= m) return; for (auto* d : {&x.br, &x.nk}) { std::vector<float>& a = *d; for (int k = 1; k < n / m; k++) std::copy(a.begin(), a.begin() + m, a.begin() + (size_t)k * m); } x.mask = n - 1; }   // (a slide down: the last turn, laid out again)
  void start(BowV& x) override { x.mask = need(x.f) - 1; std::fill(x.br.begin(), x.br.begin() + x.mask + 1, 0.f); std::fill(x.nk.begin(), x.nk.begin() + x.mask + 1, 0.f); x.w = x.cnt = 0; x.pn = 0.04f + e[POS] * 0.3f; x.lp = x.t = x.wob = x.vph = x.dcv = 0; for (int k = 0; k < 5; k++) x.y1[k] = x.y2[k] = x.x1[k] = x.x2[k] = 0; x.b1 = x.b2 = x.b3 = Svf(); x.b1.set(290, 3, sr); x.b2.set(610, 3, sr); x.b3.set(2300, 1.2f, sr); }
  static inline float rd(const float* d, int M, int w, float dly) { float p = w - dly; if (p < 0) p += M + 1; const int i = (int)p; const float f = p - i, a = d[(i + M) & M], b = d[i & M], c = d[(i + 1) & M], e = d[(i + 2) & M]; return b + 0.5f * f * (c - a + f * (2 * a - 5 * b + 4 * c - e + f * (3 * (b - c) + e - a))); }
  void voice(BowV& x, float& l, float& r) override { x.t += 1 / sr; x.wob += (rng.bi() - x.wob) * 0.0008f; const float ramp = std::min(1.f, x.t * 6);
    if ((x.cnt++ & 15) == 0) { x.vph += 16 * 5.2f / sr; const float hz = clampf(x.f * (1 + sinT(x.vph) * 0.012f * e[VIB] * clampf(x.t * 0.8f - 0.3f, 0, 1) + x.wob * 0.015f), 14, 0.2f * sr); sc.turn(x.f, sr);
      if (ty == 0) { const float w = TAU * hz / sr, a = 0.55f; x.per = sr / hz - std::atan2((1 - a) * std::sin(w), 1 - (1 - a) * std::cos(w)) / w; if (x.per + 6 > x.mask) grow(x, need(hz)); }
      else { static const float MR[5] = {1, 2.756f, 5.404f, 8.933f, 1.0021f}, GR[5] = {1, 2.32f, 4.25f, 6.63f, 1.003f}, MA[5] = {1, 0.92f, 0.8f, 0.55f, 0.85f}, GA[5] = {1, 0.42f, 0.2f, 0.08f, 0.9f}; for (int k = 0; k < 5; k++) { const float f = hz * (ty == 1 ? MR : GR)[k]; x.am[k] = f < 0.4f * sr ? (ty == 1 ? MA : GA)[k] : 0; const float bw = 0.8f + f * (ty == 1 ? 0.012f : 0.007f); x.rr[k] = std::exp(-PI * bw / sr); x.c[k] = 2 * x.rr[k] * std::cos(TAU * std::min(f, 0.4f * sr) / sr); x.r2[k] = x.rr[k] * x.rr[k]; x.g[k] = (1 - x.r2[k]) / 2; } } }
    if (ty == 0) { x.pn += (ps - x.pn) * 0.0008f;   /* (POSITION slides along the string) */ const float bridge = rd(x.br.data(), x.mask, x.w, x.per * x.pn), nut = rd(x.nk.data(), x.mask, x.w, x.per * (1 - x.pn)); x.lp += (bridge - x.lp) * 0.55f; const float bR = -x.lp * 0.985f, nR = -nut * 0.997f;
      const float vb = ramp * (vbS + x.wob * rubW + rng.bi() * rubN), dv = vb - (bR + nR); float fr = std::fabs(dv * frK) + 0.75f; fr *= fr; fr = std::min(0.98f, 1 / (fr * fr)); const float nv = dv * fr; x.nk[x.w] = sane(bR + nv); x.br[x.w] = sane(nR + nv); x.w = (x.w + 1) & x.mask;
      x.b1.run(bridge); x.b2.run(bridge); x.b3.run(bridge); l = r = (bridge * dry + (x.b1.bp * 0.5f + x.b2.bp * 0.4f + x.b3.bp * 0.3f) * wet) * sOut; }
    else { float s = 0; for (int k = 0; k < 5; k++) s += x.y1[k] * x.am[k]; const float vb = ramp * (vbS + x.wob * rubW), dv = vb - s, F = Fk * dv * std::exp(vI * dv * dv) + rng.bi() * rubN; float o = 0;   // sticks, then slips: the rubbing feeds whichever of its tones answer
      for (int k = 0; k < 5; k++) { const float in = F * x.am[k], y = x.g[k] * (in - x.x2[k]) + x.c[k] * x.y1[k] - x.r2[k] * x.y2[k]; x.x2[k] = x.x1[k]; x.x1[k] = in; x.y2[k] = x.y1[k]; x.y1[k] = sane(y); o += y * x.am[k]; } l = r = softTanh(o / vm * 0.33f * dr) * mOut; }
    x.dcv += (l - x.dcv) * 0.0008f; l = r = l - x.dcv;
    if (x.age == stamp) sc.put(*this, l * 2); }
};
static Reg rBow(new ModuleDef{"bow", "BOW", Cat::Voice, {{"TRIG", PType::Trig}}, {{"OUT", PType::Audio}},
  [] { auto p = with({PITCH(), pct("press", "PRESSURE", 0.4f), pct("speed", "SPEED", 0.4f), only(pct("pos", "POSITION", 0.3f), "v:0"), pct("rub", "RUB", 0.3f), pct("vib", "VIBRATO", 0.3f), only(pct("body", "BODY", 0.6f), "v:0")}, envP(0.5f, 0.5f, 1, 3, 1.5f), 0.4f); p.push_back(noMod(OP("type", "TYPE", {"STRING", "METAL", "GLASS"}, 0))); return p; }(), 16, 68, false, [] { return new BowM(); }});

}  // namespace tb
