// Timbient native: more rhythm modules (bursts, walker, trig tools, tracker).
#include "params.h"
#include <cstring>

namespace tb {

struct ClockIn2 {   // learns the pulse period from what arrives at a CLOCK input
  double last = -1; float cp = 0, ppb = 1;
  void tick(double t, const Event& ev) {
    if (ev.period > 0) cp = ev.period; else if (last >= 0) { const float p = (float)(t - last); if (p > 0.01f && p < 8) cp = cp > 0 ? cp * 0.6f + p * 0.4f : p; }
    last = t; ppb = ev.ppb > 0 ? ev.ppb : (ppb > 0 ? ppb : 1);
  }
};

// ---------------- BURSTS: a little clump of notes, then a rest ----------------
struct Bursts : Module {
  enum { VEL, CHANCE, HITS, CLUMP, LEN, REST, RANGE, OCT, MUTATE };
  double q[9]; int nq = 0, qi = 0, run = 0, npat = 0; float pat[9]; double restUntil = 1, at = -100; ClockIn2 ck;
  void clumped(int n, float c) {   // n points across 0..1, pulled together into a few clumps
    const int k = std::max(1, (int)std::lround(n / rng.range(2, 4))); float centres[9];
    for (int i = 0; i < k; i++) centres[i] = (i + 0.5f) / k + rng.range(-0.07f, 0.07f) / k;
    for (int i = 0; i < n; i++) { const float e0 = (float)i / n; float best = centres[0]; for (int j = 0; j < k; j++) if (std::fabs(centres[j] - e0) < std::fabs(best - e0)) best = centres[j]; pat[i] = clampf(e0 + (best - e0) * c, 0, 0.999f); }
    std::sort(pat, pat + n);
  }
  void begin(double now) { const int nh = std::min(9, (int)e[HITS]);   // MUTATE: how likely each burst is to have a new shape (else it repeats the last)
    if (nh != npat || rng.uni() < e[MUTATE]) { npat = nh; clumped(npat, e[CLUMP]); } at = now; for (int i = 0; i < npat; i++) q[i] = now + pat[i] * e[LEN]; nq = npat; qi = 0; run = 0; restUntil = now + e[LEN] + e[REST] * rng.range(0.6f, 1.4f); }
  void blockStart(int) override { clockedIn.store(patched(0)); }
  void trig(int port, const Event& ev) override { if (port != 0) return; const double now = t + eng->pos / sr; ck.tick(now, ev); if (qi >= nq && now >= restUntil - 0.02) begin(now); }
  void render(int a, int b) override {
    for (int i = a; i < b; i++) { const double now = t + i / sr; eng->pos = i;
      if (!clockedIn.load() && qi >= nq && now > restUntil) begin(now);
      while (qi < nq && q[qi] <= now) { qi++; Event ev; ev.note = note((int)e[OCT], run++ % std::max(1, (int)e[RANGE])); ev.vel = e[VEL]; emit(0, ev); } }
    disp[0].store((float)npat); for (int i = 0; i < 9; i++) disp[1 + i].store(pat[i]); disp[10].store((float)((t + b / sr - at) / e[LEN]));
  }
};
static Reg rBursts(new ModuleDef{"bursts", "BURSTS", Cat::Trig, {{"CLOCK", PType::Trig}}, {{"TRIG", PType::Trig}},
  {pct("vel", "VELOCITY", 1), pct("chance", "CHANCE", 1), ST("hits", "HITS", 2, 9, 5), pr("clump", "CLUMP", 0, 0.9f, 0.5f), T("len", "LENGTH", 0.4f, 6, 1.8f), T("rest", "REST", 0.2f, 12, 3), ST("range", "RANGE", 1, 8, 4), OCTP("oct", 1, 8, 4), pct("mutate", "MUTATE", 1)},
  7, 68, false, [] { return new Bursts(); }});

// ---------------- WALKER: a head that gets pushed along the scale and slides to a stop ----------------
struct Walker : Module {
  enum { VEL, CHANCE, PUSH, GLIDE, RANGE, OCT, TURNS };
  float head = 0.5f, vx = 0, next = 1, dir = 1; ClockIn2 ck;
  void push() { if (rng.uni() < e[TURNS]) dir = -dir;   // TURNS: how likely each push is to send it back the other way
    if (head < 0.05f) dir = 1; if (head > 0.95f) dir = -1;
    vx += dir * rng.range(0.12f, 0.22f); Event ev; ev.note = note((int)e[OCT], (int)(head * 0.999f * e[RANGE])); ev.vel = e[VEL]; emit(0, ev); }
  void blockStart(int) override { clockedIn.store(patched(0)); }
  void trig(int port, const Event& ev) override { if (port != 0) return; ck.tick(t + eng->pos / sr, ev); if (rng.uni() < 0.15f + e[PUSH] * 0.85f) push(); }
  void render(int a, int b) override {
    const float dt = 1.f / sr;
    if (!clockedIn.load()) for (int i = a; i < b; i++) { next -= dt * (0.15f + e[PUSH] * 1.6f); if (next <= 0) { next = rng.range(0.6f, 2.2f); eng->pos = i; push(); } }
    const float D = (b - a) * dt; vx *= std::exp(-D * (0.3f + (1 - e[GLIDE]) * 2.5f)); head = clampf(head + vx * D, 0, 1);
    disp[0].store(head);
  }
};
static Reg rWalker(new ModuleDef{"walker", "WALKER", Cat::Trig, {{"CLOCK", PType::Trig}}, {{"TRIG", PType::Trig}},
  {pct("vel", "VELOCITY", 1), pct("chance", "CHANCE", 1), pct("push", "PUSH", 0.4f), pct("glide", "SLIDE", 0.5f), ST("range", "RANGE", 1, 16, 10), OCTP("oct", 1, 8, 4), pct("turns", "TURNS", 0.3f)},
  6, 68, false, [] { return new Walker(); }});

// ---------------- TRIG TOOLS: thin, repeat and transpose whatever passes through ----------------
struct Tools : Module {
  enum { CHANCE, DIV, REP, GAP, FALL, STEPS, OCT, QUANT, RAT, HITS, VARY, SHAPE, CLIMB, SWELL };
  static constexpr int QN = 128; long n = 0; struct Rep { double t; Event ev; bool cut; }; Rep q[QN]; int nq = 0; unsigned hist = 0, hrat = 0; int nh = 0;
  double last = -1; float gaps[4] = {0, 0, 0, 0}; int ng = 0; int hits = 1;   // RATCHET: when the last note came, the last few gaps, and what this moment's notes do (a chord ratchets together)
  void push(double at, const Event& ev, bool cut) { if (nq >= QN) { for (int k = 1; k < QN; k++) q[k - 1] = q[k]; nq--; } q[nq++] = {at, ev, cut}; }
  void trig(int port, const Event& in) override {
    if (port != 0) return; n++; const double now = t + eng->pos / sr;
    const bool fresh = last < 0 || now - last > 0.004;   // (not another note of the same chord)
    if (fresh) { if (last >= 0 && now - last > 0.02 && now - last < 12) { gaps[ng & 3] = (float)(now - last); ng++; } last = now;
      for (int k = 0; k < nq;) { if (q[k].cut) q[k] = q[--nq]; else k++; }   // the next note came sooner than it seemed it would: the last one's ratchet stops there
      hits = e[RAT] > 0 && rng.uni() < e[RAT] ? std::max(2, std::min(8, (int)std::lround(e[HITS]))) : 1;
      if (hits > 2 && rng.uni() < e[VARY]) hits = 2 + std::min(hits - 2, (int)(rng.uni() * (hits - 1))); }
    const bool pass = (n - 1) % std::max(1, (int)e[DIV]) == 0 && rng.uni() < e[CHANCE], rat = pass && hits > 1;
    hist = (hist << 1) | (pass ? 1u : 0u); hrat = (hrat << 1) | (rat ? 1u : 0u); nh = std::min(14, nh + 1);
    if (!pass) return;
    Event ev = in; const int st = (int)e[STEPS];
    if (e[QUANT] > 0.5f || st != 0) ev.note = midiOf(nearDeg(ev.note, root(), scale()) + st, root(), scale());
    ev.note += e[OCT] * 12; const float step = in.period; if (ev.period > 0) ev.period *= e[DIV]; if (ev.ppb > 0) ev.ppb /= std::max(1.f, (float)(int)e[DIV]);   // (a clock divided is a slower clock)
    if (rat) ratchet(ev, now, step); else emit(0, ev);
    for (int i = 1; i <= (int)e[REP]; i++) { Event r = ev; r.vel = ev.vel * std::pow(1 - e[FALL], (float)i); push(now + i * e[GAP], r, false); }
  }
  // RATCHET: the note split into quick ones inside its own step. How long that is: what a sequencer says, else the shortest of the last few gaps (so it fits any source, clocked or not)
  void ratchet(const Event& ev, double now, float step) {
    float gap = step; if (gap <= 0) for (int k = 0; k < std::min(4, ng); k++) if (gap <= 0 || gaps[k] < gap) gap = gaps[k];
    if (gap <= 0) gap = 30.f / std::max(20.f, eng->tempo.bpm.load(std::memory_order_relaxed)); gap = std::max(0.03f, std::min(12.f, gap));
    const float sh = e[SHAPE], sw = e[SWELL], pw = 1 + std::fabs(sh); const int cl = (int)std::lround(e[CLIMB]), d0 = nearDeg(ev.note, root(), scale()); const float m0 = midiOf(d0, root(), scale());
    auto at = [&](int i) { const float u = (float)i / hits; return sh > 0 ? 1 - std::pow(1 - u, pw) : std::pow(u, pw); };   // SHAPE: right, they speed up; left, they slow down
    float was = -1; for (int i = 0; i < hits; i++) { const float a = at(i) * gap, room = at(i + 1) * gap - a; if (i && a - was < 0.012f) continue; was = a;   // (closer than this, they'd be a buzz)
      Event r = ev; const float k = (float)i / (hits - 1); r.vel = std::max(0.02f, ev.vel * (sw >= 0 ? 1 - 0.85f * sw * (1 - k) : 1 + 0.85f * sw * k)); r.len = std::max(0.01f, ev.len > 0 ? std::min(ev.len, room * 0.75f) : room * 0.75f); r.period = room;
      if (cl && i) r.note = std::max(0.f, std::min(127.f, ev.note + midiOf(d0 + i * cl, root(), scale()) - m0));
      if (i) push(now + a, r, step <= 0); else emit(0, r); } }
  void render(int a, int b) override {
    if (nq) for (int i = a; i < b; i++) { const double now = t + i / sr; for (int k = 0; k < nq; ) { if (q[k].t <= now) { const Event ev = q[k].ev; q[k] = q[--nq]; eng->pos = i; emit(0, ev); } else k++; } }
    disp[0].store((float)nh); disp[1].store((float)(hist & 0x3fff)); disp[2].store((float)(hrat & 0x3fff));
  }
};
static Reg rTools(new ModuleDef{"tools", "TRIG TOOLS", Cat::Trig, {{"NOTES IN", PType::Trig}}, {{"NOTES OUT", PType::Trig}},
  {pct("chance", "CHANCE", 1), ST("div", "DIVIDE", 1, 16, 1), ST("rep", "REPEATS", 0, 8, 0), T("gap", "REP GAP", 0.03f, 1, 0.12f), pct("fall", "REP FALL", 0.3f),
   ST("steps", "SHIFT", -7, 7, 0), ST("oct", "OCTAVE", -3, 3, 0), OP("quant", "QUANTISE", {"OFF", "ON"}, 0),
   pct("rat", "RATCHET", 0), ST("hits", "HITS", 2, 8, 3), pct("vary", "VARY", 0), pr("shape", "SHAPE", -1, 1, 0), ST("climb", "CLIMB", -4, 4, 0), pr("swell", "SWELL", -1, 1, 0)}, 4, 88, false, [] { return new Tools(); }});

// ---------------- TRACKER: notes typed in step by step ----------------
static const int TRK_DIV[3] = {1, 2, 4};
struct Tracker : Module {
  enum { SYNC, BPM, DIV, LEN, ESTEP, REC, VEL, CHANCE, DEL, CLEAR, W1 };   // W1..W4: each column's RANDOM NOTE, as it once was (sessions from before are moved onto their notes when loaded)
  static int wi(int row, int col) { return si(row, col + COLS); }   // each note's own RANDOM NOTE: in the unused columns 5 to 8 (-1: none)
  static constexpr int COLS = 4;   // always four columns
  int cols() const { return COLS; }
  int pos = -1; double next = -1; ClockIn2 ck; long odd = 0; int iSwing = -1;   // odd: SWING's long and short, turn about
  // LIVE RECORD: notes go in where they're played, on the nearest step, round and round until it's switched off. It waits for the first note; an
  // empty tracker (or one that was OFF) waits at the top, and that note is its step 1
  int iLive = -1; bool live = false, hold = false, wasOff = false, going = false, direct = false; double stepT = -1; float stepPer = 0; long count = 0;
  bool skip[SEQ_MAX][COLS] = {}; long put[SEQ_MAX][COLS];   // skip: just played by hand, a little early, so not again when its step comes; put: when it was written
  int iShift = -1, iFollow = -1, iHome = -1, iHomeSc = -1; struct Held { int row, col, key; float note; double at; }; Held hd[16]; int nh = 0;   // keys being held as they're recorded
  void prepare() override { iSwing = pi("swing"); iLive = pi("live"); iShift = pi("shift"); iFollow = pi("fkey"); iHome = pi("home"); iHomeSc = pi("homesc"); }
  bool inKey() const override { return iFollow >= 0 && e[iFollow] > 0.5f; }
  // a note as it's played: FOLLOW KEY moves it from the key it was written in to the one now, the nearest way (and, if the scale's another, onto that scale, unless it was off its own); then TRANSPOSE
  int keyMove() const { if (!inKey()) return 0; const int d = ((root() - (int)e[iHome]) % 12 + 12) % 12; return d > 6 ? d - 12 : d; }
  float played(float n) const { float s = n;
    if (inKey()) { const int h = (int)e[iHome], hs = std::max(0, std::min((int)scales().size() - 1, (int)e[iHomeSc])); s += keyMove(); if (scale() != hs && std::fabs(midiOf(nearDeg(n, h, hs), h, hs) - n) < 0.01f) s = midiOf(nearDeg(s, root(), scale()), root(), scale()); }
    s += std::round(e[iShift]); while (s > 127) s -= 12; while (s < 0) s += 12; return s; }
  float written(float n) const { float s = n - keyMove() - std::round(e[iShift]); while (s > 127) s -= 12; while (s < 0) s += 12; return s; }   // the other way, for recording: it plays back as it was played
  static float lenOf(double steps, int most) { return steps < 0.375 ? 0.25f : steps < 0.75 ? 0.5f : (float)std::max(1, std::min(most, (int)std::lround(steps))); }
  void heldKeys() {   // LIVE RECORD: a key let go gives its note its length
    if (!nh) return; const double now = t;
    for (int k = 0; k < nh;) { bool down = false, tells = false; for (auto& c : eng->cables) if (c.to == id && c.toPort == 1) if (Module* s = eng->byId(c.from)) if (s->tellsKeys) { tells = true; if (s->keyHeld(hd[k].key)) down = true; }
      if (live && down && now - hd[k].at < 600) { k++; continue; }
      const Held h = hd[k]; hd[k] = hd[--nh]; if (tells && stepPer > 0 && seq[si(h.row, h.col)].load() == h.note) { lenAt(h.row, h.col).store(lenOf((now - h.at) / stepPer, len())); seqVer.fetch_add(1); } } }
  Tracker() { allocSeq(); seqLen.reset(new std::atomic<float>[SEQ_MAX * LEN_COLS]); for (int i = 0; i < SEQ_MAX * LEN_COLS; i++) seqLen[i].store(0); for (auto& r : put) for (long& v : r) v = -99; }
  bool empty() const { for (int r = 0; r < len(); r++) for (int c = 0; c < COLS; c++) if (seq[si(r, c)].load(std::memory_order_relaxed) >= 0) return false; return true; }
  void liveState() {   // once a block: switched on or off?
    bool on = p[iLive].load(std::memory_order_relaxed) > 0.5f;
    if (on && p[REC].load(std::memory_order_relaxed) > 0.5f) { p[live ? iLive : (int)REC].store(0); on = !live; }   // one kind of recording at a time: the one just switched on
    if (on && !live) { live = true; going = false; wasOff = mute.load(); hold = wasOff || empty(); if (wasOff) mute.store(false); if (hold) { pos = -1; next = -1; odd = 0; } }
    else if (!on && live) { live = false; if (hold) { hold = false; next = -1; if (wasOff) mute.store(true); } }   // (nothing came: as it was)
    if (live && mute.load(std::memory_order_relaxed)) { live = hold = false; p[iLive].store(0); }   // switched OFF: that's the end of the recording
    if (live) {   // does what plays into it play the same voice as well? Then it needn't pass the notes on
      direct = false; for (auto& a : eng->cables) if (a.to == id && a.toPort == 1) for (auto& b : eng->cables) if (b.from == a.from && b.to != id && b.type == PType::Trig) for (auto& c : eng->cables) if (c.from == id && c.to == b.to && c.type == PType::Trig) direct = true; }
    disp[5].store(!live ? 0.f : going ? 2.f : 1.f); }
  void liveNote(const Event& ev) {
    const double now = t + eng->pos / sr; const int n = len(); going = true; int row;
    if (hold) { hold = false; odd = 0; pos = -1; next = -1; row = 0;   // its first note: step 1, now
      if (clockedIn.load() && ck.last >= 0 && ck.cp > 0 && now - ck.last < ck.cp * 0.5) { pos = 0; stepT = ck.last; stepPer = ck.cp; count++; } }   // (following a clock: the beat it's nearest to, the last one or the next)
    else row = pos < 0 ? 0 : stepPer > 0 && now - stepT > stepPer * 0.5 ? (pos + 1) % n : pos;
    const int cc = std::max(0, std::min(cursorCol.load(), COLS - 1)); int col = -1; auto fresh = [&](int c) { return count - put[row][c] <= 1; }; auto at = [&](int c) { return seq[si(row, c)].load(std::memory_order_relaxed); }; const float w = written(ev.note);
    for (int c = 0; c < COLS; c++) if (fresh(c) && at(c) == w) col = c;   // the same note twice in a step: once
    if (col < 0 && !fresh(cc)) col = cc;   // the cursor's column (over what was there); the rest of a chord goes into the others
    for (int k = 1; k < COLS && col < 0; k++) if (at((cc + k) % COLS) < 0) col = (cc + k) % COLS;
    for (int k = 1; k < COLS && col < 0; k++) if (!fresh((cc + k) % COLS)) col = (cc + k) % COLS;
    if (col >= 0) { seq[si(row, col)].store(w); lenAt(row, col).store(ev.len > 0 && stepPer > 0 ? lenOf(ev.len / stepPer, n) : 0.f); for (int k = 0; k < nh;) if (hd[k].row == row && hd[k].col == col) hd[k] = hd[--nh]; else k++; if (nh < 16 && ev.len <= 0) hd[nh++] = {row, col, (int)std::lround(ev.note), w, now};
      seq[si(row, col) + 1].store(std::max(0.01f, std::min(1.f, std::round(ev.vel * 100) / 100))); put[row][col] = count; if (row != pos) skip[row][col] = true;
      disp[2].store((float)row); disp[3].store(ev.note); disp[4].store(disp[4].load() + 1); seqVer.fetch_add(1); }
    if (!direct) { Event o = ev; o.period = stepPer; emit(0, o); emit(2 + std::max(0, col), o); } }   // heard as it's played
  int len() const { return std::max(1, std::min(SEQ_MAX, (int)e[LEN])); }
  void step() {
    const bool clk = clockedIn.load(); const float per = clk && ck.cp > 0 ? ck.cp : 60.f / (e[SYNC] > 0.5f ? eng->tempo.bpm.load(std::memory_order_relaxed) : e[BPM]) / TRK_DIV[(int)e[DIV]];
    const float ppb = clk ? ck.ppb : (float)TRK_DIV[(int)e[DIV]];
    pos = (pos + 1) % len(); count++; stepT = t + eng->pos / sr; if (clk) stepPer = per;
    Event p; p.note = note(4, 0); p.vel = e[VEL]; p.period = per; p.ppb = ppb; emit(1, p);
    for (int c = 0; c < cols(); c++) {   // every column's note on this step, together
      const float nt = seq[si(pos, c)].load(std::memory_order_relaxed); if (skip[pos][c]) { skip[pos][c] = false; continue; }
      if (nt >= 0 && rng.uni() < e[CHANCE]) { Event ev; ev.note = played(wander(nt, pos, c));
        if (const float L = lenAt(pos, c).load(std::memory_order_relaxed); L > 0) { const int n = len(); int to = 1; while (to < n && seq[si((pos + to) % n, c)].load(std::memory_order_relaxed) < 0) to++; ev.len = std::max(0.01f, std::min(L, (float)to) * per); }   // its own length, or up to the next note in its column
        ev.vel = std::max(0.01f, std::min(1.f, seq[si(pos, c) + 1].load(std::memory_order_relaxed))); /* each note at its own velocity */ ev.period = per; ev.ppb = ppb; disp[8 + c].store(ev.note); disp[13].store(ev.vel); disp[12].store(disp[12].load() + 1);   /* what each column last played */
        emit(0, ev); emit(2 + c, ev); } }   // TRIG has every column; outputs 1 to 4 one each (CHANCE rolled once, for both)
  }
  // RANDOM NOTE: up to N steps of the scale either side of the note entered, each equally likely. Worked out from the
  // note itself every time (so it can never drift), and at the very top or bottom of the range it goes the other way
  float wander(float nt, int row, int c) {
    const int n = std::max(0, std::min(7, (int)std::lround(seq[wi(row, c)].load(std::memory_order_relaxed)))); if (n == 0) return nt;
    return inKey() ? wanderNote(nt, n, (int)e[iHome], std::max(0, std::min((int)scales().size() - 1, (int)e[iHomeSc])), rng.next()) : wanderNote(nt, n, root(), scale(), rng.next());
  }
  void blockStart(int) override { clockedIn.store(patched(0)); liveState(); heldKeys(); int c = cursor.load(); if (c >= len()) cursor.store(len() - 1); if (cursorCol.load() >= cols()) cursorCol.store(cols() - 1); }
  void trig(int port, const Event& ev) override {
    if (port == 0) { ck.tick(t + eng->pos / sr, ev); if (!mute.load(std::memory_order_relaxed) && !hold) step(); return; }
    if (port == 2) { pos = -1; return; }   // RESET: from the top
    if (live) { if (ev.vel > 0) liveNote(ev); return; }
    if (e[REC] < 0.5f) return;   // NOTES IN (when STEP RECORD is on): write at the cursor, then move on by ADVANCE
    const int c = std::min(cursor.load(), len() - 1), cc = std::min(cursorCol.load(), cols() - 1);
    seq[si(c, cc)].store(written(ev.note)); seq[si(c, cc) + 1].store(std::round(ev.vel * 100) / 100); lenAt(c, cc).store(newLen.load());
    disp[2].store((float)c); disp[3].store(ev.note); disp[4].store(disp[4].load() + 1);
    cursor.store((c + (int)e[ESTEP]) % len()); seqVer.fetch_add(1);
  }
  void action(const std::string& k) override {
    const int c = std::min(cursor.load(), len() - 1);
    if (k == "del") { const int cc = std::min(cursorCol.load(), cols() - 1); seq[si(c, cc)].store(-1); seq[wi(c, cc)].store(-1); lenAt(c, cc).store(0); seqVer.fetch_add(1); }
    else if (k == "ins" || k == "delrow") {   // RETURN: a blank note in at the cursor, it and those below in its column moving down one; BACKSPACE: the note at the cursor out, those below in its column moving up (the other columns stay put)
      const int cc = std::min(cursorCol.load(), cols() - 1);
      if (k == "ins") { for (int r = SEQ_MAX - 1; r > c; r--) lenAt(r, cc).store(lenAt(r - 1, cc).load()); lenAt(c, cc).store(0); } else { for (int r = c; r < SEQ_MAX - 1; r++) lenAt(r, cc).store(lenAt(r + 1, cc).load()); lenAt(SEQ_MAX - 1, cc).store(0); }
      for (int col : {cc, cc + COLS}) {   // the column's notes, and their RANDOM NOTE with them
        auto mv = [&](int to, int from) { seq[si(to, col)].store(seq[si(from, col)].load()); seq[si(to, col) + 1].store(seq[si(from, col) + 1].load()); };
        auto blank = [&](int r) { seq[si(r, col)].store(-1); seq[si(r, col) + 1].store(0.8f); };
        if (k == "ins") { for (int r = SEQ_MAX - 1; r > c; r--) mv(r, r - 1); blank(c); }
        else { for (int r = c; r < SEQ_MAX - 1; r++) mv(r, r + 1); blank(SEQ_MAX - 1); } }
      seqVer.fetch_add(1); }
    else if (k == "clear") { for (int i = 0; i < SEQ_MAX * SEQ_COLS; i++) seq[i * 2].store(-1); for (int i = 0; i < SEQ_MAX * LEN_COLS; i++) seqLen[i].store(0); cursor.store(0); cursorCol.store(0); seqVer.fetch_add(1); }
  }
  void render(int a, int b) override {
    if (mute.load(std::memory_order_relaxed)) { pos = -1; next = -1; odd = 0; }   // the footer's ON/OFF starts and stops it
    else if (!clockedIn.load() && !hold) {
      const double per = 60.0 / (e[SYNC] > 0.5f ? eng->tempo.bpm.load(std::memory_order_relaxed) : e[BPM]) / TRK_DIV[(int)e[DIV]];
      for (int i = a; i < b; i++) { const double now = t + i / sr; if (next < 0 || now - next > 1) next = now; while (now >= next) { eng->pos = i; const double gap = per * (1 + (odd++ % 2 == 0 ? 0.5 : -0.5) * e[iSwing]); step(); stepPer = (float)gap; next += gap; } }
    }
    disp[0].store((float)pos); disp[1].store((float)TRK_DIV[(int)e[DIV]]);
  }
};
// TRACKER and SIXTEEN: one step at a time, with a knob or two. STEP picks it; the rest show what that step has, and change it. (The screen does it all: see
// Ui::editPull and editPut. What a module keeps for them means nothing by itself)
static ParamDef edP(const char* k, const char* l, float a, float b, float d) { ParamDef q = noMod(stepper(ST(k, l, a, b, d))); return q; }
static ParamDef edOn() { ParamDef q = noMod(OP("eon", "STEP ON", {"OFF", "ON"}, 0)); return q; }
static Reg rTracker(new ModuleDef{"tracker", "TRACKER", Cat::Trig, {{"CLOCK", PType::Trig}, {"NOTES IN", PType::Trig}, {"RESET", PType::Trig}},
  {{"TRIG", PType::Trig}, {"PULSE", PType::Trig}, {"CHN 1", PType::Trig}, {"CHN 2", PType::Trig}, {"CHN 3", PType::Trig}, {"CHN 4", PType::Trig}},
  {only(tog(OP("sync", "TEMPO", {"OWN", "SHARED"}, 1)), "free"), only(fmt([] { auto q = ST("bpm", "BPM", 20, 240, 90); q.step = 0.1f; return q; }(), [](float v) { return bpmText(v); }), "own"),
   only(OP("div", "EVERY", {"1/4", "1/8", "1/16"}, 1), "free"), ST("len", "STEPS", 1, 128, 16), noMod(ST("estep", "STEP JUMP", 0, 8, 1)), OP("rec", "STEP RECORD", {"OFF", "ON"}, 0), only(pct("vel", "VELOCITY", 1), "never"), pct("chance", "CHANCE", 1),   /* (VELOCITY: each note has its own now; this only sets PULSE's) */
   ACT("del", "CLEAR STEP"), ACT("clear", "CLEAR ALL"),
   only(ST("w1", "RANDOM 1", 0, 7, 0), "never"), only(ST("w2", "RANDOM 2", 0, 7, 0), "never"), only(ST("w3", "RANDOM 3", 0, 7, 0), "never"), only(ST("w4", "RANDOM 4", 0, 7, 0), "never"), only(OP("cellvel", "NOTE VEL", {"OLD", "YES"}, 1), "never"),
   only(ACT("ins", "INSERT STEP"), "touch"), only(ACT("delrow", "REMOVE STEP"), "touch"), only(pct("swing", "SWING", 0), "free"), OP("live", "LIVE RECORD", {"OFF", "ON"}, 0),
   edP("estp", "STEP", 1, 128, 1), edP("ecol", "COLUMN", 1, 4, 1), edP("enote", "NOTE", 0, 127, 60), edP("evel", "VELOCITY", 1, 99, 80), edOn(), edP("elen", "LENGTH", 0, 130, 0),
   ST("shift", "TRANSPOSE", -24, 24, 0), tog(OP("fkey", "FOLLOW KEY", {"OFF", "ON"}, 0)), only(OP("home", "WRITTEN IN", {KEY_NAMES[0], KEY_NAMES[1], KEY_NAMES[2], KEY_NAMES[3], KEY_NAMES[4], KEY_NAMES[5], KEY_NAMES[6], KEY_NAMES[7], KEY_NAMES[8], KEY_NAMES[9], KEY_NAMES[10], KEY_NAMES[11]}, 0), "fkey"), only(ST("homesc", "SCALE", 0, 63, 0), "never")},   /* (TOUCH CONTROLS: RETURN and BACKSPACE as buttons; at the end, so the others keep their places) */
  85, 98, false, [] { return new Tracker(); }});   /* (its velocities as little bars: as narrow as it was) */

// ---------------- SIXTEEN: 64 steps in four pages of 16, made for a controller with 16 push knobs (each knob a step on the page
// it's on). A step is on or off, has a note (a step of the scale, up to RANGE octaves from OCTAVE up) and a length (in steps; 0: the voice
// decides). Its steps are kept as the Tracker's are: column 1 [scale step, length], column 2 [1 when on] ----------------
static const char* SIX_DIRS[4] = {"FORWARD", "BACKWARD", "BOUNCE", "RANDOM"};
struct Sixteen : Module {
  enum { SYNC, BPM, DIV, STEPS, DIR, CHANCE, VEL, OCT, RANGE, PAGE, FOLLOW, LEARN, CLEAR };
  static constexpr int N = 64;
  int pos = -1, way = 1; double next = -1; ClockIn2 ck; long odd = 0; int iSwing = -1;
  void prepare() override { iSwing = pi("swing"); }
  Sixteen() { allocSeq(); for (int i = 0; i < N; i++) seq[si(i, 0) + 1].store(0); }   // lengths start at 0 (the voice decides); a new one starts blank, every step off
  int len() const { return std::max(1, std::min(N, (int)std::lround(e[STEPS]))); }
  float part(int st, int col) const { const float v = seq[si(st, col)].load(std::memory_order_relaxed); return v < 0 ? 1.f : std::min(1.f, v / 100); }   // a step's own VELOCITY (column 2) and CHANCE (3), in percent of the whole's (-1: all of it)
  void step() {
    const bool clk = clockedIn.load(); const float per = clk && ck.cp > 0 ? ck.cp : 60.f / (e[SYNC] > 0.5f ? eng->tempo.bpm.load(std::memory_order_relaxed) : e[BPM]) / TRK_DIV[(int)e[DIV]];
    const float ppb = clk ? ck.ppb : (float)TRK_DIV[(int)e[DIV]]; const int n = len(), dir = (int)e[DIR];
    if (pos < 0 || pos >= n) pos = dir == 1 ? n : -1;
    if (dir == 0) pos = (pos + 1) % n; else if (dir == 1) pos = (pos - 1 + n) % n;
    else if (dir == 2) { if (n == 1) pos = 0; else { if (pos + way < 0 || pos + way >= n) way = -way; pos += way; } }
    else pos = (int)(rng.next() % (unsigned)n);
    disp[0].store((float)pos);
    if (seq[si(pos, 1)].load(std::memory_order_relaxed) < 0.5f || rng.uni() >= e[CHANCE] * part(pos, 3)) return;
    const int nsc = (int)scales()[scale()].steps.size(); const int deg = std::max(0, std::min((int)e[RANGE] * nsc, (int)std::lround(seq[si(pos, 0)].load(std::memory_order_relaxed))));   // (RANGE: how many octaves up from OCTAVE)
    const float L = seq[si(pos, 0) + 1].load(std::memory_order_relaxed);
    Event ev; ev.note = note((int)e[OCT], deg); ev.acc = seq[si(pos, 1) + 1].load(std::memory_order_relaxed) >= 1.5f; ev.vel = ev.acc ? 1.f : e[VEL] * part(pos, 2); ev.period = per; ev.ppb = ppb; ev.len = L >= 1 ? L * per : 0; emit(0, ev);   // ACCENT: at full velocity
    disp[1].store(disp[1].load() + 1); disp[2].store((float)pos);   // (what played, for the screen to light)
  }
  void blockStart(int) override { clockedIn.store(patched(0)); }
  void trig(int port, const Event& ev) override { if (port == 0) { ck.tick(t + eng->pos / sr, ev); if (!mute.load(std::memory_order_relaxed)) step(); } else if (port == 1) { pos = -1; way = 1; } }   // RESET: from the top
  void action(const std::string& k) override { if (k == "clear") { for (int i = 0; i < N; i++) { seq[si(i, 0)].store(-1); seq[si(i, 0) + 1].store(0); seq[si(i, 1)].store(-1); seq[si(i, 1) + 1].store(0.8f); seq[si(i, 2)].store(-1); seq[si(i, 3)].store(-1); } seqVer.fetch_add(1); } }
  void render(int a, int b) override {
    if (mute.load(std::memory_order_relaxed)) { pos = -1; next = -1; odd = 0; }
    else if (!clockedIn.load()) {
      const double per = 60.0 / (e[SYNC] > 0.5f ? eng->tempo.bpm.load(std::memory_order_relaxed) : e[BPM]) / TRK_DIV[(int)e[DIV]];
      for (int i = a; i < b; i++) { const double now = t + i / sr; if (next < 0 || now - next > 1) next = now; while (now >= next) { eng->pos = i; step(); next += per * (1 + (odd++ % 2 == 0 ? 0.5 : -0.5) * e[iSwing]); } }
    }
    if (pos < 0) disp[0].store(-1);
  }
};
static Reg rSixteen(new ModuleDef{"sixteen", "SIXTEEN", Cat::Trig, {{"CLOCK", PType::Trig}, {"RESET", PType::Trig}}, {{"TRIG", PType::Trig}},
  {only(tog(OP("sync", "TEMPO", {"OWN", "SHARED"}, 1)), "free"), only(fmt([] { auto q = ST("bpm", "BPM", 20, 240, 90); q.step = 0.1f; return q; }(), [](float v) { return bpmText(v); }), "own"),
   only(OP("div", "EVERY", {"1/4", "1/8", "1/16"}, 1), "free"), ST("steps", "STEPS", 1, 64, 16), OP("dir", "DIRECTION", {SIX_DIRS[0], SIX_DIRS[1], SIX_DIRS[2], SIX_DIRS[3]}, 0),
   pct("chance", "CHANCE", 1), pct("vel", "VELOCITY", 0.8f), OCTP("oct", 1, 7, 3), fmt(ST("range", "RANGE", 1, 4, 2), [](float v) { return std::to_string((int)std::lround(v)) + " OCT"; })   /* (short: it sits between - and +) */, noMod(ST("page", "PAGE", 1, 4, 1)), OP("follow", "FOLLOW", {"OFF", "ON"}, 1),
   ACT("learn", "LEARN 64 STEPS"), ACT("clear", "CLEAR ALL"),
   // the learned controller (LEARN 64 STEPS): its channel, the first knob's CC and how it sends turns, the first push (a note or a CC)
   only(ST("mch", "MIDI CH", -1, 15, -1), "never"), only(ST("tcc", "TURN CC", -1, 127, -1), "never"), only(ST("tmode", "TURN MODE", 0, 4, 0), "never"),
   only(ST("pkind", "PUSH KIND", 0, 1, 0), "never"), only(ST("pnum", "PUSH NUM", -1, 127, -1), "never"), only(pct("swing", "SWING", 0), "free"),
   edP("estp", "STEP", 1, 64, 1), edP("enote", "NOTE", 0, 48, 0), edP("elen", "LENGTH", 0, 16, 0), edOn(), edP("evel", "STEP VEL", 1, 100, 100), edP("echn", "STEP CHANCE", 0, 100, 100)},
  54, 80, false, [] { return new Sixteen(); }});   // (the display: 54 high; 80 wide)
}  // namespace tb

