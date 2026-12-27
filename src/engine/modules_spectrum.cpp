// Timbient native: SPECTRUM. The sound passes straight through (drop it onto any audio cable); what's in it is shown from
// 10 Hz to 24 kHz, low on the left, as 64 bars a few times a second. The screen shades what's outside hearing, the edges of it,
// and (GUIDE ALL) where sound often piles up; and points at narrow peaks standing well above their neighbours.
#include "params.h"
#include "fft.h"

namespace tb {
constexpr int SPEC_BANDS = 64;
inline float specBandHz(float k) { return 10.f * std::pow(2400.f, k / SPEC_BANDS); }   // the edge of band k (k = 0..64): 10 Hz to 24 kHz, evenly on a log scale

struct Spectrum : Module {
  static constexpr int N = 8192, HOP = 2048;
  std::vector<float> ring[2], win, re, im, pw; int w = 0, since = 0; FFT fft{N};   // each side analysed on its own (a mix of the two can cancel: wide stereo, opposite sides)
  void prepare() override { ring[0].assign(N, 0); ring[1].assign(N, 0); pw.assign(N / 2, 0); win.resize(N); re.resize(N); im.resize(N); for (int i = 0; i < N; i++) win[i] = 0.5f - 0.5f * std::cos(TAU * i / N); w = since = 0;
    for (int k = 0; k < SPEC_BANDS; k++) disp[k].store(-120); }
  void analyse() {
    std::fill(pw.begin(), pw.end(), 0.f);
    for (int ch = 0; ch < 2; ch++) { for (int i = 0; i < N; i++) { re[i] = ring[ch][(w + i) & (N - 1)] * win[i]; im[i] = 0; }
      fft.run(re.data(), im.data(), false); for (int b = 0; b < N / 2; b++) pw[b] += 0.5f * (re[b] * re[b] + im[b] * im[b]); }
    const float binHz = sr / N, ref = N / 4.f;   // a full-scale sine reads 0 dB
    for (int k = 0; k < SPEC_BANDS; k++) {
      const float lo = specBandHz((float)k), hi = specBandHz((float)k + 1); float best = 0;
      if (lo >= sr / 2) { disp[k].store(-120); continue; }
      int b0 = (int)std::ceil(lo / binHz), b1 = (int)std::floor(std::min(hi, sr / 2) / binHz);
      if (b1 < b0) b0 = b1 = std::max(1, (int)std::lround(0.5f * (lo + hi) / binHz));   // narrower than one step of the analysis: the nearest
      for (int b = std::max(1, b0); b <= std::min(N / 2 - 1, b1); b++) best = std::max(best, pw[b]);
      disp[k].store(10 * std::log10(best / (ref * ref) + 1e-14f)); }
  }
  void render(int a, int b) override {
    for (int i = a; i < b; i++) { for (int ch = 0; ch < 2; ch++) out[0][ch][i] = in[0][ch][i]; ring[0][w] = in[0][0][i]; ring[1][w] = in[0][1][i]; w = (w + 1) & (N - 1); }
    since += b - a; if (since >= HOP) { since = 0; analyse(); }
    disp[SPEC_BANDS].store(sr);
  }
};
static Reg rSpectrum(new ModuleDef{"spectrum", "SPECTRUM", Cat::Proc, {{"IN", PType::Audio}}, {{"OUT", PType::Audio}},
  {noMod(OP("guide", "GUIDE", {"OFF", "EDGES", "ALL"}, 1))}, 46, 120, false, [] { return new Spectrum(); }});

// ---------------- STAGE: a video behind the patch, in the stage window (for a projector) ----------------
// It makes no sound. The app plays its VIDEO (the clips in the Videos / Timbient Modules folder, in name order) behind the
// patch in the STAGE WINDOW, shrunk to PIXEL SIZE and drawn in the theme's own colours; FADE: how strongly it shows; SPEED:
// how fast it plays. A trigger into NEXT (or NEXT VIDEO) moves on to the next clip. While a blend goes on, the last session's
// video dissolves into this one's.
struct Stage : Module {
  enum { CLIP, PIX, FADE, SPEED, OPEN, NEXTB, FOLDER, COLOUR, HUE, SAT, BRIGHT, CONTRAST, DIR, STARTAT, NEXTDOES, ENDS };
  // NEXT: on to the next clip (or the same again), maybe the other way; the app sees disp[0] go up, and jumps to a random place if asked
  void next() {
    if (p[NEXTDOES].load() < 0.5f) { const float c = p[CLIP].load(); p[CLIP].store(c >= 64 ? 1.f : c + 1); }   // (the app wraps it to how many clips there are; and picks one for RANDOM CLIP)
    disp[0].store(disp[0].load() + 1); }
  void trig(int port, const Event&) override { if (port == 0) next(); else if (port == 1) disp[12].store(disp[12].load() + 1); }   // MOSH: the app sees disp[12] go up, and snaps the picture clean
  void action(const std::string& k) override { if (k == "next") next(); }
  // BRIGHT and MOVEMENT: how light the picture is and how much it's moving, as modulation (the app measures them: disp[10], disp[11])
  // HIT: a trigger when something in the picture jumps (the app spots it: disp[14] how hard, then disp[13] goes up)
  float br = 0, mv = 0, hitSeen = -1;
  void render(int a, int b) override { modPorts = true; const float k = 1 - std::exp(-(b - a) / sr / 0.08f);
    br += (clampf(disp[10].load(std::memory_order_relaxed), 0, 1) - br) * k; mv += (clampf(disp[11].load(std::memory_order_relaxed), 0, 1) - mv) * k;
    modOut[0] = br * 2 - 1; modOut[1] = mv * 2 - 1;
    const float h = disp[13].load(std::memory_order_acquire); if (hitSeen < 0) hitSeen = h;
    if (h != hitSeen) { hitSeen = h; eng->pos = a; Event ev; ev.vel = clampf(disp[14].load(std::memory_order_relaxed), 0.3f, 1); emit(2, ev); } }
};
static Reg rStage(new ModuleDef{"stage", "STAGE", Cat::Misc, {{"NEXT", PType::Trig}, {"MOSH", PType::Trig}}, {{"BRIGHT", PType::Mod}, {"MOVEMENT", PType::Mod}, {"HIT", PType::Trig}},
  {ST("clip", "VIDEO", 1, 64, 1), stepper(ST("pix", "PIXEL SIZE", 1, 12, 3)), pct("fade", "FADE", 0.8f),
   fmt(pr("speed", "SPEED", 0, 2, 1), [](float v) { char b[16]; std::snprintf(b, 16, "X%.2f", v); return std::string(b); }),
   ACT("open", "STAGE WINDOW"), ACT("next", "NEXT VIDEO"), ACT("folder", "VIDEO FOLDER"),
   OP("colour", "COLOUR", {"THEME", "TINT", "OWN"}, 2),
   fmt(pr("hue", "HUE", 0, 1, 0), [](float v) { char b[16]; std::snprintf(b, 16, "%.0f", v * 360); return std::string(b); }),
   fmt(pr("sat", "SATURATION", 0, 2, 1), [](float v) { char b[16]; std::snprintf(b, 16, "%.0f%%", v * 100); return std::string(b); }),
   fmt(pr("bright", "BRIGHTNESS", -1, 1, 0), [](float v) { char b[16]; std::snprintf(b, 16, "%+.0f", v * 100); return std::string(b); }),
   fmt(pr("contrast", "CONTRAST", 0, 2, 1), [](float v) { char b[16]; std::snprintf(b, 16, "%.0f%%", v * 100); return std::string(b); }),
   fmt(pr("dir", "DIRECTION", 0, 1, 0), [](float v) { return std::string(v < 0.5f ? "FORWARDS" : "BACKWARDS"); }),
   OP("startat", "START AT", {"START", "RANDOM"}, 1), OP("nextdoes", "ON NEXT", {"NEW CLIP", "SAME CLIP", "RANDOM"}, 2), OP("ends", "AT THE END", {"LOOP", "BOUNCE"}, 0),
         fmt(ST("clipb", "VIDEO B", 0, 64, 0), [](float v) { char b[16]; if (v < 0.5f) return std::string("OFF"); std::snprintf(b, 16, "%.0f", v); return std::string(b); }), pct("mix", "MIX", 0), OP("source", "SOURCE", {"CLIPS", "CAMERA", "PIXELS"}, 0), pct("moddepth", "MOD DEPTH", 0.5f), OP("moddir", "MOD WAY", {"BOTH", "UP", "DOWN"}, 0), ACT("rec", "RECORD STAGE"), stepper(ST("pixb", "PIXELS B", 1, 12, 3)), pct("mosh", "MOSH", 0), pct("hitsens", "HIT SENS", 0.5f)}, 46, 68, false, [] { return new Stage(); }});

// ---------------- LENS: a frame on the patch (or over the video), whose movement plays notes ----------------
// The screen does the looking (Ui::lensTick): disp[0] MOVEMENT, disp[1] HEIGHT, and a ring of 8 notes from disp[16] (row, how hard),
// disp[15] counting them
struct Lens : Module {
  enum { SEES, SENS, SPACE, VEL, CHANCE, RANGE, OCT };
  float mv = 0, ht = 0.5f; int seen = -1;
  void prepare() override { modPorts = true; }
  void render(int a, int b) override {
    const float dt = (b - a) / sr; mv += (clampf(disp[0].load(std::memory_order_relaxed), 0, 1) - mv) * (1 - std::exp(-dt / 0.08f)); ht += (clampf(disp[1].load(std::memory_order_relaxed), 0, 1) - ht) * (1 - std::exp(-dt / 0.15f));
    modOut[1] = mv * 2 - 1; modOut[2] = ht * 2 - 1;
    const int n = (int)disp[15].load(std::memory_order_acquire); if (seen < 0 || n < seen || n - seen > 8) seen = n;
    for (; seen < n; seen++) { const int k = 16 + (seen % 8) * 2; Event ev; ev.note = note((int)e[OCT], (int)disp[k].load(std::memory_order_relaxed)); ev.vel = clampf(e[VEL] * disp[k + 1].load(std::memory_order_relaxed), 0, 1); eng->pos = a; emit(0, ev); }
  }
};
static std::string lensMove(float v) { const int i = (int)std::lround(v * 100); return (i > 0 ? "+" : "") + std::to_string(i) + "%"; }
static Reg rLens(new ModuleDef{"lens", "LENS", Cat::Trig, {}, {{"TRIG", PType::Trig}, {"MOVEMENT", PType::Mod}, {"HEIGHT", PType::Mod}},
  {OP("sees", "SEES", {"PATCH", "VIDEO", "BOTH"}, 2), pct("sens", "SENSITIVITY", 0.5f), T("space", "SPACING", 0.03f, 3, 0.12f), pct("vel", "VELOCITY", 1), pct("chance", "CHANCE", 1),
   ST("range", "RANGE", 1, 16, 8), OCTP("oct", 1, 8, 4), pct("moddepth", "MOD DEPTH", 0.5f), OP("moddir", "MOD WAY", {"BOTH", "UP", "DOWN"}, 0),
   /* the frame: how big, of the size it was drawn (halving and doubling are the same way along), and how far from where it was put */
   fmt(prExp("size", "SIZE", 0.25f, 4, 1), [](float v) { return std::to_string((int)std::lround(v * 100)) + "%"; }), fmt(pr("movx", "MOVE X", -1, 1, 0), lensMove), fmt(pr("movy", "MOVE Y", -1, 1, 0), lensMove)},
  44, 68, false, [] { return new Lens(); }});

// ---------------- SCENES: the patch drifting between ways it has been ----------------
// The screen does it all (src/ui/scenes.cpp): NEXTs are counted in disp[0] for it, and its arrivals come back in disp[1]
struct Scenes : Module { int seen = -1; void trig(int, const Event& ev) override { if (ev.vel > 0) disp[0].store(disp[0].load(std::memory_order_relaxed) + 1, std::memory_order_release); }
  void render(int a, int) override { const int n = (int)disp[1].load(std::memory_order_acquire); if (seen >= 0 && n > seen) { Event ev; ev.note = 60; ev.vel = 1; eng->pos = a; emit(0, ev); } seen = n; } };
static std::string longTime(float v) { char b[24]; if (v < 60) return fmtSecs(v); const float m = v / 60; std::snprintf(b, 24, m < 9.95f ? "%.1f MIN" : "%.0f MIN", m); return b; }
static std::vector<ParamDef> sceneParams() { std::vector<ParamDef> p = {ACT("save", "SAVE SCENE"), fmt(T("drift", "DRIFT", 0.5f, 3600, 60), longTime), OP("then", "THEN", {"WAIT", "GO ON", "WANDER"}, 0), fmt(T("rest", "REST", 0.5f, 3600, 30), longTime), pct("stag", "STAGGER", 0.5f), pct("movx", "MOVE X", 0.5f), pct("movy", "MOVE Y", 0.5f), ACT("leave", "LEAVE OUT")};
  for (int k = 1; k <= 8; k++) p.push_back(only(ACT(k == 1 ? "go1" : k == 2 ? "go2" : k == 3 ? "go3" : k == 4 ? "go4" : k == 5 ? "go5" : k == 6 ? "go6" : k == 7 ? "go7" : "go8", "GO"), "never")); return p; }   // (GO: for MIDI, learnt on the map)
static Reg rScenes(new ModuleDef{"scenes", "SCENES", Cat::Trig, {{"NEXT", PType::Trig}}, {{"ARRIVED", PType::Trig}}, sceneParams(), 70, 84, false, [] { return new Scenes(); }});

}  // namespace tb
