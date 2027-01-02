// The reverbs as the phone runs them: every TYPE, switched to while sound is playing, with long tails, in the phone's number mode.
// Built for ARM with Android's own tools and run on a pretend ARM processor (see build.yml). Says so and fails if anything jams or goes out of bounds
#include "../src/engine/engine.h"
#include "../src/engine/dsp.h"
#include "../src/ui/ui.h"
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <unistd.h>
using namespace tb;
int main() {
#if defined(__aarch64__)
  { uint64_t f; __asm__ __volatile__("mrs %0, fpcr" : "=r"(f)); f |= (1ull << 24); __asm__ __volatile__("msr fpcr, %0" : : "r"(f)); }
#endif
  int bad = 0; static float L[2048], R[2048];
  for (float sr : {48000.f, 44100.f}) for (int ty = 0; ty < 13; ty++) {
    Engine e; e.setSampleRate(sr); Ui ui(e); UiMod* o = ui.add("out", 300, 30); UiMod* d = ui.add("drone", 20, 30); UiMod* h = ui.add("reverb", 100, 30); UiMod* r = ui.add("reverb", 200, 30); ui.connect(d, "OUT", h, "IN"); ui.connect(h, "OUT", r, "IN"); ui.connect(r, "OUT", o, "IN");
    std::printf("%g type %d", sr, ty); std::fflush(stdout); alarm(240); double s = 0; int n = 0;
    auto run = [&](float secs, int k) { for (int i = 0; i < (int)(secs * sr / k); i++) { e.render(L, R, k); for (int j = 0; j < k; j++) { if (!std::isfinite(L[j]) || std::fabs(L[j]) > 4) bad++; s += L[j] * L[j]; n++; } } };
    run(0.05f, 192); ui.set(h, "size", 1); ui.set(h, "motion", 0.58f); ui.set(h, "mix", 0.68f); ui.set(r, "type", (float)ty); ui.set(r, "decay", 93.97f); ui.set(r, "size", 0.984f); ui.set(r, "pre", 0); ui.set(r, "tone", 6607); ui.set(r, "lowcut", 20); ui.set(r, "motion", 0.06f); ui.set(r, "mix", 0.31f); ui.set(r, "fall", 0.67f);
    run(0.3f, 960); run(0.5f, 89); ui.set(r, "decay", 100); run(0.3f, 441); std::printf(": %.1f dB\n", 10 * std::log10(s / n + 1e-20)); }
  const float odd = gOddDelay.load(); if (odd != 0) { bad++; std::printf("an absurd delay: %g\n", odd); }
  { DelayLine t; t.init(0.1f, 48000); t.write(1); for (float x : {INFINITY, -INFINITY, NAN, 1e30f, -1e30f, 5e6f}) if (!std::isfinite(t.read(x))) bad++; gOddDelay.store(0); }   // (and nothing handed to a delay line can jam it)
  std::printf(bad ? "WRONG: %d\n" : "reverbs: all fine\n", bad); return bad ? 1 : 0; }
