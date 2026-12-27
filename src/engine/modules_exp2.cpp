// Timbient native: PULSAR, COMPLEX, RADIO, BOW and SCAN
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
struct BowV : VoiceBase { static constexpr int M = 8192; std::vector<float> br, nk; int w = 0, cnt = 0, vc = 0; float lp = 0, t = 0, wob = 0, vph = 0, per = 200, y1[5] = {}, y2[5] = {}, x1[5] = {}, x2[5] = {}, g[5] = {}, rr[5] = {}, c[5] = {}, am[5] = {}, dcv = 0; Svf b1, b2, b3; };
struct BowM : Poly<BowV> { enum { PITCHK, PRESS, SPEED, POS, RUB, VIB, BODY }; int iType = -1; Scope sc; BowM() { gainScale = 0.5f; }
  void prepare() override { Poly<BowV>::prepare(); iType = pi("type"); for (auto& x : v) { x.br.assign(BowV::M, 0); x.nk.assign(BowV::M, 0); } }
  int type() const { return std::max(0, std::min(2, (int)std::lround(e[iType]))); }
  void start(BowV& x) override { std::fill(x.br.begin(), x.br.end(), 0.f); std::fill(x.nk.begin(), x.nk.end(), 0.f); x.w = x.cnt = 0; x.lp = x.t = x.wob = x.vph = x.dcv = 0; for (int k = 0; k < 5; k++) x.y1[k] = x.y2[k] = x.x1[k] = x.x2[k] = 0; x.b1 = x.b2 = x.b3 = Svf(); x.b1.set(290, 3, sr); x.b2.set(610, 3, sr); x.b3.set(2300, 1.2f, sr); }
  static float rd(const std::vector<float>& d, int w, float dly) { float p = w - dly; if (p < 0) p += BowV::M; const int i = (int)p; const float f = p - i, a = d[(i + BowV::M - 1) & (BowV::M - 1)], b = d[i & (BowV::M - 1)], c = d[(i + 1) & (BowV::M - 1)], e = d[(i + 2) & (BowV::M - 1)]; return b + 0.5f * f * (c - a + f * (2 * a - 5 * b + 4 * c - e + f * (3 * (b - c) + e - a))); }
  void voice(BowV& x, float& l, float& r) override { const int ty = type(); x.t += 1 / sr; x.wob += (rng.bi() - x.wob) * 0.0008f; const float ramp = std::min(1.f, x.t * 6), pr = e[PRESS], sp = e[SPEED];
    if ((x.cnt++ & 15) == 0) { x.vph += 16 * 5.2f / sr; const float hz = clampf(x.f * (1 + sinT(x.vph) * 0.012f * e[VIB] * clampf(x.t * 0.8f - 0.3f, 0, 1) + x.wob * 0.015f), 14, 0.2f * sr); sc.turn(x.f, sr);
      if (ty == 0) { const float w = TAU * hz / sr, a = 0.55f; x.per = sr / hz - std::atan2((1 - a) * std::sin(w), 1 - (1 - a) * std::cos(w)) / w; }
      else { static const float MR[5] = {1, 2.756f, 5.404f, 8.933f, 1.0021f}, GR[5] = {1, 2.32f, 4.25f, 6.63f, 1.003f}, MA[5] = {1, 0.92f, 0.8f, 0.55f, 0.85f}, GA[5] = {1, 0.42f, 0.2f, 0.08f, 0.9f}; for (int k = 0; k < 5; k++) { const float f = hz * (ty == 1 ? MR : GR)[k]; x.am[k] = f < 0.4f * sr ? (ty == 1 ? MA : GA)[k] : 0; const float bw = 0.8f + f * (ty == 1 ? 0.012f : 0.007f); x.rr[k] = std::exp(-PI * bw / sr); x.c[k] = 2 * x.rr[k] * std::cos(TAU * std::min(f, 0.4f * sr) / sr); x.g[k] = (1 - x.rr[k] * x.rr[k]) / 2; } } }
    if (ty == 0) { const float ps = 0.04f + e[POS] * 0.3f, bridge = rd(x.br, x.w, x.per * ps), nut = rd(x.nk, x.w, x.per * (1 - ps)); x.lp += (bridge - x.lp) * 0.55f; const float bR = -x.lp * 0.985f, nR = -nut * 0.997f;
      const float vb = ramp * (0.05f + 0.25f * sp + x.wob * 0.4f * e[RUB] + rng.bi() * 0.012f * e[RUB]), dv = vb - (bR + nR); float fr = std::fabs(dv * (5 - 4 * pr)) + 0.75f; fr *= fr; fr = std::min(0.98f, 1 / (fr * fr)); const float nv = dv * fr; x.nk[x.w] = sane(bR + nv); x.br[x.w] = sane(nR + nv); x.w = (x.w + 1) & (BowV::M - 1);
      x.b1.run(bridge); x.b2.run(bridge); x.b3.run(bridge); const float bd = e[BODY]; l = r = (bridge * (1 - 0.6f * bd) + (x.b1.bp * 0.5f + x.b2.bp * 0.4f + x.b3.bp * 0.3f) * bd * 1.4f) / (0.35f + sp) * 0.75f * (0.35f + 0.75f * sp); }
    else { float s = 0; for (int k = 0; k < 5; k++) s += x.y1[k] * x.am[k]; const float vb = ramp * (0.16f + 0.3f * sp + x.wob * 0.5f * e[RUB]), dv = vb - s; const float vm = 0.16f + 0.3f * sp, F = (3.2f + 8 * pr) * dv * std::exp(-1.5f * dv * dv / (vm * vm)) + rng.bi() * 0.09f * e[RUB]; float o = 0;   // sticks, then slips: the rubbing feeds whichever of its tones answer
      for (int k = 0; k < 5; k++) { const float in = F * x.am[k], y = x.g[k] * (in - x.x2[k]) + x.c[k] * x.y1[k] - x.rr[k] * x.rr[k] * x.y2[k]; x.x2[k] = x.x1[k]; x.x1[k] = in; x.y2[k] = x.y1[k]; x.y1[k] = sane(y); o += y * x.am[k]; } const float dr = 1 + (ty == 1 ? 5 : 1.5f) * pr; l = r = softTanh(o / vm * 0.33f * dr) / std::sqrt(dr) * (0.3f + 0.7f * sp) * (ty == 1 ? 1.25f : 1.05f); }
    x.dcv += (l - x.dcv) * 0.0008f; l = r = l - x.dcv;
    if (x.age == stamp) sc.put(*this, l * 2); }
};
static Reg rBow(new ModuleDef{"bow", "BOW", Cat::Voice, {{"TRIG", PType::Trig}}, {{"OUT", PType::Audio}},
  [] { auto p = with({PITCH(), pct("press", "PRESSURE", 0.4f), pct("speed", "SPEED", 0.4f), only(pct("pos", "POSITION", 0.3f), "v:0"), pct("rub", "RUB", 0.3f), pct("vib", "VIBRATO", 0.3f), only(pct("body", "BODY", 0.6f), "v:0")}, envP(0.5f, 0.5f, 1, 3, 1.5f), 0.4f); p.push_back(noMod(OP("type", "TYPE", {"STRING", "METAL", "GLASS"}, 0))); return p; }(), 16, 68, false, [] { return new BowM(); }});

