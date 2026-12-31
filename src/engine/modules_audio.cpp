// Timbient native: modules that play recorded sound: SAMPLE, GRAIN LOOPER, and STRETCH (a paulstretch of what comes in).
#include "params.h"
#include "fft.h"
#include <thread>
#include <chrono>

namespace tb {

static inline float readBuf(const std::vector<float>& d, double pos) {   // linear interpolation, silent outside
  if (pos < 0) return 0; const size_t i = (size_t)pos; if (i + 1 >= d.size()) return 0; const float f = (float)(pos - i); return d[i] + (d[i + 1] - d[i]) * f;
}

// ---------------- SAMPLER: plays recorded sound, in four ways, and records its own ----------------
// RECORD (or a trigger into REC) records what comes into IN: FREE until it's stopped (a minute at most), or so many
// bars (on the next bar when CLOCK is patched). REPLACE makes a new take; OVERDUB lays what comes in over the sound,
// round and round, each pass keeping KEEP of what was there. The take becomes the sound (the screen keeps it with the
// session). MONITOR: what comes in is heard through it while it records (or always, or never).
// ONE: one sound, a region of it. SLICES: one sound cut into equal pieces; each note (by scale step) picks a piece.
// KIT: up to eight sounds, each note (by scale step) picks one, always at its own pitch.
// MULTI: up to eight recordings of one instrument, each with the note it was recorded at (ROOT); a note uses the nearest and is shifted the rest of the way.
// It loops (crossfading each pass) or plays once per trigger; the PLAY style runs forwards, backwards, back and forth, or from a random place.
struct Sample : Module {
  enum { LOAD, KIND, SLICES, MODE, NOTES, START, LEN, PITCH, STYLE, ATK, REL, FADE, DRIFT, CUT, RES, VSENS, WIDTH, LEVEL_, EDIT_, EVERY, REC_, RECLEN, RECMODE, KEEP_, MON, SAVETAKE, SNAP, RUN, RESTART_, FIN, FOUT };
  float rg = 1;   // START / STOP: how far it has faded in (0: stopped, its playhead held where it was)
  // recording: 0 not, 1 waiting for the bar, 2 recording, 3 finishing an OVERDUB stopped part way through its first pass
  int recState = 0, takeSeq = 0, iChan = -1; long recN = 0, recLen = 0, overLen = 0; bool over = false, takePending = false, fb = false; const AudioBuf* overSrc = nullptr;
  long recClk = 0; double lastPulse = -1; float pulseP = 0, pulsePpb = 1;
  static int barsOf(float v) { static const int B[6] = {0, 1, 2, 4, 8, 16}; return B[std::max(0, std::min(5, (int)v))]; }
  double barSecs() const { return clockedIn.load(std::memory_order_relaxed) && pulseP > 0 ? pulseP * pulsePpb * 4 : 240.0 / std::max(10.f, eng->tempo.bpm.load(std::memory_order_relaxed)); }
  void beginRec() {
    AudioBuf* rb = recBuf.load(std::memory_order_relaxed); if (!rb) return; const long cap = (long)rb->d.size();
    over = e[RECMODE] > 0.5f && buf[0] && buf[0]->d.size() > 64; overSrc = over ? buf[0] : nullptr;
    overLen = over ? (long)(overSrc->d.size() * (double)sr / overSrc->sr) : 0; if (over && overLen > cap) { over = false; overSrc = nullptr; }
    const int nb = barsOf(e[RECLEN]); recLen = nb ? std::min(cap, (long)std::lround(nb * barSecs() * sr)) : 0; recN = 0; recState = 2;
    if (over) fadeAll(0.03f); }
  void endRec() {   // the take is done: the screen copies it out (takeSeq), then says "taken"
    if (over && recN < overLen) { recState = 3; return; }   // the rest of the first pass: the old sound as it was
    disp[43].store((float)(over ? overLen : recN), std::memory_order_relaxed); takePending = recN > 0; if (takePending) takeSeq++; recState = 0; p[REC_].store(0); }
  long clkN = 0;
  static constexpr int NS = 8;
  AudioBuf* buf[NS] = {nullptr};
  struct Seg { bool on = false, rev = false; const AudioBuf* b = nullptr; double pos = 0, inc = 1; long t = 0, d = 0, fi = 1, fo = 1; float gain = 1, gl = 1, gr = 1, fadeV = 1, fadeK = 0; };
  Seg vo[12]; double nextAt = -1, wob = 0; float noteIn = -1, loopVel = 1, dirty = 0; bool looping = false, bounce = false; int slicePos = 0; float sig[5] = {-9, -9, -9, -9, -9}; Biquad lp; float lpSig[2] = {-1, -1};
  float segLen = 0;   // (the length of the note starting now, if it brought one)
  Sample() { for (auto& r : roots) r.store(60); }
  ~Sample() override { for (auto* b : buf) delete b; delete recBuf.load(); }
  void prepare() override { iChan = pi("chan"); }
  AudioBuf* swapBuf(AudioBuf* b, int slot) override { if (slot == 99) { if (recState) { recState = 0; p[REC_].store(0); } return recBuf.exchange(b); }   // 99: somewhere to record
    if (slot < 0 || slot >= NS) return b; if (recState && (buf[slot] == overSrc)) { recState = 0; p[REC_].store(0); } AudioBuf* old = buf[slot]; buf[slot] = b; for (auto& v : vo) if (v.b == old) v.on = false; nextAt = -1; wob = 0; return old; }
  void fadeAll(float secs) { for (auto& v : vo) if (v.on && v.fadeK == 0) v.fadeK = 1.f / std::max(1.f, secs * sr); }
  int count() const { int n = 0; for (auto* b : buf) if (b) n++; return n; }
  const AudioBuf* nth(int k) const { int n = 0; for (auto* b : buf) if (b) { if (n == k) return b; n++; } return nullptr; }
  int stepOf(float nt) const { return nearDeg(nt, root(), scale()) - degOf(4, 0, scale()); }   // scale steps above the key's root in octave 4
  // which sound, which part of it, and how fast, for a note (nt < 0: no note, the free-running loop)
  bool pick(float nt, const AudioBuf*& b, double& s, double& len, float& rate) {
    const int kind = (int)e[KIND], n = count(); if (!n) return false;
    float shift = std::pow(2.f, e[PITCH] / 12.f);
    if (kind == 3 && nt >= 0) {   // MULTI: the nearest ROOT
      int best = -1; float bd = 1e9f; int k = 0; for (int i = 0; i < NS; i++) if (buf[i]) { const float d = std::fabs(nt - roots[i].load()); if (d < bd) { bd = d; best = i; } k++; }
      b = buf[best]; shift *= std::pow(2.f, (nt - roots[best].load()) / 12.f);
    } else if (kind == 2) { const int st = nt >= 0 ? stepOf(nt) : slicePos++; b = nth(((st % n) + n) % n); }   // KIT: one sound per scale step
    else { b = nth(0); if (e[NOTES] > 0.5f && nt >= 0) shift *= std::pow(2.f, (nt - note(4, 0)) / 12.f); }
    const double dur = b->dur();
    if (kind == 1) {   // SLICES
      const int N = std::max(1, (int)e[SLICES]), k = nt >= 0 ? stepOf(nt) : (e[STYLE] > 2.5f ? (int)(rng.uni() * N) : slicePos++);
      const int sl = ((k % N) + N) % N; s = dur * sl / N; len = std::max(0.02, dur / N * e[LEN]);
    } else {
      s = clampf((float)(e[START] * dur + wob), 0, (float)std::max(0.0, dur - 0.05)); len = std::max(0.05, e[LEN] * (dur - s));
      if (const int sn = (int)(e[SNAP] + 0.5f); sn > 0 && dur > 0.1) {   // SNAP: START and LENGTH (as modulated) held to divisions of the sound
        const double want = len; const int N = sn == 2 ? 8 : 16;
        if (sn >= 2) s = std::min(std::round(s / dur * N) * dur / N, dur * (N - 1) / N);
        if (sn == 1) len = dur / std::pow(2.0, std::max(0.0, std::round(std::log2(dur / want))));   // HALVES: the whole, a half, a quarter...
        else len = std::max(1.0, std::round(want / dur * N)) * dur / N;                           // GRID: whole eighths or sixteenths
        len = std::max(0.02, std::min(len, dur - s));
      }
      if (e[STYLE] > 2.5f) { const double room = std::max(0.0, dur - len); s = rng.uni() * room; }   // RANDOM: anywhere a pass of that length fits
    }
    rate = clampf(shift, 0.0625f, 16); return true;
  }
  void seg(float nt, float gain, double& d, double& f) {
    const AudioBuf* b; double s, len; float rate; d = 0.2; f = 0.01;
    if (!pick(nt, b, s, len, rate)) return;
    const bool once = e[MODE] > 0.5f; d = len / rate; f = once ? 0 : std::min((double)e[FADE], d / 2);
    Seg* v = nullptr; for (auto& x : vo) if (!x.on) { v = &x; break; }
    if (!v) { v = &vo[0]; for (auto& x : vo) if (x.t > v->t) v = &x; }   // twelve at once at most: the oldest goes
    const int style = (int)e[STYLE]; bool rv = style == 1; if (style == 2) { bounce = !bounce; rv = bounce; }   // BOUNCE: alternate directions
    if (style == 3) rv = rng.uni() < 0.5f;   // RANDOM: a random place and a random direction, each pass (it was only ever forwards)
    v->on = true; v->b = b; v->rev = rv; v->inc = rate * b->sr / sr; v->pos = rv ? (s + len) * b->sr : s * b->sr;
    v->t = 0; v->d = (long)((once ? d : d + f) * sr);   // LOOP: each pass rings on FADE past its end, fading out under the next (which starts right on time)
    if (once) { v->fi = e[ATK] <= ATK_ZERO ? 1L : std::max(1L, (long)(std::min((double)e[ATK], d / 2) * sr)); v->fo = std::max(1L, (long)(std::min((double)e[REL], d / 2) * sr)); }
    else { v->fi = v->fo = std::max(1L, (long)(f * sr)); }
    if (once && segLen > 0) { const long cut = (long)(segLen * sr) + v->fo; if (cut < v->d) v->d = std::max(v->fi + v->fo, cut); }   // a note with its own length: cut short there (fading out over RELEASE)
    v->gain = gain; v->fadeV = 1; v->fadeK = 0; panGains(rng.bi() * e[WIDTH], v->gl, v->gr);
    if (e[DRIFT] > 0 && (int)e[KIND] != 1) { const double dur = b->dur(); wob = clampf((float)(wob + rng.bi() * e[DRIFT] * std::min(len, 4.0) * 0.5), (float)(-e[START] * dur), (float)((1 - e[START]) * dur * 0.9)); } else wob = 0;
  }
  void restart() {   // RESTART: back to the start, crossfading if it's playing; if it's stopped, silently, ready for START
    wob = 0; slicePos = 0; bounce = false; if (!count()) return;
    if (rg <= 0) { for (auto& v : vo) v.on = false; nextAt = -1; if (patched(0)) looping = true; return; }
    fadeAll(0.15f); if (e[MODE] < 0.5f || !patched(0)) { looping = true; nextAt = t; } else { double d, f; seg(noteIn, 1, d, f); } }
  void action(const std::string& k) override { if (k == "restart") restart(); else if (k == "taken") takePending = false; else if (k == "fb:1") fb = true; else if (k == "fb:0") fb = false; }
  void blockStart(int) override {
    clockedIn.store(patched(1));
    const bool want = e[REC_] > 0.5f;
    if (want && recState == 0 && !takePending && recBuf.load(std::memory_order_relaxed)) { if (clockedIn.load(std::memory_order_relaxed) && barsOf(e[RECLEN])) recState = 1; else beginRec(); }
    else if (!want && recState == 1) recState = 0;
    else if (!want && recState == 2) endRec();
    if (want && takePending && recState == 0) p[REC_].store(0);   // still handing over the last take
    disp[40].store((float)recState, std::memory_order_relaxed); disp[41].store((float)(recN / sr), std::memory_order_relaxed); disp[42].store((float)takeSeq, std::memory_order_relaxed);
    disp[44].store(recLen > 0 ? (float)(recLen / sr) : 0.f, std::memory_order_relaxed); disp[45].store(fb ? 1.f : 0.f, std::memory_order_relaxed);
  }
  void trig(int port, const Event& ev) override {
    if (port == 3) { p[REC_].store(p[REC_].load() > 0.5f ? 0.f : 1.f); return; }   // REC: each trigger starts or stops recording
    if (port == 1) {   // the clock's pace (for bars), and a bar beginning starts a recording that waits for one
      { const double now = t + eng->pos / sr; if (ev.period > 0) pulseP = ev.period; else if (lastPulse >= 0 && now - lastPulse > 0.005 && now - lastPulse < 8) pulseP = (float)(now - lastPulse); lastPulse = now; pulsePpb = ev.ppb > 0 ? ev.ppb : 1;
        const long per = std::max(1L, std::lround(pulsePpb * 4)); const bool barNow = recClk % per == 0; recClk++; if (barNow && recState == 1) beginRec(); }   // CLOCK: RESTART EVERY so many beats (or bars of four) it starts again from the top, in time
      static const int BEATS[6] = {0, 1, 4, 8, 16, 32}; const int nb = BEATS[std::max(0, std::min(5, (int)e[EVERY]))]; if (!nb || !count()) return;
      const long every = std::max(1L, std::lround(nb * (ev.ppb > 0 ? ev.ppb : 1.f))); const bool now0 = clkN % every == 0; clkN++; if (!now0 || e[RUN] < 0.5f) return;
      const double now = t + eng->pos / sr;
      if (e[MODE] < 0.5f) { fadeAll(0.03f); wob = 0; nextAt = now; if (patched(0)) looping = true; }   // LOOP: the loop from its start
      else { double d, f; seg(patched(0) ? noteIn : -1.f, 1, d, f); }   // ONCE: plays it once
      return; }
    if (!count() || e[RUN] < 0.5f) return;   // (stopped: notes wait for START too)
    const double now = t + eng->pos / sr; noteIn = ev.note; const float vel = 1 - e[VSENS] + e[VSENS] * ev.vel;
    if (e[MODE] < 0.5f) { fadeAll(0.03f); looping = true; loopVel = vel; wob = 0; nextAt = now; return; }
    { const int ip = pi("poly"); if (ip >= 0 && e[ip] > 0.5f) fadeAll(0.015f); }   // MONO: the last one fades out
    double d, f; segLen = ev.len; seg(ev.note, vel, d, f); segLen = 0;
  }
  void inAt(int i, float& l, float& r) const { const bool mono = iChan >= 0 && e[iChan] < 0.5f; l = in[2][0][i]; r = in[2][1][i]; if (mono) l = r = 0.5f * (l + r); }   // CHANNELS MONO: the two mixed
  float overAt(long k, int ch) const { const AudioBuf* o = overSrc; const double pos = k * (double)o->sr / sr; return readBuf(ch && o->stereo() ? o->r : o->d, pos); }
  void record(int a, int b) {
    AudioBuf* rb = recBuf.load(std::memory_order_relaxed); if (!rb || recState < 2) return; const long cap = (long)rb->d.size(); const float keep = e[KEEP_];
    if (recState == 3) { const long e1 = std::min(overLen, recN + 65536); for (long k = recN; k < e1; k++) { rb->d[k] = overAt(k, 0); rb->r[k] = overAt(k, 1); } recN = e1; if (recN >= overLen) { recN = overLen; endRec(); } return; }
    for (int i = a; i < b; i++) { float il, ir; inAt(i, il, ir);
      if (!over) { if (recN >= cap) { endRec(); return; } rb->d[recN] = sane(il); rb->r[recN] = sane(ir); recN++; }
      else { const long k = recN % overLen; const float bl = recN < overLen ? overAt(k, 0) : rb->d[k], br = recN < overLen ? overAt(k, 1) : rb->r[k];
        rb->d[k] = sane(bl * keep + il); rb->r[k] = sane(br * keep + ir); recN++; }
      if (recLen > 0 && recN >= recLen) { endRec(); return; } }
  }
  void monitor(int a, int b, bool layer) {   // what comes in (MONITOR), and while overdubbing the layer underneath
    const int mon = (int)e[MON]; const bool hear = !fb && (mon == 2 || (mon == 1 && recState == 2)); AudioBuf* rb = recBuf.load(std::memory_order_relaxed);
    for (int i = a; i < b; i++) { float l = 0, r = 0; if (hear) inAt(i, l, r);
      if (layer && rb && overLen > 0) { const long k = (recN - (b - i)) % overLen; const long kk = k < 0 ? k + overLen : k; const bool first = recN - (b - i) < overLen && recState == 2;
        l += first ? overAt(kk, 0) : rb->d[kk]; r += first ? overAt(kk, 1) : rb->r[kk]; }
      out[0][0][i] += l * e[LEVEL_]; out[0][1][i] += r * e[LEVEL_]; }
  }
  void render(int a, int b) override {
    for (int i = a; i < b; i++) { out[0][0][i] = 0; out[0][1][i] = 0; }
    record(a, b); const bool going = e[RUN] > 0.5f; if (!count()) rg = going ? 1.f : 0.f;   // (nothing loaded yet: a session saved stopped arrives stopped, without a sound)
    if (!count() || (recState >= 2 && over)) { if (!count()) disp[0].store(0); if (recState >= 2 && over) monitor(a, b, true); else monitor(a, b, false); return; }
    if (!going && rg <= 0) {   // stopped: everything holds still until START
      if (nextAt >= 0) nextAt += (b - a) / sr; monitor(a, b, false); int n = 0; for (auto& v : vo) if (v.on && v.fadeK > 0) v.on = false;
      for (auto& v : vo) if (v.on && n < 12) { int slot = 0; for (int k = 0; k < NS; k++) if (buf[k] == v.b) slot = k; disp[1 + n].store((float)(v.pos / v.b->sr / v.b->dur())); disp[20 + n].store((float)slot); n++; }
      if (!n && (int)e[KIND] == 0) { disp[1].store(e[START]); disp[20].store(0); n = 1; } disp[0].store((float)n); return; }
    const float rgUp = 1.f / std::max(1.f, e[FIN] * sr), rgDn = 1.f / std::max(1.f, e[FOUT] * sr);
    const bool trigged = patched(0);
    const float s5[5] = {base(START), base(LEN), base(PITCH), base(STYLE), base(KIND)}; bool ch = false; for (int k = 0; k < 5; k++) if (s5[k] != sig[k]) ch = true;
    if (ch) { if (sig[0] > -9) dirty = 0.3f; for (int k = 0; k < 5; k++) sig[k] = s5[k]; }   // moving the region crossfades to it once the hand settles
    if (dirty > 0) { dirty -= (b - a) / sr; if (dirty <= 0 && nextAt >= 0) { fadeAll(std::min(e[FADE], 1.f)); nextAt = t + a / sr + 0.02; } }
    if (!trigged) { noteIn = -1; loopVel = 1; }
    const bool run = trigged ? (e[MODE] < 0.5f && looping) : true;
    if (!run) { if (!trigged) nextAt = -1; else if (nextAt >= 0 && e[MODE] > 0.5f) { fadeAll(0.3f); nextAt = -1; } }
    const bool filt = e[CUT] < 19000 || e[RES] > 0.01f; if (filt && (e[CUT] != lpSig[0] || e[RES] != lpSig[1])) { lpSig[0] = e[CUT]; lpSig[1] = e[RES]; lp.set(Biquad::LP, e[CUT], 0.7f + e[RES] * e[RES] * 9, sr); }
    for (int i = a; i < b; i++) {
      if (run) { const double now = t + i / sr; if (nextAt < 0 || nextAt < now - 0.5) nextAt = now + 0.005;
        if (now >= nextAt) { double d, f; seg(trigged ? noteIn : -1.f, loopVel, d, f); nextAt += std::max(0.05, d); } }   // exactly its length: the loop keeps time (it used to start each pass FADE early, and crept ahead)
      float L = 0, R = 0;
      for (auto& v : vo) { if (!v.on) continue;
        float g = v.gain; if (v.t < v.fi) g *= (float)v.t / v.fi; else if (v.t > v.d - v.fo) g *= std::max(0.f, (float)(v.d - v.t) / v.fo);
        if (v.fadeK > 0) { v.fadeV -= v.fadeK; if (v.fadeV <= 0) { v.on = false; continue; } g *= v.fadeV; }
        if (v.b->stereo()) { L += readBuf(v.b->d, v.pos) * g * v.gl * 1.41f; R += readBuf(v.b->r, v.pos) * g * v.gr * 1.41f; }   // STEREO: each side its own (WIDTH still places it)
        else { const float smp = readBuf(v.b->d, v.pos) * g; L += smp * v.gl; R += smp * v.gr; }
        v.pos += v.rev ? -v.inc : v.inc; if (++v.t >= v.d) v.on = false; }
      if (filt) { L = lp.run(L, 0); R = lp.run(R, 1); }
      if (going) { if (rg < 1) rg = std::min(1.f, rg + rgUp); } else if (rg > 0) rg = std::max(0.f, rg - rgDn);
      const float rs = rg >= 1 ? 1.f : rg * rg * (3 - 2 * rg); out[0][0][i] = L * e[LEVEL_] * rs; out[0][1][i] = R * e[LEVEL_] * rs;
    }
    monitor(a, b, false);
    int n = 0; for (auto& v : vo) if (v.on && v.fadeK == 0 && n < 12) { int slot = 0; for (int k = 0; k < NS; k++) if (buf[k] == v.b) slot = k;
      disp[1 + n].store((float)(v.pos / v.b->sr / v.b->dur())); disp[20 + n].store((float)slot); n++; } disp[0].store((float)n);
  }
};
static Reg rSample(new ModuleDef{"sample", "SAMPLER", Cat::Voice, {{"TRIG", PType::Trig}, {"CLOCK", PType::Trig}, {"IN", PType::Audio}, {"REC", PType::Trig}}, {{"OUT", PType::Audio}},
  {ACT("load", "LOAD FILE"), OP("kind", "SOUNDS", {"ONE", "SLICES", "KIT", "MULTI"}, 0), only(stepper(noMod(ST("slices", "SLICES", 2, 32, 8))), "slices"),
   OP("mode", "TRIG", {"LOOP", "ONCE"}, 0), only(OP("notes", "NOTES", {"OFF", "ON"}, 0), "one"), only(fine(pct("start", "START", 0)), "region"), fmt(prExp("len", "LENGTH", 0.0005f, 1, 1), [](float v) { char b[16]; std::snprintf(b, 16, v < 0.1f ? "%.1f%%" : "%.0f%%", v * 100); return std::string(b); }),   // the screen shows these as times
   ST("pitch", "PITCH", -24, 24, 0), OP("rev", "PLAY", {"FWD", "BACK", "BOUNCE", "RANDOM"}, 0),
   only(T("atk", "ATTACK", ATK_MIN, 10, 0.01f), "once"), only(T("rel", "RELEASE", 0.005f, 20, 0.3f), "once"), only(T("fade", "FADE", 0.005f, 4, 0.4f), "loop"),
   only(pctX("drift", "DRIFT", 3, 0), "region"), prHz("cut", "CUTOFF", 40, 20000, 20000), pct("res", "RES", 0), pct("vsens", "VEL SENS", 1), pct("width", "WIDTH", 0), LEVEL(), ACT("edit", "EDIT SOUND"),
   only(OP("every", "RESYNC", {"OFF", "BEAT", "BAR", "2 BARS", "4 BARS", "8 BARS"}, 2), "clock"),
   OP("rec", "RECORD", {"OFF", "ON"}, 0), OP("reclen", "REC BARS", {"FREE", "1", "2", "4", "8", "16"}, 0), OP("recmode", "REC MODE", {"REPLACE", "OVERDUB"}, 0),
   only(pct("keep", "KEEP", 0.8f), "overdub"), OP("mon", "MONITOR", {"OFF", "REC ONLY", "ALWAYS"}, 1), ACT("export", "EXPORT WAV"),
   only(OP("snap", "SNAP", {"OFF", "HALVES", "GRID 8", "GRID 16"}, 0), "region"),
   only(playBtn(OP("run", "START / STOP", {"STOPPED", "PLAYING"}, 1)), "long"), only(ACT("restart", "RESTART"), "long"), only(T("fin", "FADE IN", 0.005f, 60, 2), "long"), only(T("fout", "FADE OUT", 0.005f, 60, 2), "long")},
  12, 68, false, [] { return new Sample(); }});

// ---------------- GRAIN LOOPER: a cloud of grains from what's coming in (LIVE), or from a sound it holds ----------------
// LIVE: the grains come from the last LENGTH seconds of the input, so the cloud follows what's played; POSITION is
// how far back (left: LENGTH ago, right: just now). HELD: from a sound CATCH took (the last LENGTH seconds) or a file.
// FREEZE (or a trigger into FREEZE) stops LIVE listening, so the window holds; on HELD it holds the playhead.
struct Looper : Module {
  enum { SRC, CATCH, LOAD, LEN, POS, CRAWL, SIZE, DENS, PITCH, SCATTER, REV, TEX, MIX, LEVEL_, EDIT_, FRZ };
  int iChan = -1; bool liveG = false; float cols[64] = {}, colMax = 0; int colI = 0; long colN = 0;   // cols: the live window's outline (the loudest of each 64th of LENGTH)
  AudioBuf* buf = nullptr;
  struct Grain { double pos, inc; long t, len; float gl, gr, ex, gain, x; float win[65]; };   // each grain's window shape, worked out once when it starts
  static constexpr int MAXG = 96; Grain g[MAXG]; int ng = 0; double acc = 0; float head = 0.5f, dir = 1, lastPos = -1; Smooth dry, wet;
  ~Looper() override { delete buf; }
  void prepare() override { iChan = pi("chan"); ring.assign((size_t)(sr * 20), 0.f); ringR.assign((size_t)(sr * 20), 0.f); dry.setTime(0.012f, sr); wet.setTime(0.012f, sr); dry.snap(1 - e[MIX]); wet.snap(e[MIX] * e[LEVEL_]); }
  AudioBuf* swapBuf(AudioBuf* b, int) override { AudioBuf* old = buf; buf = b; ng = 0; return old; }
  void trig(int port, const Event&) override { if (port == 1) p[FRZ].store(p[FRZ].load() > 0.5f ? 0.f : 1.f); }   // FREEZE: each trigger holds or lets go
  void spawn() {
    const double dur = liveG ? (double)e[LEN] : buf->dur(), rate = std::pow(2.0, e[PITCH] / 12.0) * (1 + rng.bi() * 0.004);
    const double span = std::min(e[SIZE] * rate, dur * 0.95), center = head * dur + e[SCATTER] * rng.bi() * std::min(3.0, dur * 0.25);
    const double off = std::max(0.0, std::min(center - span / 2, std::max(0.0, dur - span))); const bool rv = rng.uni() < e[REV];
    const double bsr = liveG ? (double)sr : buf->sr, inc = rate * bsr / sr, dens = 0.3 + e[DENS] * e[DENS] * 40; Grain& q = g[ng++];
    const double base = liveG ? (double)(ringW.load(std::memory_order_relaxed) - (long)(e[LEN] * sr)) : 0;   // LIVE: from LENGTH ago, in the ring's own count
    q.pos = base + (rv ? (off + span) * bsr : off * bsr); q.inc = rv ? -inc : inc; q.len = std::max(16L, (long)(e[SIZE] * sr)); q.t = 0;
    panGains(rng.bi() * 0.4f, q.gl, q.gr); q.ex = 0.25f + e[TEX] * 3; q.x = (float)((off + span / 2) / dur);
    float mw = 0; for (int k = 0; k <= 64; k++) { q.win[k] = (k == 0 || k == 64) ? 0.f : std::pow(std::max(0.f, std::sin(PI * k / 64.f)), q.ex); mw += q.win[k] * q.win[k]; }   // the ends are exactly silent (sin(pi) in floats is a hair below zero, and a power of that is not a number)
    // each grain's level: as loud as what came in, once the grains overlapping, their shape (TEXTURE) and their spread across left and right are allowed for
    q.gain = (float)(1.41 / std::sqrt(std::max(1.0, dens * e[SIZE]) * std::max(0.02f, mw / 65)));
    for (int k = 0; k <= 64; k++) q.win[k] *= q.gain;
  }
  void render(int a, int b) override {
    // keep the last 20 seconds of the input, for CATCH
    long w = ringW.load(std::memory_order_relaxed); const long N = (long)ring.size();
    const bool frozen = e[FRZ] > 0.5f, live = e[SRC] < 0.5f;
    if (!(live && frozen)) { const long per = std::max(1L, (long)(e[LEN] * sr / 64));
      for (int i = a; i < b; i++, w++) { ring[w % N] = 0.5f * (in[0][0][i] + in[0][1][i]); ringR[w % N] = in[0][1][i];
        colMax = std::max(colMax, std::max(std::fabs(in[0][0][i]), std::fabs(in[0][1][i]))); if (++colN >= per) { cols[colI] = colMax; colI = (colI + 1) % 64; colMax = 0; colN = 0; } }   // ring: the two mixed; ringR: the right (so CATCH in STEREO can have both)
      ringW.store(w, std::memory_order_release); }   // LIVE FROZEN: it stops listening, so the window holds
    if (e[POS] != lastPos) { head = e[POS]; lastPos = e[POS]; }   // POSITION places the playhead; CRAWL moves it on
    if (!eng->freeze.load(std::memory_order_relaxed) && !(frozen && !live)) head += dir * e[CRAWL] * 0.02f * (b - a) / sr;   // FREEZE holds it where it is
    if (head > 1) { head = 1; dir = -1; } if (head < 0) { head = 0; dir = 1; }
    dry.t = 1 - e[MIX]; wet.t = e[MIX] * e[LEVEL_];
    if (live != liveG) { liveG = live; ng = 0; }   // a change of source: start the cloud afresh
    const bool run = (live || (buf && buf->d.size() > 16)) && !mute.load(std::memory_order_relaxed); const double dens = 0.3 + e[DENS] * e[DENS] * 40;
    if (!run) ng = 0;
    for (int i = a; i < b; i++) {
      float L = 0, R = 0;
      if (run) { acc += dens / sr; if (acc >= 1) { acc -= 1; if (ng < MAXG) spawn(); }
        if (live) {   // LIVE: from the ring (the two mixed, and the right: the left is twice the mix less the right)
          const bool st = iChan >= 0 && e[iChan] > 0.5f; const long wn = ringW.load(std::memory_order_relaxed);
          for (int k = 0; k < ng; ) { Grain& q = g[k];
            if (q.pos >= (double)(wn - N + 2) && q.pos < (double)(wn - 1)) { const long ip = (long)std::floor(q.pos); const float fr = (float)(q.pos - ip), u = 64.f * q.t / q.len; const int wi = std::min(63, (int)u);
              const float wv = q.win[wi] + (q.win[wi + 1] - q.win[wi]) * (u - wi); const long i0 = ((ip % N) + N) % N, i1 = (i0 + 1) % N;
              const float m = (ring[i0] + (ring[i1] - ring[i0]) * fr) * wv;
              if (st) { const float r = (ringR[i0] + (ringR[i1] - ringR[i0]) * fr) * wv; L += (2 * m - r) * q.gl * 1.41f; R += r * q.gr * 1.41f; } else { L += m * q.gl; R += m * q.gr; } }
            q.pos += q.inc; if (++q.t >= q.len) { g[k] = g[--ng]; } else k++; }
        } else {
        const float* bd = buf->d.data(); const float* bdr = buf->R().data(); const bool st = buf->stereo(); const double last = (double)buf->d.size() - 2;
        for (int k = 0; k < ng; ) { Grain& q = g[k];
          if (q.pos >= 0 && q.pos <= last) { const long ip = (long)q.pos; const float fr = (float)(q.pos - ip), u = 64.f * q.t / q.len; const int wi = std::min(63, (int)u);
            const float wv = q.win[wi] + (q.win[wi + 1] - q.win[wi]) * (u - wi), s = (bd[ip] + (bd[ip + 1] - bd[ip]) * fr) * wv;
            if (st) { const float s2 = (bdr[ip] + (bdr[ip + 1] - bdr[ip]) * fr) * wv; L += s * q.gl * 1.41f; R += s2 * q.gr * 1.41f; } else { L += s * q.gl; R += s * q.gr; } }
          q.pos += q.inc;
          if (++q.t >= q.len) { g[k] = g[--ng]; } else k++; } } }
      const float d = dry.tick(), wv = wet.tick();
      out[0][0][i] = in[0][0][i] * d + sane(L) * wv; out[0][1][i] = in[0][1][i] * d + sane(R) * wv;
    }
    disp[0].store(head); disp[40].store(live ? (frozen ? 2.f : 1.f) : 0.f); for (int k = 0; k < 64; k++) disp[64 + k].store(cols[(colI + k) % 64]); const int show = std::min(ng, 30); disp[1].store((float)show); for (int k = 0; k < show; k++) disp[2 + k].store(g[ng - 1 - k].x);
  }
};
static Reg rLooper(new ModuleDef{"looper", "GRAIN LOOPER", Cat::Proc, {{"IN", PType::Audio}, {"FREEZE", PType::Trig}}, {{"OUT", PType::Audio}},
  {OP("src", "SOURCE", {"LIVE", "HELD"}, 0), ACT("catch", "CATCH"), ACT("load", "LOAD FILE"), ST("len", "LENGTH", 2, 16, 8), pct("pos", "POSITION", 0.5f), pct("crawl", "CRAWL", 0.3f),
   T("size", "SIZE", 0.03f, 2, 0.25f), pctX("dens", "DENSITY", 1.6f, 0.35f), ST("pitch", "GR PITCH", -24, 24, 0), pctX("scatter", "SCATTER", 2, 0.2f), pct("rev", "REVERSE", 0.2f), pctX("tex", "TEXTURE", 2, 0.4f), pct("mix", "MIX", 1), LEVEL(), only(ACT("edit", "EDIT SOUND"), "held"), OP("freeze", "FREEZE", {"OFF", "ON"}, 0), only(ACT("export", "EXPORT WAV"), "held")},
  12, 68, false, [] { return new Looper(); }});

// ---------------- STRETCH: paulstretch, a random-phase spectral smear of the last few seconds ----------------
// The PaulStretch idea (written here from the published method): take overlapping windows of the sound, keep how
// loud each frequency is, give every frequency a random phase, and lay the windows down further apart than they were
// read. Here it can stretch what comes in (LIVE) or a loaded file (FILE), shift the pitch and add an octave shimmer.
struct Stretch : Module {
  enum { SRC, LOAD, AMT, WIN, POS, PITCHK, SHIM, FREEZE, MIX, EDITK, EXPORTK, LEVELK };
  static constexpr int NMAX = 262144, R = 1 << 20, NS = 8;
  static constexpr int SIZES[NS] = {2048, 4096, 8192, 16384, 32768, 65536, 131072, 262144};   // at 88.2K and up each WINDOW is one size bigger: the same length of time
  FFT* ffts[NS] = {}; int N = 4096, HOP = 2048, cur = -1;
  std::vector<float> rg, rgR, win, re, im, mag, mag2, r2, i2, acc[2], q[2], qb[2], wl, wr; long wpos = 0; int iChan = -1; double rpos = -4096, trav = 0; int qpos = 1 << 30;
  Biquad hp; Smooth dry, wet; AudioBuf* buf = nullptr; Rng wrng;
  // each window is worked out on a thread of its own, a window ahead, from a copy of the sound (so a big one never holds the audio up)
  struct Job { bool st; double ratio; float sh; } job{}; std::atomic<int> state{0};
  float bands[32] = {}, bandsB[32] = {};   // the display: 32 bands, low to high, of the window the worker made (bandsB), shown when it comes in (bands)   // 0: free, 1: asked, 2: done (in qb)
  std::atomic<bool> quit{false}; std::thread th;
  ~Stretch() override { quit.store(true); if (th.joinable()) th.join(); for (auto* f : ffts) delete f; delete buf; }
  AudioBuf* swapBuf(AudioBuf* b, int) override { AudioBuf* old = buf; buf = b; trav = 0; return old; }
  void prepare() override {
    for (int k = 0; k < NS; k++) if (!ffts[k]) ffts[k] = new FFT(SIZES[k]);
    rg.assign(R, 0.f); rgR.assign(R, 0.f); iChan = pi("chan"); win.assign(NMAX, 0); re.assign(NMAX, 0); im.assign(NMAX, 0); mag.assign(NMAX / 2 + 1, 0); mag2.assign(NMAX / 2 + 1, 0); r2.assign(NMAX, 0); i2.assign(NMAX, 0);
    wl.assign(NMAX, 0); wr.assign(NMAX, 0);
    cur = -1;   // (the window shape was just cleared: make it again, even if WINDOW hasn't changed)
    for (int c = 0; c < 2; c++) { acc[c].assign(NMAX, 0); q[c].assign(NMAX / 2, 0); qb[c].assign(NMAX / 2, 0); }
    hp.set(Biquad::HP, 60, 0.707f, sr); dry.setTime(0.012f, sr); wet.setTime(0.012f, sr); dry.snap(1 - e[MIX]); wet.snap(e[MIX] * 1.41f); setSize();
#ifndef TB_NO_THREADS   // (the web player has no threads: there each window is worked out as it's asked for, below)
    if (!th.joinable()) th = std::thread([this] { while (!quit.load()) { if (state.load(std::memory_order_acquire) == 1) { compute(); state.store(2, std::memory_order_release); } else std::this_thread::sleep_for(std::chrono::milliseconds(1)); } });
#endif
  }
  void setSize() { const int k = std::max(0, std::min(6, (int)e[WIN])) + (sr > 70000 ? 1 : 0); if (k == cur) return; cur = k; N = SIZES[k]; HOP = N / 2;
    for (int i = 0; i < N; i++) win[i] = std::sin(PI * (i + 0.5f) / N); for (int c = 0; c < 2; c++) std::fill(acc[c].begin(), acc[c].end(), 0.f); }
  bool fileMode() const { return e[SRC] > 0.5f && buf && buf->d.size() > (size_t)32768; }
  bool frozen() const { return e[FREEZE] > 0.5f || eng->freeze.load(std::memory_order_relaxed); }
  void trig(int port, const Event&) override { if (port == 1) p[FREEZE].store(p[FREEZE].load() > 0.5f ? 0.f : 1.f); }   // FREEZE in: each trigger flips it
  void ask() {   // the audio thread: the next window's sound (copied) and settings, for the worker
    setSize(); const bool fz = frozen(), file = fileMode();
    job.st = iChan >= 0 && e[iChan] > 0.5f && (!file || buf->stereo());   // CHANNELS STEREO: left and right stretched each from its own side
    job.ratio = std::pow(2.0, e[PITCHK] / 12.0); job.sh = e[SHIM];
    if (file) {   // read through the file: from POSITION, moving on 1/STRETCH as fast as it plays, round and round
      const long len = (long)buf->d.size(); job.ratio *= buf->sr / sr;
      if (!fz) trav += (double)HOP / std::max(1.f, e[AMT]) * (buf->sr / sr);
      double at = e[POS] * len + trav; at = std::fmod(at, (double)len); if (at < 0) at += len; const long fileAt = (long)at;
      disp[0].store((float)(at / len), std::memory_order_relaxed);
      const std::vector<float>& L = buf->d; const std::vector<float>& Rr = buf->R();
      for (int i = 0; i < N; i++) { const size_t k = (size_t)((fileAt + i) % len); wl[i] = L[k]; wr[i] = Rr[k]; }
    } else {
      if (!fz) { rpos += (double)HOP / std::max(1.f, e[AMT]); const double lag = wpos - rpos; if (lag > R - N - HOP) rpos = wpos - N * 3; if (lag < N) rpos = wpos - N; if (rpos < 0) rpos = 0; }
      const long base = (long)std::floor(rpos); disp[0].store(-1, std::memory_order_relaxed);
      for (int i = 0; i < N; i++) { const size_t k = (size_t)((base + i) & (R - 1)); wl[i] = rg[k]; wr[i] = rgR[k]; }
    }
  }
  void compute() {   // the worker (or, the first time, the audio thread): one window, into qb
    FFT& fft = *ffts[cur]; const int H = N / 2; const float sh = job.sh; const double ratio = job.ratio;
    auto analyse = [&](int side) {   // side 0: left (or the mix, in mono), 1: right
      const std::vector<float>& src = side ? wr : wl; for (int i = 0; i < N; i++) { re[i] = src[i] * win[i]; im[i] = 0; }
      fft.run(re.data(), im.data(), false);
      for (int k = 0; k <= H; k++) mag[k] = std::hypot(re[k], im[k]);
      for (int k = 0; k <= H; k++) { const double s1 = k / ratio, s2 = k / (ratio * 2); float v = 0;   // each output frequency takes its level from the frequency PITCH and the octave below it
        if (s1 < H) { const int i0 = (int)s1; const float f = (float)(s1 - i0); v = mag[i0] * (1 - f) + mag[std::min(H, i0 + 1)] * f; }
        if (sh > 0 && s2 < H) { const int i0 = (int)s2; v += sh * 0.8f * mag[i0]; }
        mag2[k] = v; } };
    if (!job.st) analyse(0);
    for (int c = 0; c < 2; c++) {
      if (job.st) analyse(c);
      std::fill(r2.begin(), r2.begin() + N, 0.f); std::fill(i2.begin(), i2.begin() + N, 0.f);
      for (int k = 1; k < H; k++) { const float ph = wrng.uni() * TAU; r2[k] = mag2[k] * std::cos(ph); i2[k] = mag2[k] * std::sin(ph); r2[N - k] = r2[k]; i2[N - k] = -i2[k]; }
      fft.run(r2.data(), i2.data(), true);
      float* a = acc[c].data(); for (int i = 0; i < N; i++) a[i] += (r2[i] / N) * win[i];
      std::copy(a, a + HOP, qb[c].begin()); std::copy(a + HOP, a + N, a); std::fill(a + N - HOP, a + N, 0.f);
    }
    for (int k = 0; k < 32; k++) {   // the display: how much of each band (40 Hz to 16 kHz, spaced like notes), in dB, 0..1
      const double f0 = 40 * std::pow(400.0, k / 32.0), f1 = 40 * std::pow(400.0, (k + 1) / 32.0); const int b0 = std::max(1, (int)(f0 * N / sr)), b1 = std::min(H, std::max(b0 + 1, (int)(f1 * N / sr)));
      float m = 0; for (int b = b0; b < b1; b++) m = std::max(m, mag2[b]); const float db = 20 * std::log10(m / (N * 0.25f) + 1e-9f); bandsB[k] = clampf((db + 78) / 66, 0, 1); }
  }
  void frame() {   // a hop's worth played: the worker's window comes in, and the next is asked for
    const int st = state.load(std::memory_order_acquire);
#ifdef TB_NO_THREADS
    if (st == 0) { ask(); compute(); }   // the very first: worked out here (the web player has no worker)
#else
    if (st == 0) { ask(); state.store(1, std::memory_order_release); return; }   // the very first: asked of the worker too (worked out here, its two big FFTs made the sound late as a session or blend began); a hop of quiet meanwhile
#endif
    if (st != 1) { std::swap(q[0], qb[0]); std::swap(q[1], qb[1]); std::copy(bandsB, bandsB + 32, bands); ask(); state.store(1, std::memory_order_release);
#ifdef TB_NO_THREADS
      compute(); state.store(2, std::memory_order_release);
#endif
    }   // the worker is free: take its window, ask for the next
    // still being worked out (it never should be): the last hop again, rather than wait
    qpos = 0;
  }
  void render(int a, int b) override {
    const float lev = e[LEVELK] / 0.7f;   // (70%: as loud as it always was)
    dry.t = 1 - e[MIX]; wet.t = e[MIX] * 1.41f; const bool fz = frozen();   // (x1.41: windows with random phases add up in power, not in level: 3 dB lost, given back)
    for (int i = a; i < b; i++) {
      if (!fz) { const bool st = iChan >= 0 && e[iChan] > 0.5f; rg[(size_t)(wpos & (R - 1))] = st ? in[0][0][i] : 0.5f * (in[0][0][i] + in[0][1][i]); rgR[(size_t)(wpos & (R - 1))] = in[0][1][i]; wpos++; }   // STEREO: left here, right in rgR
      if (qpos >= HOP) frame();
      const float d = dry.tick(), w = wet.tick();
      for (int c = 0; c < 2; c++) out[0][c][i] = (in[0][c][i] * d + hp.run(sane(q[c][std::min(qpos, (int)q[c].size() - 1)]), c) * w) * lev;
      qpos++;
    }
    for (int k = 0; k < 32; k++) disp[64 + k].store(bands[k], std::memory_order_relaxed); disp[40].store(fz ? 1.f : 0.f, std::memory_order_relaxed);
  }
};
static Reg rStretch(new ModuleDef{"stretch", "STRETCH", Cat::Proc, {{"IN", PType::Audio}, {"FREEZE", PType::Trig}}, {{"OUT", PType::Audio}},
  {OP("src", "SOURCE", {"LIVE", "FILE"}, 0), only(ACT("load", "LOAD FILE"), "file"),
   fmt([] { ParamDef q = prExp("amt", "STRETCH", 1, 1000, 10); q.step = 1; q.stepper = true; return q; }(), [](float v) { char b[16]; std::snprintf(b, 16, "%.0fX", v); return std::string(b); }),   // whole numbers: - 8X +
   OP("win", "WINDOW", {"0.04S", "0.09S", "0.17S", "0.34S", "0.68S", "1.4S", "2.7S"}, 4), only(pct("pos", "POSITION", 0), "file"), ST("pitch", "PITCH", -24, 24, 0),
   pct("shim", "SHIMMER", 0), OP("freeze", "FREEZE", {"OFF", "ON"}, 0), pct("mix", "MIX", 1), only(ACT("edit", "EDIT SOUND"), "file"), only(ACT("export", "EXPORT WAV"), "file"), LEVEL()}, 12, 68, false, [] { return new Stretch(); }});

// ---------------- BREAKS: a drum break cut into slices, played in time, and cut up as it goes ----------------
// The break is played across BEATS at the tempo (faster or slower: its pitch moves with it, as on the old samplers), one slice at a
// time. Each slice can CHOP (play another slice in its place), STUTTER (its start repeated, 2 or 4 times over) or play backwards
// (REVERSE); PITCH plays each slice higher or lower (it ends early, or is cut short) and GATE how much of each slice sounds.
struct Breaks : Module {
  enum { LOAD, SYNC, BPM, BEATS, SLICES, CHOP, STUT, REV, PITCHK, GATE, EDIT, EXPORT };
  int iKeep = -1;
  struct Vo { bool on = false; double p = 0, inc = 0; float g = 0, gk = 0; bool out = false; double left = 0; };
  AudioBuf* buf = nullptr; Vo v[2]; int cur = 0, pos = -1, slice = 0; double next = -1, stepT = 0.1, subNext = -1, subPer = 0; int subLeft = 0; double subStart = 0, subInc = 0;
  double ckLast = -1; float ckP = 0; int iLevel = -1;
  ~Breaks() override { delete buf; }
  AudioBuf* swapBuf(AudioBuf* b, int) override { AudioBuf* old = buf; buf = b; for (auto& x : v) x.on = false; return old; }
  void prepare() override { iLevel = pi("level"); iKeep = pi("keep"); }
  int slices() const { return std::max(1, std::min(64, (int)std::lround(e[SLICES]))); }
  double loopSecs() const { const bool clk = clockedIn.load(); if (clk && ckP > 0) return ckP * slices();
    return e[BEATS] * 60.0 / (e[SYNC] > 0.5f ? eng->tempo.bpm.load(std::memory_order_relaxed) : e[BPM]); }
  void startVoice(double from, double inc, double secs) {
    Vo& o = v[cur]; if (o.on) { o.out = true; o.gk = 1.f / (0.003f * sr); }   // the slice playing fades out quickly as the next comes in
    cur ^= 1; Vo& n = v[cur]; n.on = true; n.out = false; n.p = from; n.inc = inc; n.g = 0; n.gk = 1.f / (0.003f * sr); n.left = secs * sr + 1;   // (+1: at a full GATE the next slice, not the gate, ends it, so the two fades match. In as the last goes out, over the same 3 ms: slices that follow on join seamlessly)
  }
  void step() {
    if (!buf || buf->d.size() < 64) return;
    const int N = slices(); pos = (pos + 1) % N; slice = pos;
    if (rng.uni() < e[CHOP]) slice = (int)(rng.next() % (unsigned)N);
    const bool rev = rng.uni() < e[REV]; const double L = (double)buf->d.size() / N, ls = loopSecs(); stepT = ls / N;
    // KEEP PITCH: each slice at its own speed (only when they start follows the tempo); otherwise the loop sped up or slowed to fit, pitch and all
    const bool keep = iKeep >= 0 && e[iKeep] > 0.5f;
    const double inc = (keep ? (double)buf->sr / sr : (double)buf->d.size() / buf->sr / ls * buf->sr / sr) * std::exp2(e[PITCHK] / 12.0) * (rev ? -1 : 1);
    const double natural = keep ? L / std::fabs(inc) / sr : 1e9;   // (KEEP PITCH: a slice ends where it ends, not running on into the next)
    const double from = rev ? (slice + 1) * L - 1 : slice * L;
    subLeft = 0;
    if (rng.uni() < e[STUT]) { const int r = rng.uni() < 0.5f ? 2 : 4; subLeft = r - 1; subPer = stepT / r; subNext = 0; subStart = from; subInc = inc; startVoice(from, inc, std::min(natural, subPer * e[GATE])); subNext = subPer; }
    else startVoice(from, inc, std::min(natural, stepT * e[GATE]));
    disp[2].store((float)slice); disp[3].store(disp[3].load() + 1);
  }
  void blockStart(int) override { clockedIn.store(patched(0)); }
  void trig(int port, const Event& ev) override {
    if (port == 1) { pos = -1; return; }   // RESET: from its first slice
    const double now = t + eng->pos / sr; if (ev.period > 0) ckP = ev.period; else if (ckLast >= 0) { const float p = (float)(now - ckLast); if (p > 0.01f && p < 8) ckP = ckP > 0 ? ckP * 0.6f + p * 0.4f : p; } ckLast = now;
    if (!mute.load(std::memory_order_relaxed)) { step(); subNext = subLeft > 0 ? subPer : -1; }
  }
  void render(int a, int b) override {
    const bool clk = clockedIn.load();
    if (mute.load(std::memory_order_relaxed)) { pos = -1; next = -1; }
    const float lev = iLevel >= 0 ? e[iLevel] : 1;
    for (int i = a; i < b; i++) {
      if (!clk && !mute.load(std::memory_order_relaxed)) { const double now = t + i / sr, per = loopSecs() / slices(); if (next < 0 || now - next > 1) next = now; if (now >= next) { eng->pos = i; step(); next += per; subNext = subLeft > 0 ? subPer : -1; } }
      if (subLeft > 0 && subNext >= 0) { subNext -= 1.0 / sr; if (subNext <= 0) { startVoice(subStart, subInc, std::min(iKeep >= 0 && e[iKeep] > 0.5f ? (double)buf->d.size() / slices() / std::fabs(subInc) / sr : 1e9, subPer * e[GATE])); subLeft--; subNext = subLeft > 0 ? subPer : -1; } }   // STUTTER: its start again
      float l = 0, r = 0;
      if (buf && buf->d.size() > 2) { const auto& D = buf->d; const auto& R = buf->R(); const double end = (double)D.size() - 1;
        for (auto& x : v) { if (!x.on) continue;
          if (x.p < 0 || x.p >= end) { x.on = false; continue; }
          if (!x.out && --x.left <= 0) { x.out = true; x.gk = 1.f / (0.003f * sr); }   // GATE: this much of the slice
          if (x.out) { x.g -= x.gk; if (x.g <= 0) { x.on = false; continue; } } else if (x.g < 1) x.g = std::min(1.f, x.g + x.gk);
          const size_t k = (size_t)x.p; const float f = (float)(x.p - k);
          l += (D[k] + (D[k + 1] - D[k]) * f) * x.g; r += (R[k] + (R[k + 1] - R[k]) * f) * x.g; x.p += x.inc; } }
      out[0][0][i] = sane(l * lev); out[0][1][i] = sane(r * lev);
    }
    const Vo& o = v[cur]; if (o.on && buf && !buf->d.empty()) { disp[0].store(1); disp[1].store((float)(o.p / buf->d.size())); } else disp[0].store(0);
  }
};
static Reg rBreaks(new ModuleDef{"breaks", "BREAKS", Cat::Voice, {{"CLOCK", PType::Trig}, {"RESET", PType::Trig}}, {{"OUT", PType::Audio}},
  {ACT("load", "LOAD FILE"), only(tog(OP("sync", "TEMPO", {"OWN", "SHARED"}, 1)), "free"), only(fmt([] { auto q = ST("bpm", "BPM", 20, 240, 90); q.step = 0.1f; return q; }(), [](float v) { return bpmText(v); }), "own"),
   stepper(noMod(ST("beats", "BEATS", 1, 64, 4))), stepper(noMod(ST("slices", "SLICES", 2, 64, 16))), pct("chop", "CHOP", 0), pct("stut", "STUTTER", 0), pct("rev", "REVERSE", 0),
   ST("pitch", "PITCH", -24, 24, 0), pct("gate", "GATE", 1), ACT("edit", "EDIT SOUND"), ACT("export", "EXPORT WAV"), LEVEL(), tog(OP("keep", "KEEP PITCH", {"OFF", "ON"}, 1))}, 12, 68, false, [] { return new Breaks(); }});

// ---------------- LISTEN: hears which key and scale a sound is in ----------------
// Every 1/10 s or so it takes the last 8192 samples, measures how strongly each of the 12 note names sounds
// (its "chroma"), lets that build up over TIME seconds, then compares it with every key and scale: a scale scores
// well when its notes are the ones heard and its other notes aren't, with the key's root and fifth counting a little extra.
struct Listen : Module {
  enum { TIME, USE, USET, X2, HALF, FOLLOWK };
  int candR = -1, candS = -1, held = 0;   // FOLLOW: the key it hears, and for how many looks it has stayed the same
  static constexpr int N = 8192, HOP = 4096, EH = 512, EMAX = 2048;   // tempo: the sound's energy each 512 samples, the last 2048 of them (about 20 s)
  FFT fft{N}; std::vector<float> rg, win, re, im; long w = 0; int sinceFrame = 0; float chroma[12] = {0}, bass[12] = {0}, level = 0;
  std::vector<float> flux; int eN = 0, eAt = 0, sinceE = 0, sinceT = 0; float eAcc = 0, lastE = -14, bpm = 0, conf = 0, mul = 1;
  // the looking (a long FFT, every key and scale, the tempo) is done on a thread of its own, from a copy of the sound: done in
  // the audio, it came all at once in one block every so often, and could make the sound drop out even with little else going on
  std::vector<float> jRg, jFlux; long jW = 0; int jEN = 0, jEAt = 0; bool jTempo = false, tempoDue = false;
  std::atomic<int> state{0}; std::atomic<bool> quit{false}; std::thread th;   // (state 0: free, 1: a look asked for)
  ~Listen() override { quit.store(true); if (th.joinable()) th.join(); }
  void prepare() override { rg.assign(N, 0.f); win.resize(N); for (int i = 0; i < N; i++) win[i] = 0.5f - 0.5f * std::cos(TAU * i / N); re.assign(N, 0); im.assign(N, 0); flux.assign(EMAX, 0.f);
    if (jRg.size() != (size_t)N) { jRg.assign(N, 0.f); jFlux.assign(EMAX, 0.f); }
#ifndef TB_NO_THREADS
    if (!th.joinable()) th = std::thread([this] { while (!quit.load()) { if (state.load(std::memory_order_acquire) == 1) { look(); state.store(0, std::memory_order_release); } else std::this_thread::sleep_for(std::chrono::milliseconds(2)); } });
#endif
  }
  void look() { frame(); if (jTempo) tempo(); }
  void ask() {   // a look at what's come in: a copy for the thread (if it's still busy with the last, this one's skipped)
    if (state.load(std::memory_order_acquire) != 0) return;
    std::copy(rg.begin(), rg.end(), jRg.begin()); jW = w; jTempo = tempoDue; tempoDue = false; if (jTempo) { std::copy(flux.begin(), flux.end(), jFlux.begin()); jEN = eN; jEAt = eAt; }
#ifdef TB_NO_THREADS
    look();
#else
    state.store(1, std::memory_order_release);
#endif
  }
  void action(const std::string& k) override { if (k == "x2") mul = std::min(4.f, mul * 2); else if (k == "half") mul = std::max(0.25f, mul / 2); }
  // TEMPO: how the jumps in loudness repeat, over the LISTEN window (at least 4 seconds), between 60 and 180 BPM
  void tempo() {
    const float fps = sr / EH; const int frames = std::min(jEN, std::min(EMAX, (int)(std::max(4.f, e[TIME]) * fps))); if (frames < fps * 4) { bpm = 0; return; }
    std::vector<float> f(frames); for (int i = 0; i < frames; i++) f[i] = jFlux[(size_t)((jEAt - frames + i + EMAX * 4) % EMAX)];
    float m = 0; for (float v : f) m += v; m /= frames; for (float& v : f) v = std::max(0.f, v - m);
    float best = 0, mean = 0, bb = 0; int cnt = 0;
    for (float b = 60; b <= 180; b += 1) { const float lag = fps * 60 / b; float acc = 0; int c = 0;
      for (int i = 0; i + (int)(lag * 2) + 1 < frames; i++) { acc += f[i] * (f[i + (int)std::lround(lag)] + 0.5f * f[i + (int)std::lround(lag * 2)]); c++; }
      if (!c) continue; acc /= c; mean += acc; cnt++; if (acc > best) { best = acc; bb = b; } }
    const float ratio = cnt && mean > 0 ? best / (mean / cnt) : 0; conf = clampf((ratio - 1.5f) / 2.5f, 0, 1); bpm = ratio > 2.2f ? bb : 0;
  }
  void frame() {
    for (int i = 0; i < N; i++) { re[i] = jRg[(size_t)((jW + i) % N)] * win[i]; im[i] = 0; }
    fft.run(re.data(), im.data(), false);
    float now[12] = {0}, tot = 0; int lowPc = -1;
    // its notes: only the spectrum's peaks (a bell's in-between partials, reverb's wash and noise spread across every bin
    // and blurred the picture), each at its own frequency, with its harmonics counting towards it
    const int k0 = std::max(2, (int)(55 * N / sr)), k1 = std::min(N / 2 - 2, (int)(4000 * N / sr)); float top = 0;
    for (int k = k0; k <= k1; k++) { im[k] = std::hypot(re[k], im[k]); top = std::max(top, im[k]); }   // (im: the magnitudes, from here)
    for (int k = k0 + 1; k < k1; k++) { const float m0 = im[k]; if (m0 < top * 0.05f || m0 < im[k - 1] || m0 <= im[k + 1]) continue;
      const float a0 = im[k - 1], c0 = im[k + 1], den = a0 - 2 * m0 + c0, off = std::fabs(den) > 1e-9f ? 0.5f * (a0 - c0) / den : 0.f;
      const float f = (k + off) * sr / N, midi = 69 + 12 * std::log2(f / 440); const float cents = std::fabs(midi - std::round(midi));
      if (cents > 0.35f) continue;   // well between two notes: an out-of-tune partial, not a note
      const int pc = (((int)std::lround(midi)) % 12 + 12) % 12; now[pc] += m0; tot += m0;
      if (lowPc < 0 && f < 260 && m0 >= top * 0.25f) lowPc = pc; }   // the lowest strong note below middle C: the bass
    const float rms = tot / N; level += (rms - level) * 0.3f;
    if (tot < 1e-3f) return;   // silence: keep what it heard before
    const float k = 1 - std::exp(-(HOP / sr) / std::max(0.5f, e[TIME]));
    for (int i = 0; i < 12; i++) chroma[i] += (now[i] / tot - chroma[i]) * k;
    for (int i = 0; i < 12; i++) bass[i] += ((i == lowPc ? 1.f : 0.f) - bass[i]) * k;
    // match against every key and scale
    { int heard = 0; for (float c : chroma) if (c > 0.06f) heard++; if (heard < 4) return; }   // two or three notes can't say which scale: keep what it last thought
    KeyMatch km = matchKey(chroma, bass); const int br = km.root, bs = km.scale, sr2 = km.root2, ss = km.scale2; const float best = km.conf, second = km.conf2;
    if (e[FOLLOWK] > 0.5f && best >= 0.55f) {   // FOLLOW: when it has heard the same key for a while (about 2 s), that becomes the session's key and scale
      if (br == candR && bs == candS) held++; else { candR = br; candS = bs; held = 0; }
      if (held * HOP >= 2 * sr && (eng->key.root.load(std::memory_order_relaxed) != br || eng->key.scale.load(std::memory_order_relaxed) != bs)) { eng->key.root.store(br, std::memory_order_relaxed); eng->key.scale.store(bs, std::memory_order_relaxed); } }
    disp[0].store((float)br); disp[1].store((float)bs); disp[2].store(clampf(best, 0, 1)); disp[3].store((float)sr2); disp[4].store((float)ss); disp[5].store(clampf(second, 0, 1));
  }
  void render(int a, int b) override {
    for (int i = a; i < b; i++) { const float x = 0.5f * (in[0][0][i] + in[0][1][i]); rg[(size_t)(w % N)] = x; w++; out[0][0][i] = in[0][0][i]; out[0][1][i] = in[0][1][i];   // it passes the sound straight through
      if (++sinceFrame >= HOP) { sinceFrame = 0; ask(); }
      eAcc += x * x; if (++sinceE >= EH) { const float le = std::log(1e-6f + eAcc); flux[(size_t)(eAt % EMAX)] = std::max(0.f, le - lastE); lastE = le; eAt++; eN++; eAcc = 0; sinceE = 0;
        if (++sinceT >= 90) { sinceT = 0; tempoDue = true; } } }   // about once a second (with the next look)
    disp[19].store(bpm > 0 ? clampf(bpm * mul, 20, 300) : 0); disp[20].store(conf);
    float mx = 1e-6f; for (float c : chroma) mx = std::max(mx, c); for (int i = 0; i < 12; i++) disp[6 + i].store(chroma[i] / mx); disp[18].store(level);
  }
};
static Reg rListen(new ModuleDef{"listen", "LISTEN", Cat::Proc, {{"IN", PType::Audio}}, {{"OUT", PType::Audio}},
  {noMod(T("time", "LISTEN", 1, 60, 8)), ACT("use", "USE THIS KEY"), ACT("usetempo", "USE THIS TEMPO"), ACT("x2", "TEMPO X2"), ACT("half", "TEMPO /2"), OP("follow", "FOLLOW KEY", {"OFF", "ON"}, 0)}, 34, 68, false, [] { return new Listen(); }});

// ---------------- PITCH TO NOTES: a single line sung or played in (one note at a time), sent out as notes ----------------
// It hears the pitch of what comes in (YIN, at half the rate: 50 Hz to 1.2 kHz) about every 10 ms. A note goes out when a
// pitch has held steady (MIN TIME) while it's loud enough (SENSITIVITY): snapped to the session's key (SNAP), moved by
// OCTAVE, LENGTH long, as loud as it was sung (VELOCITY: LOUDNESS) or always the same. A new note on each change of pitch,
// or after a moment's quiet. The sound itself passes straight through.
struct PitchNotes : Module {
  enum { SENS, SNAP, OCT, LEN, MINT, VELK, MODE, VOICES };
  // CHORDS and LOUDEST: from its spectrum (a quarter of the rate, 12 kHz; 4096 long, a third of a second; a look every 1024):
  // the strongest peaks, each scored by its harmonics (so a note's overtones count towards it, not as notes of their own)
  static constexpr int SN = 4096, SHOP = 1024; FFT sfft{SN}; std::vector<float> sring = std::vector<float>(SN, 0.f), swin, sre, sim, smag; int swp = 0, sSince = 0, q4 = 0; float acc4 = 0;
  std::vector<int> pendSet, curSet; float setSteady = 0;
  static constexpr int RB = 1024, W = 512, TMIN = 20, TMAX = 480, HOP = 256;   // (at 24 kHz)
  float ring[RB] = {0}, xw[RB] = {0}, d[TMAX + 2] = {0}; int wp = 0, since = 0, half = 0; float acc = 0;
  int pend = -1, cur = -1; float steady = 0, quiet = 1, lastLvl = 0, lastMidi = -1;
  void render(int a, int b) override {
    for (int i = a; i < b; i++) { const float x = 0.5f * (in[0][0][i] + in[0][1][i]); out[0][0][i] = in[0][0][i]; out[0][1][i] = in[0][1][i];   // it passes the sound straight through
      if (e[MODE] > 0.5f) { acc4 += x; if (++q4 < 4) continue; q4 = 0; sring[swp] = acc4 * 0.25f; acc4 = 0; swp = (swp + 1) % SN; if (++sSince >= SHOP) { sSince = 0; eng->pos = i; lookSpectrum(); } continue; }   // CHORDS, LOUDEST
      acc += x; if (++half < 2) continue; half = 0; ring[wp] = acc * 0.5f; acc = 0; wp = (wp + 1) % RB;
      if (++since >= HOP) { since = 0; eng->pos = i; look(); } }
    disp[0].store(lastMidi); disp[1].store(lastLvl); disp[2].store((float)cur);
  }
  void lookSpectrum() {
    const float r4 = sr * 0.25f, dt = SHOP / r4;
    if (swin.empty()) { swin.resize(SN); sre.resize(SN); sim.resize(SN); smag.resize(SN / 2); for (int j = 0; j < SN; j++) swin[j] = 0.5f - 0.5f * std::cos(TAU * j / SN); }
    float ms = 0; for (int j = 0; j < SN; j++) { const float v = sring[(swp + j) % SN]; sre[j] = v * swin[j]; sim[j] = 0; ms += v * v; }
    const float rms = std::sqrt(ms / SN); lastLvl = rms; const float thr = std::pow(10.f, (-52.f + (1 - e[SENS]) * 36.f) / 20.f);
    std::vector<int> want;
    if (rms > thr) {
      sfft.run(sre.data(), sim.data(), false); for (int k = 0; k < SN / 2; k++) smag[k] = std::sqrt(sre[k] * sre[k] + sim[k] * sim[k]);
      const float bin = r4 / SN; const int k0 = (int)(60 / bin), k1 = std::min(SN / 2 - 2, (int)(2100 / bin));   // 60 Hz to 2.1 kHz
      float top = 0; for (int k = k0; k <= k1; k++) top = std::max(top, smag[k]);
      struct Pk { float f, m, sal; }; std::vector<Pk> pk;
      for (int k = k0; k <= k1; k++) if (smag[k] > top * 0.08f && smag[k] >= smag[k - 1] && smag[k] > smag[k + 1]) {
        const float a0 = smag[k - 1], b0 = smag[k], c0 = smag[k + 1], den = a0 - 2 * b0 + c0, off = std::fabs(den) > 1e-9f ? 0.5f * (a0 - c0) / den : 0.f; pk.push_back({(k + off) * bin, b0, 0}); }
      auto magAt = [&](float f) { const int k = (int)std::lround(f / bin); if (k < 1 || k >= SN / 2 - 1) return 0.f; return std::max(smag[k], std::max(smag[k - 1], smag[k + 1])); };
      for (auto& q : pk) { float sl = 0; for (int h = 1; h <= 6; h++) sl += magAt(q.f * h) / h; q.sal = sl; }   // a peak's harmonics count towards it
      const int voices = e[MODE] > 1.5f ? 1 : std::max(1, std::min(4, (int)std::lround(e[VOICES]))); std::vector<float> took; float first = 0;
      for (int v = 0; v < voices; v++) { int best = -1; for (int i = 0; i < (int)pk.size(); i++) { if (pk[i].sal <= 0) continue; if (best < 0 || pk[i].sal > pk[best].sal) best = i; }
        if (best < 0 || (v > 0 && pk[best].sal < first * 0.3f)) break; if (v == 0) first = pk[best].sal;
        const float f0 = pk[best].f; took.push_back(f0);
        for (auto& q : pk) { const float r = q.f / f0; const float rr = std::round(r); if (rr >= 1 && std::fabs(r - rr) < 0.03f * rr) q.sal = 0; } }   // its harmonics are its own: not notes of their own
      for (float f : took) { const float midi = 69 + 12 * std::log2(f / 440.f); int nt = (int)std::lround(midi);
        if (e[SNAP] > 0.5f) { const int rt = eng->key.root.load(std::memory_order_relaxed), sc = std::clamp(eng->key.scale.load(std::memory_order_relaxed), 0, (int)scales().size() - 1); nt = (int)std::lround(midiOf(nearDeg(midi, rt, sc), rt, sc)); }
        if (std::find(want.begin(), want.end(), nt) == want.end()) want.push_back(nt); }
      std::sort(want.begin(), want.end()); lastMidi = took.empty() ? -1 : 69 + 12 * std::log2(took[0] / 440.f);
    } else lastMidi = -1;
    if (want.empty()) { quiet += dt; if (quiet > 0.15f) { curSet.clear(); pendSet.clear(); cur = -1; } return; }
    quiet = 0;
    if (want != pendSet) { pendSet = want; setSteady = 0; return; }
    setSteady += dt;
    if (setSteady >= e[MINT] && want != curSet) {   // the notes have held, and they're new: out they go, together
      curSet = want; cur = want.front(); disp[7].store((float)want.size()); for (size_t i = 0; i < 4; i++) disp[3 + i].store(i < want.size() ? (float)want[i] : -1.f);   // (the notes sent, for the picture and the tests)
      for (int nt : want) { Event ev; ev.note = std::clamp(nt + 12 * (int)std::lround(e[OCT]), 0, 127); ev.len = e[LEN];
        ev.vel = e[VELK] > 0.5f ? 0.8f : clampf(0.3f + 0.7f * (20 * std::log10(std::max(1e-6f, rms)) + 40) / 34, 0.2f, 1.f); emit(1, ev); } }
  }
  void look() {
    const float r2 = sr * 0.5f, dt = HOP / r2;
    for (int j = 0; j < RB; j++) xw[j] = ring[(wp + j) % RB];   // the last 1024 (oldest first)
    const float* x = xw + (RB - W - TMAX);   // its window: W samples, with TMAX after them
    float ms = 0; for (int j = 0; j < W; j++) ms += x[j] * x[j]; const float rms = std::sqrt(ms / W); lastLvl = rms;
    const float thr = std::pow(10.f, (-52.f + (1 - e[SENS]) * 36.f) / 20.f);   // SENSITIVITY: from about -16 dB (least) to -52 dB (most)
    float midi = -1;
    if (rms > thr) {
      d[0] = 1; float run = 0; int tau = -1;
      for (int t = 1; t <= TMAX; t++) { float s2 = 0; for (int j = 0; j < W; j++) { const float df = x[j] - x[j + t]; s2 += df * df; } run += s2; d[t] = run > 0 ? s2 * t / run : 1; }
      for (int t = TMIN; t < TMAX; t++) if (d[t] < 0.15f) { while (t + 1 < TMAX && d[t + 1] < d[t]) t++; tau = t; break; }   // the first dip below 0.15: its period
      if (tau > 0) { const float a0 = d[tau - 1], b0 = d[tau], c0 = d[tau + 1], den = a0 - 2 * b0 + c0; const float ft = tau + (std::fabs(den) > 1e-9f ? 0.5f * (a0 - c0) / den : 0.f);
        midi = 69 + 12 * std::log2((r2 / ft) / 440.f); }
    }
    lastMidi = midi;
    if (midi < 0) { quiet += dt; if (quiet > 0.08f) { cur = -1; pend = -1; steady = 0; } return; }
    quiet = 0;
    int nt = (int)std::lround(midi);
    if (e[SNAP] > 0.5f) { const int rt = eng->key.root.load(std::memory_order_relaxed), sc = std::clamp(eng->key.scale.load(std::memory_order_relaxed), 0, (int)scales().size() - 1); nt = (int)std::lround(midiOf(nearDeg(midi, rt, sc), rt, sc)); }
    if (nt != pend) { pend = nt; steady = 0; return; }
    steady += dt;
    if (steady >= e[MINT] && nt != cur) {   // held long enough, and a new note: out it goes
      cur = nt; Event ev; ev.note = std::clamp(nt + 12 * (int)std::lround(e[OCT]), 0, 127); ev.len = e[LEN];
      ev.vel = e[VELK] > 0.5f ? 0.8f : clampf(0.3f + 0.7f * (20 * std::log10(std::max(1e-6f, rms)) + 40) / 34, 0.2f, 1.f); emit(1, ev); }
  }
};
static Reg rPitchNotes(new ModuleDef{"pitchnotes", "PITCH TO NOTES", Cat::Proc, {{"IN", PType::Audio}}, {{"OUT", PType::Audio}, {"NOTES", PType::Trig}},
  {pct("sens", "SENSITIVITY", 0.6f), OP("snap", "SNAP", {"OFF", "IN KEY"}, 1), stepper(noMod(ST("oct", "OCTAVE", -3, 3, 0))), T("len", "LENGTH", 0.05f, 4, 0.3f), T("mint", "MIN TIME", 0.01f, 0.3f, 0.04f), OP("velk", "VELOCITY", {"LOUDNESS", "FIXED"}, 0),
   OP("mode", "MODE", {"SINGLE", "CHORDS", "LOUDEST"}, 1), only(stepper(noMod(ST("voices", "VOICES", 1, 4, 3))), "chords")},
  14, 68, false, [] { return new PitchNotes(); }});

// ---------------- AUDIO IN: sound coming into the computer (a microphone, or an audio interface's inputs) ----------------
// DEVICE picks where it comes from (for the whole app: one input device at a time, so it stays in time); INPUT picks
// which of its channels (a pair, or one heard in both ears); GAIN sets the level (the meter shows it, red near the top).
static std::vector<std::string> inputOpts() { std::vector<std::string> v; for (int p = 0; p < 4; p++) { const int a = 2 * p + 1; v.push_back(std::to_string(a) + "+" + std::to_string(a + 1)); v.push_back(std::to_string(a)); v.push_back(std::to_string(a + 1)); } return v; }
struct AudioIn : Module {
  enum { PICK, INPUT, GAIN };
  uint64_t r = 0; bool started = false; float pk[2] = {0, 0};
  void render(int a, int b) override {
    AudioInput& I = eng->input; const int n = b - a; const int ch = I.ch.load(std::memory_order_relaxed);
    for (int i = a; i < b; i++) { out[0][0][i] = 0; out[0][1][i] = 0; }
    if (!I.live.load(std::memory_order_acquire) || ch <= 0 || !I.frames) { started = false; disp[2].store(0); pk[0] *= 0.9f; pk[1] *= 0.9f; disp[0].store(pk[0]); disp[1].store(pk[1]); return; }
    const int k = std::max(0, std::min(11, (int)e[INPUT])), pair = k / 3, kind = k % 3; const int c0 = 2 * pair + (kind == 2 ? 1 : 0), c1 = kind == 0 ? c0 + 1 : c0;
    if (c1 >= ch) { disp[2].store(2); return; }   // this device hasn't that many inputs
    const uint64_t w = I.w.load(std::memory_order_acquire), lag = (uint64_t)std::max(n * 2, I.lag.load(std::memory_order_relaxed));
    if (!started || r + n > w || w - r > lag * 4 || w - r > I.frames / 2) { r = w > lag ? w - lag : 0; started = true; }   // (re)start a little behind what's come in
    const float g = std::pow(10.f, e[GAIN] / 20.f);
    for (int i = 0; i < n; i++) { const float* f = &I.buf[(size_t)((r + i) % I.frames) * ch]; const float l = f[c0] * g, rr = f[c1] * g;
      out[0][0][a + i] = sane(l); out[0][1][a + i] = sane(rr); pk[0] = std::max(pk[0] * 0.9995f, std::fabs(l)); pk[1] = std::max(pk[1] * 0.9995f, std::fabs(rr)); }
    r += n; disp[0].store(pk[0]); disp[1].store(pk[1]); disp[2].store(1);
  }
};
static Reg rAudioIn(new ModuleDef{"audioin", "AUDIO IN", Cat::Proc, {}, {{"OUT", PType::Audio}},
  {ACT("pick", "DEVICE"), OP("input", "INPUT", inputOpts(), 0), noMod(fmt(pr("gain", "GAIN", -12, 36, 0), [](float v) { char b[16]; std::snprintf(b, 16, "%+.0f DB", v); return std::string(b); }))},
  16, 68, false, [] { return new AudioIn(); }});

}  // namespace tb