namespace tb {

// ---------------- TOMBOLA: a slowly turning drum with note-balls bouncing inside; a ball plays its note when it hits a wall ----------------
struct Tombola : Module {
  // notes come in only through ADD (another sequencer, say a NOTE GRID); each becomes a ball in the turning drum
  enum { VEL, CHANCE, SPIN, SPEED, BOUNCE, DISSOLVE, MAXB, SIDES, WALLS, FREEZE, CLEAR };
  static constexpr int MAXN = 12; static constexpr float RB = 0.07f, G = 3.2f;
  struct Ball { float x, y, vx, vy, age, cool, flash; float midi; };
  Ball b[MAXN]; int n = 0; float ang = 0; int seen = 0;
  Tombola() { allocEv(); }
  // its balls' notes are kept in ev (saved as the session's "notes"), so a session opens with the same notes in the drum
  void keepBalls() {
    const int v = seqVer.load(); if (v & 1) return;   // the screen is writing them in
    if (v != seen) { seen = v; const int m = std::min(MAXN, evN.load()); n = 0; for (int i = 0; i < m; i++) { const float midi = ev[i * 4].load(); if (midi >= 0 && midi < 128) addBall(midi); } return; }
    for (int i = 0; i < n; i++) if (ev[i * 4].load(std::memory_order_relaxed) != b[i].midi) { ev[i * 4].store(b[i].midi); ev[i * 4 + 1].store(0); ev[i * 4 + 2].store(0); ev[i * 4 + 3].store(0); }
    if (evN.load(std::memory_order_relaxed) != n) evN.store(n);
  }
  void addBall(float midi) {
    if (n >= std::min(MAXN, (int)e[MAXB])) { for (int i = 1; i < n; i++) b[i - 1] = b[i]; n--; }   // full: the oldest makes room
    Ball& q = b[n++]; q.x = rng.range(-0.3f, 0.3f); q.y = rng.range(-0.5f, -0.1f); q.vx = rng.range(-0.6f, 0.6f); q.vy = 0; q.age = 0; q.cool = 0.3f; q.flash = 0; q.midi = midi;
  }
  // DISSOLVE: off at the left; further right, balls last less time (down to about a second and a half), and get quieter as they go
  float life() const { const float d = e[DISSOLVE]; return d < 0.01f ? 0.f : 1.5f + 150 * std::pow(1 - d, 3.f); }
  float fadeOf(const Ball& q) const { const float L = life(); return L > 0 ? clampf(1 - q.age / L, 0, 1) : 1; }
  void shake() { for (int i = 0; i < n; i++) { b[i].vx += rng.range(-2.5f, 2.5f); b[i].vy += rng.range(-3.5f, -1); } }
  void trig(int port, const Event& ev) override { if (port == 0) addBall(ev.note); else if (port == 1) shake(); }   // ADD: a note comes in. SHAKE: each pulse shakes the drum
  void action(const std::string& k) override { if (k == "shake") shake(); else if (k == "clear") n = 0; }
  void play(Ball& q, float vn) { if (q.cool > 0) return; q.cool = 0.12f; q.flash = 0.15f;   // (CHANCE is applied as every sequencer's is)
    Event ev; ev.note = q.midi; ev.vel = clampf(vn / 2.5f, 0.15f, 1) * e[VEL] * fadeOf(q); if (ev.vel > 0.02f) emit(0, ev); }
  void render(int a, int bEnd) override {
    keepBalls();
    const float dt = (bEnd - a) / sr, bt = dt * e[SPEED]; eng->pos = a;   // SPEED: the balls in slow (or quick) motion
    const int S = (int)e[SIDES], wm = (int)e[WALLS]; const float w = (e[FREEZE] > 0.5f ? 0.f : e[SPIN]) * TAU, ap = std::cos(PI / S), rest = 0.35f + e[BOUNCE] * 0.6f, L = life();
    ang += w * dt; ang = std::fmod(ang, TAU); if (ang < 0) ang += TAU;
    const float wb = w * dt / std::max(1e-6f, bt);   // the walls' speed as the balls feel it
    for (int i = 0; i < n; i++) {
      Ball& q = b[i]; q.vy += G * bt; q.x += q.vx * bt; q.y += q.vy * bt; q.age += dt; q.cool -= dt; q.flash = std::max(0.f, q.flash - dt);
      for (int s = 0; s < S; s++) {   // each wall: push back inside, bounce off it, and get carried along a little by its turning
        const float na = ang + (s + 0.5f) * TAU / S, nx = std::cos(na), ny = std::sin(na), d = q.x * nx + q.y * ny;
        if (d <= ap - RB) continue;
        q.x -= (d - (ap - RB)) * nx; q.y -= (d - (ap - RB)) * ny;
        const float wx = -wb * q.y, wy = wb * q.x, rvx = q.vx - wx, rvy = q.vy - wy, vn = rvx * nx + rvy * ny;
        if (vn <= 0) continue;
        const float tx = rvx - vn * nx, ty = rvy - vn * ny;
        q.vx = wx + tx * 0.8f - rest * vn * nx; q.vy = wy + ty * 0.8f - rest * vn * ny;
        const bool sounds = wm == 0 || (wm == 1 && s % 2 == 0) || (wm == 2 && s == 0);   // WALLS: which walls play
        if (vn > 0.35f && sounds) play(q, vn);
      }
    }
    for (int i = 0; i < n; i++) for (int j = i + 1; j < n; j++) {   // balls knock each other, and both sound when they knock hard
      const float dx = b[j].x - b[i].x, dy = b[j].y - b[i].y, d2 = dx * dx + dy * dy; if (d2 >= 4 * RB * RB || d2 < 1e-8f) continue;
      const float d = std::sqrt(d2), nx = dx / d, ny = dy / d, over = 2 * RB - d; b[i].x -= nx * over / 2; b[i].y -= ny * over / 2; b[j].x += nx * over / 2; b[j].y += ny * over / 2;
      const float vn = (b[j].vx - b[i].vx) * nx + (b[j].vy - b[i].vy) * ny;
      if (vn < 0) { b[i].vx += vn * nx; b[i].vy += vn * ny; b[j].vx -= vn * nx; b[j].vy -= vn * ny; if (-vn > 0.6f && wm == 0) { play(b[i], -vn); play(b[j], -vn); } } }
    if (L > 0) for (int i = 0; i < n; ) { if (b[i].age > L) { for (int k = i + 1; k < n; k++) b[k - 1] = b[k]; n--; } else i++; }   // DISSOLVE: gone
    while (n > std::max(1, (int)e[MAXB])) { for (int k = 1; k < n; k++) b[k - 1] = b[k]; n--; }
    disp[0].store(ang); disp[1].store((float)S); disp[2].store((float)n); disp[51].store((float)wm);
    for (int i = 0; i < n; i++) { disp[3 + i * 4].store(b[i].x); disp[4 + i * 4].store(b[i].y); disp[5 + i * 4].store(fadeOf(b[i]) * e[VEL]); disp[6 + i * 4].store(b[i].flash); }
  }
};
static Reg rTombola(new ModuleDef{"tombola", "TOMBOLA", Cat::Trig, {{"ADD", PType::Trig}, {"SHAKE", PType::Trig}}, {{"TRIG", PType::Trig}},
  {pct("vel", "VELOCITY", 1), pct("chance", "CHANCE", 1),
   fmt(pr("spin", "SPIN", -1.5f, 1.5f, 0.08f), [](float v) { if (std::fabs(v) < 0.005f) return std::string("STOPPED"); char t[16]; std::snprintf(t, 16, "%s%.2f REV/S", v < 0 ? "<" : "", std::fabs(v)); return std::string(t); }),
   fmt(prExp("speed", "SPEED", 0.1f, 2, 1), [](float v) { char t[16]; std::snprintf(t, 16, "%.2fX", v); return std::string(t); }),
   pct("bounce", "BOUNCE", 0.6f), fmt(pct("dslv", "DISSOLVE", 0), [](float v) { return v < 0.01f ? std::string("OFF") : std::to_string((int)std::lround(v * 100)) + "%"; }),
   ST("maxb", "BALLS", 1, 12, 8), ST("sides", "SIDES", 3, 8, 6), OP("walls", "WALLS", {"ALL PLAY", "EVERY 2ND", "ONE WALL"}, 0), OP("freeze", "FREEZE", {"OFF", "ON"}, 0), ACT("clear", "CLEAR NOTES")}, 40, 68, false, [] { return new Tombola(); }});

// ---------------- NOTE LOOPER: records the notes that come in (from MIDI IN or any sequencer) and plays them round ----------------
// Notes are kept in beats: of a clock patched into CLOCK, or of the session's tempo (TEMPO SHARED), or of its own BPM.
// So patching in a clock or changing the BPM changes how fast it plays, and the notes keep their places in the bar:
// record at 90, play at 45 for half speed; record more at 45, play at 22 for half again.
// The first take sets the loop (when RECORD goes off); after that, recording overdubs a new layer. START and LENGTH
// choose which part of what's recorded plays round.
struct NoteLooper : Module {
  enum { REC, THRU, START, LEN, DIR, SYNC, BPM, TRANS, QUANT, VEL, CHANCE, UNDO, RRHY, RORD, URAND, CLEAR, DRIFT };
  static constexpr int SNAPS = 8;   // RANDOM RHYTHM / RANDOM ORDER: what it was, for UNDO RANDOM (the last 8)
  std::vector<float> snap[SNAPS]; int snapN[SNAPS] = {}; int snaps = 0, snapTop = 0;
  struct Late { float note, vel; double left; }; Late late[64]; int nLate = 0;   // DRIFT: notes held back a moment
  double pos = 0, recPos = 0; bool firstTake = false, wasRec = false, fwd = true; int layer = 0; double last = -1; float cp = 0, ppb = 1;
  NoteLooper() { allocEv(); for (auto& v : snap) v.assign((size_t)EV_MAX * 4, 0.f); }
  bool clocked() const { return clockedIn.load(std::memory_order_relaxed) && cp > 0; }
  double beatSecs() const { return clocked() ? cp * ppb : 60.0 / std::max(10.f, e[SYNC] > 0.5f ? eng->tempo.bpm.load(std::memory_order_relaxed) : e[BPM]); }
  int count() const { return evN.load(std::memory_order_relaxed); }
  void add(double t, float note, float vel) { const int n = count(); if (n >= EV_MAX) return;
    ev[n * 4].store((float)t); ev[n * 4 + 1].store(note); ev[n * 4 + 2].store(vel); ev[n * 4 + 3].store((float)layer); evN.store(n + 1); }
  void blockStart(int) override { clockedIn.store(patched(1)); }
  void trig(int port, const Event& in) override {
    const double now = t + eng->pos / sr;
    if (port == 1) { if (in.period > 0) cp = in.period; else if (last >= 0) { const float p0 = (float)(now - last); if (p0 > 0.01f && p0 < 8) cp = cp > 0 ? cp * 0.6f + p0 * 0.4f : p0; }
      last = now; ppb = in.ppb > 0 ? in.ppb : (ppb > 0 ? ppb : 1); return; }
    if (port == 2) { p[REC].store(p[REC].load() > 0.5f ? 0.f : 1.f); return; }   // REC in: each trigger starts or stops recording
    if (port != 0) return;
    if (e[THRU] > 0.5f) emit(0, in);   // THRU: you hear what comes in
    if (e[REC] < 0.5f) return;
    double tt = firstTake ? recPos : pos;
    if (e[QUANT] > 0.5f) { static const double G[4] = {0, 0.25, 0.5, 1}; const double g = G[(int)e[QUANT] & 3]; tt = std::round(tt / g) * g;
      if (!firstTake && tt >= e[START] + e[LEN]) tt -= e[LEN]; }
    add(tt, in.note, in.vel);
  }
  void action(const std::string& k) override {
    const int n = count(); const double S = e[START], L = e[LEN];
    if (k == "clear") { evN.store(0); layer = 0; firstTake = false; pos = 0; p[START].store(0); }
    else if (k == "undo") { int top = -1; for (int i = 0; i < n; i++) top = std::max(top, (int)ev[i * 4 + 3].load()); int w = 0;   // the last layer goes
      for (int i = 0; i < n; i++) if ((int)ev[i * 4 + 3].load() != top) { for (int c = 0; c < 4; c++) ev[w * 4 + c].store(ev[i * 4 + c].load()); w++; } evN.store(w); layer = std::max(0, top); }
    else if (k == "rrhythm" || k == "rorder") shuffle(k == "rrhythm", S, L);
    else if (k == "urand") { if (snaps == 0) return; snapTop = (snapTop + SNAPS - 1) % SNAPS; snaps--; const int m = snapN[snapTop];
      for (int i = 0; i < m * 4; i++) ev[i].store(snap[snapTop][i]); evN.store(m); }
  }
  // RANDOM RHYTHM: the notes in the loop (chords together, in the same order) on new places on the QUANTISE grid (1/16 when
  // it's off), the first still on the downbeat. RANDOM ORDER: the same places, the notes (or chords) shuffled among them.
  void shuffle(bool rhythm, double S, double L) {
    const int n = count(); if (n == 0) return;
    for (int i = 0; i < n * 4; i++) snap[snapTop][i] = ev[i].load(); snapN[snapTop] = n; snapTop = (snapTop + 1) % SNAPS; snaps = std::min(SNAPS, snaps + 1);
    struct Note { int i; double t; }; std::vector<Note> in; for (int i = 0; i < n; i++) { const double tt = ev[i * 4].load(); if (tt >= S && tt < S + L) in.push_back({i, tt}); }
    if (in.empty()) return;
    std::sort(in.begin(), in.end(), [](const Note& a, const Note& b) { return a.t < b.t; });
    std::vector<std::vector<int>> groups; std::vector<double> times; double gt = -1e9;   // chords: notes within a fiftieth of a beat
    for (auto& nt : in) { if (nt.t - gt > 0.02) { groups.push_back({}); times.push_back(nt.t); gt = nt.t; } groups.back().push_back(nt.i); }
    const int G = (int)groups.size(); std::vector<double> to(G);
    if (rhythm) { static const double GR[4] = {0.25, 0.25, 0.5, 1}; double g = GR[(int)e[QUANT] & 3];
      while (g > 1.0 / 32 && std::floor(L / g + 1e-6) < G * 1.5) g /= 2;   // lots of notes for the loop: a finer grid, so there's room to move them
      const int slots = std::max(1, (int)std::floor(L / g + 1e-6));
      for (int tries = 0; tries < 8; tries++) {   // a rhythm that's different from the one there now
        std::vector<int> pick; if (G >= slots) { for (int k = 0; k < G; k++) pick.push_back(k * slots / G); }   // still more notes than places: spread them evenly
        else { std::vector<int> rest; for (int k = 1; k < slots; k++) rest.push_back(k);
          for (int k = (int)rest.size() - 1; k > 0; k--) std::swap(rest[k], rest[(int)(rng.uni() * (k + 1)) % (k + 1)]);
          pick.push_back(0); for (int k = 0; k < G - 1; k++) pick.push_back(rest[k]); std::sort(pick.begin(), pick.end()); }
        bool same = true; for (int k = 0; k < G; k++) { to[k] = S + pick[k] * g; if (std::fabs(to[k] - times[k]) > 1e-4) same = false; }
        if (!same || G >= slots) break; } }
    else { std::vector<int> ord(G); for (int k = 0; k < G; k++) ord[k] = k; for (int k = G - 1; k > 0; k--) std::swap(ord[k], ord[(int)(rng.uni() * (k + 1)) % (k + 1)]);
      for (int k = 0; k < G; k++) to[ord[k]] = times[k]; }
    for (int k = 0; k < G; k++) for (int i : groups[k]) ev[i * 4].store((float)to[k]);
  }
  void play(double a0, double a1) {   // the notes between two positions (either way round)
    const double lo = std::min(a0, a1), hi = std::max(a0, a1); const int n = count();
    for (int i = 0; i < n; i++) { const double tt = ev[i * 4].load(std::memory_order_relaxed); if (tt <= lo || tt > hi) continue;
      Event o; o.note = ev[i * 4 + 1].load() + e[TRANS]; o.vel = ev[i * 4 + 2].load() * e[VEL]; if (o.note < 0 || o.note >= 128) continue;
      if (rng.uni() >= e[CHANCE]) continue;   // CHANCE: each note, each time round (notes played in through THRU always pass)
      if (e[DRIFT] > 0.001f && nLate < 64) {   // DRIFT: each note a little late, by a different amount each time round (up to a third of a beat at 100%, two thirds at 200%), and a touch softer or louder
        const double d = rng.uni() * rng.uni() * e[DRIFT] * 0.33 * beatSecs() * sr; o.vel = clampf(o.vel * (1 + (rng.uni() - 0.5f) * 0.3f * e[DRIFT]), 0.02f, 1);
        late[nLate++] = {o.note, o.vel, d}; continue; }
      emit(0, o); }
  }
  void render(int a, int b) override {
    for (int k = 0; k < nLate; ) { late[k].left -= (b - a); if (late[k].left <= 0) { eng->pos = std::max(a, b + (int)late[k].left); Event o; o.note = late[k].note; o.vel = late[k].vel; emit(0, o); late[k] = late[--nLate]; } else k++; }
    const bool rec = e[REC] > 0.5f; eng->pos = a;
    if (rec && !wasRec) { if (count() == 0) { firstTake = true; recPos = 0; layer = 0; } else layer++; }   // RECORD on: the first take, or a new layer
    if (!rec && wasRec && firstTake) { firstTake = false; const double L = clocked() ? std::max(1.0, std::round(recPos)) : std::max(0.25, recPos);   // the first take ends: that's the loop
      p[START].store(0); e[START] = 0; p[LEN].store((float)L); e[LEN] = (float)L; pos = 0; fwd = true; }
    wasRec = rec;
    const double step = (b - a) / (sr * beatSecs());   // in beats
    if (firstTake) { recPos += step; disp[0].store(0); disp[1].store(1); disp[3].store((float)recPos); }
    else if (count() > 0) {
      const double S = e[START], L = std::max(0.01f, e[LEN]), E = S + L; const int dir = (int)e[DIR];
      if (pos < S || pos > E) pos = fwd ? S : E;   // START or LENGTH moved past the playhead
      if (dir == 0) fwd = true; else if (dir == 1) fwd = false;
      double np = pos + (fwd ? step : -step);
      if (np >= E) { if (dir == 2) { play(pos, E); fwd = false; np = E - (np - E); play(np, E); } else { play(pos, E + 1e-9); np -= L; play(S - 1e-9, np); } }
      else if (np < S) { if (dir == 2) { play(np, pos); fwd = true; np = S + (S - np); play(S, np); } else { play(S - 1e-9, pos); np += L; play(np, E + 1e-9); } }
      else play(pos, np);
      pos = std::max(S, std::min(E, np));
      disp[0].store((float)pos); disp[1].store(rec ? 2.f : 0.f);
    } else { disp[0].store(0); disp[1].store(0); }
    disp[2].store(e[LEN]); disp[4].store(clocked() ? 1.f : 0.f); disp[5].store((float)layer); disp[6].store(e[START]); disp[7].store((float)beatSecs());
  }
};
static std::string beatsText(float v) { char b[24]; std::snprintf(b, 24, v < 10 && std::fabs(v - std::round(v)) > 0.01f ? "%.2f BEATS" : "%.0f BEATS", v); return b; }
static Reg rNoteLooper(new ModuleDef{"nloop", "NOTE LOOPER", Cat::Trig, {{"NOTES IN", PType::Trig}, {"CLOCK", PType::Trig}, {"REC", PType::Trig}}, {{"NOTES OUT", PType::Trig}},
  {OP("rec", "RECORD", {"OFF", "ON"}, 0), OP("thru", "THRU", {"OFF", "ON"}, 1),
   fine(fmt(pr("start", "START", 0, 128, 0), beatsText)), fmt(prExp("lenb", "LENGTH", 0.25f, 128, 16), beatsText),
   OP("dir", "PLAYS", {"FORWARDS", "BACKWARDS", "PING-PONG"}, 0),
   only(tog(OP("sync", "TEMPO", {"OWN", "SHARED"}, 1)), "free"), only(fmt([] { auto q = ST("bpm", "BPM", 20, 240, 90); q.step = 0.1f; return q; }(), [](float v) { return bpmText(v); }), "own"),
   ST("trans", "TRANSPOSE", -24, 24, 0),
   OP("quant", "QUANTISE", {"OFF", "1/16", "1/8", "1/4"}, 0), pct("vel", "VELOCITY", 1), pct("chance", "CHANCE", 1),
   ACT("undo", "UNDO LAYER"), ACT("rrhythm", "RANDOM RHYTHM"), ACT("rorder", "RANDOM ORDER"), ACT("urand", "UNDO RANDOM"), ACT("clear", "CLEAR"),
   pctX("drift", "DRIFT", 2, 0)}, 30, 88, false, [] { return new NoteLooper(); }});


// ---------------- KEY JOURNEY: a sequence of keys, moved through on the bar ----------------
// Up to 8 steps, each a key (and the home scale, or a scale of its own); ORDER goes through them forwards, there and
// back, at random, or shuffled. It moves every few bars (EVERY, with CHANCE), or on the bar after a NEXT trigger. SUGGEST
// fills the steps with a smooth progression from the home key (each a fifth from the last: one note changing).
// Its KEY output goes into sequencers' KEY sockets; MOVES SESSION KEY moves the whole session.
// SOFT CHANGE: for a bar after each move, the sequencers keep to the notes the old and new keys share.
static int pcMask(int r, int sc) { int m = 0; for (int st : scales()[sc].steps) m |= 1 << ((r + st) % 12); return m; }
static int bitsOf(int x) { int n = 0; for (; x; x &= x - 1) n++; return n; }
struct KeyJourney : Module {
  enum { STEPS, ORDER, EVERY, CHANCE, HKEY, HSCALE, SOFT, MOVES, SUGGEST, RESET };
  int cr = 0, cs = 0, step = -1, nstep = -1, pp = 1, hr = 0, hs = 0, barsLeft = 4, bag[8] = {}, bagN = 0; bool started = false, pending = false;
  double barPos = 0, softUntil = -1; long pulses = 0; ClockIn2 ck;
  KeyJourney() { allocSeq(); }   // the steps: column 1 of seq, [key or -1, 10 + its own scale (below 10: the home scale)]
  int n() const { return std::max(1, std::min(8, (int)e[STEPS])); }
  int keyAt(int i) const { return (int)std::lround(seq[si(i, 0)].load(std::memory_order_relaxed)); }
  int scaleAt(int i) const { const float v = seq[si(i, 0) + 1].load(std::memory_order_relaxed); const int sc = v >= 10 ? (int)std::lround(v) - 10 : hs; return std::max(0, std::min((int)scales().size() - 1, sc)); }
  bool filled(int i) const { return i >= 0 && i < n() && keyAt(i) >= 0; }
  int count() const { int c = 0; for (int i = 0; i < n(); i++) if (filled(i)) c++; return c; }
  bool session() const { return e[MOVES] > 0.5f; }
  void home() { const int k = (int)e[HKEY], q = (int)e[HSCALE]; hr = k >= 1 ? k - 1 : eng->key.root.load(std::memory_order_relaxed); hs = q >= 1 && q <= (int)scales().size() ? q - 1 : eng->key.scale.load(std::memory_order_relaxed); }
  int pick(int from) {   // the next step, by ORDER (only the filled ones)
    const int N = n(), c = count(); if (!c) return -1; const int o = (int)e[ORDER];
    if (o == 0 || c == 1) { for (int k = 1; k <= N; k++) { const int i = ((from < 0 ? -1 : from) + k) % N; if (filled(i)) return i; } return -1; }
    if (o == 1) { for (int tries = 0; tries < 2; tries++) { for (int i = from + pp; i >= 0 && i < N; i += pp) if (filled(i)) return i; pp = -pp; } return from; }   // PING-PONG: back at the ends
    if (o == 2) { for (int tries = 0; tries < 32; tries++) { const int i = (int)(rng.uni() * N) % N; if (filled(i) && i != from) return i; } return from; }   // RANDOM: never the same twice running
    if (bagN <= 0) { bagN = 0; for (int i = 0; i < N; i++) if (filled(i)) bag[bagN++] = i;   // SHUFFLE: each once, in a new order, then again
      for (int i = bagN - 1; i > 0; i--) { const int j = (int)(rng.uni() * (i + 1)) % (i + 1); std::swap(bag[i], bag[j]); } if (bagN > 1 && bag[bagN - 1] == from) std::swap(bag[bagN - 1], bag[0]); }
    return bag[--bagN]; }
  void plan() { nstep = pick(step); }
  void show() { keyOut = cr; scaleOut = cs; if (session()) { eng->key.root.store(cr, std::memory_order_relaxed); eng->key.scale.store(cs, std::memory_order_relaxed); } }
  double barSecs() const { return ck.cp > 0 && clockedIn.load(std::memory_order_relaxed) ? ck.cp * ck.ppb * 4 : 240.0 / std::max(10.f, eng->tempo.bpm.load(std::memory_order_relaxed)); }
  void move() {
    if (rng.uni() >= e[CHANCE] || nstep < 0 || !filled(nstep)) { plan(); return; }   // not this time (or nothing to go to)
    const int was = pcMask(cr, cs); step = nstep; cr = keyAt(step); cs = scaleAt(step); const int now = pcMask(cr, cs), common = was & now;
    softUntil = e[SOFT] > 0.5f && bitsOf(common) >= 3 && common != now ? t + eng->pos / sr + barSecs() : -1; softOut = softUntil > 0 ? common : 0;
    show(); plan(); Event ev; ev.note = 60 + cr; ev.vel = 1; emit(0, ev); emit(1, ev); }
  void bar() {
    if (mute.load(std::memory_order_relaxed)) return;
    if (pending) { pending = false; barsLeft = every(e[EVERY]); move(); return; }
    const int ev = every(e[EVERY]); if (!ev) return; if (barsLeft > ev) barsLeft = ev;   /* EVERY made shorter: no waiting out the old count */
    if (--barsLeft <= 0) { barsLeft = ev; move(); } }
  static int every(float v) { static const int E[6] = {0, 1, 2, 4, 8, 16}; return E[std::max(0, std::min(5, (int)v))]; }
  void suggest() {   // a smooth progression from home: a walk round the circle of fifths, one step at a time (one note changes), ending a step from home so it goes round smoothly too
    const int N = n(); int pos[8] = {0};
    for (int tries = 0; tries < 200; tries++) { bool ok = true; for (int i = 1; i < 8; i++) { pos[i] = pos[i - 1] + (rng.uni() < 0.5f ? -1 : 1); if (std::abs(pos[i]) > 2) { ok = false; break; } }
      if (ok && std::abs(pos[N - 1]) <= 1 && (N < 3 || pos[N - 1] != 0)) break; }   // round from the last step to the first: a fifth (or, with an odd number, the same key)
    for (int i = 0; i < 8; i++) { seq[si(i, 0)].store((float)(((hr + 7 * pos[i]) % 12 + 12) % 12)); seq[si(i, 0) + 1].store(0.8f); } bagN = 0; }
  void start() { home(); if (!count()) suggest(); step = -1; for (int i = 0; i < n(); i++) if (filled(i)) { step = i; break; }
    if (step >= 0) { cr = keyAt(step); cs = scaleAt(step); } else { cr = hr; cs = hs; } started = true; barsLeft = every(e[EVERY]); show(); plan(); }
  void blockStart(int nb) override {
    clockedIn.store(patched(1));
    if (!started) start();
    if (session() && (eng->key.root.load(std::memory_order_relaxed) != cr || eng->key.scale.load(std::memory_order_relaxed) != cs)) { cr = eng->key.root.load(); cs = eng->key.scale.load(); }   // changed by hand: from there
    keyOut = cr; scaleOut = cs; if (!filled(nstep)) plan();   // a step was emptied (or STEPS shortened): choose again
    if (softUntil > 0 && t >= softUntil) { softUntil = -1; softOut = 0; }
    if (session()) eng->key.soft = softOut;
    if (!clockedIn.load(std::memory_order_relaxed)) { barPos += nb / sr / barSecs(); if (barPos >= 1) { barPos -= std::floor(barPos); bar(); } }
    const int nk = nstep >= 0 ? keyAt(nstep) : -1, ns = nstep >= 0 ? scaleAt(nstep) : 0;
    const float v[12] = {(float)cr, (float)cs, (float)nk, (float)ns, every(e[EVERY]) ? (float)barsLeft : -1.f, pending ? 1.f : 0.f, softUntil > 0 ? 1.f : 0.f, clockedIn.load() ? -1.f : (float)barPos, (float)step, (float)nstep, (float)hs, (float)hr};
    for (int i = 0; i < 12; i++) disp[i].store(v[i], std::memory_order_relaxed);
  }
  void trig(int port, const Event& ev) override {
    if (port == 0) { pending = true; return; }   // NEXT: on the next bar
    if (port == 1) { ck.tick(t + eng->pos / sr, ev); pulses++; const long per = std::max(1L, std::lround(ck.ppb * 4)); if (pulses % per == 0) { const int k = (int)std::lround(0.25f / std::max(0.01f, ck.ppb)); if (k > 1 && barsLeft > 1) barsLeft = std::max(1, barsLeft - (k - 1)); bar(); } }   // (a clock slower than a bar: each pulse is that many)
  }
  void action(const std::string& k) override {
    if (k == "suggest") { home(); suggest(); plan(); }
    else if (k == "reset") { home(); step = -1; cr = hr; cs = hs; softUntil = -1; softOut = 0; barsLeft = every(e[EVERY]); bagN = 0; show(); plan(); Event ev; ev.note = 60 + cr; emit(1, ev); } }
  ~KeyJourney() override { if (session()) eng->key.soft = 0; }
};
static std::vector<std::string> keyNamesH() { std::vector<std::string> v = {"SESSION"}; for (int i = 0; i < 12; i++) v.push_back(KEY_NAMES[i]); return v; }
static std::vector<std::string> scaleNamesH() { std::vector<std::string> v = {"SESSION"}; for (auto& x : scales()) v.push_back(x.name); return v; }
static Reg rJourney(new ModuleDef{"journey", "KEY JOURNEY", Cat::Trig, {{"NEXT", PType::Trig}, {"CLOCK", PType::Trig}}, {{"KEY", PType::Trig}, {"CHANGED", PType::Trig}},
  {noMod(ST("steps", "STEPS", 1, 8, 4)), OP("order", "ORDER", {"FORWARD", "PING-PONG", "RANDOM", "SHUFFLE"}, 0),
   OP("every", "EVERY", {"NEXT ONLY", "1 BAR", "2 BARS", "4 BARS", "8 BARS", "16 BARS"}, 3), pct("chance", "CHANCE", 1),
   OP("hkey", "HOME KEY", keyNamesH(), 0), OP("hscale", "HOME SCALE", scaleNamesH(), 0), OP("soft", "SOFT CHANGE", {"OFF", "ON"}, 1),
   OP("moves", "MOVES", {"PATCHED", "SESSION KEY"}, 0), ACT("suggest", "SUGGEST"), ACT("reset", "GO HOME")}, 34, 96, false, [] { return new KeyJourney(); }});

}  // namespace tb