// ---------------- SCAN: a line of the STAGE's video is the wave ----------------
// The screen hands over each new picture as ready-made waves (Engine::setPicture); with no video, clouds of its own that never stop changing
void Engine::setPicture(const uint8_t* lum, int w, int h) { if (!lum || w < 2 || h < 2) return; Picture& P = pic; if (P.t.empty()) return; const int nb = (P.now.load(std::memory_order_relaxed) + 1) % Picture::KEEP; std::atomic<float>* out = P.t.data() + (size_t)nb * Picture::SIZE; float a[Picture::W], b[Picture::W]; const int H = Picture::W / 2;
  for (int r = 0; r < Picture::R; r++) { const int y0 = r * h / Picture::R, y1 = std::max(y0 + 1, (r + 1) * h / Picture::R); float m = 0;
    for (int i = 0; i < H; i++) { const int x0 = i * w / H, x1 = std::max(x0 + 1, (i + 1) * w / H); float s = 0; int n = 0; for (int y = y0; y < y1; y += std::max(1, (y1 - y0) / 3)) for (int x = x0; x < x1; x += std::max(1, (x1 - x0) / 3)) { s += lum[(size_t)y * w + x]; n++; } a[i] = s / (n * 255.f); m += a[i] / H; }
    float en = 0; for (int i = 0; i < H; i++) { a[i] -= m; a[Picture::W - 1 - i] = a[i]; en += a[i] * a[i] / H; } const float g = 0.32f / (std::sqrt(en) + 0.05f); for (int i = 0; i < Picture::W; i++) b[i] = (0.5f * a[i] + 0.25f * (a[(i + 1) % Picture::W] + a[(i + Picture::W - 1) % Picture::W])) * g;   // the line there and back (so its ends meet), its middle at 0, evened out
    size_t o = (size_t)r * Picture::ROW; int n = Picture::W; for (int l = 0; l < Picture::LV; l++) { for (int i = 0; i < n; i++) out[o + i].store(b[i], std::memory_order_relaxed); o += n; n /= 2; for (int i = 0; i < n; i++) a[i] = 0.25f * b[(2 * i + 2 * n - 1) % (2 * n)] + 0.5f * b[2 * i] + 0.25f * b[2 * i + 1]; for (int i = 0; i < n; i++) b[i] = a[i]; } }   // and again with less and less detail, for the high notes
  P.now.store(nb, std::memory_order_release); P.count.fetch_add(1, std::memory_order_release); }
