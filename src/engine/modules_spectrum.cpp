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
  // FLASH and GLITCH: counted too (disp[1], disp[2]); the app does them
  void trig(int port, const Event&) override { if (port == 0) next(); else if (port == 1 || port == 2) disp[port].store(disp[port].load() + 1); }
  void action(const std::string& k) override { if (k == "next") next(); }
  // BRIGHT and MOVEMENT: how light the picture is and how much it's moving, as modulation (the app measures them: disp[10], disp[11])
  float br = 0, mv = 0;
  void render(int a, int b) override { modPorts = true; const float k = 1 - std::exp(-(b - a) / sr / 0.08f);
    br += (clampf(disp[10].load(std::memory_order_relaxed), 0, 1) - br) * k; mv += (clampf(disp[11].load(std::memory_order_relaxed), 0, 1) - mv) * k;
    modOut[0] = br * 2 - 1; modOut[1] = mv * 2 - 1; }
};
static Reg rStage(new ModuleDef{"stage", "STAGE", Cat::Misc, {{"NEXT", PType::Trig}, {"FLASH", PType::Trig}, {"GLITCH", PType::Trig}}, {{"BRIGHT", PType::Mod}, {"MOVEMENT", PType::Mod}},
  {ST("clip", "VIDEO", 1, 64, 1), stepper(ST("pix", "PIXEL SIZE", 1, 12, 3)), pct("fade", "FADE", 0.8f),
   fmt(pr("speed", "SPEED", 0, 2, 1), [](float v) { char b[16]; std::snprintf(b, 16, "X%.2f", v); return std::string(b); }),
   ACT("open", "STAGE WINDOW"), ACT("next", "NEXT VIDEO"), ACT("folder", "VIDEO FOLDER"),
   OP("colour", "COLOUR", {"THEME", "TINT", "OWN"}, 0),
   fmt(pr("hue", "HUE", 0, 1, 0), [](float v) { char b[16]; std::snprintf(b, 16, "%.0f", v * 360); return std::string(b); }),
   fmt(pr("sat", "SATURATION", 0, 2, 1), [](float v) { char b[16]; std::snprintf(b, 16, "%.0f%%", v * 100); return std::string(b); }),
   fmt(pr("bright", "BRIGHTNESS", -1, 1, 0), [](float v) { char b[16]; std::snprintf(b, 16, "%+.0f", v * 100); return std::string(b); }),
   fmt(pr("contrast", "CONTRAST", 0, 2, 1), [](float v) { char b[16]; std::snprintf(b, 16, "%.0f%%", v * 100); return std::string(b); }),
   fmt(pr("dir", "DIRECTION", 0, 1, 0), [](float v) { return std::string(v < 0.5f ? "FORWARDS" : "BACKWARDS"); }),
   OP("startat", "START AT", {"START", "RANDOM"}, 0), OP("nextdoes", "ON NEXT", {"NEW CLIP", "SAME CLIP", "RANDOM"}, 0), OP("ends", "AT THE END", {"LOOP", "BOUNCE"}, 0), OP("stfold", "MODULES", {"OPEN", "FOLDED"}, 0),
   OP("mirror", "MIRROR", {"OFF", "SIDES", "UP+DOWN", "FOUR WAY", "KALEIDO"}, 0), only(stepper(noMod(ST("segments", "SEGMENTS", 3, 12, 6))), "kaleido"),
   fmt(pr("spin", "SPIN", -1, 1, 0), [](float v) { char b[16]; std::snprintf(b, 16, "%+.0f", v * 100); return std::string(b); }),
   fmt(pr("zoom", "ZOOM", 1, 4, 1), [](float v) { char b[16]; std::snprintf(b, 16, "X%.1f", v); return std::string(b); }),
   pct("drift", "DRIFT", 0), pct("trails", "TRAILS", 0), OP("dither", "DITHER", {"GRID", "NOISE", "LINES", "FLAT"}, 0),
   pct("flash", "FLASH", 0.8f), OP("flashst", "FLASH TYPE", {"BRIGHT", "INVERT"}, 0), pct("glitch", "GLITCH", 0.6f),
   fmt(ST("clipb", "VIDEO B", 0, 64, 0), [](float v) { char b[16]; if (v < 0.5f) return std::string("OFF"); std::snprintf(b, 16, "%.0f", v); return std::string(b); }), pct("mix", "MIX", 0.5f), OP("source", "SOURCE", {"CLIPS", "CAMERA", "PIXELS"}, 0), pct("moddepth", "MOD DEPTH", 0.5f), OP("moddir", "MOD WAY", {"BOTH", "UP", "DOWN"}, 0), ACT("rec", "RECORD STAGE")}, 46, 68, false, [] { return new Stage(); }});

}  // namespace tb
