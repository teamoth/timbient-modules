// Offline test: what a blend costs the sound thread. Loads session A, plays it, then blends to session B the way the
// app does (a second engine, B's modules added while A keeps playing) and times every block, so a spike at the
// switch (or a cost that only builds up later) shows. Usage: timbient_blendcost a.tmbnt b.tmbnt [block] [blend secs]
#include "../src/ui/ui.h"
#include "../src/ui/session.h"
#include "../src/app/audio_files.h"
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <algorithm>
using namespace tb;

static void giveSounds(Ui& ui, Engine& eng, const Json& f) {   // each module's sounds, from the file's pack
  const Json* pack = f.get("audio");
  for (auto& up : ui.mods) for (int k = 0; k < UiMod::SLOTS; k++) {
    const std::string& id = up->snd[k].id; if (id.empty() || !pack) continue;
    const Json* s = pack->get(id); if (!s) { std::printf("  sound %s: not in the file\n", id.c_str()); continue; }
    AudioBuf* b = fromBase64Pcm16(s->str("b64"), (float)s->num("sr", 48000), (int)s->num("ch", 1));
    if (b) { std::printf("  %s: sound %s, %.2fs\n", up->m->def->name.c_str(), id.c_str(), b->dur()); eng.setBuffer(up->m->id, b, k); }
  }
}

int main(int argc, char** argv) {
  if (argc < 3) { std::printf("usage: %s a.tmbnt b.tmbnt [block] [blend secs]\n", argv[0]); return 1; }
  const int B = argc > 3 ? std::atoi(argv[3]) : 256; const double blendSecs = argc > 4 ? std::atof(argv[4]) : 10; const float SR = 48000;
  Json fa, fb; if (!Json::parse(readFile(argv[1]), fa) || !Json::parse(readFile(argv[2]), fb)) { std::printf("could not read the files\n"); return 1; }
  Engine eA, eB; eA.setSampleRate(SR); eB.setSampleRate(SR); Ui ui(eA);
  std::vector<float> L(B), R(B); const double period = B / (double)SR;
  auto block = [&](Engine& e) { const auto t0 = std::chrono::steady_clock::now(); e.render(L.data(), R.data(), B); return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count() / period * 100; };
  auto report = [&](const char* what, std::vector<double>& v) { std::vector<double> s = v; std::sort(s.begin(), s.end()); double sum = 0; for (double x : v) sum += x;
    std::printf("%-34s avg %5.1f%%  median %5.1f%%  99%% %5.1f%%  worst %6.1f%% (block %d of %d)\n", what, sum / v.size(), s[s.size() / 2], s[s.size() * 99 / 100], s.back(), (int)(std::max_element(v.begin(), v.end()) - v.begin()), (int)v.size()); };
  auto t0 = std::chrono::steady_clock::now();
  loadPatch(ui, *patchIn(fa)); giveSounds(ui, eA, fa);
  std::printf("A loaded in %.1f ms\n", std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count() * 1000);
  std::vector<double> a; for (int i = 0; i < (int)(SR * 12 / B); i++) { a.push_back(block(eA)); eA.collectGarbage(); }
  std::vector<double> aWarm(a.begin() + a.size() / 2, a.end()); report("A alone (after 6 s)", aWarm);
  // the blend, as the app starts it: B's engine plays A inside it, B's modules come in, the fade goes
  eB.tempo.bpm.store(eA.tempo.bpm.load()); eB.blendFrom(&eA, blendSecs); ui.setEngine(eB);
  t0 = std::chrono::steady_clock::now(); loadPatch(ui, *patchIn(fb)); giveSounds(ui, eB, fb);
  std::printf("B loaded in %.1f ms (on the screen's thread)\n", std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count() * 1000);
  eB.blendGo();
  std::vector<double> sw; for (int i = 0; i < (int)(SR * (blendSecs + 4) / B); i++) { sw.push_back(block(eB)); eB.collectGarbage(); }
  std::printf("first blocks after the switch:"); for (int i = 0; i < 24 && i < (int)sw.size(); i++) std::printf(" %.0f", sw[i]); std::printf("\n");
  std::vector<double> mid(sw.begin() + 5, sw.begin() + (size_t)(SR * blendSecs / B * 0.9)); report("during the blend (both)", mid);
  std::vector<double> all(sw.begin(), sw.end()); report("the whole switch", all);
  // each second of the blend: where it gets heaviest
  std::printf("worst block in each second:"); const int per = (int)(SR / B); for (size_t s = 0; s * per < sw.size(); s++) { double w = 0; for (size_t i = s * per; i < std::min(sw.size(), (s + 1) * per); i++) w = std::max(w, sw[i]); std::printf(" %.0f", w); } std::printf("\n");
  std::vector<double> b; for (int i = 0; i < (int)(SR * 8 / B); i++) { b.push_back(block(eB)); eB.collectGarbage(); }
  report("B alone (after the blend)", b);
  return 0;
}