struct ScanV : VoiceBase { float ph[2] = {}, rowAt = 0, lph = 0, lv = 0; int cnt = 0, L = 0; bool own = false; float row = 0, dt[2] = {1, 1}; Svf f1, f2; };
struct Scan : Poly<ScanV> { enum { PITCHK, ROWK, ROAM, DETAIL, SPREADK, HOLDP, CUT }; std::vector<float> A, B; int seen = -1; float mixv = 1, quietT = 9, ct = 0; int loadAt = Picture::R; bool video = false; int from = 0; Scope sc; float cwait = 0; Scan() { gainScale = 0.3f; selfPan = true; }
  void prepare() override { Poly<ScanV>::prepare(); A.assign(Picture::SIZE, 0); B.assign(Picture::SIZE, 0); for (int r = 0; r < Picture::R; r++) clouds(r, B); A = B; }
  // one line of them: six harmonics, each slowly turning and coming and going (the waves themselves worked out once)
  void clouds(int r, std::vector<float>& T) { static const int HN[6] = {1, 2, 3, 5, 8, 13}; static const std::vector<float> SC = [] { std::vector<float> t(6 * 2 * Picture::W); for (int q = 0; q < 6; q++) for (int i = 0; i < Picture::W; i++) { const double a = 6.283185307179586 * HN[q] * i / Picture::W; t[(size_t)(q * 2) * Picture::W + i] = (float)std::sin(a); t[(size_t)(q * 2 + 1) * Picture::W + i] = (float)std::cos(a); } return t; }();
    const size_t o0 = (size_t)r * Picture::ROW; const float y = r / (float)Picture::R; float ca[6], cb[6]; for (int q = 0; q < 6; q++) { const float ph = 0.4f * sinT(ct * (0.031f + q * 0.013f) + y * (1 + q * 0.7f)), am = 0.42f * (0.55f + 0.45f * sinT(ct * (0.047f + 0.011f * q) + y * 2.3f + q * 0.37f)) / std::sqrt((float)HN[q]); ca[q] = am * sinT(ph + 0.25f); cb[q] = am * sinT(ph); }
    size_t o = o0; int n = Picture::W, st = 1; for (int l = 0; l < Picture::LV; l++) { if (l && HN[5] * 4 <= n) for (int i = 0; i < n; i++) T[o + i] = T[o0 + (size_t)i * st]; else { for (int i = 0; i < n; i++) T[o + i] = 0; for (int q = 0; q < 6; q++) if (HN[q] * 4 <= n) { const float *S = &SC[(size_t)(q * 2) * Picture::W], *C = S + Picture::W; for (int i = 0; i < n; i++) T[o + i] += S[i * st] * ca[q] + C[i * st] * cb[q]; } } o += n; n /= 2; st *= 2; } }
  void voicePrep() override { if (skipPrep) return; const bool in = patched(0); bool own = false; for (auto& x : v) if (x.env.active() && x.own) { own = true; if (in && x.fadeK == 0) x.fadeK = 1.f / (0.3f * sr); }
    if (!in && !own) { Event ev; ev.note = note(2, 0); ev.vel = 1; ev.len = 1e9f; trig(0, ev); ScanV* nw = &v[0]; for (auto& x : v) if (x.age > nw->age) nw = &x; nw->own = true; nw->glLen = 0; } if (!in) for (auto& x : v) if (x.own) x.f = mtof(note(2, 0) + e[PITCHK]);
    // a new picture: a few lines a block into B, then over from A to B
    const float dt = BLOCK / sr; ct += dt; quietT += dt; cwait -= dt; const int n = eng->pic.count.load(std::memory_order_acquire); const bool hold = e[HOLDP] > 0.5f; if (seen < 0) seen = n; if (n != seen) { quietT = 0; }
    if (loadAt >= Picture::R && mixv >= 1 && !hold) { if (n != seen) { seen = n; from = eng->pic.now.load(std::memory_order_acquire); video = true; A.swap(B); mixv = 0; loadAt = 0; } else if (quietT > 1.5f && cwait <= 0 && [this] { for (auto& x : v) if (x.env.active()) return true; return false; }()) { video = false; cwait = 0.2f; A.swap(B); mixv = 0; loadAt = 0; } }
    if (loadAt < Picture::R) { for (int k = 0; k < (video ? 6 : 1) && loadAt < Picture::R; k++, loadAt++) { if (video) { const std::atomic<float>* s = eng->pic.t.data() + (size_t)from * Picture::SIZE + (size_t)loadAt * Picture::ROW; float* d = &B[(size_t)loadAt * Picture::ROW]; for (int i = 0; i < Picture::ROW; i++) d[i] = s[i].load(std::memory_order_relaxed); } else clouds(loadAt, B); } } }
  void start(ScanV& x) override { x.ph[0] = 0; x.ph[1] = 0.5f; x.lph = rng.uni(); x.cnt = 0; x.own = false; x.f1 = x.f2 = Svf(); x.row = clampf(e[ROWK], 0, 1); }
  void voice(ScanV& x, float& l, float& r) override {
    if ((x.cnt++ & 31) == 0) { x.lph += 32 * 0.07f / sr; const float tg = clampf(1 - e[ROWK] + sinT(x.lph) * e[ROAM] * 0.5f, 0, 1); x.row += (tg - x.row) * 0.02f; const float want = clampf((1 - e[DETAIL]) * (Picture::LV - 1), 0, Picture::LV - 1); float need = std::log2(std::max(1.f, Picture::W * x.f / (sr * 0.7f))); x.lv = clampf(std::max(want, need), 0, Picture::LV - 1); const float d = e[SPREADK] * 0.012f; x.dt[0] = 1 - d; x.dt[1] = 1 + d; x.f1.set(e[CUT], 0.75f, sr); x.f2.set(e[CUT], 0.75f, sr); sc.turn(x.f, sr); }
    const float ry = x.row * (Picture::R - 1.001f); const int r0 = (int)ry; const float fy = ry - r0; const int l0 = std::min(Picture::LV - 2, (int)x.lv); const float fl = x.lv - l0; float o[2]; const float mx = mixv; const bool fading = mx < 1;
    for (int q = 0; q < 2; q++) { x.ph[q] += x.f * x.dt[q] / sr; if (x.ph[q] >= 1) x.ph[q] -= 1; float s = 0; for (int z = 0; z < 2; z++) { const float wz = z ? fl : 1 - fl; if (wz <= 0) continue; const int n = Picture::W >> (l0 + z), off = 2 * Picture::W - 2 * n; const float u = x.ph[q] * n; const int i = (int)u, j = (i + 1) & (n - 1); const float f = u - i; for (int y = 0; y < 2; y++) { const size_t at = (size_t)std::min(Picture::R - 1, r0 + y + q) * Picture::ROW + off; const float wy = (y ? fy : 1 - fy) * wz; const float vb = B[at + i] + (B[at + j] - B[at + i]) * f; s += wy * (fading ? (A[at + i] + (A[at + j] - A[at + i]) * f) * (1 - mx) + vb * mx : vb); } } o[q] = s; }
    x.f1.run(o[0]); x.f2.run(o[1]); const float m = 0.5f - 0.5f * e[iWidth]; l = x.f1.lp * (1 - m) + x.f2.lp * m; r = x.f2.lp * (1 - m) + x.f1.lp * m; if (x.age == stamp) sc.put(*this, l); }
  void render(int a, int b) override { for (int i = a; i < b; i += 8) { const int to = std::min(b, i + 8); if (loadAt >= Picture::R && mixv < 1) mixv = std::min(1.f, mixv + (to - i) / (sr * (video ? 0.03f : 0.16f))); if (i == a) Poly<ScanV>::render(i, to); else part(i, to); } disp[60].store(clampf(e[ROWK], 0, 1), std::memory_order_relaxed); disp[61].store(video ? 1.f : 0.f, std::memory_order_relaxed); }
  void part(int a, int b) { skipPrep = true; Poly<ScanV>::render(a, b); skipPrep = false; } bool skipPrep = false;
};
static Reg rScan(new ModuleDef{"scan", "SCAN", Cat::Voice, {{"TRIG", PType::Trig}}, {{"OUT", PType::Audio}},
  with({PITCH(), pct("row", "HEIGHT", 0.5f), pct("roam", "ROAM", 0.3f), pct("detail", "DETAIL", 0.7f), pct("spread", "SPREAD", 0.2f), tog(OP("hold", "HOLD PIC", {"OFF", "ON"}, 0)), prHz("cut", "CUTOFF", 40, 20000, 3500)}, envP(0.8f, 1, 0.9f, 3, 3), 0.8f), 16, 68, false, [] { return new Scan(); }});

}  // namespace tb
