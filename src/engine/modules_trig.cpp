// Timbient native: rhythm modules, the Note Grid, the LFO and the Output.
// All of their timing runs on the audio thread, accurate to the sample.
#include "params.h"

namespace tb {

// shared by anything with a CLOCK input: learns the pulse period from what arrives
struct ClockIn {
  double last = -1; float cp = 0, ppb = 1; long pulses = 0;
  void tick(double t, const Event& ev) {
    if (ev.period > 0) cp = ev.period; else if (last >= 0) { const float p = (float)(t - last); if (p > 0.01f && p < 8) cp = cp > 0 ? cp * 0.6f + p * 0.4f : p; }
    last = t; ppb = ev.ppb > 0 ? ev.ppb : (ppb > 0 ? ppb : 1); pulses++;
  }
};
static const float PPB_TABLE[8] = {1, 2, 4, 3, 0.5f, 0.25f, 0.125f, 0.0625f};   // pulses a beat: 1/4, 1/8, 1/16, 1/8T, then 1/2, and 1, 2 and 4 bars
static const int ORBIT_TABLE[8] = {32, 16, 12, 8, 6, 4, 3, 2};
static const float SYNC_TABLE[8] = {0.25f, 0.5f, 1, 2, 4, 8, 16, 32};
static float bpmOf(Module* m, int syncK, int bpmK) { return m->e[syncK] > 0.5f ? m->eng->tempo.bpm.load(std::memory_order_relaxed) : m->e[bpmK]; }

// ---------------- CLOCK ----------------
struct Clock : Module {
  double next = -1; long n = 0; double now = 0;
  void render(int a, int b) override {
    const float run = mute.load(std::memory_order_relaxed) ? 0.f : 1.f;   // the footer's ON/OFF starts and stops it
    const int div = std::max(0, std::min(7, (int)e[2])); const float ppb = PPB_TABLE[div], tick = std::max(ppb, 0.25f), per = 60.f / bpmOf(this, 0, 1) / tick;   // (it ticks at least once a bar, for BAR; a slower PULSE comes on every second or fourth)
    const long every = std::max(1L, std::lround(tick / ppb)), bars = std::max(1L, std::lround(tick * 4)); const float sw = tick > 0.25f ? e[3] : 0;
    for (int i = a; i < b; i++) {
      now = t + (i) / sr;
      if (run < 0.5f) { next = -1; continue; }
      if (next < 0 || now - next > 1) next = now;
      while (now >= next) {
        eng->pos = i;
        if (n % bars == 0) { Event bar; bar.note = note(3, 0); bar.vel = e[4]; bar.period = per * bars; bar.ppb = 0.25f; emit(1, bar); }   // (BAR first: into a sequencer's RESET, the pulse with it is then its first step)
        if (n % every == 0) { Event ev; ev.note = note(4, 0); ev.vel = e[4]; ev.period = per * every; ev.ppb = ppb; emit(0, ev); }
        next += per * (1 + (n % 2 == 0 ? 1 : -1) * sw * 0.5f); n++;
      }
    }
    disp[0].store((float)((long)std::floor((n - 1) / tick) % 4)); disp[1].store(run);
  }
};
static Reg rClock(new ModuleDef{"clock", "CLOCK", Cat::Trig, {}, {{"PULSE", PType::Trig}, {"BAR", PType::Trig}},
  {tog(OP("sync", "TEMPO", {"OWN", "SHARED"}, 1)), fmt([] { auto q = ST("bpm", "BPM", 20, 240, 72); q.step = 0.1f; return q; }(), [](float v) { return bpmText(v); }),   // on SHARED, this is the session's tempo (the top bar's)
   OP("div", "EVERY", {"1/4", "1/8", "1/16", "1/8T", "1/2", "1 BAR", "2 BARS", "4 BARS"}, 1), pct("swing", "SWING", 0), pct("vel", "VELOCITY", 1)}, 5, 68, false, [] { return new Clock(); }});

// ---------------- CLUMP SEQ ----------------
struct Clump : Module {
  struct Step { float r, r2, f, fl, pos; int o; };
  Step st[16]; int nsteps = 0, total = 1, unit = 0; float ph = 0; ClockIn ck;
  enum { VEL, CHANCE, STEPS, CLUMP, SPEED, DRIFT, MUTATE, RANGE, OCT };
  void prepare() override { for (auto& s : st) { s.r = rng.uni(); s.r2 = rng.uni(); s.f = rng.uni(); s.fl = 0; } }
  void layout() {
    nsteps = (int)e[STEPS]; int o = 0;
    for (int i = 0; i < nsteps; i++) { st[i].o = o; o += st[i].r < e[CLUMP] ? 1 : 2 + (int)(st[i].r2 * 4); }
    total = std::max(1, o); for (int i = 0; i < nsteps; i++) st[i].pos = (float)st[i].o / total;
  }
  void fire(Step& s) { s.fl = 0.15f; Event ev; ev.note = note((int)e[OCT], (int)(s.f * e[RANGE])); ev.vel = e[VEL]; emit(0, ev); }
  void mutate() { for (float k = e[MUTATE]; k > 0; k -= 1) if (rng.uni() < std::min(1.f, k)) { Step& s = st[rng.next() % std::max(1, nsteps)];
      s.f = clampf(s.f + (rng.uni() < 0.5f ? -1 : 1) * (1 + (rng.uni() < k - 1 ? 1 : 0)) / e[RANGE], 0, 0.999f); } }
  void blockStart(int n) override { layout(); for (int i = 0; i < nsteps; i++) st[i].fl = std::max(0.f, st[i].fl - n / sr); clockedIn.store(patched(0)); }
  void trig(int port, const Event& ev) override {
    if (port != 0) return; ck.tick(t + eng->pos / sr, ev);
    unit = (unit + 1) % total; if (unit == 0) mutate(); ph = (float)unit / total;
    for (int i = 0; i < nsteps; i++) if (st[i].o == unit) fire(st[i]);
  }
  void render(int a, int b) override {
    if (!clockedIn.load()) for (int i = a; i < b; i++) {
      const double tt = t + i / sr; const float rub = 1 + e[DRIFT] * 0.6f * std::sin((float)tt * 0.37f) * std::sin((float)tt * 0.11f + 1);
      const float prev = ph; ph += (1.f / sr) * rub * e[SPEED] / total; bool wrap = false; if (ph >= 1) { ph -= 1; wrap = true; mutate(); }
      eng->pos = i;
      for (int k = 0; k < nsteps; k++) { const float p = st[k].pos; if (wrap ? (p > prev || p <= ph) : (p > prev && p <= ph)) fire(st[k]); }
    }
    disp[0].store(ph); disp[1].store((float)nsteps);
    for (int k = 0; k < nsteps && k < 16; k++) { disp[2 + k].store(st[k].pos); disp[18 + k].store(st[k].f); disp[34 + k].store(st[k].fl); }
  }
};
static Reg rClump(new ModuleDef{"clump", "CLUMP SEQ", Cat::Trig, {{"CLOCK", PType::Trig}}, {{"TRIG", PType::Trig}},
  {pct("vel", "VELOCITY", 1), pct("chance", "CHANCE", 1), ST("steps", "STEPS", 2, 16, 8), pct("clump", "CLUMP", 0.6f),
   only(fmt([] { auto q = prExp("speed", "BPM", 0.2f, 8, 1.6f); q.step = 0.1f / 60; return q; }(), [](float v) { return bpmText(v * 60) + " BPM"; }), "free"),   // stored as steps a second; shown as BPM, in tenths
   only(pctX("drift", "DRIFT", 1.6f, 0.25f), "free"), pctX("mutate", "MUTATE", 3, 0.2f), ST("range", "RANGE", 1, 14, 7), OCTP("oct", 1, 8, 4)}, 14, 68, false, [] { return new Clump(); }});

// ---------------- ORBITS ----------------
struct Orbits : Module {
  double ang[8]; float fl[8]; int off[8] = {}; int n = 0; ClockIn ck;   // off: how many scale notes MUTATE has moved each ring from its own   // angles in double, kept within one turn: a float angle that keeps growing loses its small steps and the rings stall
  enum { VEL, CHANCE, RINGS, SPEED, PHASE, HITS, RANGE, OCT, MUTATE };
  // MUTATE: each time a ring goes round, it may step a scale note up or down; a pull back home keeps it near its own note
  int home(int r) const { return n > 1 ? (int)std::lround((n - 1 - r) * (e[RANGE] - 1) / (n - 1)) : 0; }
  void mutate(int r) { if (e[MUTATE] <= 0 || rng.uni() >= e[MUTATE]) return; const float down = 0.5f + 0.15f * off[r]; const int d = rng.uni() < down ? -1 : 1; const int to = home(r) + off[r] + d; if (to >= 0 && to <= (int)e[RANGE] - 1) off[r] += d; }
  void prepare() override { for (int i = 0; i < 8; i++) { ang[i] = rng.uni() * 6.283185307179586; fl[i] = 0; } }
  void blockStart(int nn) override { clockedIn.store(patched(0)); for (int i = 0; i < 8; i++) fl[i] = std::max(0.f, fl[i] - nn / sr); }
  void trig(int port, const Event& ev) override { if (port == 0) ck.tick(t + eng->pos / sr, ev); }
  void render(int a, int b) override {
    n = (int)e[RINGS];
    const float base = clockedIn.load() && ck.cp > 0 ? TAU / (ck.cp * (float)ORBIT_TABLE[std::min(7, (int)(e[SPEED] * 8))]) : 0.5f + e[SPEED] * 4;
    const double step = 6.283185307179586 / e[HITS];
    for (int i = a; i < b; i++) for (int r = 0; r < n; r++) {
      const double w = base * (1 + e[PHASE] * r * 0.13f) / (1 + r * 0.12f) * (r & 1 ? -1 : 1), pv = ang[r]; ang[r] += w / sr;
      if (std::floor(pv / step) != std::floor(ang[r] / step)) { fl[r] = 0.15f; eng->pos = i; Event ev; ev.note = note((int)e[OCT], std::max(0, std::min((int)e[RANGE] - 1, home(r) + off[r]))); /* the rings share out RANGE scale notes (MUTATE moves them) */ ev.vel = e[VEL]; emit(0, ev); }
      if (ang[r] >= 6.283185307179586) { ang[r] -= 6.283185307179586; mutate(r); } else if (ang[r] < 0) { ang[r] += 6.283185307179586; mutate(r); }   // a turn done: perhaps a new note   // a whole turn is a whole number of HITS steps, so crossings are unchanged
    }
    disp[0].store((float)n); for (int r = 0; r < 8; r++) { disp[1 + r].store((float)ang[r]); disp[9 + r].store(fl[r]); disp[17 + r].store((float)off[r]); }
  }
};
static Reg rOrbits(new ModuleDef{"orbits", "ORBITS", Cat::Trig, {{"CLOCK", PType::Trig}}, {{"TRIG", PType::Trig}},
  {pct("vel", "VELOCITY", 1), pct("chance", "CHANCE", 1), ST("rings", "RINGS", 1, 8, 5), pct("speed", "SPEED", 0.3f), pct("phase", "PHASING", 0.4f), ST("hits", "HITS", 1, 5, 2), ST("range", "RANGE", 1, 14, 5), OCTP("oct", 1, 8, 4), pct("mutate", "MUTATE", 0)},
  26, 68, false, [] { return new Orbits(); }});

// ---------------- RANDOM HOPS ----------------
struct Hops : Module {
  double next = 0.5; double q[16]; int nq = 0; ClockIn ck;
  enum { VEL, CHANCE, RATE, CLUSTER, SPREAD, OCT };
  int fired = 0;
  void fire() { const int st = (int)(rng.uni() * e[SPREAD]); Event ev; ev.note = note((int)e[OCT], st); ev.vel = rng.range(0.5f, 1) * e[VEL]; emit(0, ev);
    disp[1].store(e[SPREAD] > 1 ? st / (e[SPREAD] - 1) : 0.5f); disp[2].store(ev.vel); disp[0].store((float)++fired); }   // for the display: where the hop landed
  void hop(double now) { fire(); if (rng.uni() < e[CLUSTER]) { const int k = 2 + (int)(rng.uni() * 3); for (int i = 0; i < k && nq < 16; i++) q[nq++] = now + rng.range(0.02f, 0.25f); } }
  void blockStart(int) override { clockedIn.store(patched(0)); }
  void trig(int port, const Event& ev) override { if (port != 0) return; ck.tick(t + eng->pos / sr, ev); if (rng.uni() < clampf(e[RATE] * (ck.cp > 0 ? ck.cp : 0.5f), 0, 1)) hop(t + eng->pos / sr); }
  void render(int a, int b) override {
    for (int i = a; i < b; i++) {
      const double now = t + i / sr; eng->pos = i;
      if (!clockedIn.load()) { next -= 1.0 / sr; if (next <= 0) { next = -std::log(1 - rng.uni() * 0.9999) / e[RATE]; hop(now); } }
      for (int k = 0; k < nq; ) { if (q[k] <= now) { fire(); q[k] = q[--nq]; } else k++; }
    }
  }
};
static Reg rHops(new ModuleDef{"hops", "RANDOM HOPS", Cat::Trig, {{"CLOCK", PType::Trig}}, {{"TRIG", PType::Trig}},
  {pct("vel", "VELOCITY", 1), pct("chance", "CHANCE", 1), fmt([] { auto q = prExp("rate", "BPM", 0.1f, 20, 2); q.step = 0.1f / 60; return q; }(), [](float v) { return bpmText(v * 60) + " BPM"; }),   // BPM, in tenths
   pct("cluster", "CLUMP", 0.3f), ST("spread", "RANGE", 1, 14, 8), OCTP("oct", 1, 8, 4)}, 16, 68, false, [] { return new Hops(); }});

// ---------------- NOTE GRID: pads pressed on screen arrive here and go out as notes ----------------
struct Keys : Module {
  void trig(int port, const Event& ev) override { if (port == -1) emit(0, ev); }
};
static Reg rKeys(new ModuleDef{"keys", "NOTE GRID", Cat::Trig, {}, {{"NOTE", PType::Trig}},
  {noMod(pct("vel", "VELOCITY", 0.8f)), noMod(OCTP("oct", 1, 8, 4)), OP("size", "SIZE", {"SMALL", "MEDIUM", "LARGE"}, 1), pct("chance", "CHANCE", 1)}, 36, 118, false, [] { return new Keys(); }});

// ---------------- QWERTY MIDI: the computer keyboard plays notes, three octaves of them (C-0 to B-2), on keys you choose ----------------
// The screen sends each key press in (port -1) as a note; OCTAVE says where C-0 sits
struct Qwerty : Module { Qwerty() { tellsKeys = true; } void trig(int port, const Event& ev) override { if (port == -1) emit(0, ev); } };
static Reg rQwerty(new ModuleDef{"qwerty", "QWERTY MIDI", Cat::Trig, {}, {{"NOTE", PType::Trig}},
  {noMod(pct("vel", "VELOCITY", 0.8f)), noMod(fmt(ST("oct", "OCTAVE", 1, 8, 4), [](float v) { return "C-0 = C" + std::to_string((int)std::lround(v)); })), ACT("reset", "KEY LAYOUTS"), pct("chance", "CHANCE", 1)}, 32, 118, false, [] { return new Qwerty(); }});

// ---------------- KNOBS: a controller's 16 knobs, each with a socket to patch to any setting. Turning one moves the setting itself, from wherever it is ----------------
// All of it is the screen's work (Ui::knobTurn and the rest); here it's only somewhere for the cables to come from
struct Knobs : Module { Knobs() { turns = modPorts = true; } void render(int, int) override {} };
static Reg rKnobs(new ModuleDef{"knobs", "KNOBS", Cat::Mod, {}, {{"1", PType::Mod}, {"2", PType::Mod}, {"3", PType::Mod}, {"4", PType::Mod}, {"5", PType::Mod}, {"6", PType::Mod}, {"7", PType::Mod}, {"8", PType::Mod}, {"9", PType::Mod}, {"10", PType::Mod}, {"11", PType::Mod}, {"12", PType::Mod}, {"13", PType::Mod}, {"14", PType::Mod}, {"15", PType::Mod}, {"16", PType::Mod}},
  {noMod(ST("group", "GROUP", 1, 4, 1)), ACT("learn", "LEARN KNOBS"), only(ST("mch", "MIDI CH", -1, 15, -1), "never"), only(ST("tcc", "TURN CC", -1, 127, -1), "never"), only(ST("tmode", "TURN MODE", 0, 4, 0), "never"), only(ST("pkind", "PUSH KIND", 0, 1, 0), "never"), only(ST("pnum", "PUSH NUM", -1, 127, -1), "never")},
  85, 124, false, [] { return new Knobs(); }});

// ---------------- LFO ----------------
struct Lfo : Module {
  float ph = 0, a = 0, bv = 0; ClockIn ck;
  enum { SHAPE, RATE, SYNC, DEPTH, DIR };
  void prepare() override { ph = rng.uni(); bv = rng.bi(); }
  float beats() const { return (ck.ppb > 0 ? ck.ppb : 1) * SYNC_TABLE[(int)e[SYNC]]; }
  void blockStart(int) override { clockedIn.store(patched(0)); }
  void trig(int port, const Event& ev) override { if (port != 0) return; ck.tick(t + eng->pos / sr, ev); const float per = beats();
    if (per >= 1) { const int P = (int)std::round(per); const float target = (float)(ck.pulses % P) / P; if (target < ph - 0.5f) { a = bv; bv = rng.bi(); } ph = target; } }
  void render(int from, int to) override {
    const float per = clockedIn.load() && ck.cp > 0 ? ck.cp * beats() : e[RATE];
    ph += (to - from) / sr / per; while (ph >= 1) { ph -= 1; a = bv; bv = rng.bi(); }
    const int s = (int)e[SHAPE]; const float p = ph;
    modv = mute.load() ? 0 : s == 0 ? std::sin(p * TAU) : s == 1 ? 1 - 4 * std::fabs(p - 0.5f) : s == 2 ? (p < 0.5f ? 1.f : -1.f) : s == 3 ? bv : a + (bv - a) * (0.5f - 0.5f * std::cos(PI * p));
    disp[0].store(modv);
  }
};
static Reg rLfo(new ModuleDef{"lfo", "LFO", Cat::Mod, {{"CLOCK", PType::Trig}}, {{"MOD", PType::Mod}},
  {OP("shape", "SHAPE", {"SINE", "TRI", "SQUARE", "RANDOM", "DRIFT"}, 4),
   only(rev(fmt(prExp("rate", "RATE", 0.05f, 300, 20), [](float v) { char b[16]; if (v < 1) std::snprintf(b, 16, "%.1fHZ", 1 / v); else if (v < 10) std::snprintf(b, 16, "1 PER %.1fS", v); else if (v < 120) std::snprintf(b, 16, "1 PER %dS", (int)v); else std::snprintf(b, 16, "1 PER %.1fM", v / 60); return std::string(b); })), "free"),
   only(OP("sync", "SYNC", {"1/4 BEAT", "1/2 BEAT", "1 BEAT", "2 BEATS", "4 BEATS", "8 BEATS", "16 BEATS", "32 BEATS"}, 4), "clock"),   // (dimmed until a clock is patched in, as ECHO's NOTE is)
   pct("depth", "DEPTH", 0.5f), OP("dir", "DIRECTION", {"BOTH", "UP", "DOWN"}, 0), OP("steps", "STEPS", {"OFF", "6 & 12", "FIFTHS", "IN KEY", "4 STEPS", "8 STEPS", "16 STEPS"}, 0)}, 7, 68, false, [] { return new Lfo(); }});

// ---------------- OUTPUT: LOW / MID / HIGH EQ, an optional MASTER (rumble out, glue, warmth, width, louder, a ceiling), level, to the speakers.
// Its OUT carries what it makes, for SPECTRUM and the like ----------------
static inline float toDb(float x) { return 20 * std::log10(std::max(1e-7f, x)); }
struct FinishChain {   // MASTER. It follows how loud the patch is, so it does as much for a quiet one as for a loud one, and adds no loudness but LOUDER's
  float sr = 48000; Biquad hp, sc, sideHp; Compressor lim; Smooth glueS, warmS, widS, loudS; float cutWas = -1; bool fresh = true;
  float env = -90, slow = -90, heard = 0; double in2 = 1e-9, out2 = 1e-9, ref2 = 1e-9; float worstG = 0, worstL = 1;
  static float over(float x, float knee, float slope) { return x <= -knee / 2 ? 0.f : x >= knee / 2 ? -slope * x : -slope * (x + knee / 2) * (x + knee / 2) / (2 * knee); }
  void run(float* L, float* R, int n, float cut, float glue, float warm, float width, float louder, float ceilDb) {
    if (fresh) { fresh = false; for (Smooth* q : {&glueS, &warmS, &widS, &loudS}) q->setTime(0.02f, sr); glueS.snap(glue); warmS.snap(warm); widS.snap(width); loudS.snap(dbToGain(louder)); sc.set(Biquad::HP, 140, 0.707f, sr); sideHp.set(Biquad::HP, 140, 0.707f, sr); lim.sr = sr; }
    if (cut != cutWas) { cutWas = cut; hp.set(Biquad::HP, cut, 0.707f, sr); }
    glueS.t = glue; warmS.t = warm; widS.t = width; loudS.t = dbToGain(louder); lim.ceil = dbToGain(ceilDb); worstG = 0;
    const float aC = std::exp(-1.f / (0.03f * sr)), rC = std::exp(-1.f / (0.3f * sr)), m1 = 1 / (0.4f * sr), up = 1 / (0.15f * sr), dn = 1 / (1.5f * sr);
    for (int i = 0; i < n; i++) {
      float l = hp.run(sane(L[i]), 0), r = hp.run(sane(R[i]), 1); const float gl = glueS.tick(), wm = warmS.tick(), wd = widS.tick(), ld = loudS.tick();
      const float lev = toDb(std::max(std::fabs(sc.run(l, 0)), std::fabs(sc.run(r, 1))) + 1e-6f); env = lev > env ? lev + aC * (env - lev) : lev + rC * (env - lev);   // how loud it is now (hardly hearing the deep bass)
      if (env > -70) { heard += 1 / sr; const float tc = heard < 0.6f ? 0.05f : env > slow ? 1.5f : 5.f; slow += (env - slow) / (tc * sr); }   // and usually
      if (gl > 0.0005f) { const float slope = 1 - 1 / (1 + 2 * gl), d = 10 * gl; const float g = std::max(-10.f, std::min(7.f, over(env - slow + d, 8, slope) - over(d, 8, slope))); worstG = std::min(worstG, g); const float k = dbToGain(g); l *= k; r *= k; }   // GLUE: what's louder than usual comes down, what's quieter comes up a little
      const double pw = 0.5 * ((double)l * l + (double)r * r); ref2 += (pw - ref2) * (pw > ref2 ? up : dn);
      if (wm > 0.0005f) { const float ref = 2.5f * (float)std::sqrt(ref2) + 1e-3f, k = (0.5f + 2 * wm) / ref; const float yl = l * (1 - wm) + std::tanh(l * k) / k * wm, yr = r * (1 - wm) + std::tanh(r * k) / k * wm;
        in2 += (pw - in2) * m1; out2 += (0.5 * ((double)yl * yl + (double)yr * yr) - out2) * m1; const float mk = (float)std::sqrt((in2 + 1e-10) / (out2 + 1e-10)); const float g = std::max(1.f, std::min(3.f, mk)); l = yl * g; r = yr * g; }   // WARMTH: rounded off, as loud as it was
      else in2 = out2 = pw;
      const float m = (l + r) * 0.5f, s = (l - r) * 0.5f, hi = sideHp.run(s, 0), lo = s - hi, sd = hi * wd + lo * std::min(1.f, wd);   // WIDTH: wider only above the bass
      L[i] = (m + sd) * ld; R[i] = (m - sd) * ld; }
    lim.process(L, R, n); worstL = lim.gainRed; }
};
struct Loudness {   // short-term loudness (the last 3 seconds) as BS.1770 has it: LUFS
  Biquad sh, hp; float sr = 0; double sum = 0, ring[30] = {}; int cnt = 0, at = 0; float now = -99;
  void run(const float* L, const float* R, int n, float rate) { if (sr != rate) { sr = rate; sh.setShelf(true, 1499.f, 4, sr); hp.set(Biquad::HP, 38.135f, 0.5003f, sr); }
    for (int i = 0; i < n; i++) { const double l = hp.run(sh.run(L[i], 0), 0), r = hp.run(sh.run(R[i], 1), 1); sum += l * l + r * r;
      if (++cnt >= (int)(sr * 0.1f)) { ring[at] = sum / cnt; at = (at + 1) % 30; sum = 0; cnt = 0; double t = 0; for (double q : ring) t += q; now = (float)(-0.691 + 10 * std::log10(t / 30 + 1e-12)); } } }
};
struct Out : Module {
  Biquad lo, mid, hi; float lev = 0.85f, peak = 0, sig[3] = {99, 99, 99}; FinishChain fin; Loudness loud; float on = 0;
  enum { REC, LEVEL_, LOW, MID, HIGH, MAS, LOUDER, GLUE, WARMTH, WIDTH, LOWCUT, CEIL };
  void prepare() override { fin.sr = sr; on = e[MAS] > 0.5f ? 1.f : 0.f; }
  void render(int a, int b) override {
    const float k = 1 - std::exp(-1.f / (0.012f * sr));
    if (e[LOW] != sig[0] || e[MID] != sig[1] || e[HIGH] != sig[2]) { sig[0] = e[LOW]; sig[1] = e[MID]; sig[2] = e[HIGH];   // two gentle shelves and a broad middle
      lo.setShelf(false, 200, e[LOW], sr); mid.set(Biquad::PEAK, 1000, 0.6f, sr, e[MID]); hi.setShelf(true, 4000, e[HIGH], sr); }
    const bool flat = std::fabs(e[LOW]) < 0.05f && std::fabs(e[MID]) < 0.05f && std::fabs(e[HIGH]) < 0.05f, want = e[MAS] > 0.5f; const int n = b - a;
    float x[2][BLOCK], y[2][BLOCK]; for (int ch = 0; ch < 2; ch++) for (int i = 0; i < n; i++) { const float v = in[0][ch][a + i]; x[ch][i] = sane(flat ? v : hi.run(mid.run(lo.run(v, ch), ch), ch)); }
    if (want || on > 0) {   // MASTER: switched in and out over 30 ms
      for (int ch = 0; ch < 2; ch++) std::copy(x[ch], x[ch] + n, y[ch]); fin.run(y[0], y[1], n, e[LOWCUT], e[GLUE], e[WARMTH], e[WIDTH], e[LOUDER], e[CEIL]);
      const float st = 1 / (0.03f * sr); for (int i = 0; i < n; i++) { on = want ? std::min(1.f, on + st) : std::max(0.f, on - st); for (int ch = 0; ch < 2; ch++) x[ch][i] += (y[ch][i] - x[ch][i]) * on; }
      if (!want && on <= 0) { const float r = fin.sr; fin = FinishChain(); fin.sr = r; } }
    for (int i = 0; i < n; i++) { lev += (e[LEVEL_] - lev) * k;
      for (int ch = 0; ch < 2; ch++) { const float v = x[ch][i] * lev; x[ch][i] = v; out[0][ch][a + i] = v; (ch ? eng->masterR : eng->masterL)[a + i] += v; float& pk = ch ? peakR : peak; pk = std::max(pk * 0.99995f, std::fabs(v)); } }
    if (want) { loud.run(x[0], x[1], n, sr); disp[4].store(fin.worstG); disp[5].store(toDb(fin.worstL)); disp[6].store(loud.now); } else if (loud.sr > 0) { loud = Loudness(); disp[6].store(-99); }
    disp[0].store(peak); disp[3].store(peakR);   // left, right
  }
  float peakR = 0;
};
static ParamDef eqP(const char* k, const char* l) { auto p = pr(k, l, -12, 12, 0); p.fmt = [](float v) { char b[16]; std::snprintf(b, 16, "%+.1fDB", v); return std::string(std::fabs(v) < 0.05f ? "0DB" : b); }; return p; }
static ParamDef mas(ParamDef q) { q.only = "mas"; return q; }   // (these show with MASTER on)
static std::string dbs(float v) { char b[16]; std::snprintf(b, 16, "%.1fDB", v); return b; }
static Reg rOut(new ModuleDef{"out", "OUTPUT", Cat::Out, {{"IN", PType::Audio}}, {{"OUT", PType::Audio}},
  {ACT("rec", "RECORD"), pctX("level", "LEVEL", 1.5f, 0.85f), noMod(eqP("low", "LOW")), noMod(eqP("mid", "MID")), noMod(eqP("high", "HIGH")), [] { ParamDef q = noMod(OP("mas", "MASTER", {"OFF", "ON"}, 0)); q.tog = true; return q; }(),
   mas(fmt(pr("louder", "LOUDER", 0, 24, 0), dbs)), mas(pct("glue", "GLUE", 0.3f)), mas(pct("warmth", "WARMTH", 0.2f)), mas(fmt(pr("width", "WIDTH", 0, 2, 1), [](float v) { return std::to_string((int)std::lround(v * 100)) + "%"; })),
   mas(noMod(fmt(prExp("lowcut", "LOW CUT", 15, 200, 30), [](float v) { return std::to_string((int)std::lround(v)) + "HZ"; }))), mas(noMod(fmt(pr("ceil", "CEILING", -12, -1, -1), dbs)))}, 22, 68, true, [] { return new Out(); }});

}  // namespace tb
