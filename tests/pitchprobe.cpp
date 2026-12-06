// Offline test: what PITCH TO NOTES (each MODE) and LISTEN make of a sound file.
// Usage: timbient_pitchprobe file.wav [snap 0/1] [sensitivity 0-1]
#include "../src/ui/ui.h"
#include "../src/app/audio_files.h"
#include <cstdio>
#include <cstdlib>
#include <map>
using namespace tb;

int main(int argc, char** argv) {
  if (argc < 2) { std::printf("usage: %s file.wav [snap] [sensitivity]\n", argv[0]); return 1; }
  std::string err; AudioBuf* src = decodeAudio(argv[1], 600, err, true); if (!src) { std::printf("could not read: %s\n", err.c_str()); return 1; }
  const float snap = argc > 2 ? (float)std::atof(argv[2]) : 0, sens = argc > 3 ? (float)std::atof(argv[3]) : 0.6f;
  std::printf("%s: %.1f s at %.0f Hz\n", argv[1], src->dur(), src->sr);
  const char* MODES[] = {"SINGLE", "CHORDS", "LOUDEST"};
  for (int mode = 0; mode < 4; mode++) {   // (mode 3: LISTEN)
    Engine eng; eng.setSampleRate(48000); Ui ui(eng);
    UiMod* sm = ui.add("sample", 0, 20); AudioBuf* b = new AudioBuf(*src); eng.setBuffer(sm->m->id, b, 0); ui.set(sm, "mode", 0); ui.set(sm, "len", 1); ui.set(sm, "fade", 0.001f);
    UiMod* pn = ui.add(mode < 3 ? "pitchnotes" : "listen", 200, 20); ui.connect(sm, "OUT", pn, "IN");
    if (mode < 3) { ui.set(pn, "mode", (float)mode); ui.set(pn, "snap", snap); ui.set(pn, "sens", sens); }
    Event ev; ev.note = 60; ev.vel = 1; ev.len = (float)src->dur() + 1; eng.trigger(sm->m->id, 0, ev);
    std::vector<float> L(256), R(256); std::map<int, int> count; std::string line; int sent = 0; std::string last;
    const int blocks = (int)(src->dur() * 48000 / 256);
    for (int k = 0; k < blocks; k++) {
      eng.render(L.data(), R.data(), 256);
      if (mode < 3) {
        std::string now;
        if (mode == 1) { for (int i = 0; i < (int)pn->m->disp[7].load(); i++) now += noteName((int)pn->m->disp[3 + i].load()) + " "; }
        else { const int c = (int)pn->m->disp[2].load(); if (c >= 0) now = noteName(c); }
        if (!now.empty() && now != last) { sent++; if (mode == 1) { for (int i = 0; i < (int)pn->m->disp[7].load(); i++) count[(int)pn->m->disp[3 + i].load()]++; } else count[(int)pn->m->disp[2].load()]++;
          if (line.size() < 600) { char t[16]; std::snprintf(t, 16, "%.1fs ", k * 256 / 48000.0); line += t + now + " | "; } }
        last = now;
      } else if (k % (48000 * 4 / 256) == 0 && k > 0) { const int r = (int)pn->m->disp[0].load(), s = (int)pn->m->disp[1].load(); if (r >= 0 && s >= 0 && s < (int)scales().size()) { char t[64]; std::snprintf(t, 64, "%.0fs %s %s %.0f%% | ", k * 256 / 48000.0, KEY_NAMES[r], scales()[s].name, pn->m->disp[2].load() * 100); line += t; } }
    }
    if (mode < 3) {
      std::printf("\n%s: %d changes\n  first: %s\n  most sent:", MODES[mode], sent, line.c_str());
      std::vector<std::pair<int, int>> v(count.begin(), count.end()); std::sort(v.begin(), v.end(), [](auto& a, auto& b) { return a.second > b.second; });
      for (size_t i = 0; i < v.size() && i < 10; i++) std::printf(" %s x%d", noteName(v[i].first).c_str(), v[i].second); std::printf("\n");
    } else {
      const int r = (int)pn->m->disp[0].load(), s = (int)pn->m->disp[1].load();
      std::printf("\nLISTEN over time: %s\nLISTEN: key %s %s, sure %.0f%%\n", line.c_str(), r >= 0 ? noteName(r + 60).substr(0, noteName(r + 60).size() - 1).c_str() : "?", s >= 0 && s < (int)scales().size() ? scales()[s].name : "?", pn->m->disp[2].load() * 100);
    }
  }
  return 0;
}
