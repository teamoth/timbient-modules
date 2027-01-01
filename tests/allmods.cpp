#include "../src/engine/hitwatch.h"
#include <set>
#include <ctime>
#include <thread>
#include <cstdlib>
// Offline test: play every module type in a small patch for a few seconds; check the sound stays finite and
// reasonably loud, and report what each one costs. Then, if a session file is given, load it and render it.
#include "../src/ui/ui.h"
#include "../src/ui/session.h"
#include "../src/ui/help.h"
#include "../src/engine/fft.h"
#include "../src/engine/params.h"
namespace tb { bool euclidHit(int i, int steps, int hits, int rot); }
#include "../src/ui/theme.h"
#include <random>
#include <map>
#include <chrono>
#include <array>
#include <cstdio>
#include <cstring>
using namespace tb;

static const float RATE = std::getenv("TB_RATE") ? (float)std::atof(std::getenv("TB_RATE")) : 48000.f;   // TB_RATE=96000 tries another rate
struct Result { float peak = 0, rms = 0; int bad = 0; double cost = 0; };
static Result run(Engine& eng, float secs) {
  Result r; std::vector<float> L(256), R(256); const int blocks = (int)(eng.sr * secs / 256); double sq = 0; long n = 0;
  const auto t0 = std::chrono::steady_clock::now();
  for (int b = 0; b < blocks; b++) { eng.render(L.data(), R.data(), 256); for (int i = 0; i < 256; i++) { if (!std::isfinite(L[i]) || !std::isfinite(R[i])) r.bad++; r.peak = std::max(r.peak, std::max(std::fabs(L[i]), std::fabs(R[i]))); sq += L[i] * L[i]; n++; } }
  r.cost = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count() / secs * 100; r.rms = (float)std::sqrt(sq / std::max(1L, n)); eng.collectGarbage(); return r;
}

static float sixV(const UiMod& u, const char* k) { const int i = u.m->def->paramIndex(k); return i >= 0 ? u.m->p[i].load() : 0.f; }
namespace tb { struct BarPeek { static auto& hits(Ui& u) { return u.barHits; } }; }
using tb::BarPeek;
int main(int argc, char** argv) {
  Engine eng; eng.setSampleRate(RATE); Ui ui(eng);
  int fails = 0;
  for (const ModuleDef* d : allDefs()) {
    if (d->type == "out" || d->type == "keys" || d->type == "qwerty" || d->type == "midi" || d->type == "midiout") continue;   // these need a device or a hand
    ui.clearPatch(); UiMod* out = ui.add("out", 300, 20); UiMod* clk = ui.add("clock", 0, 20); ui.set(clk, "sync", 0); ui.set(clk, "bpm", 100);
    UiMod* m = ui.add(d->type, 100, 20);
    if (d->cat == Cat::Voice) { ui.connect(clk, "PULSE", m, d->ins[0].name); ui.connect(m, "OUT", out, "IN"); }
    else if (d->cat == Cat::Proc) { UiMod* v = ui.add("pluck", 50, 20); ui.connect(clk, "PULSE", v, "TRIG"); ui.connect(v, "OUT", m, d->ins[0].name); ui.connect(m, "OUT", out, "IN");
      if (d->inIndex("TRIG") >= 0) ui.connect(clk, "PULSE", m, "TRIG"); if (d->inIndex("KEY") >= 0) ui.connect(clk, "BAR", m, "KEY"); }
    else if (d->cat == Cat::Mod) { UiMod* v = ui.add("pluck", 50, 20); UiMod* f = ui.add("filter", 150, 20); ui.connect(clk, "PULSE", v, "TRIG"); ui.connect(v, "OUT", f, "IN"); ui.connect(f, "OUT", out, "IN");
      if (d->ins.size() && d->ins[0].type == PType::Trig) ui.connect(clk, "PULSE", m, d->ins[0].name); if (d->ins.size() && d->ins[0].type == PType::Audio) ui.connect(v, "OUT", m, "IN");
      ui.modulate(m, f, f->m->def->paramIndex("cut")); }
    else { UiMod* v = ui.add("pluck", 150, 20); ui.connect(m, d->outs[0].name, v, "TRIG"); ui.connect(v, "OUT", out, "IN");
      if (d->ins.size()) ui.connect(clk, "PULSE", m, d->ins[0].name);
      if (d->type == "tracker") { for (int i = 0; i < 16; i += 2) { m->m->seq[i * 2].store(60.f + i); m->m->seq[i * 2 + 1].store(0.8f); } } }
    if (d->type == "stretch") ui.set(m, "src", 1);  // stretch a file
    if (d->type == "looper") ui.set(m, "len", 1.5f);
    if (d->type == "sixteen") for (int k : {0, 4, 8, 12}) m->m->seq[Module::si(k, 1)].store(1);   // (it starts blank: some steps on, to hear it)   // (a short window, so it has heard something well within the 4 seconds)
    if (d->type == "sample" || d->type == "looper" || d->type == "stretch" || d->type == "breaks") {   // give it a sound: a few seconds of a gliding tone with some noise
      AudioBuf* b = new AudioBuf(); b->sr = 44100; b->d.resize(44100 * 3); float ph = 0; Rng rr(5);
      for (size_t i = 0; i < b->d.size(); i++) { ph += (220 + i * 0.003f) / 44100.f; b->d[i] = 0.6f * std::sin(TAU * ph) + 0.05f * rr.bi(); }
      eng.setBuffer(m->m->id, b); }
    const Result r = run(eng, 4);
    const bool silent = r.peak < 0.005f && d->type != "audioin" && d->type != "notes" && d->type != "stage" && d->type != "lens" && d->type != "scenes";   /* AUDIO IN: silent with nothing coming in; NOTES and STAGE make no sound */ if (r.bad || silent) fails++;
    std::printf("%-10s peak %.3f  rms %.4f  cost %5.2f%%%s%s\n", d->type.c_str(), r.peak, r.rms, r.cost, r.bad ? "  NOT FINITE" : "", silent ? "  SILENT" : "");
  }
  // every voice must follow the note it's given: its sound should repeat at the note's period (or a whole multiple of it)
  for (const ModuleDef* d : allDefs()) {
    if (d->cat != Cat::Voice || d->type == "sample" || d->type == "click" || d->type == "grains" || d->type == "euclid" || d->type == "breaks" || d->type == "drone" || d->type == "chaos" || d->type == "radio" || d->type == "pulsar") continue;   // (PULSAR runs by itself with nothing patched in: tested below)
    // noise bursts, grain clouds and drums don't follow a note
    bool ok = true; char msg[160] = ""; int lags[2] = {0, 0}, li = 0;
    for (float nt : {57.f, 69.f}) { Engine e2; e2.setSampleRate(RATE); Ui u2(e2); UiMod* o = u2.add("out", 0, 0); UiMod* v = u2.add(d->type, 0, 0); u2.connect(v, "OUT", o, "IN");
      if (d->paramIndex("env") >= 0) u2.set(v, "env", 1);
      std::vector<float> L(256), R(256), buf; for (int i = 0; i < 20; i++) e2.render(L.data(), R.data(), 256);
      Event ev; ev.note = nt; ev.vel = 1; e2.trigger(v->m->id, 0, ev);
      for (int i = 0; i < 60; i++) { e2.render(L.data(), R.data(), 256); if (i > 20) buf.insert(buf.end(), L.begin(), L.end()); }
      std::vector<double> ac(1400, 0.0); double bv = -1e18; for (int lag = 20; lag < 1400; lag++) { double sum = 0; for (size_t i = 0; i + lag < buf.size(); i++) sum += buf[i] * buf[i + lag]; ac[lag] = sum / (buf.size() - lag); bv = std::max(bv, ac[lag]); }
      int best = 0; for (int lag = 21; lag < 1399 && !best; lag++) if (ac[lag] >= 0.9 * bv && ac[lag] >= ac[lag - 1] && ac[lag] >= ac[lag + 1]) best = lag;   // the shortest repeat that matches nearly as well as any
      const double per = RATE / mtof(nt), k = std::round(best / per), err = std::fabs(best / per - k);
      lags[li++] = best; if (k < 1 || err > 0.06) ok = false; std::snprintf(msg + std::strlen(msg), 80, "  note %.0f repeats every %d (expect %.0f)", nt, best, per); e2.collectGarbage(); }
    if (std::fabs((double)lags[0] / std::max(1, lags[1]) - 1) < 0.1) ok = false;   // the two notes must not come out the same
    if (!ok) fails++;
    std::printf("%-10s pitch%s%s\n", d->type.c_str(), msg, ok ? "" : "  DOES NOT FOLLOW THE NOTE");
  }
  // every voice at once, all twelve notes each, to see the worst case
  { ui.clearPatch(); UiMod* out = ui.add("out", 300, 20); UiMod* h = ui.add("hops", 0, 0); ui.set(h, "rate", 20);
    for (const ModuleDef* d : allDefs()) if (d->cat == Cat::Voice) { UiMod* v = ui.add(d->type, 0, 0); ui.connect(h, "TRIG", v, "TRIG"); ui.connect(v, "OUT", out, "IN"); }
    const Result r = run(eng, 6); std::printf("ALL VOICES, 20 NOTES/S: peak %.3f cost %.1f%%%s\n", r.peak, r.cost, r.bad ? " NOT FINITE" : ""); }
  // a clock into a SWITCH socket: each pulse turns the module over (on, off, on...); and the cable survives saving
  { ui.clearPatch(); ui.add("out", 300, 20); UiMod* clk = ui.add("clock", 0, 20); UiMod* v = ui.add("pluck", 100, 20); ui.set(clk, "sync", 0); ui.set(clk, "bpm", 60); ui.set(clk, "div", 0);
    int po = 0; for (int k = 0; k < (int)clk->m->def->outs.size(); k++) if (clk->m->def->outs[k].name == "PULSE") po = k; const bool plugged = ui.connect(clk, po, v, SWITCH_PORT); int flips = 0; bool was = v->m->mute.load();
    for (int k = 0; k < 40; k++) { run(eng, 0.1f); if (v->m->mute.load() != was) { flips++; was = !was; } }
    const std::string S = serializePatch(ui).dump(); const bool saved = S.find("\"SWITCH\"") != std::string::npos;
    Json j; Json::parse(S, j); ui.clearPatch(); loadPatch(ui, j); bool back = false; for (auto& cb : ui.cables) if (cb.toPort == SWITCH_PORT) back = true;
    const bool ok = plugged && flips >= 2 && saved && back; if (!ok) fails++;
    std::printf("switch socket: plugged %d, turned over %d times in 4 s, saved %d, loaded %d%s\n", plugged, flips, saved, back, ok ? "" : "  WRONG"); }
  // TRACKER: output 2 plays only column 2; TRIG plays all four; no socket on STEP JUMP
  { ui.clearPatch(); UiMod* out = ui.add("out", 300, 20); UiMod* tr = ui.add("tracker", 0, 20); UiMod* a = ui.add("pluck", 100, 20); UiMod* b = ui.add("pluck", 100, 120); UiMod* lfo = ui.add("lfo", 0, 200);
    ui.set(tr, "sync", 0); ui.set(tr, "bpm", 120); ui.set(tr, "len", 4);
    for (int r = 0; r < 4; r++) tr->m->seq[Module::si(r, 1)].store(60.f); tr->m->seq[Module::si(0, 0)].store(48.f);
    ui.connect(tr, tr->m->def->outIndex("CHN 2"), a, a->m->def->inIndex("TRIG")); ui.connect(tr, tr->m->def->outIndex("TRIG"), b, b->m->def->inIndex("TRIG"));
    ui.connect(a, "OUT", out, "IN"); ui.connect(b, "OUT", out, "IN");
    run(eng, 2.1f); const int f2 = tr->m->fires[tr->m->def->outIndex("CHN 2")].load(), ft = tr->m->fires[0].load();
    const bool nm = !ui.modulate(lfo, tr, tr->m->def->paramIndex("estep"));
    const bool ok = f2 >= 6 && ft >= f2 + 1 && nm; if (!ok) fails++;
    std::printf("tracker columns: out 2 %d, trig %d, step jump unmodulatable %d%s\n", f2, ft, nm, ok ? "" : "  WRONG"); }
  // DUPLICATE (as the app does it): a Tracker copy keeps its steps and settings, gets no cables
  { ui.clearPatch(); UiMod* out = ui.add("out", 300, 20); UiMod* tr = ui.add("tracker", 0, 20); UiMod* v = ui.add("pluck", 100, 20); ui.connect(tr, 0, v, v->m->def->inIndex("TRIG"));
    ui.set(tr, "len", 7); tr->m->seq[Module::si(3, 2)].store(65); tr->m->mute.store(true);
    Json data = serializePatch(ui); Json* mods = data.getm("mods"); int maxId = 0; Json copy; for (auto& m : mods->a) { maxId = std::max(maxId, (int)m.num("id")); if ((int)m.num("id") == tr->m->id) copy = m; }
    copy.set("id", Json::number(maxId + 1)); copy.set("x", Json::number(12)); mods->push(copy); std::vector<std::pair<UiMod*, int>> sc; applyPatch(ui, data, sc);
    UiMod* d = ui.byId(maxId + 1); int cab = 0; for (auto& c : ui.cables) if (c.from == maxId + 1 || c.to == maxId + 1) cab++;
    const bool ok = d && d->m->def->type == "tracker" && d->m->seq[Module::si(3, 2)].load() == 65 && (int)d->m->p[d->m->def->paramIndex("len")].load() == 7 && d->m->mute.load() && cab == 0 && ui.cables.size() == 1;
    if (!ok) fails++; std::printf("duplicate: %s%s\n", d ? "made" : "none", ok ? "" : "  WRONG"); }
  // NOTE LOOPER: CHANCE 0 plays nothing; RANDOM RHYTHM keeps the notes, moves them onto the grid, first on the downbeat; UNDO RANDOM puts them back
  { ui.clearPatch(); ui.add("out", 300, 20); UiMod* nl = ui.add("nloop", 0, 20); UiMod* v = ui.add("pluck", 100, 20); ui.connect(nl, 0, v, v->m->def->inIndex("TRIG"));
    Module* m = nl->m; const float T[6] = {0.1f, 1.3f, 1.3f, 2.7f, 5.2f, 6.9f}; for (int i = 0; i < 6; i++) { m->ev[i * 4].store(T[i]); m->ev[i * 4 + 1].store(60.f + i); m->ev[i * 4 + 2].store(0.8f); m->ev[i * 4 + 3].store(0); } m->evN.store(6);
    ui.set(nl, "lenb", 8); ui.set(nl, "chance", 0); run(eng, 3); const int f0 = m->fires[0].load(); ui.set(nl, "chance", 1); run(eng, 3); const int f1 = m->fires[0].load() - f0;
    eng.action(m->id, "rrhythm"); run(eng, 0.05f); bool grid = true; float first = 99; int chordSame = m->ev[1 * 4].load() == m->ev[2 * 4].load();
    for (int i = 0; i < 6; i++) { const float t = m->ev[i * 4].load(); first = std::min(first, t); if (std::fabs(t * 4 - std::round(t * 4)) > 1e-3f) grid = false; }
    eng.action(m->id, "urand"); run(eng, 0.05f); bool back = true; for (int i = 0; i < 6; i++) if (std::fabs(m->ev[i * 4].load() - T[i]) > 1e-4f) back = false;
    const bool ok = f0 == 0 && f1 > 0 && grid && first == 0 && chordSame && back; if (!ok) fails++;
    std::printf("note looper: chance 0 -> %d, 1 -> %d, random rhythm on grid %d, first %.2f, chord kept %d, undo %d%s\n", f0, f1, grid, first, chordSame, back, ok ? "" : "  WRONG"); }
  // NOTE LOOPER: RANDOM RHYTHM moves dense, already-even notes too (20 notes on the 1/16s of 4 beats)
  { ui.clearPatch(); ui.add("out", 300, 20); UiMod* nl = ui.add("nloop", 0, 20); Module* m = nl->m; ui.set(nl, "lenb", 4); ui.set(nl, "quant", 1);
    for (int i = 0; i < 20; i++) { m->ev[i * 4].store(i * 0.2f); m->ev[i * 4 + 1].store(60.f + i % 7); m->ev[i * 4 + 2].store(0.8f); m->ev[i * 4 + 3].store(0); } m->evN.store(20);
    int moved = 0; for (int r = 0; r < 3; r++) { float before[20]; for (int i = 0; i < 20; i++) before[i] = m->ev[i * 4].load(); eng.action(m->id, "rrhythm"); run(eng, 0.02f);
      int ch = 0; for (int i = 0; i < 20; i++) if (std::fabs(m->ev[i * 4].load() - before[i]) > 1e-4f) ch++; if (ch > 0) moved++; }
    const bool ok = moved == 3; if (!ok) fails++; std::printf("random rhythm, dense: changed %d of 3 presses%s\n", moved, ok ? "" : "  WRONG"); }
  // TOMBOLA: its balls' notes go into the session and come back
  { ui.clearPatch(); ui.add("out", 300, 20); UiMod* tb = ui.add("tombola", 0, 20); for (float nt : {60.f, 64.f, 67.f}) { Event ev; ev.note = nt; eng.trigger(tb->m->id, tb->m->def->inIndex("ADD"), ev); }
    run(eng, 0.2f); const std::string S = serializePatch(ui).dump(); Json j; Json::parse(S, j); ui.clearPatch(); loadPatch(ui, j); run(eng, 0.2f);
    int balls = 0; for (auto& um : ui.mods) if (um->m->def->type == "tombola") balls = (int)um->m->disp[2].load();
    const bool ok = balls == 3; if (!ok) fails++; std::printf("tombola balls kept: %d%s\n", balls, ok ? "" : "  WRONG"); }
  // DUCKER: a loud sound into SIDE pushes IN down
  { float lv[2]; for (int k = 0; k < 2; k++) { ui.clearPatch(); UiMod* out = ui.add("out", 300, 20); UiMod* tn = ui.add("tone", 0, 20); UiMod* dk = ui.add("ducker", 100, 20); UiMod* clk = ui.add("clock", 0, 120); ui.set(clk, "sync", 0);
      ui.connect(clk, "PULSE", tn, "TRIG"); ui.connect(tn, "OUT", dk, "IN"); ui.connect(dk, "OUT", out, "IN"); ui.set(dk, "dip", 60);
      if (k) { UiMod* ns = ui.add("pluck", 0, 200); UiMod* c2 = ui.add("clock", 0, 260); ui.set(c2, "sync", 0); ui.set(c2, "bpm", 240); ui.connect(c2, "PULSE", ns, "TRIG"); ui.connect(ns, "OUT", dk, "SIDE"); }
      run(eng, 1); lv[k] = dk->m->outLev[0].load(); Result r = run(eng, 3); lv[k] = r.rms; }
    const bool ok = lv[1] < lv[0] * 0.8f; if (!ok) fails++; std::printf("ducker side: without %.4f, with %.4f%s\n", lv[0], lv[1], ok ? "" : "  WRONG"); }
  // VOICES: MONO plays one note at a time (POLY overlaps them); GLIDE slides between notes
  { float rm[2]; for (int k = 0; k < 2; k++) { ui.clearPatch(); UiMod* out = ui.add("out", 300, 20); UiMod* v = ui.add("pad", 100, 20); ui.connect(v, "OUT", out, "IN"); ui.set(v, "poly", (float)k);
      for (int i = 0; i < 6; i++) { Event ev; ev.note = 48.f + i * 4; eng.trigger(v->m->id, 0, ev); run(eng, 0.05f); } rm[k] = run(eng, 0.3f).rms; }
    const bool ok = rm[1] < rm[0] * 0.7f; if (!ok) fails++; std::printf("voices: poly rms %.4f, mono rms %.4f%s\n", rm[0], rm[1], ok ? "" : "  WRONG"); }
  // FOLLOWER: CLOCK fires on each hit of a beat
  { ui.clearPatch(); ui.add("out", 300, 20); UiMod* clk = ui.add("clock", 0, 20); ui.set(clk, "sync", 0); ui.set(clk, "bpm", 120); UiMod* v = ui.add("pluck", 100, 20); UiMod* fo = ui.add("follow", 200, 20);
    ui.connect(clk, "PULSE", v, "TRIG"); ui.connect(v, "OUT", fo, "IN"); run(eng, 4); const int hits = fo->m->fires[1].load(), beats = clk->m->fires[0].load();
    const bool ok = hits >= beats - 2 && hits <= beats + 2; if (!ok) fails++; std::printf("follower clock: %d hits for %d notes%s\n", hits, beats, ok ? "" : "  WRONG"); }
  // LISTEN: hears the tempo of a beat
  { ui.clearPatch(); ui.add("out", 300, 20); UiMod* clk = ui.add("clock", 0, 20); ui.set(clk, "sync", 0); ui.set(clk, "bpm", 100); UiMod* v = ui.add("click", 100, 20); UiMod* li = ui.add("listen", 200, 20);
    ui.connect(clk, "PULSE", v, "TRIG"); ui.connect(v, "OUT", li, "IN"); run(eng, 10); const float bp = li->m->disp[19].load();
    const bool ok = std::fabs(bp - 100) < 3 || std::fabs(bp - 50) < 2 || std::fabs(bp - 200) < 4; if (!ok) fails++; std::printf("listen tempo: %.0f BPM (clock 100), sure %.0f%%%s\n", bp, li->m->disp[20].load() * 100, ok ? "" : "  WRONG"); }
  // CHANNELS STEREO: a sound with only a left side plays on the left
  { ui.clearPatch(); UiMod* out = ui.add("out", 300, 20); UiMod* sm = ui.add("sample", 0, 20); ui.connect(sm, "OUT", out, "IN");
    AudioBuf* b = new AudioBuf(); b->sr = 48000; b->d.resize(48000); b->r.assign(48000, 0.f); for (int i = 0; i < 48000; i++) b->d[i] = 0.5f * std::sin(i * 0.05f);
    eng.setBuffer(sm->m->id, b, 0); run(eng, 0.3f); float l = 0, r = 0; std::vector<float> L(256), R(256); for (int k = 0; k < 40; k++) { eng.render(L.data(), R.data(), 256); for (int i = 0; i < 256; i++) { l = std::max(l, std::fabs(L[i])); r = std::max(r, std::fabs(R[i])); } }
    const bool ok = l > 0.05f && r < l * 0.05f; if (!ok) fails++; std::printf("stereo sample: left %.3f right %.4f%s\n", l, r, ok ? "" : "  WRONG"); }
  // KEY JOURNEY: a sequence of keys into a sequencer's KEY socket, one a bar; saved and loaded with the steps; unplugged, the sequencer's own
  { ui.clearPatch(); ui.add("out", 300, 20); eng.tempo.bpm.store(120); eng.key.root.store(0); eng.key.scale.store(0);
    UiMod* j = ui.add("journey", 0, 20); UiMod* cl = ui.add("clump", 100, 20); ui.set(j, "every", 1); ui.set(j, "steps", 3);
    const int keysWanted[3] = {2, 7, 9}; for (int i = 0; i < 8; i++) { j->m->seq[Module::si(i, 0)].store(i < 3 ? (float)keysWanted[i] : -1.f); j->m->seq[Module::si(i, 0) + 1].store(i == 2 ? 10.f + 4 : 0.8f); }   // D, G, A (step 3 in scale 4)
    const bool plugged = ui.connect(j, 0, cl, KEY_PORT);
    run(eng, 0.2f); const int k0 = cl->m->keyIn.load(); run(eng, 2.0f); const int k1 = cl->m->keyIn.load(); run(eng, 2.0f); const int k2 = cl->m->keyIn.load(), s2 = cl->m->scaleIn.load(); run(eng, 2.0f); const int k3 = cl->m->keyIn.load();
    const std::string S = serializePatch(ui).dump(); Json jj; Json::parse(S, jj); ui.clearPatch(); loadPatch(ui, jj); UiMod* j2 = nullptr; for (auto& um : ui.mods) if (um->m->def->type == "journey") j2 = um.get();
    const bool steps = j2 && std::lround(j2->m->seq[Module::si(1, 0)].load()) == 7 && std::lround(j2->m->seq[Module::si(2, 0) + 1].load()) == 14;
    const bool ok = plugged && k0 == 2 && k1 == 7 && k2 == 9 && s2 == 4 && k3 == 2 && steps; if (!ok) fails++;
    std::printf("key journey: %d %d %d (scale %d) %d (D G A, D again), steps saved %d%s\n", k0, k1, k2, s2, k3, steps, ok ? "" : "  WRONG"); }
  // KEY JOURNEY: SUGGEST fills smooth steps (each a fifth from the last); SHUFFLE plays each once before repeating; an old session gets steps
  { ui.clearPatch(); eng.key.root.store(2); eng.key.scale.store(0); UiMod* j = ui.add("journey", 0, 20); ui.set(j, "steps", 8); run(eng, 0.05f); eng.action(j->m->id, "suggest"); run(eng, 0.05f);
    bool smooth = true; for (int i = 0; i < 8; i++) { const int a = (int)std::lround(j->m->seq[Module::si(i, 0)].load()), b2 = (int)std::lround(j->m->seq[Module::si((i + 1) % 8, 0)].load()); const int dk = ((b2 - a) % 12 + 12) % 12; if (!(dk == 0 || dk == 5 || dk == 7)) smooth = false; }   /* each a fifth from the last, round the end too */
    ui.set(j, "order", 3); ui.set(j, "moves", 1); ui.set(j, "every", 1); eng.tempo.bpm.store(240); std::set<int> seen; for (int k = 0; k < 48; k++) { run(eng, 0.25f); seen.insert((int)j->m->disp[8].load()); }   /* twelve bars: SHUFFLE has played every step by then */
    const char* old = R"({"v":2,"w":2,"mods":[{"id":1,"type":"journey","x":0,"y":20,"p":{"path":2,"dir":0,"every":3}}],"cables":[]})";
    Json jj; Json::parse(old, jj); ui.clearPatch(); loadPatch(ui, jj); run(eng, 0.1f); int filled = 0; for (auto& um : ui.mods) if (um->m->def->type == "journey") for (int i = 0; i < 4; i++) if (um->m->seq[Module::si(i, 0)].load() >= 0) filled++;
    const bool ok = smooth && seen.size() == 8 && filled == 4; if (!ok) fails++; eng.key.root.store(2); eng.key.scale.store(0);
    std::printf("key journey: suggest smooth %d, shuffle visited %zu of 8 steps in 12 bars, an old one gets %d steps%s\n", smooth, seen.size(), filled, ok ? "" : "  WRONG"); }
  // SOUND EDITOR: FADE OUT twice is steeper, DELETE shortens with a smooth join, NORMALISE, its UNDO; app UNDO leaves it open
  { ui.clearPatch(); UiMod* sm = ui.add("sample", 0, 20); std::vector<float> L(48000, 0.25f); ui.openEditor(sm->m->id, 0, "TEST", std::move(L), 48000);
    Canvas cv; cv.resize(400, 300); auto press = [&](int id) { cv.beginFrame(); ui.draw(cv, 0.016f); for (auto& b : ui.edBtns) if (b.id == id) { ui.pointerDown(b.x + 2, b.y + 2); ui.pointerUp(b.x + 2, b.y + 2); return true; } return false; };
    ui.ed.a = 0.5; ui.ed.b = 1.0; press(11); const float f1 = ui.ed.d[36000]; press(11); const float f2 = ui.ed.d[36000];   // halfway through the fade: 1/2, then 1/4
    press(6); press(6); ui.ed.a = 0.25; ui.ed.b = 0.5; press(13); const size_t n1 = ui.ed.d.size(); float jump = 0; for (size_t i = 1; i < n1; i++) jump = std::max(jump, std::fabs(ui.ed.d[i] - ui.ed.d[i - 1]));
    ui.ed.a = 0; ui.ed.b = 0.2; press(9); const float nm = ui.ed.d[4800]; press(6); const float un = ui.ed.d[4800];
    ui.pointerDown(5, 3); const bool stillOpen = ui.ed.open; press(17); const bool asks = ui.ed.open; press(17);   /* (17: CLOSE) */ const bool shut = !ui.ed.open;
    const bool ok = std::fabs(f1 - 0.125f) < 0.01f && std::fabs(f2 - 0.0625f) < 0.01f && std::abs((long)n1 - 36000) < 400 && jump < 0.01f && std::fabs(nm - 0.95f) < 0.01f && std::fabs(un - 0.25f) < 0.01f && stillOpen && asks && shut;
    if (!ok) fails++;
    std::printf("sound editor: fades %.3f %.3f, delete -> %zu (biggest step %.4f), normalise %.2f, undo %.2f, open after bar tap %d, close asks %d then closes %d%s\n", f1, f2, n1, jump, nm, un, stillOpen, asks, shut, ok ? "" : "  WRONG"); }
  // taking away a playing SAMPLE: it's gone in about a second (not left ringing for 20)
  { ui.clearPatch(); UiMod* out = ui.add("out", 300, 20); UiMod* sm = ui.add("sample", 0, 20); ui.connect(sm, "OUT", out, "IN"); AudioBuf* b = new AudioBuf(); b->d.assign(48000 * 30, 0.3f); eng.setBuffer(sm->m->id, b);
    ui.set(sm, "trig", 1); eng.trigger(sm->m->id, 0, Event{}); const float pk0 = run(eng, 0.5f).peak; const int id = sm->m->id; ui.removeGently(sm); float gone = -1;
    for (int k = 0; k < 40; k++) { run(eng, 0.1f); if (!eng.byId(id)) { gone = (k + 1) * 0.1f; break; } }
    const bool ok = gone > 0 && gone < 1.6f; if (!ok) fails++; std::printf("playing sample taken away: gone after %.1fs (was playing at %.2f)%s\n", gone, pk0, ok ? "" : "  WRONG"); }
  // every slider: its ends and default map to and from the slider without NaN (an exponential slider can't start at 0)
  { int bad = 0; std::string which; for (auto* d : allDefs()) for (auto& q : d->params) { if (!q.opts.empty() || q.act) continue;
      for (float v : {q.min, q.max, q.def}) { const float n = q.toNorm(v), b = q.fromNorm(n); if (!std::isfinite(n) || !std::isfinite(b) || std::fabs(b - v) > 1e-3f * std::max(1.f, std::fabs(v))) { bad++; which += " " + d->type + "." + q.key; break; } } }
    if (bad) fails++; std::printf("sliders map cleanly: %s%s\n", bad ? "NO:" : "all", which.c_str()); }
  // SAMPLER: REPLACE records what comes in; 1 BAR stops by itself; OVERDUB layers on (louder each pass); MONITOR WHILE REC
  { ui.clearPatch(); eng.tempo.bpm.store(120); UiMod* out = ui.add("out", 300, 20); UiMod* src = ui.add("tone", 0, 20); UiMod* sm = ui.add("sample", 100, 20);
    ui.connect(src, "OUT", sm, "IN"); ui.connect(sm, "OUT", out, "IN");
    { const int at = src->m->def->paramIndex("atk"); src->m->p[at + 2].store(1); src->m->p[at + 3].store(60); }
    Event nt; nt.note = 60; nt.vel = 1; eng.trigger(src->m->id, 0, nt); run(eng, 0.3f);
    AudioBuf* rb = new AudioBuf(); rb->sr = 48000; rb->d.assign(48000 * 60, 0.f); rb->r.assign(48000 * 60, 0.f); eng.setBuffer(sm->m->id, rb, 99); run(eng, 0.05f);
    ui.set(sm, "rec", 1); const float hearRec = run(eng, 1.0f).rms; ui.set(sm, "rec", 0); run(eng, 0.05f);
    const int take1 = (int)sm->m->disp[42].load(); const float n1 = sm->m->disp[43].load(); double e1 = 0; for (long i = 0; i < (long)n1; i++) e1 += rb->d[i] * rb->d[i]; const float rms1 = (float)std::sqrt(e1 / std::max(1.f, n1));
    const float quietAfter = run(eng, 0.3f).rms;   // MONITOR WHILE REC: quiet again (no sound kept here, in the test)
    eng.action(sm->m->id, "taken"); ui.set(sm, "reclen", 1); ui.set(sm, "rec", 1); run(eng, 2.3f); const float n2 = sm->m->disp[43].load(); const bool stopped = sm->m->p[sm->m->def->paramIndex("rec")].load() < 0.5f;
    eng.action(sm->m->id, "taken"); ui.set(sm, "reclen", 0);
    AudioBuf* one = new AudioBuf(); one->sr = 48000; one->d.assign(48000, 0.f); for (int i = 0; i < 48000; i++) one->d[i] = 0.3f * std::sin(i * 0.01f); eng.setBuffer(sm->m->id, one, 0);
    ui.set(sm, "recmode", 1); ui.set(sm, "keep", 0.8f); run(eng, 0.1f); ui.set(sm, "rec", 1); run(eng, 2.5f); ui.set(sm, "rec", 0); run(eng, 0.1f);
    const float n3 = sm->m->disp[43].load(); double e3 = 0; for (long i = 0; i < 48000; i++) e3 += rb->d[i] * rb->d[i]; const float rms3 = (float)std::sqrt(e3 / 48000);
    const bool ok = take1 == 1 && std::fabs(n1 - 48000) < 600 && rms1 > 0.05f && hearRec > 0.02f && quietAfter < 0.005f && std::fabs(n2 - 96000) < 300 && stopped && std::fabs(n3 - 48000) < 2 && rms3 > rms1 * 0.9f;
    if (!ok) fails++;
    std::printf("sampler: take %d of %.0f samples (rms %.3f), heard while recording %.3f, quiet after %.4f; 1 bar -> %.0f, stopped %d; overdub %.0f (rms %.3f)%s\n", take1, n1, rms1, hearRec, quietAfter, n2, stopped, n3, rms3, ok ? "" : "  WRONG"); }
  // an old session's TAPE LOOP comes back as a SAMPLER set to OVERDUB, its cables kept
  { const char* old = R"({"v":2,"w":2,"mods":[{"id":1,"type":"out","x":300,"y":20,"p":{}},{"id":2,"type":"tloop","x":0,"y":20,"p":{"keep":0.6,"len":8,"level":0.5}},{"id":3,"type":"tone","x":0,"y":120,"p":{}}],
      "cables":[{"f":2,"fp":"OUT","t":1,"tp":"A","ty":"audio"},{"f":3,"fp":"OUT","t":2,"tp":"IN","ty":"audio"}]})";
    Json j; Json::parse(old, j); ui.clearPatch(); loadPatch(ui, j); UiMod* sm = nullptr; for (auto& um : ui.mods) if (um->m->def->type == "sample") sm = um.get();
    int cab = 0; for (auto& c : ui.cables) if (sm && (c.to == sm->m->id || c.from == sm->m->id)) cab++;
    const bool ok = sm && std::fabs(sm->m->p[sm->m->def->paramIndex("keep")].load() - 0.6f) < 1e-4f && sm->m->p[sm->m->def->paramIndex("recmode")].load() > 0.5f && sm->m->p[sm->m->def->paramIndex("len")].load() > 0.99f && cab == 2;
    if (!ok) fails++; std::printf("old tape loop -> sampler %d, keep and overdub kept, %d cables%s\n", sm != nullptr, cab, ok ? "" : "  WRONG"); }
  // GRAIN LOOPER LIVE: grains straight from what comes in; FROZEN it keeps playing the window after the input stops
  { ui.clearPatch(); UiMod* out = ui.add("out", 300, 20); UiMod* src = ui.add("tone", 0, 20); UiMod* gl = ui.add("looper", 100, 20); ui.connect(src, "OUT", gl, "IN"); ui.connect(gl, "OUT", out, "IN");
    ui.set(gl, "len", 4); const int at = src->m->def->paramIndex("atk"); src->m->p[at + 2].store(1); src->m->p[at + 3].store(3); src->m->p[at + 4].store(0.05f);
    Event nt; nt.note = 64; nt.vel = 1; eng.trigger(src->m->id, 0, nt); run(eng, 2.5f); const float liveR = run(eng, 0.5f).rms;
    ui.set(gl, "freeze", 1); run(eng, 3.0f); const float srcGone = src->m->disp[0].load(); (void)srcGone; const float frozenR = run(eng, 1.0f).rms;
    ui.set(gl, "freeze", 0); run(eng, 5.0f); const float afterR = run(eng, 1.0f).rms;   // listening again: the input is silent now, so the cloud dies away
    const bool def = gl->m->p[0].load() < 0.5f;
    const char* old = R"({"v":2,"w":2,"mods":[{"id":1,"type":"out","x":300,"y":20,"p":{}},{"id":2,"type":"looper","x":0,"y":20,"p":{"len":6}}],"cables":[]})";
    Json j; Json::parse(old, j); ui.clearPatch(); loadPatch(ui, j); bool held = false; for (auto& um : ui.mods) if (um->m->def->type == "looper") held = um->m->p[0].load() > 0.5f;
    const bool ok = def && liveR > 0.005f && frozenR > 0.005f && afterR < frozenR * 0.2f && held;   /* (sounding: how loud depends on where the grains land) */ if (!ok) fails++;
    std::printf("grain looper live: %.4f, frozen after the input stops %.4f, let go %.4f, new ones LIVE %d, old sessions HELD %d%s\n", liveR, frozenR, afterR, def, held, ok ? "" : "  WRONG"); }
  // STRETCH: the 2.7S window sounds, and its big windows (worked out on their own thread) never hold an audio block up
  { ui.clearPatch(); UiMod* out = ui.add("out", 300, 20); UiMod* src = ui.add("pad", 0, 20); UiMod* st = ui.add("stretch", 100, 20); ui.connect(src, "OUT", st, "IN"); ui.connect(st, "OUT", out, "IN");
    ui.set(st, "win", std::getenv("TB_WIN") ? std::atoi(std::getenv("TB_WIN")) : 6); ui.set(st, "amt", 8); const int at = src->m->def->paramIndex("atk"); src->m->p[at].store(0.01f); src->m->p[at + 2].store(1); src->m->p[at + 3].store(20);
    Event nt; nt.note = 57; nt.vel = 1; eng.trigger(src->m->id, 0, nt);
    std::vector<float> L(64), R(64); double worst = 0, worst2 = 0; double e2 = 0; long n = 0;
    const auto tStart = std::chrono::steady_clock::now();   // at four times real speed (the worker needs some real time, as it gets when the app plays)
    for (int k = 0; k < 48000 * 10 / 64; k++) { while (std::chrono::duration<double>(std::chrono::steady_clock::now() - tStart).count() < k * 64 / 48000.0 / 4) std::this_thread::sleep_for(std::chrono::microseconds(200));
      timespec c0, c1; clock_gettime(CLOCK_THREAD_CPUTIME_ID, &c0); eng.render(L.data(), R.data(), 64); clock_gettime(CLOCK_THREAD_CPUTIME_ID, &c1);   // this thread's own time (not the other's)
      const double ms = (c1.tv_sec - c0.tv_sec) * 1e3 + (c1.tv_nsec - c0.tv_nsec) / 1e6;
      if (k > 100) { if (ms > worst) { worst2 = worst; worst = ms; } else worst2 = std::max(worst2, ms); } /* the second slowest: one stray hiccup of the machine isn't the module's */ if (k > 48000 * 6 / 64) for (int i = 0; i < 64; i++) { e2 += L[i] * L[i]; n++; } }
    const float rms = (float)std::sqrt(e2 / std::max(1L, n)); const bool whole = std::fabs(st->m->def->params[st->m->def->paramIndex("amt")].fromNorm(0.37f) - std::round(st->m->def->params[st->m->def->paramIndex("amt")].fromNorm(0.37f))) < 1e-4f;
    const bool ok = rms > 0.002f && worst2 < 1.3 && whole; if (!ok) fails++;
    std::printf("stretch 2.7s window: rms %.4f, slowest 64-sample blocks %.2f, %.2f ms of work (a block lasts 1.33), whole-number STRETCH %d%s\n", rms, worst, worst2, whole, ok ? "" : "  WRONG"); }
  // ROW ORDER: VOICES first, GLIDE under PITCH, LEVEL last (PAN and WIDTH just above), on every module; nothing cut off
  { ui.clearPatch(); std::string bad;
    for (auto* d : allDefs()) { if (d->type == "out" || d->fixed) continue; UiMod* u = ui.add(d->type, 0, 0); const auto o = ui.shownRows(*u); auto at = [&](const char* k) { const int j = d->paramIndex(k); for (size_t r = 0; r < o.size(); r++) if ((int)o[r] == j) return (int)r; return -1; };
      const int lv = at("level"), pv = at("poly"), pi_ = at("pitch"), gl = d->type == "formant" ? at("pglide") : at("glide"), pn = at("pan");   /* FORMANT's "glide" is its MOVE TO */
      if (lv >= 0 && lv != (int)o.size() - 1) bad += " " + d->type + "(level)";
      if (pv > 0) bad += " " + d->type + "(voices)";
      if (gl >= 0 && pi_ >= 0 && d->type != "tone" && gl != pi_ + 1) bad += " " + d->type + "(glide)";
      if (pn >= 0 && lv >= 0 && pn < lv - 2) bad += " " + d->type + "(pan)"; ui.remove(u); }
    const auto cut = ui.cutOff(); std::string cs; for (auto& c : cut) cs += "  [" + c + "]";
    const bool ok = bad.empty() && cut.empty(); if (!ok) fails++; std::printf("row order:%s; cut off:%s%s\n", bad.empty() ? " all as they should be" : bad.c_str(), cut.empty() ? " nothing" : cs.c_str(), ok ? "" : "  WRONG"); }
  // AUDIO IN: what the input brings, from the channels chosen, at GAIN
  { ui.clearPatch(); UiMod* out = ui.add("out", 300, 20); UiMod* ai = ui.add("audioin", 0, 20); ui.connect(ai, "OUT", out, "IN");
    AudioInput& I = eng.input; I.live.store(false); I.ch.store(4); I.frames = 65536; I.buf.assign(I.frames * 4, 0.f); I.w.store(0); I.lag.store(512); I.live.store(true);
    std::vector<float> blk(256 * 4); float got[4] = {}; const float want[4] = {0.1f, 0.2f, 0.3f, 0.4f};
    auto feed = [&](float secs) { for (int k = 0; k < (int)(secs * 48000 / 256); k++) { for (int i = 0; i < 256; i++) for (int c = 0; c < 4; c++) blk[i * 4 + c] = want[c]; I.write(blk.data(), 256); run(eng, 256 / 48000.f); } };
    feed(0.2f); { std::vector<float> L(64), R(64); eng.render(L.data(), R.data(), 64); got[0] = ai->m->disp[0].load(); got[1] = ai->m->disp[1].load(); }
    ui.set(ai, "input", 4); feed(0.2f); got[2] = ai->m->disp[0].load(); ui.set(ai, "input", 6); feed(0.1f); const float missing = ai->m->disp[2].load();
    ui.set(ai, "input", 3); ui.set(ai, "gain", 6); feed(0.3f); got[3] = ai->m->disp[0].load(); I.live.store(false);
    const bool ok = std::fabs(got[0] - 0.1f) < 0.01f && std::fabs(got[1] - 0.2f) < 0.01f && std::fabs(got[2] - 0.3f) < 0.01f && missing > 1.5f && std::fabs(got[3] - 0.3f * 1.995f) < 0.03f; if (!ok) fails++;
    std::printf("audio in: 1+2 %.2f %.2f, 3 %.2f, 5 on a 4-in device -> %s, +6 dB %.3f%s\n", got[0], got[1], got[2], missing > 1.5f ? "not there" : "?", got[3], ok ? "" : "  WRONG"); }
  // ORBITS MUTATE: at 0 the notes stay put; turned up they move (never out of RANGE)
  { ui.clearPatch(); UiMod* ob = ui.add("orbits", 0, 20); ui.set(ob, "speed", 1); run(eng, 10); bool moved0 = false; for (int r = 0; r < 8; r++) if (std::fabs(ob->m->disp[17 + r].load()) > 0.5f) moved0 = true;
    ui.set(ob, "mutate", 1); run(eng, 20); int moved = 0; for (int r = 0; r < 5; r++) if (std::fabs(ob->m->disp[17 + r].load()) > 0.5f) moved++;
    const bool ok = !moved0 && moved >= 2; if (!ok) fails++; std::printf("orbits mutate: still at 0 %d, rings moved at full %d of 5%s\n", !moved0, moved, ok ? "" : "  WRONG"); }
  // HELP: every module, setting and socket has a note; the pointer resting on things finds them
  { std::string missing; int n = 0;
    for (auto* d : allDefs()) { if (helpModule(d->type).empty()) missing += " " + d->type; n++;
      for (auto& q : d->params) { if (helpParam(d, q).empty()) missing += " " + d->type + "." + q.key; n++; }
      for (int k = 0; k < (int)d->ins.size(); k++) { if (helpPort(d, false, k).empty()) missing += " " + d->type + "<" + d->ins[k].name; n++; }
      for (int k = 0; k < (int)d->outs.size(); k++) { if (helpPort(d, true, k).empty()) missing += " " + d->type + ">" + d->outs[k].name; n++; } }
    for (const char* o : {"M", "S", "B", "ON", "FOLD", "SWITCH", "KEYSOCKET", "CLOSE", "MODRING", "CABLE", "+ ADD", "SESSIONS", "SETTINGS", "UNDO", "REDO", "FOLD ALL", "OPEN ALL", "?", "FULLSCREEN", "WINDOW", "ZOOM", "AUDIO"})
      { if (helpOther(o).empty()) missing += std::string(" ") + o; n++; }
    ui.clearPatch(); UiMod* pd = ui.add("pad", 100, 40); UiMod* lf = ui.add("lfo", 10, 40); ui.connect(lf, 0, pd, pd->m->def->paramIndex("cut"));
    Canvas cv; cv.resize(400, 300); cv.beginFrame(); ui.draw(cv, 0.016f);
    const std::string onTitle = ui.helpAt(110 - ui.viewX, 43 - ui.viewY); std::string onRow; for (int yy = 20; yy < 90 && onRow.find("JUMP STRAIGHT TO -24") == std::string::npos; yy++) onRow = ui.helpAt(140 - ui.viewX + 0.f, (float)(pd->y + yy - ui.viewY));   /* PITCH, a row or two down */
    std::string stepNote; { UiMod* kj = ui.add("journey", 200, 150); ui.set(kj, "steps", 2); kj->m->seq[Module::si(0, 0)].store(2); kj->m->seq[Module::si(1, 0)].store(7); cv.beginFrame(); ui.draw(cv, 0.016f);
      for (int yy = 0; yy < 120 && stepNote.find("SMOOTH") == std::string::npos; yy++) stepNote = ui.helpAt((float)(kj->x - ui.viewX + 3 + 20), (float)(kj->y - ui.viewY + yy)); }   /* step 2 (G after D): one note changes */
    ui.setAddMenu(true); cv.beginFrame(); ui.draw(cv, 0.016f); std::string inMenu; { int mx, my; if (ui.menuItemAt("reverb", mx, my)) inMenu = ui.helpAt((float)mx + 2, (float)my + 2); } ui.setAddMenu(false);
    const bool ok = stepNote.find("SMOOTH: ONE NOTE") != std::string::npos && inMenu.rfind("Reverb|", 0) == 0 && missing.empty() && onTitle.rfind("Pad|", 0) == 0 && onRow.find("JUMP STRAIGHT TO -24") != std::string::npos;   /* the row under it is PITCH: its note tells of the octave jumps */ if (!ok) fails++;
    std::printf("help: %d notes, missing:%s; title %s; a row %s%s\n", n, missing.empty() ? " none" : missing.c_str(), onTitle.substr(0, 12).c_str(), onRow.substr(0, 20).c_str(), ok ? "" : "  WRONG"); }
  // MI VOICES: the chosen model's own names on its three rows (and help), and the LPG rows only where Plaits uses its gate
  { ui.clearPatch(); UiMod* mi = ui.add("mi", 0, 20); Canvas cv; cv.resize(300, 300);
    auto rows = [&] { return ui.shownRows(*mi).size(); }; ui.set(mi, "voice", 0); const size_t nA = rows(); ui.set(mi, "voice", 18); const size_t nK = rows();
    cv.beginFrame(); ui.draw(cv, 0.016f); std::string note; const auto o = ui.shownRows(*mi);
    for (size_t r = 0; r < o.size(); r++) if (mi->m->def->params[o[r]].key == "harm") { for (int y = 0; y < 200 && note.empty(); y++) { const std::string h = ui.helpAt((float)(mi->x - ui.viewX + 30), (float)(mi->y - ui.viewY + y)); if (h.rfind("DRIVE|", 0) == 0) note = h; } }
    const bool ok = nA == nK + 2 && !note.empty(); if (!ok) fails++; std::printf("mi voices: ANALOG %zu rows, KICK %zu (no LPG), KICK's first control: %s%s\n", nA, nK, note.substr(0, 40).c_str(), ok ? "" : "  WRONG"); }
  // SAMPLER LOOP keeps time: a pass every LENGTH exactly, however long FADE is (it used to come round FADE early)
  { ui.clearPatch(); UiMod* out = ui.add("out", 300, 20); UiMod* sm = ui.add("sample", 0, 20); ui.connect(sm, "OUT", out, "IN");
    AudioBuf* b = new AudioBuf(); b->sr = 48000; b->d.assign(48000, 0.f); for (int i = 0; i < 2400; i++) b->d[i] = 0.8f; eng.setBuffer(sm->m->id, b, 0); ui.set(sm, "fade", 0.2f);
    std::vector<float> L(64), R(64); std::vector<long> starts; bool above = false; long n = 0;
    for (int k = 0; k < 48000 * 6 / 64; k++) { eng.render(L.data(), R.data(), 64); for (int i = 0; i < 64; i++, n++) { const bool on = std::fabs(L[i]) > 0.05f; if (on && !above) starts.push_back(n); above = on; } }
    double per = 0; int cnt = 0; for (size_t i = 2; i < starts.size(); i++) { per += starts[i] - starts[i - 1]; cnt++; } per = cnt ? per / cnt / 48000.0 : 0;
    const bool ok = std::fabs(per - 1.0) < 0.003; if (!ok) fails++; std::printf("sampler loop: a pass every %.4fs (its length 1s, FADE 0.2s)%s\n", per, ok ? "" : "  WRONG"); }
  // BREAKS: a "break" whose every sample says where it is in it (0.1 at the start up to 0.5 at the end), so what comes out
  // shows which part plays when: in order and in time; CHOP out of order; REVERSE backwards; the BEATS guess
  { std::string res; bool ok = true; auto chk = [&](bool c, const std::string& w) { if (!c) { ok = false; res += " [" + w + "]"; } };
    chk(breakBeats(1.765) == 4 && breakBeats(7.06) == 16 && breakBeats(0.44) == 1 && breakBeats(3.2) == 8, "BEATS guessed (" + std::to_string(breakBeats(1.765)) + " " + std::to_string(breakBeats(7.06)) + " " + std::to_string(breakBeats(3.2)) + ")");
    ui.clearPatch(); UiMod* out = ui.add("out", 300, 20); UiMod* bk = ui.add("breaks", 0, 20); ui.connect(bk, "OUT", out, "IN"); eng.tempo.bpm.store(120);
    AudioBuf* b = new AudioBuf(); b->sr = 48000; b->d.resize(96000); for (size_t i = 0; i < b->d.size(); i++) b->d[i] = 0.1f + 0.4f * i / b->d.size(); eng.setBuffer(bk->m->id, b, 0);
    ui.set(bk, "beats", 4); ui.set(bk, "slices", 8); ui.set(bk, "level", 1); ui.set(out, "level", 1);   // 4 beats at 120: the 2 s break plays at its own speed, a slice every 0.25 s
    std::vector<float> L(64), R(64); auto grab = [&](float secs) { std::vector<float> o; for (int k = 0; k < (int)(48000 * secs / 64); k++) { eng.render(L.data(), R.data(), 64); o.insert(o.end(), bk->m->out[0][0].begin(), bk->m->out[0][0].begin() + 64); } return o; };   // (BREAKS' own output, before OUT)
    grab(0.3f); auto o = grab(4.f);
    auto where = [&](size_t i) { return (o[i] - 0.1f) / 0.4f; };   // what it read: back to a place in the break
    int ups = 0, wraps = 0, downs = 0; for (size_t i = 200; i + 200 < o.size(); i += 200) { const float d = where(i + 200) - where(i); if (d > 0) ups++; else if (d < -0.5f) wraps++; else downs++; }
    float m0 = 1e9f, m1 = -1e9f; for (float v : o) { m0 = std::min(m0, v); m1 = std::max(m1, v); }
    chk(ups > 80 && wraps >= 1 && wraps <= 3 && downs <= wraps + 2, "in order (" + std::to_string(ups) + " up, " + std::to_string(wraps) + " round, " + std::to_string(downs) + " down)");
    ui.set(bk, "rev", 1); o = grab(2.f); ups = downs = 0; for (size_t i = 3000; i + 300 < o.size(); i += 300) { const float d = where(i + 100) - where(i); if (d > 0.0005f) ups++; else if (d < -0.0005f) downs++; }
    chk(downs > ups * 3, "REVERSE: backwards (" + std::to_string(downs) + " down, " + std::to_string(ups) + " up)"); ui.set(bk, "rev", 0);
    ui.set(bk, "chop", 1); o = grab(4.f); int jumps = 0; for (size_t s = 1; s < 15; s++) { const size_t i = (size_t)(s * 0.25 * 48000) + 1200; const float w = where(i); const int sl = (int)(w * 8); if (sl != (int)((s + 1) % 8) && sl != (int)(s % 8)) jumps++; }
    chk(jumps >= 6, "CHOP: out of order (" + std::to_string(jumps) + " of 14)"); ui.set(bk, "chop", 0);
    ui.set(bk, "stut", 1); o = grab(2.f); int back = 0; for (size_t i = 300; i < o.size(); i += 300) if (where(i) - where(i - 300) < -0.02f && where(i) - where(i - 300) > -0.2f) back++;
    chk(back >= 8, "STUTTER: starts again within a slice (" + std::to_string(back) + ")"); ui.set(bk, "stut", 0);
    if (std::getenv("SHOT")) { UiMod* lv = ui.add("level", 120, 10); (void)lv; UiMod* qw = ui.add("qwerty", 10, 100); (void)qw; for (int i = 0; i < 36; i++) ui.qwKeys[i] = std::string(1, "ZSXDCVGBHNJMQ2W3ER5T6Y7UI9O0P[=]AFKL"[i]); eng.key.root.store(2); eng.key.scale.store(0); }
    if (std::getenv("SHOT")) { bk->snd[0].peaks.assign(64, 0.f); for (int k = 0; k < 64; k++) bk->snd[0].peaks[k] = (k % 8 == 0 ? 0.9f : k % 4 == 0 ? 0.6f : 0.25f); bk->snd[0].secs = 2; ui.set(bk, "chop", 0.3f); ui.viewX = ui.viewY = 0; bk->x = 10; bk->y = 10; grab(1.1f); Canvas sc; sc.resize(200, 200); sc.beginFrame(); ui.draw(sc, 0.016f); applyTheme(sc, presets()[0].second); sc.toRGBA();
      FILE* f = std::fopen("/tmp/breaks.ppm", "wb"); std::fprintf(f, "P6 %d %d 255\n", sc.W, sc.H); for (auto px : sc.rgba) { unsigned char rgb[3] = {(unsigned char)(px >> 16), (unsigned char)(px >> 8), (unsigned char)px}; std::fwrite(rgb, 1, 3, f); } std::fclose(f); }
    eng.tempo.bpm.store(100); ui.clearPatch(); if (!ok) fails++; std::printf("breaks:%s%s\n", ok ? " all fine" : "  WRONG", res.c_str()); }
  // ATTACK down to 0 (shown 0MS): straight in at full, clicky; at 0.5MS it still ramps
  { ui.clearPatch(); UiMod* out = ui.add("out", 300, 20); UiMod* an = ui.add("analog", 0, 20); ui.connect(an, "OUT", out, "IN"); const int ak = an->m->def->paramIndex("atk"); const ParamDef& q = an->m->def->params[ak];
    const bool range = std::fabs(q.min - ATK_MIN) < 1e-7f && fmtParam(q, ATK_MIN, 0) == "0MS" && fmtParam(q, 0.0005f, 0) == "0.5MS" && fmtParam(q, 0.05f, 0) == "50MS";
    auto onset = [&](float atk, float& first, float& peak) { ui.set(an, "atk", atk); ui.set(an, "rel", 0.05f); ui.set(an, "hold", 0.05f); run(eng, 0.4f); Event ev; ev.note = 48; ev.vel = 1; ev.len = 0.3f; eng.trigger(an->m->id, 0, ev);
      const int lat = eng.comp.win; std::vector<float> L(48 + lat), R(48 + lat); eng.render(L.data(), R.data(), 48 + lat); first = 0; peak = 0;   // (the master's limiter holds the sound back lat samples)
      for (int i = 0; i < 48; i++) { peak = std::max(peak, std::fabs(L[lat + i])); if (i < 24) first += std::fabs(L[lat + i]) / 24; } };
    float f0 = 0, p0 = 0, f5 = 0, p5 = 0; for (int i = 0; i < 40; i++) { float f, p; onset(ATK_MIN, f, p); f0 += f / 40; p0 += p / 40; onset(0.0005f, f, p); f5 += f / 40; p5 += p / 40; }   // (its wave starts anywhere: so, the average of a few)
    const bool ok = range && p0 > 0.02f && f0 > f5 * 1.3f; if (!ok) fails++;
    std::printf("attack: least is 0 (%s); first samples at 0 %.3f of %.3f, at 0.5ms %.3f of %.3f%s\n", range ? "shown 0MS" : "NOT", f0, p0, f5, p5, ok ? "" : "  WRONG"); ui.clearPatch(); }
  // STAGE: BRIGHT and MOVEMENT go out as modulation, each from its own socket: MOVEMENT plugged into a REVERB's MIX moves it, BRIGHT's level doesn't
  { ui.clearPatch(); UiMod* st = ui.add("stage", 0, 20); UiMod* rv = ui.add("reverb", 100, 20); const int mk = rv->m->def->paramIndex("mix"); ui.set(rv, "mix", 0.5f);
    const bool made = ui.modulate(st, rv, mk, st->m->def->outIndex("MOVEMENT"));
    st->m->disp[10].store(1); st->m->disp[11].store(0); run(eng, 0.5f); const float still = rv->m->eff[mk].load();
    st->m->disp[11].store(1); run(eng, 0.5f); const float moving = rv->m->eff[mk].load();
    const bool ok = made && std::fabs(still - 0.5f) < 0.3f && moving > still + 0.1f; if (!ok) fails++;
    std::printf("stage: MOVEMENT into a REVERB's MIX: plugged %d, still %.2f, moving %.2f%s\n", made, still, moving, ok ? "" : "  WRONG"); ui.clearPatch(); }
  // HIDE ON STAGE: kept with the session; the stage-only drawing leaves it out and puts everything back as it was
  { ui.clearPatch(); UiMod* a1 = ui.add("lfo", 0, 20); UiMod* b1 = ui.add("reverb", 100, 20); ui.modulate(a1, b1, b1->m->def->paramIndex("mix")); a1->stageHide = true;
    const std::string S = serializePatch(ui).dump(); Json j; Json::parse(S, j); ui.clearPatch(); loadPatch(ui, j); int hid = 0; for (auto& um : ui.mods) if (um->stageHide) hid++;
    const size_t nm = ui.mods.size(), nc = ui.cables.size(); Canvas cv; cv.resize(320, 200); cv.beginFrame(); ui.drawPatch(cv, true); bool folds = false; for (auto& um : ui.mods) if (um->fold) folds = true;
    const bool ok = hid == 1 && ui.mods.size() == nm && ui.cables.size() == nc && nc == 1 && !folds && ui.anyStageHidden(); if (!ok) fails++;
    std::printf("hide on stage: saved and loaded %d; after a stage drawing %zu modules, %zu cables, none left folded%s\n", hid, ui.mods.size(), ui.cables.size(), ok ? "" : "  WRONG"); ui.clearPatch(); }
  // BREAKS: KEEP PITCH on for a new one, off for one from a session saved before it
  { ui.clearPatch(); UiMod* bk = ui.add("breaks", 0, 20); const int ki = bk->m->def->paramIndex("keep"); const float fresh = bk->m->p[ki].load();
    Json j = serializePatch(ui); Json* mods = j.getm("mods"); for (auto& m : mods->a) if (m.str("type") == "breaks") { Json np = Json::object(); m.set("p", np); }
    const std::string S = j.dump(); Json jj; Json::parse(S, jj); ui.clearPatch(); loadPatch(ui, jj); float old = -1; for (auto& um : ui.mods) if (um->m->def->type == "breaks") old = um->m->p[ki].load();
    const bool ok = fresh == 1 && old == 0; if (!ok) fails++; std::printf("breaks: KEEP PITCH %.0f when new, %.0f from an older session%s\n", fresh, old, ok ? "" : "  WRONG"); ui.clearPatch(); }
  // a cable taken hold of near its output, and dropped on another output, moves its output end (its input end stays)
  { ui.clearPatch(); ui.viewX = ui.viewY = 0; UiMod* a1 = ui.add("pluck", 10, 40); UiMod* b1 = ui.add("pad", 10, 200); UiMod* rv = ui.add("reverb", 250, 120);
    ui.connect(a1, "OUT", rv, "IN"); Canvas cv; cv.resize(640, 400); cv.beginFrame(); ui.draw(cv, 0.016f);
    float ax, ay, bx, by; ui.cableEnds(ui.cables.back(), ax, ay, bx, by); float gx = ax, gy = ay; bool hitC = false; for (int r = 6; r < 60 && !hitC; r += 2) for (int dy = -r; dy <= r && !hitC; dy += 2) { const float px = ax + r, py = ay + dy; if (ui.cableAt((int)px, (int)py, 2.f) >= 0 && std::hypot(px - ax, py - ay) < std::hypot(px - bx, py - by)) { gx = px; gy = py; hitC = true; } }
    const int op = b1->m->def->outIndex("OUT"); const float tx = (float)ui.outJackX(*b1, op), ty = (float)(b1->y + ui.outJackY(*b1, op));
    ui.pointerDown(gx - ui.viewX, gy - ui.viewY); ui.pointerMove(gx - ui.viewX + 20, gy - ui.viewY + 20); ui.pointerMove(tx - ui.viewX, ty - ui.viewY); ui.pointerUp(tx - ui.viewX, ty - ui.viewY);
    bool fromB = false, fromA = false; for (auto& c : ui.cables) if (c.to == rv->m->id) { if (c.from == b1->m->id) fromB = true; if (c.from == a1->m->id) fromA = true; }
    const bool ok = fromB && !fromA; if (!ok) fails++; std::printf("cable moved at its output: now from the other output %d, the old one gone %d%s\n", fromB, !fromA, ok ? "" : "  WRONG"); ui.clearPatch(); }
  // CLOCK on SHARED: changing its BPM takes it onto its own tempo, leaving the session's alone
  { ui.clearPatch(); eng.tempo.bpm.store(90); UiMod* ck = ui.add("clock", 0, 20); ck->m->p[0].store(1); const int bk = ck->m->def->paramIndex("bpm"); ui.nudge(ck, bk, 1); ui.nudge(ck, bk, 1);
    const bool ok = eng.tempo.bpm.load() == 90 && ck->m->p[0].load() < 0.5f && ck->m->p[bk].load() > 90; if (!ok) fails++;
    std::printf("clock: BPM nudged on SHARED: session tempo %.1f, the clock now OWN at %.1f%s\n", eng.tempo.bpm.load(), ck->m->p[bk].load(), ok ? "" : "  WRONG"); ui.clearPatch(); }
  // STAGE: a trigger into NEXT, or NEXT VIDEO, moves on a clip (round from 64 to 1)
  { Module* st = eng.create("stage", 995); st->prepare(); st->p[st->def->paramIndex("nextdoes")].store(0); const int ci = st->def->paramIndex("clip"); Event ev; st->trig(0, ev); const float a = st->p[ci].load(); st->action("next"); const float b = st->p[ci].load();
    st->p[ci].store(64); st->trig(0, ev); const float c = st->p[ci].load();
    { const int nd = st->def->paramIndex("nextdoes"); st->p[nd].store(1); st->p[ci].store(5);
      const float n0 = st->disp[0].load(); for (int k = 0; k < 40; k++) st->trig(0, ev);
      const bool ok2 = st->p[ci].load() == 5 && st->disp[0].load() - n0 == 40 && st->def->paramIndex("ends") >= 0; if (!ok2) fails++;
      std::printf("stage: SAME CLIP stays on %.0f; NEXTs counted %.0f%s\n", st->p[ci].load(), st->disp[0].load() - n0, ok2 ? "" : "  WRONG"); }
    delete st; const bool ok = a == 2 && b == 3 && c == 1; if (!ok) fails++;
    std::printf("stage: NEXT 1 -> %.0f, NEXT VIDEO -> %.0f, past 64 -> %.0f%s\n", a, b, c, ok ? "" : "  WRONG"); }
  // PITCH TO NOTES: a sung-like line (A3, then E4, a gap, A3 again) comes out as those notes; snapped to the key; FOLLOW KEY on LISTEN
  { std::string res; bool ok = true; auto chk = [&](bool c, const std::string& w) { if (!c) { ok = false; res += " [" + w + "]"; } };
    ui.clearPatch(); UiMod* sm = ui.add("sample", 0, 20); UiMod* pn = ui.add("pitchnotes", 200, 20); UiMod* out = ui.add("out", 400, 20); ui.connect(sm, "OUT", pn, "IN"); ui.connect(pn, "OUT", out, "IN");
    AudioBuf* b = new AudioBuf(); b->sr = 48000; b->d.assign(48000 * 2, 0.f); double ph = 0;
    for (int i = 0; i < 96000; i++) { const double t = i / 48000.0; const double f = t < 0.5 ? 220 : t < 1.0 ? 329.63 : t < 1.3 ? 0 : 220.0 * 1.012; if (f > 0) { ph += f / 48000; b->d[i] = (float)(0.3 * std::sin(TAU * ph) + 0.15 * std::sin(2 * TAU * ph) + 0.08 * std::sin(3 * TAU * ph)); } }
    eng.setBuffer(sm->m->id, b, 0); ui.set(sm, "mode", 0); ui.set(sm, "len", 1); ui.set(sm, "fade", 0.001f); ui.set(pn, "snap", 0); ui.set(pn, "mode", 0);
    Event ev; ev.note = 60; ev.vel = 1; ev.len = 3; eng.trigger(sm->m->id, 0, ev);
    std::vector<int> seen; for (int k = 0; k < 2000 / 16; k++) { run(eng, 0.016f); const int c = (int)pn->m->disp[2].load(); if (c >= 0 && (seen.empty() || seen.back() != c)) seen.push_back(c); }
    std::string sq; for (int n : seen) sq += noteName(n) + " ";
    chk(seen.size() >= 3 && seen[0] == 57 && seen[1] == 64 && seen.back() == 57, "A3 E4 A3 heard (" + sq + ")");
    // CHORDS and LOUDEST: a chord's own notes, in their octaves (not the low ghost note SINGLE hears), and the strongest one
    { const double fs[3][3] = {{261.63, 329.63, 392.0}, {220, 261.63, 329.63}, {130.81, 196.0, 329.63}}; const int want[3][3] = {{60, 64, 67}, {57, 60, 64}, {48, 55, 64}};
      for (int ex = 0; ex < 3; ex++) {
        ui.clearPatch(); UiMod* s2 = ui.add("sample", 0, 20); UiMod* p2 = ui.add("pitchnotes", 200, 20); UiMod* vo = ui.add("pad", 400, 20); ui.connect(s2, "OUT", p2, "IN"); ui.connect(p2, "NOTES", vo, "TRIG"); ui.set(p2, "snap", 0); ui.set(p2, "mode", 1);
        AudioBuf* bb = new AudioBuf(); bb->sr = 48000; bb->d.assign(48000 * 2, 0.f);
        for (int i = 0; i < 96000; i++) { double v = 0; for (int q = 0; q < 3; q++) for (int h = 1; h <= 4; h++) v += 0.12 / h * std::sin(TAU * fs[ex][q] * h * (1 + 0.002 * (q - 1)) * i / 48000.0); bb->d[i] = (float)v; }
        eng.setBuffer(s2->m->id, bb, 0); ui.set(s2, "mode", 0); ui.set(s2, "len", 1); Event e2; e2.note = 60; e2.vel = 1; e2.len = 3; eng.trigger(s2->m->id, 0, e2);
        std::vector<int> got; for (int k = 0; k < 90; k++) { run(eng, 0.016f); }
        for (int i = 0; i < (int)p2->m->disp[7].load(); i++) got.push_back((int)p2->m->disp[3 + i].load());
        std::string gs; for (int n : got) gs += noteName(n) + " ";
        chk(got.size() == 3 && got[0] == want[ex][0] && got[1] == want[ex][1] && got[2] == want[ex][2], "CHORDS: chord " + std::to_string(ex + 1) + " heard as " + gs);
        if (ex == 2) { ui.set(p2, "mode", 2); for (int k = 0; k < 40; k++) run(eng, 0.016f); const int lo = (int)p2->m->disp[2].load(); chk(lo == 48 || lo == 55 || lo == 64, "LOUDEST: one of the chord's notes (" + (lo >= 0 ? noteName(lo) : std::string("none")) + ")"); } } }

    // the third A3 is a little sharp: snapped to the key it stays A3; and FOLLOW KEY sets the session's key from what LISTEN hears
    ui.clearPatch(); UiMod* ls = ui.add("listen", 0, 20); ui.set(ls, "follow", 1); eng.key.root.store(0); eng.key.scale.store(0);
    chk(ls->m->def->paramIndex("follow") >= 0, "LISTEN has FOLLOW KEY");
    ui.clearPatch(); if (!ok) fails++; std::printf("pitch to notes:%s%s\n", ok ? " all fine" : "  WRONG", res.c_str()); }
  // ACID: a note arriving while the last is held slides (no new snap of the filter, the pitch glides there); an accent is louder
  { ui.clearPatch(); UiMod* out = ui.add("out", 300, 20); UiMod* ac = ui.add("acid", 0, 20); ui.connect(ac, "OUT", out, "IN"); ui.set(ac, "decay", 0.15f); ui.set(ac, "envmod", 0.8f);
    std::vector<float> L(64), R(64);
    auto grab = [&](float secs) { std::vector<float> o; for (int k = 0; k < (int)(48000 * secs / 64); k++) { eng.render(L.data(), R.data(), 64); o.insert(o.end(), L.begin(), L.end()); } return o; };
    auto bright = [](const std::vector<float>& v, size_t a, size_t b) { double d = 0, r = 0; for (size_t i = a + 1; i < b; i++) { d += (v[i] - v[i - 1]) * (v[i] - v[i - 1]); r += v[i] * v[i]; } return r > 0 ? std::sqrt(d / r) : 0.0; };
    auto period = [](const std::vector<float>& v, size_t a, size_t b) { std::vector<size_t> up; for (size_t i = a + 1; i < b; i++) if (v[i - 1] < 0 && v[i] >= 0) up.push_back(i); return up.size() > 2 ? (double)(up.back() - up.front()) / (up.size() - 1) : 0.0; };
    auto two = [&](float len1, float vel2) { grab(0.6f); Event a; a.note = 45; a.vel = 0.8f; a.len = len1; eng.trigger(ac->m->id, 0, a); auto o = grab(0.2f);
      Event b; b.note = 57; b.vel = vel2; b.len = 0.2f; eng.trigger(ac->m->id, 0, b); auto o2 = grab(0.3f); o.insert(o.end(), o2.begin(), o2.end()); return o; };
    const auto sl = two(0.4f, 0.8f), re = two(0.05f, 0.8f), ax = two(0.05f, 1.f);
    float wild = 0; { ui.set(ac, "res", 1); ui.set(ac, "drive", 1); ui.set(ac, "cut", 8000); ui.set(ac, "envmod", 1); ui.set(ac, "acc", 1);
      for (int k = 0; k < 24; k++) { Event a; a.note = 30 + (k * 7) % 40; a.vel = 1; a.len = k % 3 ? 0.13f : 0.05f; eng.trigger(ac->m->id, 0, a); for (float x : grab(0.125f)) wild = std::isfinite(x) ? std::max(wild, std::fabs(x)) : 99.f; }
      ui.set(ac, "res", 0.7f); ui.set(ac, "drive", 0.2f); ui.set(ac, "cut", 300); ui.set(ac, "envmod", 0.8f); ui.set(ac, "acc", 0.6f); }
    const size_t B = (size_t)(0.2 * 48000) / 64 * 64; const double bS = bright(sl, B + 48, B + 1400), bR = bright(re, B + 48, B + 1400), pS = period(sl, B + 9000, B + 12000);
    auto peak = [&](const std::vector<float>& v) { float m = 0; for (size_t i = B; i < B + 4800 && i < v.size(); i++) m = std::max(m, std::fabs(v[i])); return m; };
    const bool ok = bR > bS * 1.3 && std::fabs(pS - 48000 / 220.0) < 4 && peak(ax) > peak(re) * 1.3f && wild < 0.9f; if (!ok) fails++;
    std::printf("acid: brightness after a slide %.3f, after a new note %.3f; slid to a period of %.1f (220 Hz: %.1f); accent %.3f vs %.3f; everything up, accents in a row: peak %.3f%s\n", bS, bR, pS, 48000 / 220.0, peak(ax), peak(re), wild, ok ? "" : "  WRONG"); ui.clearPatch(); }
  // SAMPLER SNAP: LENGTH held to halves, or to whole eighths or sixteenths of the sound
  { ui.clearPatch(); UiMod* out = ui.add("out", 300, 20); UiMod* sm = ui.add("sample", 0, 20); ui.connect(sm, "OUT", out, "IN");
    AudioBuf* b = new AudioBuf(); b->sr = 48000; b->d.assign(48000, 0.f); for (int i = 0; i < 2400; i++) b->d[i] = 0.8f; eng.setBuffer(sm->m->id, b, 0); ui.set(sm, "fade", 0.01f);
    auto pass = [&](float len, int snap) { ui.set(sm, "len", len); ui.set(sm, "snap", (float)snap); std::vector<float> L(64), R(64); std::vector<long> st; bool above = false; long n = 0;
      for (int k = 0; k < 48000 * 4 / 64; k++) { eng.render(L.data(), R.data(), 64); for (int i = 0; i < 64; i++, n++) { const bool on = std::fabs(L[i]) > 0.05f; if (on && !above) st.push_back(n); above = on; } }
      double per = 0; int cnt = 0; for (size_t i = 2; i < st.size(); i++) { per += st[i] - st[i - 1]; cnt++; } return cnt ? per / cnt / 48000.0 : 0.0; };
    const double f6 = pass(0.6f, 0), h6 = pass(0.6f, 1), g6 = pass(0.6f, 2), f3 = pass(0.3f, 0), h3 = pass(0.3f, 1), g3 = pass(0.3f, 2), s3 = pass(0.3f, 3);
    auto near = [](double a, double b) { return std::fabs(a - b) < 0.004; };
    const bool ok = near(f6, 0.6) && near(h6, 0.5) && near(g6, 0.625) && near(f3, 0.3) && near(h3, 0.25) && near(g3, 0.25) && near(s3, 0.3125); if (!ok) fails++;
    std::printf("sampler snap: 0.6 free %.3f halves %.3f grid8 %.3f; 0.3 free %.3f halves %.3f grid8 %.3f grid16 %.4f%s\n", f6, h6, g6, f3, h3, g3, s3, ok ? "" : "  WRONG"); ui.clearPatch(); }
  // undo / redo only change what differs: a module that stays is the very same one (so it keeps playing)
  { ui.clearPatch(); ui.demoPatch(); run(eng, 0.3f); const std::string A = serializePatch(ui).dump(); Module* first = ui.mods[0]->m;
    ui.remove(ui.mods[3].get()); ui.set(ui.mods[0].get(), "speed", 5); ui.add("tracker", 10, 10); ui.unplug(ui.cables[0]); run(eng, 0.1f);
    const std::string B = serializePatch(ui).dump(); std::vector<std::pair<UiMod*, int>> sc;
    Json ja; Json::parse(A, ja); applyPatch(ui, ja, sc); run(eng, 0.1f); const bool u1 = serializePatch(ui).dump() == A && ui.mods[0]->m == first;
    Json jb; Json::parse(B, jb); applyPatch(ui, jb, sc); run(eng, 0.1f); const bool u2 = serializePatch(ui).dump() == B;
    std::printf("undo %s, redo %s\n", u1 ? "ok" : "WRONG", u2 ? "ok" : "WRONG"); if (!u1 || !u2) fails++; }
  // REVERB: each TYPE rings for about its DECAY, all at about the same loudness; INFINITE holds; old REVERB and INFINITE HALL sessions open as types
  { const float DEC[13] = {0.9f, 2.5f, 6, 10, 10, 8, 8, 1.5f, 12, 5, 10, 14, 14}; std::string res; bool ok = true;
    for (int ty = 0; ty < 13; ty++) {
      for (int infm = 0; infm < 2; infm++) {
        Module* m = eng.create("reverb", 900 + ty); const ModuleDef* d = m->def; auto set = [&](const char* k, float v) { m->e[d->paramIndex(k)] = v; m->p[d->paramIndex(k)].store(v); };
        set("type", (float)ty); set("decay", infm ? 100.f : DEC[ty]); set("mix", 1); m->prepare(); Rng r(5); std::vector<double> w;   /* 50ms windows */ double acc = 0; int cnt = 0;
        const int blocks = (int)((infm ? 22 : 16) * 48000 / 64);
        for (int k = 0; k < blocks; k++) { for (int i = 0; i < 64; i++) { const float x = k * 64 + i < 4800 ? (r.uni() * 2 - 1) * 0.5f : 0; m->in[0][0][i] = x; m->in[0][1][i] = x; }
          m->render(0, 64); for (int i = 0; i < 64; i++) { const float y = m->out[0][0][i]; if (!std::isfinite(y)) ok = false; acc += y * y; } if (++cnt == 37) { w.push_back(acc / (37 * 64)); acc = 0; cnt = 0; } }
        delete m;
        int pk = 0; for (size_t i = 0; i < w.size(); i++) if (w[i] > w[pk]) pk = (int)i;
        const double peakDb = 10 * std::log10(w[pk] / 0.0833);
        if (!infm) { double t5 = -1, t35 = -1; for (size_t i = pk; i < w.size(); i++) { const double db = 10 * std::log10(w[i] / w[pk] + 1e-30); if (t5 < 0 && db < -5) t5 = i * 0.05; if (t35 < 0 && db < -35) { t35 = i * 0.05; break; } }
          const double rt = (t35 - t5) * 2; char b[64]; std::snprintf(b, 64, " %.1f/%.1fs %.0fdB", rt, DEC[ty], peakDb); res += b;
          if (ty != 7 && ty != 4 && ty != 12 && (rt < DEC[ty] * 0.75 || rt > DEC[ty] * 1.3)) ok = false;   /* FROZEN holds then stops; SHIMMER's pitched part rings on */
          if (std::fabs(peakDb + 10.3) > 2.5) ok = false; }
        else { double a = 0, b2 = 0; for (int i = 100; i < 200; i++) a += w[i]; for (int i = 340; i < 440; i++) b2 += w[i]; const double drop = 10 * std::log10(a / b2);
          if (drop > 8 || drop < -3) ok = false; char b[32]; std::snprintf(b, 32, " inf-%.1fdB", drop); res += b; } } }
    const char* old = R"({"v":2,"w":2,"mods":[{"id":1,"type":"hall","x":0,"y":20,"p":{"size":1.2,"decay":100,"damp":0.35,"mix":0.6}},{"id":2,"type":"reverb","x":100,"y":20,"p":{"size":1.2,"damp":0.4}},{"id":3,"type":"lfo","x":200,"y":20,"p":{}}],"cables":[{"f":3,"fp":"OUT","t":1,"tq":"damp","ty":"mod"},{"f":3,"fp":"OUT","t":2,"tq":"size","ty":"mod"}]})";
    Json jj; Json::parse(old, jj); ui.clearPatch(); loadPatch(ui, jj); std::vector<UiMod*> vs; for (auto& um : ui.mods) if (um->m->def->type == "reverb") vs.push_back(um.get());
    const ModuleDef* d = vs.empty() ? nullptr : vs[0]->m->def; std::set<std::string> modded; for (auto& cb : ui.cables) if (cb.type == PType::Mod && d) modded.insert(d->params[cb.toParam].key);
    const bool mig = vs.size() == 2 && std::lround(vs[0]->m->p[0].load()) == 2 && vs[0]->m->p[d->paramIndex("decay")].load() >= 99 && std::fabs(vs[0]->m->p[d->paramIndex("size")].load() - 0.444f) < 0.01f
      && std::lround(vs[1]->m->p[0].load()) == 0 && std::fabs(vs[1]->m->p[d->paramIndex("decay")].load() - 1.2f) < 0.01f && modded.count("tone") && modded.count("decay");
    UiMod* v = vs.empty() ? nullptr : vs[0]; size_t nH = 0, nS = 0, nN = 0;
    if (v) { ui.set(v, "type", 2); nH = ui.shownRows(*v).size(); ui.set(v, "type", 4); nS = ui.shownRows(*v).size(); ui.set(v, "type", 6); nN = ui.shownRows(*v).size(); }
    const bool rows = nS == nH + 2 && nN == nH + 1 && helpPort(findDef("reverb"), false, 0).find("STEREO") != std::string::npos;
    if (!ok || !mig || !rows) fails++;
    std::printf("reverb:%s; old sessions %s; rows HALL %zu SHIMMER %zu NEBULA %zu%s\n", res.c_str(), mig ? "ok" : "WRONG", nH, nS, nN, ok && mig && rows ? "" : "  WRONG"); }
  // TRACKER RANDOM NOTE: never further than its steps from the note entered, never off the scale, never off the keyboard. Every scale, every key,
  // every range, every note 0..127 (the very edges too), many times over: the once-in-a-blue-moon wild note must not happen
  { long bad = 0, plays = 0; unsigned rr = 12345; int spread[15] = {};
    for (int sc = 0; sc < (int)scales().size(); sc++) for (int root = 0; root < 12; root++) for (int n = 1; n <= 7; n++) for (int nt = 0; nt <= 127; nt++) for (int k = 0; k < 12; k++) {
      rr = rr * 1664525u + 1013904223u; const float m = wanderNote((float)nt, n, root, sc, rr >> 3); plays++;
      if (m < 0 || m > 127 || !std::isfinite(m)) { bad++; continue; }
      const int d0 = nearDeg((float)nt, root, sc), d1 = nearDeg(m, root, sc);
      if (m != (float)nt && (std::abs(d1 - d0) > n || std::fabs(midiOf(d1, root, sc) - m) > 0.01f)) bad++;   // too far, or not a note of the scale
      if (std::fabs(m - nt) > 12.f * n + 12) bad++;   // and plainly never a wild leap
      if (n == 7 && sc == 0 && nt > 30 && nt < 100 && m != (float)nt) spread[std::max(0, std::min(14, d1 - d0 + 7))]++; }
    int lo = 1 << 30, hi = 0; for (int i = 0; i < 15; i++) if (i != 7) { lo = std::min(lo, spread[i]); hi = std::max(hi, spread[i]); }
    // and in the module itself: column 1 at 3 steps, column 2 off, run for a long time
    UiMod* tr = ui.add("tracker", 10, 10); Module* m = tr->m; const ModuleDef* d = m->def;
    m->seq[Module::si(0, 0)].store(60); m->seq[Module::si(0, 1)].store(64); ui.set(tr, "len", 1); m->seq[Module::si(0, 4)].store(3);   // (step 1 column 1's note at 3 steps; column 2's off)
    ui.set(tr, "sync", 0); ui.set(tr, "bpm", 240); ui.set(tr, "div", 2);   // 16 steps a second
    int got = 0, wild = 0; std::set<int> heard; float seen = m->disp[12].load(); std::vector<float> L(64), R(64);
    for (int b = 0; b < 48000 * 200 / 64 && got < 3000; b++) { eng.render(L.data(), R.data(), 64); const float c = m->disp[12].load();
      if (c != seen) { seen = c; got++; const float a = m->disp[8].load(), b2 = m->disp[9].load(); heard.insert((int)a); if (std::abs(nearDeg(a, m->root(), m->scale()) - nearDeg(60, m->root(), m->scale())) > 3) wild++; if (b2 != 64) wild++; } }
    ui.remove(tr);
    const bool ok = bad == 0 && lo > 0 && hi < lo * 1.3 && wild == 0 && got >= 3000 && heard.size() == 7 && d->paramIndex("w4") >= 0;
    if (!ok) fails++;
    std::printf("tracker random note: %ld plays, %ld out of range; spread even %s; in the module %d notes, %zu different, %d wild%s\n", plays, bad, hi < lo * 1.3 ? "yes" : "NO", got, heard.size(), wild, ok ? "" : "  WRONG"); }
  // TRACKER: RETURN puts a blank step in at the cursor (those below move down), BACKSPACE takes it out (those below move up),
  // a note's own RANDOM NOTE ([ ], SHIFT-drag) moves with it, and an old session's column RANDOM NOTE lands on that column's notes
  { std::string res; bool ok = true; auto chk = [&](bool c, const std::string& w) { if (!c) { ok = false; res += " [" + w + "]"; } };
    ui.clearPatch(); UiMod* tr = ui.add("tracker", 10, 10); Module* m = tr->m; ui.set(tr, "len", 8);
    auto nt = [&](int r, int c) { return m->seq[Module::si(r, c)].load(); }; auto wn = [&](int r, int c) { return m->seq[Module::si(r, c + 4)].load(); };
    for (int r = 0; r < 4; r++) m->seq[Module::si(r, 0)].store(60.f + r); m->seq[Module::si(2, 1)].store(70); m->seq[Module::si(2, 5)].store(2);
    ui.pointerDown((float)(tr->x - ui.viewX + 3 + 18), (float)(tr->y - ui.viewY + ui.geom(*tr).vy + 7 + 1 + 2 * 6 + 2)); ui.pointerUp(0, 0);
    chk(m->cursor.load() == 2 && m->cursorCol.load() == 0, "a tap puts the cursor on step 3 (" + std::to_string(m->cursor.load()) + ")");
    ui.trackerKey(9); ui.trackerKey(9); run(eng, 0.02f); chk(wn(2, 0) == 2, "] twice: step 3's note wanders 2");
    ui.trackerKey(6); run(eng, 0.02f);
    chk(nt(0, 0) == 60 && nt(1, 0) == 61 && nt(2, 0) < 0 && wn(2, 0) < 0 && nt(3, 0) == 62 && wn(3, 0) == 2 && nt(4, 0) == 63, "RETURN: a gap in column 1, its notes down (with their RANDOM NOTE)");
    chk(nt(2, 1) == 70 && wn(2, 1) == 2 && nt(3, 1) < 0, "and column 2 stays put");
    ui.trackerKey(7); run(eng, 0.02f);
    chk(nt(2, 0) == 62 && wn(2, 0) == 2 && nt(3, 0) == 63 && nt(4, 0) < 0 && nt(2, 1) == 70, "BACKSPACE: column 1's note out, the rest of it up; column 2 still put");
    ui.trackerKey(8); ui.trackerKey(8); run(eng, 0.02f); chk(wn(2, 0) < 0, "[ twice: back to none");
    { ui.shiftHeld = true; const float px = (float)(tr->x - ui.viewX + 3 + 18), py = (float)(tr->y - ui.viewY + ui.geom(*tr).vy + 7 + 1 + 1 * 6 + 2); ui.pointerDown(px, py); ui.pointerMove(px, py - 25); ui.pointerUp(px, py - 25); ui.shiftHeld = false;
      chk(wn(1, 0) == 4 && m->cursor.load() == 1, "SHIFT-drag up a note: its RANDOM NOTE (" + std::to_string(wn(1, 0)) + ")"); }
    { Json j = serializePatch(ui); std::string t = j.dump(); const size_t at = t.find("\"w1\":"); if (at != std::string::npos) t.replace(at, 6, "\"w1\":5"); else ok = false;
      Json f; Json::parse(t, f); ui.clearPatch(); loadPatch(ui, f); Module* m2 = nullptr; for (auto& up : ui.mods) if (up->m->def->type == "tracker") m2 = up->m;
      chk(m2 && m2->seq[Module::si(0, 4)].load() == 5 && m2->seq[Module::si(2, 4)].load() == 5 && m2->seq[Module::si(1, 4)].load() == 4 && m2->seq[Module::si(5, 4)].load() < 0 && m2->p[m2->def->paramIndex("w1")].load() == 0, "an old session's column 1 RANDOM NOTE: onto its notes (not one with its own, nor an empty step), and the column's own off"); }
    { Module* m3 = nullptr; UiMod* t3 = nullptr; for (auto& up : ui.mods) if (up->m->def->type == "tracker") { m3 = up->m; t3 = up.get(); }
      if (m3) { ui.trFocus = m3->id; m3->cursor.store(0); m3->cursorCol.store(0); const float v0 = m3->seq[Module::si(0, 0) + 1].load(); ui.trackerKey(11); ui.trackerKey(11);
        chk(std::fabs(m3->seq[Module::si(0, 0) + 1].load() * 99 - std::min(99.f, std::round(v0 * 99) + 10)) < 0.01f, ". twice: its velocity up 10");
        ui.trackerKey(10); chk(std::fabs(m3->seq[Module::si(0, 0) + 1].load() * 99 - std::min(99.f, std::round(v0 * 99) + 5)) < 0.01f, ", : down 5");
        const auto g3 = ui.geom(*t3); const int cw3 = (g3.w - 6 - 16) / 4; ui.shiftHeld = true; const float px = (float)(t3->x - ui.viewX + 3 + 16 + 16 + 0 * cw3), py = (float)(t3->y - ui.viewY + g3.vy + 7 + 1 + 2);
        ui.pointerDown(px, py); ui.pointerMove(px, py + 300); ui.pointerUp(px, py + 300); ui.shiftHeld = false;
        chk(std::fabs(m3->seq[Module::si(0, 0) + 1].load() * 99 - 1) < 0.01f && m3->seq[Module::si(0, 4)].load() == 5, "SHIFT-drag down on its velocity: down to 01 (its RANDOM NOTE untouched)");
        m3->seq[Module::si(0, 0) + 1].store(0.25f); m3->seq[Module::si(0, 4)].store(-1); ui.set(t3, "len", 1); ui.set(t3, "chance", 1); m3->disp[13].store(-1); run(eng, 1.5f);
        chk(std::fabs(m3->disp[13].load() - 0.25f) < 0.001f, "it plays at the note's own velocity (" + std::to_string(m3->disp[13].load()) + ")"); } }
    { UiMod* tr = nullptr; for (auto& up : ui.mods) if (up->m->def->type == "tracker") tr = up.get(); if (!tr) tr = ui.add("tracker", 10, 10); Module* m = tr->m;   // (the one in the patch now: the test above loaded another)
      ui.set(tr, "len", 64); for (int r = 0; r < 64; r++) m->seq[Module::si(r, 2)].store(50); tr->scroll = 10; const float px = (float)(tr->x - ui.viewX + 3 + 60), py = (float)(tr->y - ui.viewY + ui.geom(*tr).vy + 7 + 20);
      ui.pointerDown(px, py); ui.pointerMove(px, py + 30); ui.pointerUp(px, py + 30); chk(tr->scroll > 12, "a drag down the steps: later steps, the way the scroll bar goes (" + std::to_string(tr->scroll) + ")");
      const float s0 = tr->scroll; ui.noteWheel(px, py, -1); chk(tr->scroll > s0, "the wheel over the steps scrolls them (" + std::to_string(tr->scroll) + " from " + std::to_string(s0) + ")");
      const int vx0 = ui.viewY; ui.noteWheel(px, (float)(tr->y - ui.viewY + 2), -1); chk(ui.viewY == vx0, "(over its title: not the steps)"); }
    { UiMod* t = nullptr; for (auto& up : ui.mods) if (up->m->def->type == "tracker") t = up.get(); if (!t) t = ui.add("tracker", 10, 10);   // only its STEPS on show; CHN 1-4 on the column numbers
      ui.set(t, "len", 4); t->m->seq[Module::si(9, 0)].store(60); const auto g = ui.geom(*t); std::string res2; bool ok2 = g.vh == 4 * 6 + 1 + 7;
      for (int k = 2; k < 6; k++) { if (ui.outJackY(*t, k) != g.vy + 2) ok2 = false; if (k > 2 && ui.outJackX(*t, k) - ui.outJackX(*t, k - 1) != (g.w - 22) / 4) ok2 = false; }
      if (ui.outJackY(*t, 1) >= g.vy || ui.outJackX(*t, 1) != t->x + g.w - 1 - 4) ok2 = false;   // (PULSE still on the right, above)
      { const int lk = t->m->def->paramIndex("len"); const auto rows = ui.shownRows(*t); const auto g4 = ui.geom(*t); ui.set(t, "len", 12); const auto g12 = ui.geom(*t); ui.set(t, "len", 4);
        if (!(!rows.empty() && rows[0] == lk && g4.vy == g12.vy && g4.py == g12.py && g4.py < g4.vy && g12.h == g4.h + 8 * 6)) { ok2 = false; res += " [STEPS first, above the steps, staying put: vy " + std::to_string(g4.vy) + "/" + std::to_string(g12.vy) + " h " + std::to_string(g4.h) + "/" + std::to_string(g12.h) + "]"; } }
      chk(ok2, "STEPS 4: 4 rows on show (" + std::to_string(g.vh) + "), CHN 1-4 by the column numbers"); t->m->seq[Module::si(9, 0)].store(-1); }
    { UiMod* t = nullptr; for (auto& up : ui.mods) if (up->m->def->type == "tracker") t = up.get(); if (!t) t = ui.add("tracker", 10, 10);   // TOUCH CONTROLS: INSERT and REMOVE STEP buttons; the top bar's SHIFT, for one touch
      const int ik = t->m->def->paramIndex("ins"); auto shown = [&]() { Canvas sc; sc.resize(400, 300); sc.beginFrame(); ui.draw(sc, 0.016f); const auto r = ui.shownRows(*t); return std::find(r.begin(), r.end(), ik) != r.end(); };
      const bool off = !shown(); ui.touchControls = true; const bool on = shown();
      std::vector<float> keep(Module::SEQ_MAX * Module::SEQ_COLS * 2); for (size_t i = 0; i < keep.size(); i++) keep[i] = t->m->seq[i].load();   // (put back after)
      t->m->cursor.store(0); t->m->cursorCol.store(0); t->m->seq[Module::si(0, 0)].store(60); t->m->seq[Module::si(1, 0)].store(-1); eng.action(t->m->id, "ins"); run(eng, 0.02f);
      const bool ins = t->m->seq[Module::si(0, 0)].load() < 0 && t->m->seq[Module::si(1, 0)].load() == 60;
      ui.stickyShift = 1; ui.shiftHeld = true; ui.pointerDown(390, 290); ui.pointerUp(390, 290); const bool once = ui.stickyShift == 0;
      for (size_t i = 0; i < keep.size(); i++) t->m->seq[i].store(keep[i]);   // (as it was, for the tests after)
      ui.stickyShift = 0; ui.touchControls = false; chk(off && on && ins && once, std::string("TOUCH CONTROLS: step buttons ") + (on && off ? "shown only then" : "WRONG") + (ins ? "" : ", INSERT didn't") + (once ? "" : ", SHIFT stayed on")); }
    if (std::getenv("SHOT3")) { ui.clearPatch(); UiMod* t = ui.add("tracker", 4, 4); t->x = 4; t->y = 4; ui.viewX = ui.viewY = 0; ui.set(t, "len", 16); const int nn[] = {62, 65, 69, 72, 74, 69, 65, 64};
      for (int r = 0; r < 16; r++) { if (r % 2 == 0) { t->m->seq[Module::si(r, 0)].store((float)nn[(r / 2) % 8]); t->m->seq[Module::si(r, 0) + 1].store(0.8f); } if (r % 4 == 1) { t->m->seq[Module::si(r, 1)].store(50); t->m->seq[Module::si(r, 1) + 1].store(0.6f); } }
      t->m->seq[Module::si(4, 4)].store(2); t->scroll = 0;
      int navy = 0; for (size_t i = 0; i < presets().size(); i++) if (std::string(presets()[i].first) == "NAVY") navy = (int)i;
      t->y = 14; const int wNow = t->m->def->width; for (int pass = 0; pass < 4; pass++) { const_cast<ModuleDef*>(t->m->def)->width = pass == 0 ? wNow : pass == 1 ? 100 : pass == 2 ? 98 : 62; if (pass >= 2) setenv("TRK_COMPACT", "1", 1);
      Canvas sc; sc.resize(170, 260); sc.beginFrame(); ui.draw(sc, 0.016f); applyTheme(sc, presets()[navy].second); sc.toRGBA();
      const char* fnm[] = {"/tmp/trk.ppm", "/tmp/trk100.ppm", "/tmp/trk98c.ppm", "/tmp/trk62c.ppm"}; FILE* f = std::fopen(fnm[pass], "wb"); std::fprintf(f, "P6 %d %d 255\n", sc.W, sc.H); for (auto px : sc.rgba) { unsigned char rgb[3] = {(unsigned char)(px >> 16), (unsigned char)(px >> 8), (unsigned char)px}; std::fwrite(rgb, 1, 3, f); } std::fclose(f); } const_cast<ModuleDef*>(t->m->def)->width = wNow; unsetenv("TRK_COMPACT");
      const auto g = ui.geom(*t); std::printf("TRK geom w %d h %d vy %d vh %d\n", g.w, g.h, g.vy, g.vh); }
    if (std::getenv("SHOT")) { for (auto& up : ui.mods) if (up->m->def->type == "tracker") { up->x = 10; up->y = 10; up->m->seq[Module::si(0, 1)].store(73); up->m->seq[Module::si(0, 5)].store(7); } ui.viewX = ui.viewY = 0;
      Canvas sc; sc.resize(200, 160); sc.beginFrame(); ui.draw(sc, 0.016f); applyTheme(sc, presets()[0].second); sc.toRGBA();
      FILE* f = std::fopen("/tmp/tracker.ppm", "wb"); std::fprintf(f, "P6 %d %d 255\n", sc.W, sc.H); for (auto px : sc.rgba) { unsigned char rgb[3] = {(unsigned char)(px >> 16), (unsigned char)(px >> 8), (unsigned char)px}; std::fwrite(rgb, 1, 3, f); } std::fclose(f); }
    { Json j = serializePatch(ui); std::string t = j.dump(); size_t at = t.find("\"cellvel\":"); if (at != std::string::npos) { const size_t e2 = t.find_first_of(",}", at); t.erase(at, e2 - at + (t[e2] == ',' ? 1 : 0)); } else ok = false;
      at = t.find("\"vel\":"); if (at != std::string::npos) { const size_t e2 = t.find_first_of(",}", at); t.replace(at, e2 - at, "\"vel\":0.5"); }
      Json f; Json::parse(t, f); ui.clearPatch(); loadPatch(ui, f); Module* m4 = nullptr; for (auto& up : ui.mods) if (up->m->def->type == "tracker") m4 = up->m;
      chk(m4 && std::fabs(m4->seq[Module::si(0, 0) + 1].load() - 0.5f) < 0.001f && std::fabs(m4->seq[Module::si(2, 1) + 1].load() - 0.5f) < 0.001f && m4->p[m4->def->paramIndex("vel")].load() == 1 && m4->p[m4->def->paramIndex("cellvel")].load() == 1, "an old session's VELOCITY (0.5) onto every note"); }
    ui.clearPatch(); if (!ok) fails++; std::printf("tracker steps:%s%s\n", ok ? " all fine" : "  WRONG", res.c_str()); }
  // LEVEL, CROSSFADER, SPECTRUM; and old sessions: OUTPUT's B left out, A into IN, TIMELINE and MUTE SEQUENCER left out with a note
  { auto sineIn = [](Module* m, double& ph, float hz, float amp, int port) { for (int i = 0; i < 64; i++) { const float x = amp * (float)std::sin(ph); ph += TAU * hz / 48000; m->in[port][0][i] = m->in[port][1][i] = x; } };
    auto rmsOf = [](Module* m) { double s2 = 0; for (int i = 0; i < 64; i++) s2 += m->out[0][0][i] * m->out[0][0][i]; return std::sqrt(s2 / 64); };
    // LEVEL at +6 dB: twice as loud
    Module* lv = eng.create("level", 990); lv->e[0] = 2; lv->p[0].store(2); lv->prepare(); double ph = 0, r1 = 0; for (int b = 0; b < 200; b++) { sineIn(lv, ph, 440, 0.1f, 0); lv->render(0, 64); if (b > 100) r1 += rmsOf(lv) / 99; } delete lv;
    const bool lvOk = std::fabs(r1 / (0.1 / std::sqrt(2.0)) - 2) < 0.05;
    // CROSSFADER: FADE 0 only A, 1 only B, 0.5 both at -3 dB; SQUARE on its own 120 BPM, 1 beat: swaps side every quarter second; RANDOM jumps
    double rA[3] = {}, rB[3] = {}; const float F[3] = {0, 1, 0.5f};
    for (int k = 0; k < 3; k++) for (int side = 0; side < 2; side++) { Module* xf = eng.create("xfade", 991); xf->e[0] = F[k]; xf->p[0].store(F[k]); xf->prepare(); double pa = 0, pb = 0, acc = 0;
      for (int b = 0; b < 200; b++) { sineIn(xf, pa, 440, side == 0 ? 0.1f : 0, 0); sineIn(xf, pb, 660, side == 1 ? 0.1f : 0, 1); xf->blockStart(64); xf->render(0, 64); if (b > 100) acc += rmsOf(xf) / 99; }
      (side ? rB : rA)[k] = acc / (0.1 / std::sqrt(2.0)); delete xf; }
    const bool fadeOk = rA[0] > 0.99 && rB[0] < 0.01 && rA[1] < 0.01 && rB[1] > 0.99 && std::fabs(rA[2] - 0.7071) < 0.02 && std::fabs(rB[2] - 0.7071) < 0.02;
    int swaps = 0, jumps = 0; for (int mv : {3, 4}) { Module* xf = eng.create("xfade", 992); const ModuleDef* d = xf->def; auto set = [&](const char* k2, float v) { xf->e[d->paramIndex(k2)] = v; xf->p[d->paramIndex(k2)].store(v); };
      set("move", (float)mv); set("cycle", 2); set("sync", 0); set("bpm", 120); set("fade", 0.5f); set("range", 1); xf->prepare(); int n = 0, side = -1; float atCycle = -1;
      for (int b = 0; b < 48000 * 4 / 64; b++) { xf->blockStart(64); xf->render(0, 64); const float p = xf->disp[0].load();
        if (mv == 3) { const int sd = p > 0.5f; if (side >= 0 && sd != side) n++; side = sd; }   // SQUARE: each change of side
        else if (b % 375 == 187) { if (atCycle >= 0 && std::fabs(p - atCycle) > 0.02f) n++; atCycle = p; } }   // RANDOM: somewhere new each cycle (half a second), steady within it
      (mv == 3 ? swaps : jumps) = n; delete xf; }
    const bool moveOk = swaps >= 15 && swaps <= 16 && jumps >= 5;
    // SPECTRUM: a 1 kHz tone shows at 1 kHz near its level; 15 Hz rumble shows down there; the sound passes untouched
    Module* sp = eng.create("spectrum", 993); sp->prepare(); double ps = 0, diff = 0; for (int b = 0; b < 400; b++) { for (int i = 0; i < 64; i++) { const float x = 0.5f * (float)std::sin(ps) + 0.1f * (float)std::sin(ps * 15.0 / 1000); ps += TAU * 1000 / 48000; sp->in[0][0][i] = sp->in[0][1][i] = x; }
      sp->render(0, 64); for (int i = 0; i < 64; i++) diff = std::max(diff, (double)std::fabs(sp->out[0][0][i] - sp->in[0][0][i])); }
    int top = 0; for (int k = 1; k < 64; k++) if (sp->disp[k].load() > sp->disp[top].load()) top = k; const float topHz = 10.f * std::pow(2400.f, (top + 0.5f) / 64), topDb = sp->disp[top].load();
    float low = -120; for (int k = 0; k < 64; k++) { const float hz = 10.f * std::pow(2400.f, (k + 0.5f) / 64); if (hz < 20) low = std::max(low, sp->disp[k].load()); } delete sp;
    const bool specOk = topHz > 880 && topHz < 1130 && std::fabs(topDb - 20 * std::log10(0.5f)) < 2 && low > -30 && diff == 0;
    // an old session: something in OUTPUT's A and B, a TIMELINE and a MUTE SEQUENCER
    const char* old = R"({"v":2,"w":2,"mods":[{"id":1,"type":"out","x":300,"y":20,"p":{"xf":0.4}},{"id":2,"type":"tone","x":0,"y":20,"p":{}},{"id":3,"type":"pluck","x":0,"y":120,"p":{}},{"id":4,"type":"timeline","x":0,"y":220,"p":{}},{"id":5,"type":"mutes","x":100,"y":220,"p":{}}],"cables":[{"f":2,"fp":"OUT","t":1,"tp":"A","ty":"audio"},{"f":3,"fp":"OUT","t":1,"tp":"B","ty":"audio"}]})";
    Json j; Json::parse(old, j); ui.clearPatch(); const std::string note = loadPatch(ui, j); int nc = 0; bool intoIn = false; for (auto& cb : ui.cables) { nc++; if (cb.toPort == 0) intoIn = true; }
    bool stray = false; for (auto& um : ui.mods) if (um->m->def->type == "timeline" || um->m->def->type == "mutes") stray = true;
    const bool oldOk = nc == 1 && intoIn && !stray && note.find("TIMELINE") != std::string::npos && note.find("MUTE SEQUENCER") != std::string::npos && note.find("REMOVED") != std::string::npos;
    const bool ok = lvOk && fadeOk && moveOk && specOk && oldOk; if (!ok) fails++;
    std::printf("level x%.2f; crossfader A %.2f %.2f %.2f, B %.2f %.2f %.2f, square swaps %d in 4 s, random jumps %d; spectrum loudest %.0f Hz at %.1f dB, below 20 Hz %.0f dB, passes %s; old session %d cable(s), into IN %d, note \"%s\"%s\n",
      r1 / (0.1 / std::sqrt(2.0)), rA[0], rA[1], rA[2], rB[0], rB[1], rB[2], swaps, jumps, topHz, topDb, low, diff == 0 ? "untouched" : "CHANGED", nc, intoIn, note.c_str(), ok ? "" : "  WRONG"); }
  // BLEND TO: a second engine plays the first inside itself, fading it out as its own session fades in, keeping the loudness level
  // (each quarter second within 1.5 dB of what equal-loudness gains give); a recording hands over; CANCEL turns round without a
  // jump; and the screen's patch, set aside, comes back as it was
  { std::string res; bool ok = true; auto chk = [&](bool c, const std::string& w) { if (!c) { ok = false; res += " [" + w + "]"; } };
    Engine e1, e2; e1.setSampleRate(RATE); e2.setSampleRate(RATE); Ui u1(e1), u2(e2);
    auto voice = [&](Ui& u, Engine& e, float note) { u.clearPatch(); UiMod* o = u.add("out", 300, 20); UiMod* v = u.add("pad", 0, 20); u.set(v, "sus", 1); u.set(v, "hold", 30); u.connect(v, "OUT", o, "IN");
      run(e, 0.1f); Event ev; ev.note = note; ev.vel = 1; e.trigger(v->m->id, 0, ev); run(e, 1.5f); };
    Engine ea, eb; ea.setSampleRate(RATE); eb.setSampleRate(RATE); Ui ua(ea), ub(eb);   // the same two sessions again, played alone in step: the reference
    voice(u1, e1, 57); voice(u2, e2, 64); voice(ua, ea, 57); voice(ub, eb, 64); const float ra = run(e1, 1.f).rms, rb = run(e2, 1.f).rms; run(ea, 1.f); run(eb, 1.f);
    const float rec0 = 1; e1.recBuf.assign(48000 * 2, 0.f); e1.recOn.store(true); e2.recBuf.assign(48000 * 2, 0.f); e2.recR = e2.recW.load(); e2.recOn.store(true);
    e2.blendFrom(&e1, 2.0); e2.blendGo(); float worst = 0; bool handed = false;
    for (int w = 0; w < 10; w++) { const float u0 = std::max(0.f, e2.blendAt.load()); const float r = run(e2, 0.25f).rms, xa = run(ea, 0.25f).rms, xb = run(eb, 0.25f).rms; if (w == 0) handed = !e1.recOn.load() && e2.recW.load() > 0;
      const float u = std::min(1.f, (u0 + std::max(0.f, e2.blendAt.load())) / 2), a = u * PI / 2, want = std::sqrt(xa * xa * std::cos(a) * std::cos(a) + xb * xb * std::sin(a) * std::sin(a));
      worst = std::max(worst, std::fabs(20 * std::log10(std::max(1e-6f, r) / want))); if (std::getenv("TB_BLENDLOG")) std::printf("  u %.2f  blend %.4f  want %.4f  a %.4f  b %.4f\n", u, r, want, xa, xb); }
    const float done = e2.blendAt.load(), after = run(e2, 0.5f).rms, alone = run(eb, 0.5f).rms; run(ea, 0.5f); (void)rec0;
    chk(worst < 1.5f, "level " + std::to_string(worst)); chk(done >= 1 && std::fabs(20 * std::log10(after / alone)) < 0.5f, "ends on the new one"); chk(handed, "recording hands over");
    // CANCEL halfway: the old engine takes over again, from where the fade had got to
    e2.blendRelease(); run(e2, 0.05f); e2.blendFrom(&e1, 2.0); e2.blendGo(); run(e2, 1.0f); const float p = e2.blendAt.load(), r1 = run(e2, 0.05f).rms;
    const float q = e2.blendAt.load(); e1.blendFrom(&e2, (q * 2.0) / q, 1 - q); e1.blendGo(); e2.blendRelease(); const float r2 = run(e1, 0.05f).rms, back0 = e1.blendAt.load();
    run(e1, 1.3f); const float back = e1.blendAt.load(), r3 = run(e1, 0.5f).rms;
    chk(std::fabs(20 * std::log10(r2 / r1)) < 1 && back0 < 0.6f && back >= 1 && std::fabs(20 * std::log10(r3 / ra)) < 1, "cancel");
    // the screen: set aside, the engine keeps it; put back, the same modules
    Module* m0 = u1.mods.empty() ? nullptr : u1.mods[0]->m; const size_t n0 = u1.mods.size(); Ui::Stash st; u1.stashPatch(st); const bool emptied = u1.mods.empty() && e1.mods.size() == n0;
    u2.clearPatch(); u1.unstashPatch(st); chk(emptied && u1.mods.size() == n0 && u1.mods[0]->m == m0 && u1.eng == &e1, "set aside and back");
    e1.blendRelease(); e1.recOn.store(false); e2.recOn.store(false); run(e2, 0.05f); run(e1, 0.1f); u1.clearPatch(); run(e1, 0.2f); if (!ok) fails++;
    std::printf("blend: level within %.2f dB of equal loudness, done %.2f, then %.1f dB from the new one alone; recording %s; cancel at %.2f: %.1f dB jump, back %.2f; screen %s%s%s\n",
      worst, done, 20 * std::log10(after / alone), handed ? "handed over" : "LOST", p, 20 * std::log10(r2 / r1), back, emptied ? "set aside" : "NOT", ok ? "" : "  WRONG", res.c_str()); }
  // BLEND TO, the moment it starts: a loud session (well into the master compressor) sounds exactly as it did alone; it isn't
  // put through a second compressor that has to catch up (that was a click)
  { Engine e1, e2, ea; for (Engine* e : {&e1, &e2, &ea}) e->setSampleRate(RATE); Ui u1(e1), u2(e2), ua(ea);
    auto loud = [&](Ui& u, Engine& e, float note) { UiMod* o = u.add("out", 300, 20); UiMod* v = u.add("pad", 0, 20); u.set(v, "sus", 1); u.set(v, "hold", 30); u.set(v, "level", 1); u.set(o, "level", 1.5f); u.connect(v, "OUT", o, "IN");
      for (int k = 0; k < 3; k++) { run(e, 0.05f); Event ev; ev.note = note + 4 * k; ev.vel = 1; e.trigger(v->m->id, 0, ev); } run(e, 1.5f); };
    loud(u1, e1, 50); loud(ua, ea, 50); loud(u2, e2, 62);
    e2.blendFrom(&e1, 30.0); e2.blendGo(); float worst = 0, pk = 0; std::vector<float> L(256), R(256), L2(256), R2(256);
    for (int b = 0; b < 40; b++) { e2.render(L.data(), R.data(), 256); ea.render(L2.data(), R2.data(), 256);   // (30 s: the first quarter second is still all the old one)
      for (int i = 0; i < 256; i++) { worst = std::max(worst, std::fabs(L[i] - L2[i]) * (b < 4 ? 1.f : 0.f)); pk = std::max(pk, std::fabs(L2[i])); } }
    const bool ok = worst < 0.01f * std::max(pk, 0.01f) + 0.002f; if (!ok) fails++;
    std::printf("blend's first moment: off by %.4f at most (peak %.2f)%s\n", worst, pk, ok ? "" : "  WRONG"); e2.blendRelease(); }
  // every kind of module comes back from a saved session as itself, its settings as they were (DRONE came back as a PAD)
  { std::string res; ui.clearPatch(); ui.add("out", 0, 0); std::map<std::string, std::vector<float>> want; int n = 0; for (auto* d : allDefs()) { if (d->fixed || d->type == "spy" || d->type == "spy2") continue; UiMod* m = ui.add(d->type, 0, 0); if (!m) continue; n++; auto& v = want[d->type]; for (size_t k = 0; k < d->params.size(); k++) { const ParamDef& q = d->params[k]; float x = q.opts.empty() ? q.fromNorm(0.3f + 0.01f * (k % 40)) : (float)((int)q.def + 1 < (int)q.opts.size() ? (int)q.def + 1 : (int)q.def - 1); if (q.act || q.key == "rec" || q.key == "live" || isStepEdit(q.key) || q.key == "open" || (d->type == "tracker" && q.only == "never")) x = q.def; m->m->p[k].store(x); v.push_back(x); } }
    const std::string S = serializePatch(ui).dump(); Json j; Json::parse(S, j); ui.clearPatch(); loadPatch(ui, j); for (auto& w : want) { UiMod* m = nullptr; for (auto& um : ui.mods) if (um->m->def->type == w.first) m = um.get(); if (!m) { res += " " + w.first + " LOST"; continue; } for (size_t k = 0; k < w.second.size(); k++) if (std::fabs(w.second[k] - m->m->p[k].load()) > 1e-3f * std::max(1.f, std::fabs(w.second[k]))) res += " " + w.first + "." + m->m->def->params[k].key; }
    if (!res.empty()) fails++; std::printf("saved and opened again: %d kinds of module%s%s\n", n, res.empty() ? ", all as they were" : "  WRONG", res.c_str()); ui.clearPatch(); }
  // a slider that jumps, a choice switched and a module muted: no clicks; MI VOICES' SIX-OP FM: every preset speaks; PITCH SHIFT keeps left and right
  { std::string res; auto step = [&](const char* key, float a, float b2, int how) { Engine e2; e2.setSampleRate(RATE); Ui u2(e2); UiMod* o = u2.add("out", 300, 0); UiMod* v = u2.add("tone", 0, 0); u2.connect(v, "OUT", o, "IN"); u2.set(v, "hold", 20); u2.set(v, "sus", 1); u2.set(v, "vib", 0); if (key[0]) u2.set(v, key, a); std::vector<float> L(64), R(64); for (int i = 0; i < 20; i++) e2.render(L.data(), R.data(), 64); Event ev; ev.note = 45; ev.vel = 1; ev.len = 20; e2.trigger(v->m->id, 0, ev); float w = 0, x1 = 0, x2 = 0; for (int i = 0; i < 1500; i++) { if (i > 700 && i % 60 == 0) { const bool on = (i / 60) % 2; if (how == 1) u2.set(v, key, on ? b2 : a); if (how == 2) v->m->mute.store(on); } e2.render(L.data(), R.data(), 64); for (int q = 0; q < 64; q++) { const float x = v->m->out[0][0][q]; if (i > 600) w = std::max(w, std::fabs(x - 2 * x1 + x2)); x2 = x1; x1 = x; } } return w; };
    const float still = step("", 0, 0, 0), lv = step("level", 0.3f, 0.9f, 1), wv = step("wave", 0, 1, 1), mu = step("", 0, 0, 2); if (lv > still * 12 + 0.01f) res += " [LEVEL]"; if (wv > still * 12 + 0.012f) res += " [WAVE]"; if (mu > still * 12 + 0.01f) res += " [MUTE]";
    int quiet = 0; for (int k = 0; k < 32; k += 3) { Engine e2; e2.setSampleRate(RATE); Ui u2(e2); UiMod* o = u2.add("out", 300, 0); UiMod* v = u2.add("mi", 0, 0); u2.connect(v, "OUT", o, "IN"); u2.set(v, "voice", 4); u2.set(v, "harm", (k + 0.5f) / 32.64f); std::vector<float> L(256), R(256); e2.render(L.data(), R.data(), 256); Event ev; ev.note = 57; ev.vel = 0.8f; e2.trigger(v->m->id, 0, ev); float pk = 0; for (int i = 0; i < 300; i++) { e2.render(L.data(), R.data(), 256); for (float x : L) pk = std::max(pk, std::fabs(x)); } if (pk < 0.01f) quiet++; } if (quiet) res += " [SIX-OP FM: " + std::to_string(quiet) + " silent]";
    if (!res.empty()) fails++; std::printf("no clicks: steps %.4f still, %.4f LEVEL, %.4f WAVE, %.4f muting; SIX-OP FM presets all speak%s%s\n", still, lv, wv, mu, res.empty() ? "" : "  WRONG", res.c_str()); }
  // CLOCK slower than a beat, BAR into RESET, SWING on TRACKER and SIXTEEN; VEL SENS on ENVELOPE VCA; BREAKS' CUTOFF, STRETCH's LEVEL
  { std::string res; bool ok = true; auto chk = [&](bool c, const std::string& w) { if (!c) { ok = false; res += " [" + w + "]"; } };
    struct Hit { double t; int p; float n, per, ppb; }; static std::vector<Hit> got; struct Spy2 : Module { void trig(int p, const Event& ev) override { got.push_back({t + eng->pos / sr, p, ev.note, ev.period, ev.ppb}); } void render(int, int) override {} };
    static ModuleDef* sd = nullptr; if (!sd) { sd = new ModuleDef{"spy2", "SPY2", Cat::Trig, {{"A", PType::Trig}, {"B", PType::Trig}}, {{"X", PType::Trig}}, {}, 5, 60, false, [] { return new Spy2(); }}; registerDef(sd); }
    auto times = [&](int p) { std::vector<double> v; for (auto& h : got) if (h.p == p) v.push_back(h.t); return v; };
    const double WANT[4] = {1, 2, 4, 8}; for (int k = 0; k < 4; k++) { ui.clearPatch(); got.clear(); UiMod* c = ui.add("clock", 0, 0); UiMod* y = ui.add("spy2", 200, 0); ui.set(c, "sync", 0); ui.set(c, "bpm", 120); ui.set(c, "div", (float)(4 + k)); ui.connect(c, "PULSE", y, "A"); ui.connect(c, "BAR", y, "B"); run(eng, 17); const auto a = times(0), b = times(1); chk(a.size() >= 3 && std::fabs(a[1] - a[0] - WANT[k]) < 0.001 && std::fabs(got[0].per - (k == 0 ? 2 : 2)) < 0.001, "EVERY " + std::to_string(k)); chk(b.size() >= 8 && std::fabs(b[1] - b[0] - 2) < 0.001 && std::fabs(b[7] - b[0] - 14) < 0.001, "BAR stays a bar"); float per = 0; for (auto& h : got) if (h.p == 0) per = h.per; chk(std::fabs(per - WANT[k]) < 0.001, "its period"); }
    // RESET from BAR: 5 steps against a bar of 8: step 1 falls on every bar
    for (const char* ty : {"tracker", "sixteen"}) { ui.clearPatch(); got.clear(); UiMod* c = ui.add("clock", 0, 0); UiMod* s = ui.add(ty, 100, 0); UiMod* y = ui.add("spy2", 300, 0); ui.set(c, "sync", 0); ui.set(c, "bpm", 120); ui.set(c, "div", 1); const bool tr = ty[0] == 't'; ui.set(s, tr ? "len" : "steps", 5); for (int i = 0; i < 5; i++) { if (tr) s->m->seq[Module::si(i, 0)].store(50 + i); else { ui.sixSet(*s, i, 0, (float)i); ui.sixSet(*s, i, 2, 1); } }
      ui.connect(c, "PULSE", s, "CLOCK"); ui.connect(c, "BAR", s, "RESET"); ui.connect(s, "TRIG", y, "A"); run(eng, 6.1f); std::vector<float> n; for (auto& h : got) n.push_back(h.n); chk(n.size() >= 24 && n[0] == n[8] && n[0] == n[16] && n[5] == n[0] && n[7] == n[2] && n[1] != n[0], std::string(ty) + " RESET on the bar"); }
    { ui.clearPatch(); UiMod* c = ui.add("clock", 0, 0); UiMod* s = ui.add("euclid", 100, 0); UiMod* y = ui.add("spy2", 300, 0); got.clear(); ui.set(c, "sync", 0); ui.set(c, "bpm", 120); ui.set(c, "div", 1); ui.set(s, "st1", 5); ui.set(s, "hi1", 1); ui.connect(c, "PULSE", s, "CLOCK"); ui.connect(c, "BAR", s, "RESET"); ui.connect(s, "KICK", y, "A"); run(eng, 6.1f); const auto a = times(0); chk(a.size() >= 5 && std::fabs(a[1] - a[0] - 1.25) < 0.003 && std::fabs(a[2] - a[0] - 2) < 0.003, "EUCLID DRUMS RESET"); }
    for (const char* ty : {"tracker", "sixteen"}) { ui.clearPatch(); got.clear(); UiMod* s = ui.add(ty, 100, 0); UiMod* y = ui.add("spy2", 300, 0); const bool tr = ty[0] == 't'; ui.set(s, "sync", 0); ui.set(s, "bpm", 120); ui.set(s, "swing", 0.5f); for (int i = 0; i < 16; i++) { if (tr) s->m->seq[Module::si(i, 0)].store(50); else ui.sixSet(*s, i, 2, 1); } ui.connect(s, "TRIG", y, "A"); run(eng, 4); const auto a = times(0); chk(a.size() > 10 && std::fabs(a[1] - a[0] - 0.3125) < 0.001 && std::fabs(a[2] - a[0] - 0.5) < 0.001 && std::fabs(a[10] - a[0] - 2.5) < 0.001, std::string(ty) + " SWING"); }
    { auto lev = [&](float vs, float vel) { ui.clearPatch(); UiMod* o = ui.add("out", 300, 0); UiMod* d = ui.add("drone", 0, 0); UiMod* v = ui.add("vca", 100, 0); UiMod* k = ui.add("keys", 0, 200); ui.connect(d, "OUT", v, "IN"); ui.connect(v, "OUT", o, "IN"); ui.connect(k, "NOTE", v, "TRIG"); ui.set(v, "vsens", vs); ui.set(v, "atk", 0.001f); ui.set(v, "hold", 3); run(eng, 2); Event ev; ev.note = 60; ev.vel = vel; eng.trigger(v->m->id, 1, ev); run(eng, 0.5f); return v->m->disp[0].load(); }; const float a = lev(1, 1), b = lev(1, 0.25f), c = lev(0, 0.25f); chk(std::fabs(b / a - 0.25f) < 0.02f && std::fabs(c / a - 1) < 0.02f, "VEL SENS on ENVELOPE VCA");
      Json j; const std::string S = R"({"mods":[{"id":1,"type":"vca","x":0,"y":0,"p":{"atk":0.02}}],"cables":[]})"; Json::parse(S, j); ui.clearPatch(); loadPatch(ui, j); for (auto& um : ui.mods) if (um->m->def->type == "vca") chk(um->m->p[um->m->def->paramIndex("vsens")].load() == 0, "an old ENVELOPE VCA as it was"); }
    chk(findDef("breaks")->paramIndex("cut") >= 0 && findDef("breaks")->paramIndex("res") >= 0 && findDef("breaks")->lpCut >= 0 && findDef("stretch")->paramIndex("level") >= 0, "BREAKS, STRETCH");
    if (!ok) fails++; std::printf("slow clocks, RESET, SWING, VEL SENS:%s%s\n", ok ? " all fine" : "  WRONG", res.c_str()); ui.clearPatch(); }
  // OUTPUT folds (and stays folded in a saved session), keeps passing sound, and its small REC works
  { std::string res; auto chk = [&](bool c, const std::string& w) { if (!c) res += " [" + w + "]"; }; ui.clearPatch(); ui.viewX = ui.viewY = 0; UiMod* o = ui.add("out", 60, 40); UiMod* d = ui.add("drone", 200, 40); ui.connect(d, "OUT", o, "IN"); Canvas c; c.fine = true; c.resize(500, 300); c.beginFrame(); ui.draw(c, 0.016f);
    chk(o->m->def->paramIndex("again") < 0, "RECORDINGS gone"); auto tap = [&](int dx) { const Ui::Geom g = ui.geom(*o); ui.pointerDown((float)(o->x + dx), (float)(o->y + g.h - 5)); ui.pointerUp((float)(o->x + dx), (float)(o->y + g.h - 5)); }; const int h0 = ui.geom(*o).h; int recs = 0; auto was = ui.onAction; ui.onAction = [&](UiMod*, const std::string& k) { if (k == "rec") recs++; return true; };
    tap(ui.geom(*o).w - 7); chk(o->fold && ui.geom(*o).h < h0, "folds"); c.beginFrame(); ui.draw(c, 0.016f); bool shown = false; for (auto& r : c.runs) if (r.s == "REC") shown = true; chk(shown, "REC shown"); tap(8); chk(recs == 1 && o->fold, "REC"); chk(run(eng, 2).peak > 0.01f, "still sounds");
    const std::string S = serializePatch(ui).dump(); Json j; Json::parse(S, j); ui.clearPatch(); loadPatch(ui, j); o = nullptr; for (auto& um : ui.mods) if (um->m->def->type == "out") o = um.get(); chk(o && o->fold, "kept"); if (o) { ui.viewX = ui.viewY = 0; tap(ui.geom(*o).w - 7); chk(!o->fold && ui.geom(*o).h == h0, "opens"); } ui.onAction = was;
    if (!res.empty()) fails++; std::printf("OUTPUT folds:%s%s\n", res.empty() ? " all fine" : "  WRONG", res.c_str()); ui.clearPatch(); }
  // BACK TO DEFAULT in the right-click menu: every setting that shows, on every kind of module; buttons don't have it
  { std::string res; int n = 0; ui.clearPatch(); auto wasA = ui.onAction; ui.onAction = [](UiMod*, const std::string&) { return true; }; for (auto* d : allDefs()) { if (d->type.rfind("spy", 0) == 0 || d->type == "notes") continue; ui.clearPatch(); UiMod* m = ui.add(d->type, 30, 40); if (!m) continue; ui.viewX = ui.viewY = 0; for (int j : ui.shownRows(*m)) { const ParamDef& q = d->params[j]; ui.clearPatch(); m = ui.add(d->type, 30, 40); Canvas c; c.fine = true; c.resize(500, 700); const float want = q.def, off = q.opts.empty() ? q.fromNorm(q.toNorm(q.def) > 0.5f ? 0.2f : 0.8f) : (float)((int)q.def + 1 < (int)q.opts.size() ? (int)q.def + 1 : (int)q.def - 1); m->m->p[j].store(q.act ? 0 : off); c.beginFrame(); ui.draw(c, 0.016f);
        int ly = -1; for (int y = 8; y < ui.geom(*m).h && ly < 0; y++) if (ui.rowAt(m, y) == j) ly = y + 2; if (ly < 0) continue; ui.contextAt(33.f, (float)(40 + ly)); int at = -1; if (const Dropdown* l = ui.openList()) for (size_t i = 0; i < l->items.size(); i++) if (l->items[i].rfind("BACK TO DEFAULT", 0) == 0) at = (int)i; const bool should = !q.act && q.key != "rec" && q.key != "live" && !isStepEdit(q.key); if ((at >= 0) != should) { res += " " + d->type + "." + q.key + "(menu)"; continue; } if (at < 0) continue;
        auto pick = ui.openList()->pick; pick(at); n++; const float dec = d->type == "reverb" && q.key == "decay" ? 6.f : want; if (std::fabs(m->m->p[j].load() - dec) > 1e-3f * std::max(1.f, std::fabs(dec))) res += " " + d->type + "." + q.key; ui.closeList(); } }
    ui.onAction = wasA; if (!res.empty() || n < 400) fails++; std::printf("BACK TO DEFAULT: %d settings%s%s\n", n, res.empty() && n >= 400 ? ", all back where they start" : "  WRONG", res.c_str()); ui.clearPatch(); }
  // ONE STEP AT A TIME: STEP picks, NOTE and the rest change it: by mouse, by a knob sending turns, by one sending positions (told where to be, or not)
  { std::string res; auto chk = [&](bool c, const std::string& w) { if (!c) res += " [" + w + "]"; }; const auto wasNames = ui.midiDevNames; const auto wasSend = ui.onMidiSend; ui.midiDevNames = {"KNOBS"};
    for (const char* ty : {"tracker", "sixteen"}) { const bool tr = ty[0] == 't'; const std::string T = std::string(ty) + " "; ui.clearPatch(); UiMod* u = ui.add(ty, 30, 30); Module* m = u->m; const int top = tr ? 127 : ui.editTop(*u, "enote"); auto P = [&](const char* k) { return m->p[m->def->paramIndex(k)].load(); }; auto nt = [&](int st) { return m->seq[Module::si(st, 0)].load(); }; auto on = [&](int st) { return tr ? nt(st) >= 0 : m->seq[Module::si(st, 1)].load() > 0.5f; };
      if (tr) m->cursor.store(0); m->seq[Module::si(0, 0)].store(tr ? 50.f : 3.f); m->seq[Module::si(5, 0)].store(tr ? 70.f : 9.f); m->seq[Module::si(5, 1)].store(tr ? -1.f : 1.f); ui.midiFrame(0.02f); chk(P("estp") == 1 && P("enote") == (tr ? 50 : 3), T + "shows step 1's note");
      auto map = [&](const char* key, int num, int mode, int kind) { Ui::MidiMap mm; mm.dev = "KNOBS"; mm.num = num; mm.mode = mode; mm.kind = kind; mm.mod = m->id; mm.key = key; ui.midiMaps.push_back(mm); }; auto cc = [&](int num, int v) { ui.midiIn(0, 0xB0, (unsigned char)num, (unsigned char)v); };
      // turns
      map("estp", 1, 2, 0); map("enote", 2, 2, 0); map("eon", 3, 0, 1); ui.onMidiSend = nullptr; for (int i = 0; i < 5; i++) cc(1, 1); chk(m->cursor.load() == 5 && P("enote") == (tr ? 70 : 9), T + "turns: step 6, its note"); cc(2, 127); cc(2, 127); chk(nt(5) == (tr ? 68 : 7) && nt(0) == (tr ? 50 : 3), T + "turns: its note, no other's " + std::to_string(nt(5)));
      for (int i = 0; i < 40; i++) cc(1, 1); chk(m->cursor.load() == 15, T + "stops at the last of STEPS " + std::to_string(m->cursor.load())); for (int i = 0; i < 10; i++) cc(1, 127); chk(m->cursor.load() == 5, T + "and back");
      const bool was = on(5); ui.midiIn(0, 0x90, 3, 100); ui.midiIn(0, 0x80, 3, 0); chk(on(5) != was, T + "a push: off"); ui.midiIn(0, 0x90, 3, 100); ui.midiIn(0, 0x80, 3, 0); chk(on(5) == was && nt(5) == (tr ? 68 : 7), T + "a push: back as it was " + std::to_string(nt(5)));
      // positions, a device that hears nothing back
      ui.midiMaps.clear(); map("estp", 1, 0, 0); map("enote", 2, 0, 0); cc(2, 100); cc(2, 101); cc(2, 100); const float n5 = nt(5); chk(std::fabs(n5 - (tr ? 68 : 7)) <= 1, T + "positions: no jump " + std::to_string(n5)); cc(1, 60); for (int v = 60; v >= 0; v--) cc(1, v); chk(m->cursor.load() == 0, T + "positions: down to step 1"); cc(2, 101); chk(std::fabs(nt(0) - (tr ? 50 : 3)) <= (tr ? 3 : 1), T + "positions: another step, hardly a jump " + std::to_string(nt(0)));
      for (int v = 101; v < 128; v++) cc(2, v); chk(nt(0) == top, T + "positions: reaches the top " + std::to_string(nt(0))); for (int v = 127; v >= 0; v--) cc(2, v); chk(nt(0) == 0, T + "and the bottom " + std::to_string(nt(0))); for (int v = 0; v < 128; v++) cc(1, v); chk(m->cursor.load() == 15, T + "positions: up to the last step");
      // positions, a device told where its knob should be
      static int told[4]; told[1] = told[2] = -1; ui.midiMaps.clear(); map("estp", 1, 0, 0); map("enote", 2, 0, 0); ui.onMidiSend = [](const std::string&, const unsigned char* b, int) { if (b[1] < 4) told[b[1]] = b[2]; return true; }; m->cursor.store(5); m->seq[Module::si(5, 0)].store(tr ? 70.f : 9.f); for (int i = 0; i < 10; i++) ui.midiFrame(0.05f); chk(told[2] == (tr ? 70 : (int)std::lround(9 * 127.f / top)), T + "told: " + std::to_string(told[2]));
      cc(2, told[2] + 1); chk(std::fabs(nt(5) - (tr ? 71 : 9)) < 0.5f, T + "told: carries on " + std::to_string(nt(5))); for (int v = told[2] + 2; v < 128; v++) cc(2, v); chk(nt(5) == top, T + "told: to the top");
      // the mouse: - and + on NOTE, and nothing else moves
      ui.midiMaps.clear(); ui.onMidiSend = nullptr; m->cursor.store(2); m->seq[Module::si(2, 0)].store(tr ? 60.f : 4.f); ui.viewX = ui.viewY = 0; Canvas c; c.fine = true; c.resize(400, 400); ui.midiFrame(0.02f); c.beginFrame(); ui.draw(c, 0.016f); int ly = -1; for (int y = 8; y < ui.geom(*u).h && ly < 0; y++) if (ui.rowAt(u, y) == m->def->paramIndex("enote")) ly = y + 3; const float px = (float)(30 + ui.geom(*u).w - 4); ui.pointerDown(px, (float)(30 + ly)); ui.pointerUp(px, (float)(30 + ly)); chk(ly > 0 && nt(2) == (tr ? 61 : 5), T + "the + by NOTE " + std::to_string(nt(2)));
      if (tr) { m->cursor.store(3); ui.midiFrame(0.02f); chk(P("eon") == 0 && nt(3) < 0 && P("enote") == 61, "an empty step: nothing put in by looking"); map("enote", 2, 2, 0); ui.midiIn(0, 0xB0, 2, 1); chk(nt(3) == 62, "turned: a note near the last one " + std::to_string(nt(3))); }
      // a session opened, and undo: the steps are as they were saved
      const float a = nt(2), b = nt(5); Json j = serializePatch(ui); ui.midiMaps.clear(); m->cursor.store(7); ui.midiFrame(0.02f); std::vector<std::pair<UiMod*, int>> ch; applyPatch(ui, j, ch); for (int i = 0; i < 3; i++) ui.midiFrame(0.02f); chk(nt(2) == a && nt(5) == b && nt(7) <= 0, T + "undo leaves the steps alone"); }
    { ui.clearPatch(); UiMod* u = ui.add("sixteen", 30, 30); Module* m = u->m; ui.set(u, "mch", 0); ui.set(u, "tcc", 1); ui.set(u, "tmode", 2); ui.set(u, "pkind", 0); ui.set(u, "pnum", 1); u->dev = "KNOBS"; Ui::MidiMap mm; mm.dev = "KNOBS"; mm.num = 1; mm.mode = 2; mm.mod = m->id; mm.key = "estp"; ui.midiMaps.push_back(mm);   // a SIXTEEN with all its knobs learned, and the first given to STEP
      for (int i = 0; i < 3; i++) ui.midiIn(0, 0xB0, 1, 1); chk(m->cursor.load() == 3 && m->seq[Module::si(0, 0)].load() <= 0, "a learned knob given to STEP moves STEP"); for (int i = 0; i < 3; i++) ui.midiIn(0, 0xB0, 2, 1); chk(m->seq[Module::si(1, 0)].load() == 3, "the next still turns step 2");
      ui.viewX = ui.viewY = 0; ui.contextAt(50, 33); const Dropdown* l = ui.openList(); int at = -1; if (l) for (size_t i = 0; i < l->items.size(); i++) if (l->items[i].rfind("FORGET ITS 64", 0) == 0) at = (int)i; chk(at >= 0, "FORGET ITS 64 STEPS' KNOBS on offer"); if (at >= 0) { auto pick = l->pick; pick(at); ui.closeList(); for (int i = 0; i < 3; i++) ui.midiIn(0, 0xB0, 2, 1); chk(m->seq[Module::si(1, 0)].load() == 3, "then they're free"); } }
    ui.midiDevNames = wasNames; ui.onMidiSend = wasSend; ui.midiMaps.clear(); if (!res.empty()) fails++; std::printf("one step at a time:%s%s\n", res.empty() ? " all fine" : "  WRONG", res.c_str()); ui.clearPatch(); }
  // TRACKER: LENGTH (kept, saved, moved with its step, cut short by the next note), measured by LIVE RECORD; TRANSPOSE and FOLLOW KEY
  { std::string res; auto chk = [&](bool c, const std::string& w) { if (!c) res += " [" + w + "]"; };
    struct LHit { int p; float n, len, per; }; static std::vector<LHit> got; struct Spy4 : Module { void trig(int p, const Event& ev) override { got.push_back({p, ev.note, ev.len, ev.period}); } void render(int, int) override {} };
    static ModuleDef* sd = nullptr; if (!sd) { sd = new ModuleDef{"spy4", "SPY4", Cat::Trig, {{"A", PType::Trig}}, {{"X", PType::Trig}}, {}, 5, 60, false, [] { return new Spy4(); }}; registerDef(sd); }
    const int key0 = eng.key.root.load(), sc0 = eng.key.scale.load(); eng.key.root.store(0); ui.clearPatch(); UiMod* q = ui.add("qwerty", 0, 0); UiMod* u = ui.add("tracker", 100, 0); UiMod* y = ui.add("spy4", 300, 0); Module* m = u->m; ui.connect(q, 0, u, 1); ui.connect(u, "TRIG", y, "A"); ui.set(u, "sync", 0); ui.set(u, "bpm", 120); ui.set(u, "div", 1); ui.set(u, "len", 8);
    auto K = [&](const char* k) { return m->def->paramIndex(k); }; auto put = [&](const char* k, float v) { ui.editPull(*u); ui.editPut(*u, K(k), v); }; auto N = [&](int r, int c) -> std::atomic<float>& { return m->seq[Module::si(r, c)]; }; auto find = [&](float n) { for (auto& h : got) if (h.n == n) return h.len / h.per; return -1.f; };
    put("estp", 1); put("enote", 60); put("elen", 5); put("estp", 2); put("ecol", 2); put("enote", 64); chk(m->lenAt(0, 0).load() == 3 && m->lenAt(1, 1).load() == 3, "LENGTH 3, and the next note gets it too"); put("elen", 1); put("estp", 5); put("ecol", 1); put("enote", 67); put("elen", 10); put("estp", 7); put("enote", 69); put("elen", 0); got.clear(); run(eng, 2.1f);
    chk(std::fabs(find(60) - 3) < 0.01f && std::fabs(find(64) - 0.25f) < 0.01f && std::fabs(find(67) - 2) < 0.01f && find(69) == 0, "played: 3, a quarter, cut to 2 by the next, the voice's " + std::to_string(find(60)) + " " + std::to_string(find(64)) + " " + std::to_string(find(67)) + " " + std::to_string(find(69)));
    { Json j; Json::parse(serializePatch(ui).dump(), j); std::vector<std::pair<UiMod*, int>> ch; for (int i = 0; i < 512; i++) m->seqLen[i].store(9); applyPatch(ui, j, ch); chk(m->lenAt(0, 0).load() == 3 && m->lenAt(1, 1).load() == 0.25f && m->lenAt(4, 0).load() == 8 && m->lenAt(6, 0).load() == 0 && m->lenAt(3, 0).load() == 0, "saved and opened"); }
    m->cursor.store(0); m->cursorCol.store(0); eng.action(m->id, "ins"); run(eng, 0.05f); chk(m->lenAt(1, 0).load() == 3 && m->lenAt(0, 0).load() == 0 && N(1, 0).load() == 60, "a gap put in: the length moves with its note"); eng.action(m->id, "delrow"); run(eng, 0.05f); chk(m->lenAt(0, 0).load() == 3, "and back");
    ui.set(u, "shift", 5); run(eng, 0.05f); got.clear(); run(eng, 2.1f); chk(find(65) > 0 && find(69) > 0 && find(74) == 0 && N(0, 0).load() == 60, "TRANSPOSE +5, as written underneath"); ui.set(u, "shift", 0);
    // FOLLOW KEY: C to D: up two; to B: down one; to another scale: onto it
    { ui.viewX = ui.viewY = 0; Canvas c; c.fine = true; c.resize(500, 500); c.beginFrame(); ui.draw(c, 0.016f); int ly = -1; for (int yy = 8; yy < ui.geom(*u).h && ly < 0; yy++) if (ui.rowAt(u, yy) == K("fkey")) ly = yy + 2; const float px = (float)(u->x + ui.geom(*u).w - 8); ui.pointerDown(px, (float)(u->y + ly)); ui.pointerUp(px, (float)(u->y + ly)); chk(m->p[K("fkey")].load() == 1 && m->p[K("home")].load() == 0, "FOLLOW KEY on: written in C"); }
    eng.key.root.store(2); run(eng, 0.05f); got.clear(); run(eng, 2.1f); chk(find(62) > 0 && find(66) > 0, "to D"); eng.key.root.store(11); run(eng, 0.05f); got.clear(); run(eng, 2.1f); chk(find(59) > 0 && find(63) > 0, "to B: the near way"); eng.key.root.store(0); ui.set(u, "fkey", 0);
    // live: keys held
    eng.action(m->id, "clear"); run(eng, 0.05f); ui.set(u, "shift", 12); ui.set(u, "live", 1); run(eng, 0.1f); got.clear(); ui.qwertyPlay(0); run(eng, 0.76f); ui.qwertyUp(0); run(eng, 0.05f); ui.qwertyPlay(4); run(eng, 0.03f); ui.qwertyUp(4); run(eng, 0.05f); const float n0 = got.empty() ? 0 : got[0].n; float l0 = -1, l1 = -1; int cnt = 0; for (int r = 0; r < 8; r++) for (int c = 0; c < 4; c++) if (N(r, c).load() >= 0) { cnt++; if (N(r, c).load() == n0 - 12) l0 = m->lenAt(r, c).load(); if (N(r, c).load() == n0 - 8) l1 = m->lenAt(r, c).load(); }
    chk(cnt == 2 && l0 == 3 && l1 == 0.25f, "LIVE RECORD: held 3 steps, and a tap " + std::to_string(l0) + " " + std::to_string(l1)); ui.set(u, "live", 0); run(eng, 0.05f); got.clear(); run(eng, 2.1f); chk(find(n0) > 0, "and it plays back at the pitch it was played, TRANSPOSE and all");
    // the same through MIDI IN: a chord held 4 steps, a note let go as a velocity of 0, and one held by the pedal
    { ui.clearPatch(); UiMod* mi = ui.add("midi", 0, 0); u = ui.add("tracker", 100, 0); m = u->m; ui.set(u, "sync", 0); ui.set(u, "bpm", 120); ui.set(u, "div", 1); ui.set(u, "len", 16); ui.connect(mi, 0, u, 1); ui.set(u, "live", 1); run(eng, 0.1f); auto msg = [&](int s, int a, int b) { MidiMsg x; x.st = (uint8_t)s; x.d1 = (uint8_t)a; x.d2 = (uint8_t)b; eng.midiInQ[0].push(x); };
      msg(0x90, 48, 90); msg(0x90, 52, 90); msg(0x90, 55, 90); run(eng, 1.f); msg(0x80, 48, 0); msg(0x80, 52, 0); msg(0x90, 55, 0); run(eng, 0.26f); msg(0xB0, 64, 127); msg(0x90, 60, 90); run(eng, 0.1f); msg(0x80, 60, 0); run(eng, 0.42f); msg(0xB0, 64, 0); run(eng, 0.05f);
      std::map<int, float> L; for (int r = 0; r < 16; r++) for (int c = 0; c < 4; c++) if (N(r, c).load() >= 0) L[(int)N(r, c).load()] = m->lenAt(r, c).load(); chk(L.size() == 4 && L[48] == 4 && L[52] == 4 && L[55] == 4 && L[60] == 2, "MIDI IN: a chord held 4 steps, and the pedal " + std::to_string(L.size()) + " " + std::to_string(L[48]) + " " + std::to_string(L[55]) + " " + std::to_string(L[60])); }
    eng.key.root.store(key0); eng.key.scale.store(sc0); if (!res.empty()) fails++; std::printf("TRACKER's LENGTH, TRANSPOSE, FOLLOW KEY:%s%s\n", res.empty() ? " all fine" : "  WRONG", res.c_str()); ui.clearPatch(); }
  // THE TOP BAR at every width: nothing off the edge or on top of anything else, every word there, and the name in full when the second row has room
  { std::string res; ui.clearPatch(); const auto bar0 = ui.bar; const auto zoom0 = ui.onZoom; const std::string title0 = ui.sessionTitle; const bool ch0 = ui.sessionChanged, touch0 = ui.touchControls; const float bl0 = ui.blendAt; ui.bar.clear(); for (const char* l : {"SESSIONS", "SETTINGS", "UNDO", "REDO"}) ui.bar.push_back({l, [](int) {}}); ui.onZoom = [](int) {}; ui.sessionTitle = "harmonium evening"; ui.sessionChanged = true; ui.statusT = 0;
    int bad = 0; for (bool touch : {false, true}) for (float bl : {-1.f, 0.4f}) for (int w = 170; w <= 700; w += 3) { ui.touchControls = touch; ui.blendAt = bl; Canvas c; c.resize(w, 120); ui.statusT = 0; c.beginFrame(); ui.draw(c, 0.001f); std::string why; int words = 0; bool name = false;
        for (size_t i = 0; i < BarPeek::hits(ui).size(); i++) { const auto& a = BarPeek::hits(ui)[i]; if (a.x0 < 0 || a.x1 > w + 1) why = a.label + " off the edge"; if (a.row * 10 >= ui.topH) why = a.label + " below the bar"; if (a.label == "SESSION NAME") name = a.x1 - a.x0 >= Canvas::tw("HARMONIUM EVENING"); for (const char* l : {"+ ADD", "SESSIONS", "SETTINGS", "UNDO", "REDO", "FOLD ALL", "OPEN ALL", "SHIFT", "NOTEPAD", "?"}) if (a.label == l) words++; for (size_t j = i + 1; j < BarPeek::hits(ui).size(); j++) { const auto& b = BarPeek::hits(ui)[j]; if (a.row == b.row && a.x0 < b.x1 - 2 && b.x0 < a.x1 - 2) why = a.label + " on " + b.label; } }
        if (words != (touch ? 9 : 8)) why = "words " + std::to_string(words); if (bl < 0 && w >= 290 && !name) why = "the name cut short"; if (!why.empty() && !(w < (bl >= 0 ? 260 : 200)) && bad++ < 6) res += " [" + std::to_string(w) + (touch ? " touch" : "") + (bl >= 0 ? " blending" : "") + ": " + why + "]"; }
    ui.bar = bar0; ui.onZoom = zoom0; ui.sessionTitle = title0; ui.sessionChanged = ch0; ui.touchControls = touch0; ui.blendAt = bl0; if (!res.empty()) fails++; std::printf("the top bar at every width:%s%s\n", res.empty() ? " all fine" : "  WRONG", res.c_str()); }
  // SIXTEEN: each step's own velocity and chance, and CHANCE once, not twice
  { std::string res; auto chk = [&](bool c, const std::string& w) { if (!c) res += " [" + w + "]"; };
    struct VHit { float n, v; }; static std::vector<VHit> got; struct Spy5 : Module { void trig(int, const Event& ev) override { got.push_back({ev.note, ev.vel}); } void render(int, int) override {} };
    static ModuleDef* sd = nullptr; if (!sd) { sd = new ModuleDef{"spy5", "SPY5", Cat::Trig, {{"A", PType::Trig}}, {{"X", PType::Trig}}, {}, 5, 60, false, [] { return new Spy5(); }}; registerDef(sd); }
    ui.clearPatch(); UiMod* u = ui.add("sixteen", 30, 30); Module* m = u->m; ui.connect(u, "TRIG", ui.add("spy5", 300, 0), "A"); ui.set(u, "sync", 0); ui.set(u, "bpm", 240); ui.set(u, "div", 2); ui.set(u, "steps", 3); ui.set(u, "vel", 0.8f); ui.set(u, "chance", 1);
    auto put = [&](const char* k, float v) { ui.editPull(*u); ui.editPut(*u, m->def->paramIndex(k), v); }; for (int i = 0; i < 3; i++) { put("estp", (float)(i + 1)); put("enote", (float)i); put("eon", 1); } put("estp", 2); put("evel", 50); put("estp", 3); put("echn", 30);
    auto count = [&](int* n, float* v) { got.clear(); run(eng, 60.f); std::set<float> ns; for (auto& h : got) ns.insert(h.n); for (int k = 0; k < 3; k++) n[k] = 0; std::vector<float> o(ns.begin(), ns.end()); for (auto& h : got) for (size_t k = 0; k < o.size() && k < 3; k++) if (h.n == o[k]) { n[k]++; v[k] = h.v; } }; int n[3]; float v[3] = {};
    count(n, v); chk(std::fabs(v[0] - 0.8f) < 0.01f && std::fabs(v[1] - 0.4f) < 0.01f, "velocities " + std::to_string(v[0]) + " " + std::to_string(v[1])); chk(n[0] > 300 && std::abs(n[0] - n[1]) < 3 && n[2] > n[0] * 0.2f && n[2] < n[0] * 0.4f, "chance 30%: " + std::to_string(n[2]) + " of " + std::to_string(n[0]));
    const int full = n[0]; ui.set(u, "chance", 0.5f); count(n, v); chk(n[0] > full * 0.4f && n[0] < full * 0.6f, "CHANCE 50% plays half: " + std::to_string(n[0]) + " of " + std::to_string(full));
    { Json j; Json::parse(serializePatch(ui).dump(), j); std::vector<std::pair<UiMod*, int>> ch; put("echn", 90); put("evel", 10); applyPatch(ui, j, ch); chk(m->seq[Module::si(1, 2)].load() == 50 && m->seq[Module::si(2, 3)].load() == 30 && m->seq[Module::si(0, 2)].load() < 0 && m->seq[Module::si(2, 2)].load() < 0, "saved and opened"); } eng.action(m->id, "clear"); run(eng, 0.05f); chk(m->seq[Module::si(1, 2)].load() < 0 && m->seq[Module::si(2, 3)].load() < 0, "CLEAR ALL clears them");
    if (!res.empty()) fails++; std::printf("SIXTEEN's step velocity and chance:%s%s\n", res.empty() ? " all fine" : "  WRONG", res.c_str()); ui.clearPatch(); }
  // BITCRUSH, and ECHO's LO-FI: turned all the way up, a quiet sound is crushed, not lost
  { std::string res; for (const char* ty : {"amp", "echo"}) for (float a : {0.01f, 0.05f, 0.3f, 1.f}) { float lev[3]; int z = 0; for (float am : {0.f, 0.7f, 1.f}) { Engine e2; e2.setSampleRate(RATE); Module* m = e2.create(ty, 1); const ModuleDef* d = m->def; for (size_t k = 0; k < d->params.size(); k++) m->e[k] = d->params[k].def; auto S = [&](const char* k, float v) { const int i = d->paramIndex(k); if (i >= 0) m->e[i] = v; }; S("mix", 1); S("tone", 1); if (ty[0] == 'a') { S("type", 5); S("amt", am); } else { S("type", 10); S("crush", am); S("fb", 0.3f); } m->sr = RATE; m->eng = &e2; m->prepare();
        double q = 0; long n = 0; const int nb = (int)(3 * RATE / BLOCK); for (int b = 0; b < nb; b++) { for (int i = 0; i < BLOCK; i++) m->in[0][0][i] = m->in[0][1][i] = a * (float)std::sin(6.283185307 * 220 * (b * (double)BLOCK + i) / RATE); m->render(0, BLOCK); if (b > nb / 2) for (int i = 0; i < BLOCK; i++) { q += m->out[0][0][i] * m->out[0][0][i]; n++; } } lev[z++] = 10 * (float)std::log10(q / n / (a * a) + 1e-12); delete m; }
      if (std::fabs(lev[1] - lev[0]) > 3 || std::fabs(lev[2] - lev[0]) > 4) res += " [" + std::string(ty) + " at " + std::to_string(a) + ": " + std::to_string(lev[0]) + " " + std::to_string(lev[1]) + " " + std::to_string(lev[2]) + "]"; }
    if (!res.empty()) fails++; std::printf("crushed, not lost:%s%s\n", res.empty() ? " all fine" : "  WRONG", res.c_str()); }
  // SLIDERS THAT PICK FROM A LIST: each - or + is the next choice, each choice sounds different, and the name shown is the one that plays all along its stretch
  { std::string res; auto chk = [&](bool c, const std::string& w) { if (!c) res += " [" + w + "]"; }; struct PC { const char *ty, *key; std::vector<std::pair<const char*, float>> set; int n; };
    for (const PC& p : std::vector<PC>{{"mi", "harm", {{"voice", 4}}, 32}, {"mi", "harm", {{"voice", 10}}, 11}, {"mi", "harm", {{"voice", 11}}, 11}, {"mi", "harm", {{"voice", 12}}, 6}, {"pluck", "rstruct", {{"type", 5}, {"rmodel", 4}}, 11}, {"pluck", "rstruct", {{"type", 5}, {"rmodel", 4}, {"poly", 1}}, 11}, {"resonator", "rstruct", {{"type", 3}, {"rmodel", 4}}, 11}, {"mi", "harm", {{"voice", 0}}, 0}}) {
      const std::string who = std::string(p.ty) + " " + std::to_string((int)p.set[0].second) + (p.set.size() > 2 ? " mono" : ""); auto sound = [&](float v) { Engine e2; e2.setSampleRate(RATE); Ui u2(e2); UiMod* m = u2.add(p.ty, 0, 0); UiMod* s = nullptr; if (std::string(p.ty) == "resonator") { s = u2.add("pluck", 0, 200); u2.connect(s, "OUT", m, "IN"); } u2.connect(m, "OUT", u2.add("out", 300, 0), "IN"); for (auto& kv : p.set) u2.set(m, kv.first, kv.second); u2.set(m, p.key, v); std::vector<float> L(256), R(256), o; for (int i = 0; i < 12; i++) e2.render(L.data(), R.data(), 256); Event ev; ev.note = 50; ev.vel = 0.9f; e2.trigger((s ? s : m)->m->id, 0, ev); for (int i = 0; i < 45; i++) { e2.render(L.data(), R.data(), 256); o.insert(o.end(), L.begin(), L.end()); } return o; };
      ui.clearPatch(); UiMod* m = ui.add(p.ty, 30, 30); for (auto& kv : p.set) ui.set(m, kv.first, kv.second); const int k = m->m->def->paramIndex(p.key); chk(ui.picks(*m, k) == p.n, who + " choices " + std::to_string(ui.picks(*m, k))); if (!p.n) continue; const bool exact = std::string(p.ty) != "pluck" && std::string(p.ty) != "resonator" && p.set[0].second != 12;   // (the others have noise in them: no two alike)
      m->m->p[k].store(ui.pickAt(*m, k, 0)); std::vector<float> was = sound(m->m->p[k].load()); std::set<std::string> names{ui.pickName(*m, k, 0)}; for (int i = 1; i < p.n; i++) { ui.nudge(m, k, 1); const float v = m->m->p[k].load(); chk(ui.pickOf(*m, k, v) == i, who + " + goes to " + std::to_string(i)); if (!exact) { names.insert(ui.pickName(*m, k, i)); continue; } auto now = sound(v); chk(now != was, who + " no change at " + std::to_string(i)); was = now; names.insert(ui.pickName(*m, k, i)); } chk((int)names.size() == p.n, who + " names"); ui.nudge(m, k, 1); chk(ui.pickOf(*m, k, m->m->p[k].load()) == p.n - 1, who + " stops at the last"); ui.nudge(m, k, -1); chk(ui.pickOf(*m, k, m->m->p[k].load()) == p.n - 2, who + " and back");
      if (exact) for (float v : {0.37f, 0.42f, 0.52f, 0.61f, 0.7f, 0.83f, 0.97f}) chk(sound(v) == sound(ui.pickAt(*m, k, ui.pickOf(*m, k, v))), who + " the name isn't what plays at " + std::to_string(v)); }
    { ui.clearPatch(); UiMod* m = ui.add("mi", 30, 30); ui.set(m, "voice", 4); ui.viewX = ui.viewY = 0; Canvas c; c.fine = true; c.resize(400, 400); c.beginFrame(); ui.draw(c, 0.016f); const int k = m->m->def->paramIndex("harm"); int ly = -1; for (int y = 8; y < ui.geom(*m).h && ly < 0; y++) if (ui.rowAt(m, y) == k) ly = y + 3; ui.pointerDown((float)(30 + ui.geom(*m).w / 2 + 12), (float)(30 + ly)); ui.pointerUp((float)(30 + ui.geom(*m).w / 2 + 12), (float)(30 + ly)); const Dropdown* l = ui.openList(); chk(l && l->items.size() == 32, "a tap lists them"); if (l) { auto pick = l->pick; pick(17); ui.closeList(); chk(ui.pickOf(*m, k, m->m->p[k].load()) == 17, "and picks one"); } }
    if (!res.empty()) fails++; std::printf("sliders that pick from a list:%s%s\n", res.empty() ? " all fine" : "  WRONG", res.c_str()); ui.clearPatch(); }
  // SECTIONS: on every module each setting is there once, in order, none on top of another; folding hides a section's and nothing else's, makes it shorter, and is kept
  { std::string res; int nsec = 0, most = 0; auto chk = [&](bool c, const std::string& w) { if (!c) res += " [" + w + "]"; }; ui.clearPatch();
    for (auto* d : allDefs()) { if (d->fixed && d->type != "out") continue; if (d->type.rfind("spy", 0) == 0) continue; ui.clearPatch(); UiMod* u = ui.add(d->type, 20, 20); if (!u) continue; const auto o0 = ui.shownRows(*u); const auto S0 = ui.sections(*u); nsec += (int)S0.size(); most = std::max(most, (int)S0.size()); const int h0 = ui.geom(*u).h; std::set<int> seen; int last = -1; for (int y = 0; y < h0; y++) { const int p = ui.rowAt(u, y), q = ui.sectionAt(u, y); chk(p < 0 || q < 0, d->type + " a name on a row"); if (p >= 0 && p != last) { chk(seen.insert(p).second, d->type + " a row twice"); last = p; } }
      chk(seen.size() == o0.size(), d->type + " rows lost " + std::to_string(seen.size()) + " of " + std::to_string(o0.size())); std::set<std::string> nm; for (auto& s : S0) { chk(nm.insert(s.name).second, d->type + " two called " + s.name); chk(Canvas::tw(s.name) + 20 < ui.geom(*u).w, d->type + " " + s.name + " too long"); chk(s.n > 0, d->type + " " + s.name + " empty");
        ui.foldSection(u, s.name, true); const auto o1 = ui.shownRows(*u); chk((int)o1.size() == (int)o0.size() - s.n && ui.geom(*u).h < h0 - s.n * 6, d->type + " " + s.name + " folds"); for (int j : s.rows) chk(std::find(o1.begin(), o1.end(), j) == o1.end(), d->type + " still showing"); ui.foldSection(u, s.name, false); chk(ui.shownRows(*u) == o0, d->type + " " + s.name + " opens"); } }
    chk(nsec > 80, "sections " + std::to_string(nsec));
    // a tap on the name; a cable to what's inside ends at the name; saved with the session; an older session makes room
    ui.clearPatch(); ui.lastFolds.clear(); ui.viewX = ui.viewY = 0; UiMod* u = ui.add("pad", 20, 20); UiMod* below = ui.add("lfo", 20, 20 + ui.geom(*u).h + 4); auto kind = [&](const char* t, int x) { for (auto& q : ui.mods) if (q->m->def->type == t && q->x == x) return q.get(); return (UiMod*)nullptr; }; const int belowY = below->y; ui.modulate(below, u, u->m->def->paramIndex("cut")); Canvas c; c.fine = true; c.resize(400, 400); c.beginFrame(); ui.draw(c, 0.016f); int ly = -1; for (int y = 0; y < ui.geom(*u).h && ly < 0; y++) { const int q = ui.sectionAt(u, y); if (q >= 0 && ui.sections(*u)[(size_t)q].name == "FILTER") ly = y + 3; }
    ui.pointerDown(60, (float)(20 + ly)); ui.pointerUp(60, (float)(20 + ly)); chk(u->secFold.count("FILTER") && ui.rowAt(u, ly) < 0 && ui.sectionAt(u, ly) >= 0, "a tap folds it"); chk(ui.helpAt(60, (float)(20 + ly)).find("CUTOFF") != std::string::npos, "its help lists what's inside"); c.beginFrame(); ui.draw(c, 0.016f);
    { Json j; Json::parse(serializePatch(ui).dump(), j); ui.clearPatch(); loadPatch(ui, j); UiMod* p = kind("pad", 20); chk(p && p->secFold.count("FILTER") && p->secFold.size() == 1 && kind("lfo", 20)->y == belowY, "kept with the session"); u = p; below = kind("lfo", 20); ui.foldSections(u, false); }
    { const int h = ui.geom(*u).h, n = (int)ui.sections(*u).size(); below->y = u->y + h - n * 5 + 4; UiMod* side = ui.add("lfo", 300, 60); (void)side; const int was = below->y; Json j; Json::parse(serializePatch(ui).dump(), j); std::string t = j.dump(); const size_t a = t.find("\"secs\":1"); chk(a != std::string::npos, "marked"); if (a != std::string::npos) t.replace(a, 8, "\"secz\":1"); j = Json(); Json::parse(t, j); ui.clearPatch(); loadPatch(ui, j); UiMod *p = kind("pad", 20), *q = kind("lfo", 20); chk(q->y >= p->y + ui.geom(*p).h && q->y < was + n * 5 + 8 && kind("lfo", 300)->y == 60, "an older session: moved clear " + std::to_string(q->y) + " " + std::to_string(p->y + ui.geom(*p).h)); }
    ui.lastFolds.clear(); ui.foldsDirty = false; if (!res.empty()) fails++; std::printf("sections: %d on all the modules, %d at most on one:%s%s\n", nsec, most, res.empty() ? " all fine" : "  WRONG", res.substr(0, 1500).c_str()); ui.clearPatch(); }
  // KNOBS: turns move the setting itself, from where it is; a push puts it back; a knob that sends positions never jumps
  { std::string res; bool ok = true; auto is = [&](const char* n, bool g) { if (!g) { ok = false; res += std::string("  ") + n + " (!)"; } }; const auto oldNames = ui.midiDevNames; const auto oldSend = ui.onMidiSend;
    std::vector<std::array<int, 3>> sent; ui.onMidiSend = [&](const std::string&, const unsigned char* b, int) { sent.push_back({b[0], b[1], b[2]}); return true; }; ui.midiMaps.clear(); ui.midiDevNames = {"EC4"};
    ui.clearPatch(); UiMod* k = ui.add("knobs", 20, 20); UiMod* p = ui.add("pad", 250, 20); UiMod* l = ui.add("lfo", 20, 300);
    ui.startSixLearn(k); for (int i = 0; i < 4; i++) ui.midiIn(0, 0xB0, 10, 1); for (int i = 0; i < 60; i++) ui.midiFrame(0.03f); is("LEARNED BEFORE A PUSH", ui.knobSet.cc == 10 && ui.knobSet.pn == -1); for (int i = 0; i < 600; i++) ui.midiFrame(0.03f); is("NO PUSH CAME: KEPT", !ui.sixLearning() && ui.knobSet.cc == 10);
    ui.startSixLearn(k); for (int i = 0; i < 4; i++) ui.midiIn(0, 0xB0, 10, 1); for (int i = 0; i < 60; i++) ui.midiFrame(0.03f); ui.midiIn(0, 0x90, 10, 127); is("LEARNED", ui.knobSet.cc == 10 && ui.knobSet.mode == 2 && ui.knobSet.pn == 10 && ui.knobSetDirty);
    const int cut = p->m->def->paramIndex("cut"), rs = p->m->def->paramIndex("res"); auto N = [&](UiMod* m, int q) { return m->m->def->params[(size_t)q].toNorm(m->m->p[q].load()); };
    const float c0 = p->m->p[cut].load(), r0 = p->m->p[rs].load(); ui.modulate(k, p, cut, 9); is("PORT KEPT", ui.cables.back().fromPort == 9); is("NO JUMP ON PLUGGING IN", p->m->p[cut].load() == c0);
    run(eng, 0.05); is("NOT A SIGNAL", std::fabs(p->m->eff[cut].load() - c0) < 1e-3f);
    const float n0 = N(p, cut); for (int i = 0; i < 5; i++) ui.midiIn(0, 0xB0, 19, 127); is("FIVE CLICKS DOWN", std::fabs(N(p, cut) - (n0 - 5 / 128.f)) < 0.002f); ui.midiIn(0, 0xB0, 18, 1); is("ANOTHER KNOB DOES NOTHING", std::fabs(N(p, cut) - (n0 - 5 / 128.f)) < 0.002f);
    ui.modulate(k, p, rs, 9); for (int i = 0; i < 4; i++) ui.midiIn(0, 0xB0, 19, 1); is("TWO AT ONCE", std::fabs(N(p, cut) - (n0 - 1 / 128.f)) < 0.002f && p->m->p[rs].load() > r0);
    { ui.modulate(l, p, cut); run(eng, 0.3); is("AN LFO AS WELL", std::fabs(p->m->eff[cut].load() - p->m->p[cut].load()) > 1e-3f); }
    { Json j = serializePatch(ui); Json f; Json::parse(j.dump(), f); ui.clearPatch(); loadPatch(ui, f); k = p = nullptr; for (auto& up : ui.mods) { if (up->m->def->type == "knobs") k = up.get(); if (up->m->def->type == "pad") p = up.get(); } int n9 = 0; for (auto& c : ui.cables) if (c.turns && c.fromPort == 9) n9++; is("SAVED", k && p && n9 == 2); if (k && p) { is("HOMES SAVED", k->homes.size() == 2); ui.midiFrame(0.03f);
      ui.midiIn(0, 0x90, 19, 127); is("A PUSH PUTS BOTH BACK", p->m->p[cut].load() == c0 && p->m->p[rs].load() == r0);
      const int ct = (int)ui.mods.size(); UiMod* k2 = ui.add("knobs", 20, 400); ui.set(k2, "group", 2); ui.modulate(k2, p, rs, 0); const float r1 = N(p, rs); ui.midiIn(0, 0xB0, 26, 1); is("THE SECOND 16", ct > 0 && N(p, rs) > r1); ui.midiIn(0, 0xB1, 10, 1); is("THE SECOND 16, BY CHANNEL", N(p, rs) > r1 + 1.5f / 128);
      ui.midiIn(0, 0x90, 19, 127); ui.midiFrame(0.03f);
      // positions
      for (int i = 0; i < 3; i++) ui.midiFrame(0.03f); ui.knobSet.mode = 0; for (size_t q = 0; q < ui.cables.size();) if (ui.cables[q].turns && ui.cables[q].toParam == rs) { UiCable cb = ui.cables[q]; ui.unplug(cb); } else q++; sent.clear(); for (int i = 0; i < 20; i++) ui.midiFrame(0.03f); is("UNPLUGGED: HOME FORGOTTEN", k->homes.size() == 1);
      const int want = (int)std::lround(N(p, cut) * 127); bool told = false; for (auto& s : sent) if (s[0] == 0xB0 && s[1] == 19 && s[2] == want) told = true; is("TOLD WHERE IT IS", told);
      const float a = N(p, cut); ui.midiIn(0, 0xB0, 19, (unsigned char)(want - 1)); is("POSITIONS: ONE DOWN", N(p, cut) < a && a - N(p, cut) < 0.02f);
      for (int i = 0; i < 30; i++) ui.midiFrame(0.03f); const float b = N(p, cut); ui.midiIn(0, 0xB0, 19, 5); is("IT DOESN'T LISTEN: NO GREAT JUMP", std::fabs(N(p, cut) - b) < 1.f); for (int x = 5; x >= 0; x--) ui.midiIn(0, 0xB0, 19, (unsigned char)x); is("ALL THE WAY DOWN", N(p, cut) < 0.01f); for (int x = 1; x <= 127; x++) ui.midiIn(0, 0xB0, 19, (unsigned char)x); is("ALL THE WAY UP", N(p, cut) > 0.99f);
      // a MIDI LEARN on that knob wins
      { Ui::MidiMap mm; mm.dev = "EC4"; mm.num = 19; mm.ch = 0; mm.kind = 0; mm.mode = 2; mm.mod = p->m->id; mm.key = "res"; ui.midiMaps.push_back(mm); const float q0 = N(p, cut); ui.midiIn(0, 0xB0, 19, 100); is("MIDI LEARN WINS", N(p, cut) == q0); ui.midiMaps.clear(); }
      // on the screen: two taps put it back
      ui.knobHome(*k, 9); const auto g = ui.geom(*k); Canvas cv; cv.resize(700, 700); ui.viewX = ui.viewY = 0; for (int i = 0; i < 2; i++) { cv.beginFrame(); ui.draw(cv, 0.016f); } const float z = ui.pz; const float sx = (k->x + 3 + Ui::KNOB_W + 8 - ui.viewX) / z, sy = (k->y + g.vy + 2 * Ui::KNOB_H + 9 - ui.viewY) / z; const float h0 = N(p, cut);
      ui.pointerMove(sx, sy); ui.pointerDown(sx, sy); ui.pointerMove(sx, sy + 20); ui.pointerUp(sx, sy + 20); is("DRAGGED DOWN", N(p, cut) < h0 - 0.1f);
      for (int i = 0; i < 2; i++) { ui.pointerMove(sx, sy); ui.pointerDown(sx, sy); ui.pointerUp(sx, sy); } is("TWO TAPS", std::fabs(N(p, cut) - h0) < 1e-3f); } }
    { ui.clearPatch(); UiMod* s = ui.add("sixteen", 20, 20); ui.startSixLearn(s); for (int i = 0; i < 4; i++) ui.midiIn(0, 0xB0, 10, 1); for (int i = 0; i < 60; i++) ui.midiFrame(0.03f); for (int i = 0; i < 600; i++) ui.midiFrame(0.03f); const float n0 = s->m->seq[Module::si(0, 0)].load(); for (int i = 0; i < 4; i++) ui.midiIn(0, 0xB0, 10, 1);
      is("SIXTEEN: TURNS WITHOUT A PUSH", !ui.sixLearning() && s->m->seq[Module::si(0, 0)].load() > n0); }
    ui.onMidiSend = oldSend; ui.midiDevNames = oldNames; ui.knobSet = {}; ui.knobSetDirty = false; ui.clearPatch(); if (!ok) fails++; std::printf("knobs:%s%s\n", ok ? " all fine" : "  WRONG", res.c_str()); }
  // TRACKER's LIVE RECORD: waits, starts on the first note, puts notes on the nearest step, plays each once, goes round, and follows a clock
  { std::string res; auto chk = [&](bool c, const std::string& w) { if (!c) res += " [" + w + "]"; };
    struct Hit { double t; int p; float n; }; static std::vector<Hit> got; struct Spy3 : Module { void trig(int p, const Event& ev) override { got.push_back({t + eng->pos / sr, p, ev.note}); } void render(int, int) override {} };
    static ModuleDef* sd = nullptr; if (!sd) { sd = new ModuleDef{"spy3", "SPY3", Cat::Trig, {{"A", PType::Trig}, {"B", PType::Trig}}, {{"X", PType::Trig}}, {}, 5, 60, false, [] { return new Spy3(); }}; registerDef(sd); }
    struct Rig { UiMod *tr, *y, *src; }; auto rig = [&](bool direct) { ui.clearPatch(); got.clear(); Rig r; r.src = ui.add("qwerty", 0, 0); r.tr = ui.add("tracker", 100, 0); r.y = ui.add("spy3", 300, 0); ui.set(r.tr, "sync", 0); ui.set(r.tr, "bpm", 120); ui.set(r.tr, "div", 1); ui.set(r.tr, "len", 8); ui.connect(r.src, 0, r.tr, 1); ui.connect(r.tr, "TRIG", r.y, "A"); if (direct) ui.connect(r.src, 0, r.y, 1); return r; };
    auto play = [&](Rig& r, float n) { Event ev; ev.note = n; ev.vel = 0.7f; eng.trigger(r.tr->m->id, 1, ev); }; auto cell = [&](Rig& r, int row, int col) { return r.tr->m->seq[Module::si(row, col)].load(); }; auto live = [&](Rig& r) { return r.tr->m->disp[5].load(); };
    { Rig r = rig(false); run(eng, 0.3f); ui.set(r.tr, "live", 1); run(eng, 1.1f); chk(live(r) == 1 && r.tr->m->disp[0].load() < 0, "empty: waits at the top"); got.clear(); play(r, 60); run(eng, 0.27f); chk(live(r) == 2 && cell(r, 0, 0) == 60, "the first note is step 1");
      play(r, 62); run(eng, 0.21f); play(r, 64); run(eng, 0.05f); play(r, 65); run(eng, 0.02f); play(r, 67); run(eng, 0.1f);   // steps are 0.25 s: 0.27 is step 2 late; 0.48 step 3 early; 0.53 step 3 (a chord's second note); 0.55 its third
      chk(cell(r, 1, 0) == 62 && cell(r, 2, 0) == 64 && cell(r, 2, 1) == 65 && cell(r, 2, 2) == 67, "nearest steps, a chord spread out: " + std::to_string(cell(r, 1, 0)) + " " + std::to_string(cell(r, 2, 0)) + " " + std::to_string(cell(r, 2, 1)) + " " + std::to_string(cell(r, 2, 2)));
      chk((int)got.size() == 5, "each heard once: " + std::to_string(got.size())); run(eng, 1.2f); got.clear(); run(eng, 2.f); chk((int)got.size() == 5, "and all of them next time round: " + std::to_string(got.size()));
      ui.set(r.tr, "live", 0); run(eng, 0.05f); play(r, 72); run(eng, 0.05f); int n = 0; for (int i = 0; i < 8; i++) for (int c = 0; c < 4; c++) n += cell(r, i, c) >= 0; chk(n == 5 && live(r) == 0 && r.tr->m->disp[0].load() >= 0, "off: plays on, writes nothing"); }
    { Rig r = rig(true); ui.set(r.tr, "live", 1); run(eng, 0.2f); got.clear(); play(r, 60); run(eng, 0.1f); chk(got.empty(), "the voice hears the keys already: not passed on"); }
    { Rig r = rig(false); r.tr->m->seq[Module::si(4, 0)].store(50); run(eng, 0.1f); r.tr->m->mute.store(true); ui.set(r.tr, "live", 1); run(eng, 0.6f); chk(live(r) == 1 && !r.tr->m->mute.load() && r.tr->m->disp[0].load() < 0, "OFF: armed, waits"); ui.set(r.tr, "live", 0); run(eng, 0.1f); chk(r.tr->m->mute.load(), "called off: OFF again"); }
    { Rig r = rig(false); r.tr->m->seq[Module::si(4, 0)].store(50); run(eng, 0.1f); ui.set(r.tr, "live", 1); run(eng, 0.6f); chk(live(r) == 1 && r.tr->m->disp[0].load() > 0, "with notes in: plays on while it waits"); const int at = (int)r.tr->m->disp[0].load(); play(r, 70); run(eng, 0.01f); chk(cell(r, at, 0) == 70 || cell(r, (at + 1) % 8, 0) == 70, "written where it's played"); 
      ui.set(r.tr, "rec", 1); run(eng, 0.05f); chk(live(r) == 0 && r.tr->m->p[r.tr->m->def->paramIndex("live")].load() == 0, "STEP RECORD takes over"); ui.set(r.tr, "live", 1); run(eng, 0.05f); chk(live(r) > 0 && r.tr->m->p[r.tr->m->def->paramIndex("rec")].load() == 0, "and back"); r.tr->m->mute.store(true); run(eng, 0.05f); chk(live(r) == 0 && r.tr->m->mute.load(), "switched OFF: stops recording"); }
    for (float when : {0.05f, 0.2f}) { Rig r = rig(false); UiMod* c = ui.add("clock", 0, 200); ui.set(c, "sync", 0); ui.set(c, "bpm", 120); ui.set(c, "div", 1); ui.connect(c, "PULSE", r.tr, "CLOCK"); ui.set(r.tr, "live", 1); run(eng, 1.f); chk(live(r) == 1 && r.tr->m->disp[0].load() < 0, "clocked: waits"); const int f0 = c->m->fires[0].load(); for (int k = 0; k < 4000 && c->m->fires[0].load() == f0; k++) run(eng, 0.011f); const float per = 0.25f;
      run(eng, when); got.clear(); play(r, 60); run(eng, 0.01f); chk(cell(r, 0, 0) == 60, "clocked: step 1"); const int f1 = c->m->fires[0].load(); for (int k = 0; k < 4000 && c->m->fires[0].load() == f1; k++) run(eng, 0.011f); run(eng, 0.02f); chk((int)r.tr->m->disp[0].load() == (when < per / 2 ? 1 : 0), "clocked: on the nearest beat " + std::to_string(when) + ": " + std::to_string(r.tr->m->disp[0].load())); chk(got.size() == 1, "clocked: once " + std::to_string(got.size())); }
    { Rig r = rig(false); ui.set(r.tr, "live", 1); std::string s = serializePatch(ui).dump(); const size_t q = s.find("NOTES IN"); chk(q != std::string::npos, "saved as NOTES IN"); while (true) { const size_t z = s.find("\"NOTES IN\""); if (z == std::string::npos) break; s.replace(z, 10, "\"STEP ENTER\""); } Json f; Json::parse(s, f); ui.clearPatch(); loadPatch(ui, f); bool in = false; UiMod* t2 = nullptr; for (auto& u : ui.mods) if (u->m->def->type == "tracker") t2 = u.get(); for (auto& cb : ui.cables) if (t2 && cb.to == t2->m->id && cb.toPort == 1) in = true; chk(in, "older sessions' STEP ENTER cables"); chk(t2 && t2->m->p[t2->m->def->paramIndex("live")].load() == 0, "never opens recording"); }
    if (!res.empty()) fails++; std::printf("LIVE RECORD:%s%s\n", res.empty() ? " all fine" : "  WRONG", res.c_str()); ui.clearPatch(); }
  // OUTPUT's MASTER: off, it changes nothing; WARMTH and GLUE leave a steady sound as loud as it was, loud or quiet; LOUDER, CEILING, WIDTH and the loudness reading; and OUT
  { std::string res; auto chk = [&](bool c, const std::string& w) { if (!c) res += " [" + w + "]"; }; auto st = [](float v) { char b[24]; std::snprintf(b, 24, "%.2f", v); return std::string(b); };
    struct R { float l, r, pk, lufs, h3, side; }; const ModuleDef* od = findDef("out");
    auto go = [&](std::map<std::string, float> set, float amp, float hz, float sideAmp, float sideHz, float secs = 8) { Engine e2; e2.setSampleRate(RATE); Module* m = e2.create("out", 1); for (size_t k = 0; k < od->params.size(); k++) m->e[k] = od->params[k].def; m->e[od->paramIndex("level")] = 1; for (auto& kv : set) m->e[od->paramIndex(kv.first)] = kv.second; m->sr = RATE; m->eng = &e2; m->prepare();
      double ql = 0, qr = 0, c3 = 0, s3 = 0, sd = 0; float pk = 0; long n = 0; const int nb = (int)(secs * RATE / BLOCK); for (int b = 0; b < nb; b++) { std::fill(e2.masterL, e2.masterL + BLOCK, 0.f); std::fill(e2.masterR, e2.masterR + BLOCK, 0.f); for (int i = 0; i < BLOCK; i++) { const double t = (double)(b * (long)BLOCK + i) / RATE; const float x = amp * (float)std::sin(6.283185307 * hz * t), y = sideAmp * (float)std::sin(6.283185307 * sideHz * t); m->in[0][0][i] = x + y; m->in[0][1][i] = x - y; }
        m->render(0, BLOCK); if (b < nb / 2) continue; for (int i = 0; i < BLOCK; i++) { const double t = (double)(b * (long)BLOCK + i) / RATE; const float l = m->out[0][0][i], r = m->out[0][1][i]; ql += l * l; qr += r * r; sd += 0.25 * (l - r) * (l - r); pk = std::max(pk, std::max(std::fabs(l), std::fabs(r))); c3 += l * std::cos(6.283185307 * 3 * hz * t); s3 += l * std::sin(6.283185307 * 3 * hz * t); n++; if (l != e2.masterL[i]) pk = 99; } }
      R o; o.l = (float)std::sqrt(2 * ql / n); o.r = (float)std::sqrt(2 * qr / n); o.side = (float)std::sqrt(2 * sd / n); o.pk = pk; o.lufs = m->disp[6].load(); o.h3 = 20 * std::log10((float)(2 * std::hypot(c3, s3) / n) / o.l + 1e-9f); delete m; return o; };
    auto dB = [](float a, float b) { return 20 * std::log10(a / b); };
    { const R o = go({}, 0.3f, 500, 0, 100); chk(std::fabs(o.l - 0.3f) < 1e-4f && o.pk < 1, "off: untouched, and OUT is what's heard " + st(o.l)); }
    for (float a : {0.01f, 0.1f, 0.5f}) for (float w : {0.2f, 1.f}) { const R o = go({{"mas", 1}, {"glue", 0}, {"warmth", w}}, a, 330, 0, 100); chk(std::fabs(dB(o.l, a)) < 0.3f, "WARMTH " + st(w) + " at " + st(a) + " loudness " + st(dB(o.l, a))); chk(w < 0.5f || (o.h3 > -32 && o.h3 < -14), "WARMTH's colour at " + st(a) + " " + st(o.h3)); }
    for (float a : {0.01f, 0.1f, 0.5f}) for (float g : {0.3f, 1.f}) { const R o = go({{"mas", 1}, {"glue", g}, {"warmth", 0}}, a, 330, 0, 100, 12); chk(std::fabs(dB(o.l, a)) < 0.7f, "GLUE " + st(g) + " at " + st(a) + " " + st(dB(o.l, a))); }
    { const R o = go({{"mas", 1}, {"glue", 0}, {"warmth", 0}, {"louder", 6}}, 0.1f, 500, 0, 100); chk(std::fabs(dB(o.l, 0.1f) - 6) < 0.1f, "LOUDER +6 " + st(dB(o.l, 0.1f))); }
    { const R o = go({{"mas", 1}, {"louder", 24}, {"ceil", -6}}, 0.5f, 200, 0, 100); chk(o.pk < 0.504f && o.pk > 0.45f, "CEILING -6 " + st(o.pk)); }
    { const R o = go({{"mas", 1}, {"glue", 0}, {"warmth", 0}, {"width", 2}}, 0, 500, 0.1f, 2000), q = go({{"mas", 1}, {"glue", 0}, {"warmth", 0}, {"width", 2}}, 0, 500, 0.1f, 50), z = go({{"mas", 1}, {"glue", 0}, {"warmth", 0}, {"width", 0}}, 0, 500, 0.1f, 50); chk(std::fabs(dB(o.side, 0.1f) - 6) < 0.3f, "WIDTH 200 up high " + st(dB(o.side, 0.1f))); chk(std::fabs(dB(q.side, 0.1f)) < 1.6f, "but not the bass " + st(dB(q.side, 0.1f))); chk(z.side < 0.001f, "WIDTH 0: mono"); }
    { const R o = go({{"mas", 1}, {"glue", 0}, {"warmth", 0}}, 0.1f, 997, 0, 100); chk(std::fabs(o.lufs + 20) < 0.25f, "a -20 dB tone in both ears reads -20 LUFS: " + st(o.lufs)); }
    { UiMod* o = nullptr; ui.clearPatch(); o = ui.add("out", 100, 20); UiMod* sp = ui.add("spectrum", 300, 20); chk(ui.connect(o, "OUT", sp, "IN"), "OUT into SPECTRUM"); const int h0 = ui.geom(*o).h, r0 = (int)ui.shownRows(*o).size(); ui.set(o, "mas", 1); chk((int)ui.shownRows(*o).size() == r0 + 6 && ui.geom(*o).h > h0 + 40, "its rows open up"); }
    if (!res.empty()) fails++; std::printf("OUTPUT's MASTER:%s%s\n", res.empty() ? " all fine" : "  WRONG", res.c_str()); ui.clearPatch(); }
  // MOVE TO A MIXER: the sound before and after, sample for sample (its own sound comes a block later, 1.3 ms: it goes out of the mixer and back), and how it's all plugged in
  { std::string res; auto chk = [&](bool c, const std::string& w) { if (!c) res += " [" + w + "]"; };
    for (const char* fx : {"reverb", "echo", "resonator", "pitchshift"}) for (int nv : {1, 3, 6}) for (float mix : {0.f, 1.f}) { std::vector<float> wave[2]; const std::string who = std::string(fx) + " " + std::to_string(nv) + (mix > 0 ? " wet" : " dry");
      for (int pass = 0; pass < 2; pass++) { Engine e2; e2.setSampleRate(RATE); Ui u2(e2); UiMod* o = u2.add("out", 400, 20); UiMod* f = u2.add(fx, 200, 20); u2.set(f, "mix", mix); for (const char* z : {"mod", "moddepth", "drift", "wow"}) u2.set(f, z, 0); std::vector<int> vs; for (int k = 0; k < nv; k++) { UiMod* v = u2.add(k % 2 ? "radio" : "drone", 0, 20 + k * 100); vs.push_back(v->m->id); u2.connect(v, "OUT", f, "IN"); } u2.connect(f, "OUT", o, "IN");
        const int fid = f->m->id, oid = o->m->id; if (pass) { chk(u2.canSend(*f), who + " offered"); u2.sendToMixer(f); UiMod* mx = nullptr; for (auto& m : u2.mods) if (m->m->def->type == "mixer") mx = m.get(); if (!mx) { chk(false, "no mixer"); break; } f = u2.byId(fid);
          int a = 0, b = 0, c = 0, z = 0; for (auto& cb : u2.cables) { if (cb.to == mx->m->id && cb.toPort < 8) a++; else if (cb.from == mx->m->id && cb.to == fid) b++; else if (cb.from == fid && cb.to == mx->m->id) c++; else if (cb.from == mx->m->id && cb.to == oid) z++; else chk(false, who + " a stray cable"); } chk(a == nv && b == 1 && c == 1 && z == 1, who + " plugged in"); chk(!u2.canSend(*f), who + " not offered twice"); { auto V = [&](const char* k) { return mx->m->p[mx->m->def->paramIndex(k)].load(); }; chk(V("ret") == mix && V("l1") == 1 - mix && V("s1") == 1 && f->m->p[f->m->def->paramIndex("mix")].load() == 1, who + " its levels"); } chk((mx->m->p[mx->m->def->paramIndex("chans")].load() > 0.5f) == (nv > 4), who + " channels");
          for (auto& m : u2.mods) if (m.get() != mx) { const auto g = u2.geom(*mx), q = u2.geom(*m); chk(!(mx->x < m->x + q.w && m->x < mx->x + g.w && mx->y < m->y + q.h && m->y < mx->y + g.h), who + " on top of " + m->m->def->name); } }
        std::vector<float> L(256), Rr(256); for (int i = 0; i < 1100; i++) { e2.render(L.data(), Rr.data(), 256); if (i > 700) { wave[pass].insert(wave[pass].end(), L.begin(), L.end()); } } }
      double d = 0, q = 0, q1 = 0; const size_t lag = mix > 0 ? BLOCK : 0; for (size_t i = 0; i + lag < std::min(wave[0].size(), wave[1].size()); i++) { d += std::pow(wave[0][i] - wave[1][i + lag], 2); q += wave[0][i] * wave[0][i]; q1 += wave[1][i] * wave[1][i]; } const double off = 10 * std::log10(d / (q + 1e-12) + 1e-12), lv = 10 * std::log10((q1 + 1e-12) / (q + 1e-12)); char b[80]; std::snprintf(b, 80, " %s: level %+.2f dB, difference %.0f dB", who.c_str(), lv, off); std::printf("%s\n", b); chk(q > 1e-3 && std::fabs(lv) < 0.2 && (off < -25 || (mix > 0 && std::string(fx) == "pitchshift")), b); }   // (PITCH SHIFT's pieces fall in other places a block later: only its loudness is the same)
    if (!res.empty()) fails++; std::printf("MOVE TO A MIXER:%s%s\n", res.empty() ? " all fine" : "  WRONG", res.c_str()); }
  // BYPASS on TRIG TOOLS and NOTE LOOPER: its button (and only there), and the notes: changed, let by untouched, stopped by OFF
  { std::string res; auto chk = [&](bool c, const std::string& w) { if (!c) res += " [" + w + "]"; };
    for (const char* ty : {"tools", "nloop"}) { ui.clearPatch(); ui.viewX = ui.viewY = 0; Canvas c; c.fine = true; c.resize(700, 400); UiMod* s = ui.add("clock", 10, 10); UiMod* m = ui.add(ty, 300, 10); UiMod* v = ui.add("pluck", 500, 10); ui.connect(s, "PULSE", m, "NOTES IN"); ui.connect(m, "NOTES OUT", v, "TRIG");
      const bool t = std::string(ty) == "tools"; if (t) { m->m->p[m->m->def->paramIndex("rep")].store(3); m->m->p[m->m->def->paramIndex("oct")].store(2); } else m->m->p[m->m->def->paramIndex("thru")].store(0);
      std::vector<float> L(256), R(256); auto run = [&](int& in, int& out, float& hz) { for (int i = 0; i < 400; i++) eng.render(L.data(), R.data(), 256); const int a = s->m->fires[0].load(), b = m->m->fires[0].load(); for (int i = 0; i < 1500; i++) eng.render(L.data(), R.data(), 256); in = s->m->fires[0].load() - a; out = m->m->fires[0].load() - b; hz = v->m->waveHz; };
      auto tap = [&] { const auto g = ui.geom(*m); ui.pointerDown((float)(m->x + 24), (float)(m->y + g.h - 5)); ui.pointerUp((float)(m->x + 24), (float)(m->y + g.h - 5)); };
      int i0, o0, i1, o1, i2, o2, i3, o3; float h; run(i0, o0, h); chk(i0 > 3 && (t ? o0 > i0 * 2 : o0 == 0), std::string(ty) + " working " + std::to_string(i0) + " " + std::to_string(o0)); const float hzWas = h;
      tap(); chk(m->m->bypass.load() && !m->m->mute.load(), std::string(ty) + " button"); run(i1, o1, h); chk(i1 > 3 && std::abs(o1 - i1) <= 1, std::string(ty) + " bypassed " + std::to_string(i1) + " " + std::to_string(o1)); if (t) chk(std::fabs(h * 4 / hzWas - 1) < 0.01f, "untouched pitch");
      m->m->mute.store(true); run(i2, o2, h); chk(o2 == 0, std::string(ty) + " off"); m->m->mute.store(false); tap(); run(i3, o3, h); chk(!m->m->bypass.load() && (t ? o3 > i3 * 2 : o3 == 0), std::string(ty) + " back in"); }
    if (!res.empty()) fails++; std::printf("BYPASS for notes:%s%s\n", res.empty() ? " all fine" : "  WRONG", res.c_str()); ui.clearPatch(); }
  // dropping TRIG TOOLS and the like onto a trig cable
  { std::string res; auto chk = [&](bool c, const std::string& w) { if (!c) res += " [" + w + "]"; }; auto joined = [&](UiMod* a, UiMod* b) { int n = 0; for (auto& c : ui.cables) if (c.from == a->m->id && c.to == b->m->id) n++; return n; };
    auto drop = [&](const char* ty, const char* src, const char* port, const char* dst, const char* in, bool want) { ui.clearPatch(); ui.viewX = ui.viewY = 0; Canvas c; c.fine = true; c.resize(700, 400); UiMod* a = ui.add(src, 20, 30); UiMod* b = ui.add(dst, 520, 30); ui.connect(a, port, b, in); UiMod* m = ui.add(ty, 200, 250); c.beginFrame(); ui.draw(c, 0.016f);
      const int gx = 30, gy = 3; ui.pointerDown((float)(m->x + gx), (float)(m->y + gy)); bool lit = false; for (int y = 240; y > 20 && !lit; y--) { ui.pointerMove(330, (float)y); if (ui.statusMsg.rfind("DROP TO INSERT", 0) == 0) { lit = true; ui.pointerUp(330, (float)y); } } if (!lit) ui.pointerUp(330, 21); ui.statusMsg.clear(); const std::string who = std::string(ty) + " into " + src + " " + port; chk(lit == want, who); if (!lit || !want) return;
      const Dropdown* l = ui.openList(); chk(l && l->items.size() == 3, who + " asks"); if (!l) return; auto pick = l->pick; pick(1); ui.closeList(); chk(!joined(a, b) && joined(a, m) == 1 && joined(m, b) == 1, who + " joined up"); if (std::string(ty) == "tools") { ui.removeGently(m); chk(joined(a, b) == 1, who + ": taken out again"); } };
    drop("tools", "walker", "TRIG", "pluck", "TRIG", true); drop("nloop", "walker", "TRIG", "pluck", "TRIG", true); drop("tombola", "walker", "TRIG", "pluck", "TRIG", true); drop("tools", "clock", "PULSE", "tracker", "CLOCK", true); drop("walker", "clock", "PULSE", "pluck", "TRIG", true); drop("walker", "tracker", "CHN 1", "pluck", "TRIG", false); drop("echo", "walker", "TRIG", "pluck", "TRIG", false); drop("tools", "pluck", "OUT", "echo", "IN", false); drop("echo", "pluck", "OUT", "reverb", "IN", true); drop("pluck", "walker", "TRIG", "tone", "TRIG", false);
    if (!res.empty()) fails++; std::printf("dropped onto trig cables:%s%s\n", res.empty() ? " all fine" : "  WRONG", res.c_str()); ui.clearPatch(); }
  // TRIG TOOLS' RATCHET: hits evenly inside the step, the steps themselves unmoved; SHAPE, CLIMB, SWELL; and a source with no clock
  { std::string res; bool ok = true; auto chk = [&](bool c, const std::string& w) { if (!c) { ok = false; res += " [" + w + "]"; } };
    struct Hit { double t; float n, v, len; }; static std::vector<Hit> got; struct Spy : Module { void trig(int, const Event& ev) override { got.push_back({t + eng->pos / sr, ev.note, ev.vel, ev.len}); } void render(int, int) override {} };
    static ModuleDef* sd = nullptr; if (!sd) { sd = new ModuleDef{"spy", "SPY", Cat::Trig, {{"IN", PType::Trig}}, {{"X", PType::Trig}}, {}, 5, 60, false, [] { return new Spy(); }}; registerDef(sd); }
    auto go = [&](std::vector<std::pair<const char*, float>> ps, bool clock) { ui.clearPatch(); got.clear(); UiMod* t = ui.add("tools", 200, 0); UiMod* y = ui.add("spy", 400, 0); for (auto& p : ps) ui.set(t, p.first, p.second); ui.connect(t, "NOTES OUT", y, "IN");
      if (clock) { UiMod* k = ui.add("clock", 0, 0); ui.set(k, "sync", 0); ui.set(k, "bpm", 120); ui.set(k, "div", 1); ui.connect(k, "PULSE", t, "NOTES IN"); run(eng, 3); }
      else for (int i = 0; i < 6; i++) { Event ev; ev.note = 60; ev.vel = 0.8f; eng.trigger(t->m->id, 0, ev); run(eng, i == 4 ? 0.2f : 0.4f); }
      return got; };
    auto plain = go({}, true); chk(plain.size() >= 5, "a clock"); const double per = plain[2].t - plain[1].t;
    auto r4 = go({{"rat", 1}, {"hits", 4}}, true); double off = 0; for (size_t i = 1; i < r4.size(); i++) off = std::max(off, std::fabs(r4[i].t - r4[i - 1].t - per / 4)); chk(r4.size() >= plain.size() * 4 - 4 && off < 0.0002, "four even hits"); chk(r4[0].len > 0 && r4[0].len < per / 4, "each let go before the next");
    auto up = go({{"rat", 1}, {"hits", 4}, {"shape", 1}}, true); chk(up[1].t - up[0].t > 2 * (up[3].t - up[2].t) && std::fabs(up[4].t - up[0].t - per) < 0.0002, "speeds up, and the step stays put");
    auto dn = go({{"rat", 1}, {"hits", 4}, {"shape", -1}}, true); chk(dn[3].t - dn[2].t > 2 * (dn[1].t - dn[0].t), "slows down");
    auto cs = go({{"rat", 1}, {"hits", 3}, {"climb", 1}, {"swell", 1}}, true); chk(cs[1].n > cs[0].n && cs[2].n > cs[1].n && std::fabs(cs[3].n - cs[0].n) < 0.01f, "climbs"); chk(cs[0].v < cs[1].v && cs[1].v < cs[2].v && std::fabs(cs[2].v - plain[0].v) < 0.01f, "swells");
    auto hf = go({{"rat", 0.5f}, {"hits", 8}, {"vary", 1}}, true); chk(hf.size() > plain.size() && hf.size() < plain.size() * 8, "some of them");
    auto fr = go({{"rat", 1}, {"hits", 4}}, false); int nth = 0; for (auto& h : fr) if (h.v > 0) nth++; chk(nth >= 20 && nth <= 24, "no clock: " + std::to_string(nth));
    if (!ok) fails++; std::printf("RATCHET: a step of %.3f s in four, off by %.2f ms at most%s%s\n", per, off * 1000, ok ? "" : "  WRONG", res.c_str()); ui.clearPatch(); }
  // SAMPLER START / STOP: the playhead held still, and carrying on; RESTART, playing or stopped; the fades; arriving stopped
  { std::string res; bool ok = true; auto chk = [&](bool c, const std::string& w) { if (!c) { ok = false; res += " [" + w + "]"; } };
    auto mk = [&](bool trig) { ui.clearPatch(); UiMod* out = ui.add("out", 300, 20); UiMod* sm = ui.add("sample", 0, 20); ui.connect(sm, "OUT", out, "IN"); if (trig) { UiMod* k = ui.add("keys", 0, 300); ui.connect(k, "NOTE", sm, "TRIG"); } return sm; };
    auto give = [&](UiMod* sm, float secs) { AudioBuf* b = new AudioBuf(); b->d.assign((size_t)(48000 * secs), 0.3f); eng.setBuffer(sm->m->id, b); };
    auto loud = [&](float secs) { std::vector<float> L(256), R(256); float pk = 0; for (int i = 0; i < (int)(secs * RATE / 256); i++) { eng.render(L.data(), R.data(), 256); for (float x : L) pk = std::max(pk, std::fabs(x)); } return pk; };
    auto at = [&](UiMod* sm) { return sm->m->disp[1].load() * 30; };
    UiMod* sm = mk(false); give(sm, 30); ui.set(sm, "fin", 1); ui.set(sm, "fout", 0.1f); loud(3); const float full = loud(0.2f), p0 = at(sm); chk(full > 0.01f && std::fabs(p0 - 3.2f) < 0.2f, "plays from the start as before");
    ui.set(sm, "run", 0); loud(0.6f); const float p1 = at(sm); const float q = loud(2); chk(q < 1e-5f, "silent"); chk(std::fabs(at(sm) - p1) < 0.001f && p1 - p0 < 0.25f, "held still");
    ui.set(sm, "run", 1); const float a1 = loud(0.15f), a2 = loud(0.5f), a3 = loud(1); chk(a1 < full * 0.35f && a2 > a1 && a3 > full * 0.9f, "fades in"); chk(std::fabs(at(sm) - p1 - 1.65f) < 0.1f, "carries on");
    eng.action(sm->m->id, "restart"); loud(0.5f); chk(std::fabs(at(sm) - 0.5f) < 0.1f, "restarts playing"); chk(loud(0.2f) > full * 0.8f, "and is heard");
    ui.set(sm, "run", 0); loud(1); eng.action(sm->m->id, "restart"); chk(loud(1) < 1e-5f && at(sm) < 0.01f, "restarts stopped, silently"); ui.set(sm, "run", 1); loud(1); chk(std::fabs(at(sm) - 1) < 0.1f, "then from the start");
    ui.set(sm, "run", 0); loud(0.5f); const Json j = serializePatch(ui); ui.clearPatch(); loadPatch(ui, j); UiMod* s2 = nullptr; for (auto& um : ui.mods) if (um->m->def->type == "sample") s2 = um.get(); chk(s2, "reloads"); if (s2) { float pk = loud(0.1f); give(s2, 30); pk = std::max(pk, loud(2)); chk(pk < 1e-5f, "arrives stopped"); ui.set(s2, "run", 1); chk(loud(2.5f) > full * 0.9f, "and starts when asked"); }
    sm = mk(true); give(sm, 30); ui.set(sm, "run", 0); loud(2.5f); Event ev; ev.note = 60; eng.trigger(sm->m->id, 0, ev); chk(loud(1) < 1e-5f, "notes wait too"); ui.set(sm, "run", 1); eng.trigger(sm->m->id, 0, ev); chk(loud(1) > 0.001f, "a note starts it");
    sm = mk(false); auto shows = [&](const char* t) { Canvas k; k.fine = true; k.resize(500, 500); k.beginFrame(); ui.draw(k, 0.016f); for (auto& r : k.runs) if (r.s == t) return true; return false; };
    sm->snd[0].secs = 2; chk(!shows("STOP") && !shows("RESTART"), "hidden for a short sound"); sm->snd[0].secs = 40; chk(shows("STOP") && shows("RESTART"), "shown for a long one"); ui.set(sm, "run", 0); sm->snd[0].secs = 2; chk(shows("START"), "always a way to start it");
    if (!ok) fails++; std::printf("SAMPLER START / STOP: held at %.2f s, silent (%.6f)%s%s\n", p1, q, ok ? "" : "  WRONG", res.c_str()); ui.clearPatch(); }
  // BLEND by hand: PAUSE holds it; a position set by hand glides there (no jump) and stays; on the screen, dragging the bar sets it,
  // right-click learns a MIDI knob for it, and the knob picks the blend up where it is; the top bar shows the session's name and a dot
  { std::string res; bool ok = true; auto chk = [&](bool c, const std::string& w) { if (!c) { ok = false; res += " [" + w + "]"; } };
    Engine e1, e2; e1.setSampleRate(RATE); e2.setSampleRate(RATE);
    e2.blendFrom(&e1, 2.0); e2.blendGo(); run(e2, 0.5f); const float a0 = e2.blendAt.load(); e2.blendPause(); run(e2, 0.5f); const float a1 = e2.blendAt.load();
    e2.blendSet(0.8f); run(e2, 0.05f); const float mid = e2.blendAt.load(); run(e2, 0.3f); const float a2 = e2.blendAt.load(); run(e2, 0.5f); const float a3 = e2.blendAt.load();
    chk(std::fabs(a0 - 0.25f) < 0.03f && std::fabs(a1 - a0) < 0.001f, "pause"); chk(mid > a1 + 0.05f && mid < 0.75f && std::fabs(a2 - 0.8f) < 0.001f && std::fabs(a3 - 0.8f) < 0.001f, "set by hand glides, then stays");
    e2.blendRelease(); run(e2, 0.05f);
    // the screen
    float set = -1; int pauses = 0; ui.onBlendSet = [&](float u) { set = u; }; ui.onBlendPause = [&] { pauses++; };
    ui.blendAt = 0.3f; ui.sessionTitle = "moss diner"; ui.sessionChanged = true; ui.statusT = 0; Canvas c; c.fine = true; c.resize(800, 300); c.beginFrame(); ui.draw(c, 0.016f);
    bool named = false; for (auto& r : c.runs) if (r.s.find("MOSS DINER") != std::string::npos) named = true; chk(named, "session name");
    const int bx0 = ui.blendBarX0, bx1 = ui.blendBarX1; chk(bx1 - bx0 == 60, "the bar"); auto says = [&](float at, int w, const char* t) { ui.blendAt = at; Canvas k; k.fine = true; k.resize(w, 300); k.beginFrame(); ui.draw(k, 0.016f); for (auto& r : k.runs) if (r.s == t && r.y < 20) return true; return false; }; chk(says(0.3f, 800, "30%") && says(0.999f, 800, "99%") && says(1, 800, "100%") && says(0, 800, "0%") && says(0.5f, 420, "50%"), "percent"); ui.blendAt = 0.3f; { c.beginFrame(); ui.draw(c, 0.016f); }
    ui.pointerDown((float)(bx0 + 15), 5); ui.pointerMove((float)(bx0 + 45), 5); ui.pointerUp((float)(bx0 + 45), 5); chk(std::fabs(set - 0.75f) < 0.02f, "drag the bar");
    { const int px = bx1 + 6 + 21 + 2; ui.pointerDown((float)px, 5); ui.pointerUp((float)px, 5); } chk(pauses == 1, "pause button");
    ui.midiDevNames = {"EC4"}; ui.contextAt((float)(bx0 + 10), 5); const Dropdown* d = ui.openList(); chk(d && d->items.size() == 1 && d->items[0] == "MIDI LEARN: BLEND", "right-click");
    if (d) d->pick(0); ui.closeList(); ui.midiIn(0, 0xB0, 20, 10); ui.midiIn(0, 0xB0, 20, 12); ui.midiFrame(0.7f);
    bool mapped = false; for (auto& m : ui.midiMaps) if (m.gType == "#app" && m.key == "#blend" && m.kind == 0 && m.num == 20) mapped = true; chk(mapped, "learned");
    ui.blendAt = 0.3f; ui.blendWas = false; ui.midiFrame(0.016f); set = -1; ui.midiIn(0, 0xB0, 20, 13);   // (a new blend: the knob, at 0.1, must come up to 0.3 first)
    const bool held = set < 0; ui.midiIn(0, 0xB0, 20, 45); ui.midiIn(0, 0xB0, 20, 64); chk(held && std::fabs(set - 64 / 127.f) < 0.01f, "pickup");
    ui.midiMaps.erase(std::remove_if(ui.midiMaps.begin(), ui.midiMaps.end(), [](const Ui::MidiMap& m) { return m.gType == "#app"; }), ui.midiMaps.end());
    ui.blendAt = -1; ui.onBlendSet = nullptr; ui.onBlendPause = nullptr; ui.sessionTitle.clear(); ui.midiDevNames.clear(); if (!ok) fails++;
    std::printf("blend by hand: paused at %.2f (still %.2f), set to 0.8: %.2f a moment on, then %.2f, %.2f%s%s\n", a0, a1, mid, a2, a3, ok ? "" : "  WRONG", res.c_str()); }
  // NOTES: click in it and type (Enter: a new line, Backspace, arrows), it wraps at its width, a drag on its corner resizes it,
  // folded it shows its first line, the text and size are saved with the session, the web player can't type in it; and the name
  // box's tick box (ADD KEY AND SCALE) toggles and is passed on
  { std::string res; bool ok = true; auto chk = [&](bool c, const std::string& w) { if (!c) { ok = false; res += " [" + w + "]"; } };
    ui.clearPatch(); ui.viewX = ui.viewY = 0; UiMod* n = ui.add("notes", 40, 40); Canvas c; c.fine = true; c.resize(700, 400);
    auto frame = [&] { c.beginFrame(); ui.draw(c, 0.016f); };
    frame(); Ui::Geom g = ui.geom(*n); ui.pointerDown((float)(n->x + 10), (float)(n->y + g.vy + 3)); ui.pointerUp((float)(n->x + 10), (float)(n->y + g.vy + 3));
    chk(ui.noteEdit == n->m->id && ui.typing(), "click starts typing");
    ui.typed("CC 21 is the filter"); ui.noteKey(7); ui.typed("slow"); ui.noteKey(5); ui.noteKey(3); ui.typed("l");
    chk(n->text == "CC 21 is the filter\nsllo", "typing");
    ui.noteKey(1); ui.noteKey(8); ui.typed(">"); chk(n->text == ">CC 21 is the filter\nsllo", "up, home");
    n->text = "one two three four five six seven eight nine ten eleven twelve"; const auto L = ui.noteLines(*n); bool fits = L.size() >= 3; for (auto& l : L) if ((int)l.len * 4 > g.w - 8) fits = false; chk(fits, "wraps");
    ui.noteKey(27); chk(!ui.noteEdit, "escape");
    frame(); g = ui.geom(*n); ui.pointerDown((float)(n->x + g.w - 3), (float)(n->y + g.h - 3)); ui.pointerMove((float)(n->x + g.w + 57), (float)(n->y + g.h + 37)); ui.pointerUp(0, 0);
    chk(n->noteW == 158 && n->noteH == 80, "resize " + std::to_string(n->noteW) + "x" + std::to_string(n->noteH));
    n->text = "SET LIST\nmore"; n->fold = true; frame(); bool label = false, more = false; for (auto& r : c.runs) { if (r.s == "SET LIST") label = true; if (r.s == "more") more = true; } chk(label && !more, "folded: first line");
    n->fold = false; Json j = serializePatch(ui); ui.clearPatch(); loadPatch(ui, j); UiMod* back = nullptr; for (auto& u : ui.mods) if (u->m->def->type == "notes") back = u.get();
    chk(back && back->text == "SET LIST\nmore" && back->noteW == 158 && back->noteH == 80, "saved and loaded");
    ui.viewOnly = true; frame(); if (back) { g = ui.geom(*back); ui.pointerDown((float)(back->x + 10), (float)(back->y + g.vy + 3)); ui.pointerUp(0, 0); } chk(!ui.noteEdit, "web player: read only"); ui.viewOnly = false;
    // the name box's tick box
    ui.askName("NAME THIS SESSION", [](const std::string&) {}); ui.ask->check = 0; ui.ask->checkLabel = "ADD KEY AND SCALE"; frame();
    { const int w = std::min(700 - 10, 150), x = (700 - w) / 2, y = 10 + 30; /* the name box: TOP + 30 */ ui.pointerDown((float)(x + 8), (float)(y + 26)); ui.pointerUp(0, 0); } const bool ticked = ui.ask && ui.ask->check == 1; ui.keyEnter();
    chk(ticked && ui.askChecked == 1, "tick box");
    ui.clearPatch(); run(eng, 0.1f); if (!ok) fails++; std::printf("notes: %d lines wrapped%s%s\n", (int)L.size(), ok ? "" : "  WRONG", res.c_str()); }
  // NOTES as a text editor: Shift + arrows select, by word with the word mod; typing replaces a selection; cut and select all;
  // a double click selects a word; dragging selects; undo and redo of the typing; the wheel scrolls a long note
  { std::string res; bool ok = true; auto chk = [&](bool c, const std::string& w) { if (!c) { ok = false; res += " [" + w + "]"; } };
    ui.clearPatch(); ui.viewX = ui.viewY = 0; UiMod* n = ui.add("notes", 40, 40); n->noteW = 200; n->noteH = 40; Canvas c; c.fine = true; c.resize(700, 400);
    auto frame = [&] { c.beginFrame(); ui.draw(c, 0.016f); }; frame(); Ui::Geom g = ui.geom(*n);
    auto press = [&](int col, int row) { const float px = (float)(n->x + 2 + 3 + col * 4), py = (float)(n->y + g.vy + 3 + row * 8); ui.pointerDown(px, py); ui.pointerUp(px, py); };
    press(0, 0); ui.typed("calm example in db"); chk(ui.noteEdit == n->m->id && n->text == "calm example in db", "typing");
    ui.noteKey(3, Ui::NK_SHIFT | Ui::NK_WORD); chk(ui.noteText() == "db", "shift+word left selects a word"); ui.typed("g"); chk(n->text == "calm example in g", "typing replaces the selection");
    ui.noteKey(8); ui.noteKey(4, Ui::NK_WORD); ui.noteKey(4, Ui::NK_SHIFT | Ui::NK_WORD); chk(ui.noteText() == " example", "word right, then select the next");
    ui.noteSelectAll(); chk(ui.noteText() == n->text, "select all"); ui.noteCut(); chk(n->text.empty(), "cut");
    ui.noteUndo(); chk(n->text == "calm example in g", "undo the cut"); ui.noteUndo(); chk(n->text == "calm example in db", "undo the replacing"); ui.noteUndo(false); ui.noteUndo(true); ui.noteUndo(true);
    chk(n->text == "calm example in g", "redo");
    frame(); press(7, 0); frame(); press(7, 0); chk(ui.noteText() == "example", "double click: " + ui.noteText());
    frame(); { const float y = (float)(n->y + g.vy + 3); ui.pointerDown((float)(n->x + 5), y); ui.pointerMove((float)(n->x + 5 + 4 * 4), y); ui.pointerUp(0, 0); } chk(ui.noteText() == "calm", "drag selects: " + ui.noteText());
    n->text = "1\n2\n3\n4\n5\n6\n7\n8\n9\n10"; ui.noteEdit = 0; frame(); const bool wheeled = ui.noteWheel((float)(n->x + 10), (float)(n->y + g.vy + 5), -2); frame();
    chk(wheeled && n->noteScroll >= 4, "wheel scrolls");
    ui.clearPatch(); if (!ok) fails++; std::printf("notes editor:%s%s\n", ok ? " all fine" : "  WRONG", res.c_str()); }
  // NOTEPAD: the top bar's button opens it; typing goes into it (not marking the session as changed); a new session leaves it be;
  // its title moves it, its X closes it
  { std::string res; bool ok = true; auto chk = [&](bool c, const std::string& w) { if (!c) { ok = false; res += " [" + w + "]"; } };
    ui.clearPatch(); Canvas c; c.fine = true; c.resize(700, 400); auto frame = [&] { c.beginFrame(); ui.draw(c, 0.016f); };
    int sessionEdits = 0; auto oc = ui.onChange; ui.onChange = [&] { sessionEdits++; };
    frame(); for (auto& r : c.runs) if (r.s == "NOTEPAD" && r.y < 10) { ui.pointerDown((float)r.x + 2, 4); ui.pointerUp(0, 0); break; }
    frame(); chk(ui.padOpen && ui.pad && ui.padX >= 0, "opens");
    if (ui.pad) { const Ui::Geom g = ui.geom(*ui.pad); ui.pointerDown((float)ui.padX + 10, (float)ui.padY + g.vy + 3); ui.pointerUp(0, 0);
      chk(ui.noteEdit == Ui::PAD_ID, "click to type"); ui.typed("1 moss diner"); ui.noteKey(7); ui.typed("2 faded chapel");
      chk(ui.pad->text == "1 moss diner\n2 faded chapel" && sessionEdits == 0 && ui.padDirty, "typing (the app's, not the session's)");
      ui.noteKey(27); ui.clearPatch(); ui.add("out", 300, 30); frame(); chk(ui.padOpen && ui.pad->text == "1 moss diner\n2 faded chapel", "a new session leaves it");
      const int x0 = ui.padX, y0 = ui.padY; ui.pointerDown((float)x0 + 20, (float)y0 + 3); ui.pointerMove((float)x0 - 80, (float)y0 + 43); ui.pointerUp(0, 0); frame();
      chk(ui.padX == x0 - 100 && ui.padY == y0 + 40, "moves");
      ui.pointerDown((float)ui.padX + 20, (float)ui.padY + 3); ui.pointerMove(5000, (float)ui.padY + 3); ui.pointerUp(0, 0); frame(); chk(ui.padX > 700 - g.w && ui.padX <= 700 - 24, "off the right edge, some left in reach (" + std::to_string(ui.padX) + ")");
      ui.pointerDown((float)ui.padX + 10, (float)ui.padY + 3); ui.pointerMove(-5000, (float)ui.padY + 3); ui.pointerUp(0, 0); frame(); chk(ui.padX < 0 && ui.padX >= 24 - g.w, "and the left");
      { const int px = ui.padX; ui.pointerDown((float)px + g.w - 15, (float)ui.padY + 3); ui.pointerMove((float)px + g.w + 45, (float)ui.padY + 3); ui.pointerUp(0, 0); frame();
        chk(ui.padX == px + 60, "off the left edge, it still moves (" + std::to_string(ui.padX) + " from " + std::to_string(px) + ")"); }
      ui.padX = x0 - 100; frame(); ui.pointerDown((float)ui.padX + g.w - 5, (float)ui.padY + 3); ui.pointerUp(0, 0); chk(!ui.padOpen, "X closes"); }
    ui.onChange = oc; ui.padOpen = false; ui.pad.reset(); ui.padX = ui.padY = Ui::PAD_UNSET; ui.clearPatch(); if (!ok) fails++; std::printf("notepad:%s%s\n", ok ? " all fine" : "  WRONG", res.c_str()); }
  // BPMs in tenths (72.1), shown without .0 when whole; the shared tempo's - and + move a tenth; a module's own BPM steps by tenths too
  { std::string res; bool ok = true; auto chk = [&](bool c, const std::string& w) { if (!c) { ok = false; res += " [" + w + "]"; } };
    chk(bpmText(72) == "72" && bpmText(72.5f) == "72.5" && bpmText(72.1f) == "72.1" && bpmText(72.04f) == "72" && bpmText(119.96f) == "120" && roundBpm(99.76f) == 99.8f, "text and rounding");
    const ModuleDef* cd = findDef("clock"); const ParamDef& q = cd->params[cd->paramIndex("bpm")]; chk(q.step == 0.1f && fmtParam(q, 72.1f, 0) == "72.1" && fmtParam(q, 90, 0) == "90", "clock BPM");
    const ModuleDef* hd = findDef("hops"); const ParamDef& hq = hd->params[hd->paramIndex("rate")]; chk(fmtParam(hq, 72.1f / 60, 0) == "72.1 BPM", "steps a second shown as BPM");
    ui.clearPatch(); ui.add("out", 300, 30); Canvas c; c.fine = true; c.resize(700, 400); auto frame = [&] { c.beginFrame(); ui.draw(c, 0.016f); };
    eng.tempo.bpm.store(72); ui.openTempo(100, 40); frame(); ui.pointerDown(100 + 126 - 9, 40 + 14); ui.pointerUp(100 + 126 - 9, 40 + 14); const float up = eng.tempo.bpm.load();
    ui.pointerDown(100 + 8, 40 + 14); ui.pointerUp(100 + 8, 40 + 14); ui.pointerDown(100 + 8, 40 + 14); ui.pointerUp(100 + 8, 40 + 14); const float down = eng.tempo.bpm.load();
    frame(); bool shown = false; for (auto& r : c.runs) if (r.s == "71.9 BPM") shown = true;
    chk(up == roundBpm(72.1f) && down == roundBpm(71.9f) && shown, "tempo panel +, - (" + bpmText(up) + ", " + bpmText(down) + ")");
    // a CLOCK at 72.1 BPM ticks at 72.1
    ui.closeList(); ui.pointerDown(5, 300); ui.pointerUp(5, 300); ui.clearPatch(); eng.tempo.bpm.store(roundBpm(72.1f)); UiMod* ck = ui.add("clock", 40, 40); ui.set(ck, "sync", 1); ui.set(ck, "div", 2);
    const unsigned f0 = ck->m->fires[0].load(); run(eng, 300.f); const int ticks = (int)(ck->m->fires[0].load() - f0);
    chk(std::abs(ticks - 1442) <= 1, "clock at 72.1, 1/16: " + std::to_string(ticks) + " ticks in 300 s (72 would be 1440, 72.2 1444)");
    eng.tempo.bpm.store(72); ui.clearPatch(); if (!ok) fails++; std::printf("bpms in tenths:%s%s\n", ok ? " all fine" : "  WRONG", res.c_str()); }
  // SELECTING several modules: a Shift-drag box picks the modules it touches, Shift-click on a title adds one; dragging one title
  // moves them all; a group of them (and the cables between them) copies, pastes as new modules wired the same way, OUTPUT
  // meaning this session's own; deleting asks, then takes them all; a tap on empty space lets go. Ctx menus offer it all
  { std::string res; bool ok = true; auto chk = [&](bool c, const std::string& w) { if (!c) { ok = false; res += " [" + w + "]"; } };
    ui.clearPatch(); ui.viewX = ui.viewY = 0; UiMod* o = ui.add("out", 600, 30); UiMod* p = ui.add("pad", 40, 40); UiMod* e = ui.add("echo", 200, 40); UiMod* l = ui.add("lfo", 600, 300);
    ui.connect(p, "OUT", e, "IN"); ui.connect(e, "OUT", o, "IN"); ui.modulate(l, e, e->m->def->paramIndex("time"));
    Canvas c; c.fine = true; c.resize(900, 600); auto frame = [&] { c.beginFrame(); ui.draw(c, 0.016f); }; frame();
    ui.shiftHeld = true; ui.pointerDown(20, 25); ui.pointerMove(200, 100); ui.pointerMove(380, 200); frame(); ui.pointerUp(380, 200);
    chk(ui.picked.size() == 2 && ui.isPicked(p->m->id) && ui.isPicked(e->m->id), "box picks two (" + std::to_string(ui.picked.size()) + ")");
    ui.pointerDown((float)l->x + 8, (float)l->y + 3); ui.pointerUp((float)l->x + 8, (float)l->y + 3); chk(ui.picked.size() == 3, "shift-click a title adds");
    ui.pointerDown((float)l->x + 8, (float)l->y + 3); ui.pointerUp((float)l->x + 8, (float)l->y + 3); chk(ui.picked.size() == 2, "and again takes it out");
    ui.shiftHeld = false; frame(); ui.pointerDown((float)p->x + 8, (float)p->y + 3); ui.pointerMove((float)p->x + 58, (float)p->y + 23); ui.pointerUp(0, 0);
    chk(p->x == 90 && p->y == 60 && e->x == 250 && e->y == 60 && l->x == 600, "a title moves them all");
    int x0, y0; Json g = groupOf(ui, ui.picked, x0, y0); chk(x0 == 90 && y0 == 60 && g.get("mods") && g.get("mods")->a.size() == 2 && g.get("cables")->a.size() == 1, "the group: two modules, one cable");
    { Json f; chk(Json::parse(g.dump(), f), "as text"); g = f; }   // (as it goes through the clipboard)
    std::vector<std::pair<UiMod*, int>> sc; bool unk = false; const size_t nm0 = ui.mods.size(), nc0 = ui.cables.size();
    std::vector<int> made = addGroup(ui, g, 100, 300, sc, unk);
    UiMod *p2 = nullptr, *e2 = nullptr; for (int id : made) if (UiMod* u = ui.byId(id)) (u->m->def->type == "pad" ? p2 : e2) = u;
    chk(p2 && e2 && p2->m->def->type == "pad" && e2->m->def->type == "echo" && p2->x == 100 && p2->y == 300 && e2->x == 260 && e2->y == 300, "pasted where asked");
    bool wired = false; for (auto& cb : ui.cables) if (p2 && e2 && cb.from == p2->m->id && cb.to == e2->m->id) wired = true;
    chk(ui.mods.size() == nm0 + 2 && ui.cables.size() == nc0 + 1 && wired && ui.picked == made, "wired the same, and selected");
    chk(e2 && std::fabs(e2->m->p[e2->m->def->paramIndex("time")].load() - e->m->p[e->m->def->paramIndex("time")].load()) < 1e-6f, "settings come too");
    // with OUTPUT in it: cables into OUTPUT go into this session's
    g = groupOf(ui, {e->m->id, o->m->id}, x0, y0); made = addGroup(ui, g, 400, 400, sc, unk); bool toOut = false;
    for (auto& cb : ui.cables) if (made.size() == 1 && cb.from == made[0] && cb.to == o->m->id) toOut = true; int outs = 0; for (auto& u : ui.mods) if (u->m->def->type == "out") outs++;
    chk(made.size() == 1 && toOut && outs == 1, "OUTPUT: this session's own");
    chk(groupOf(ui, {o->m->id}, x0, y0).t != Json::OBJ, "OUTPUT alone: nothing to copy");
    // the right-click menus
    ui.picked = {p->m->id, e->m->id}; ui.contextAt((float)p->x + 8, (float)p->y + 3); const Dropdown* d = ui.openList(); bool many = false; if (d) for (auto& it : d->items) if (it == "COPY THE 2 SELECTED") many = true;
    chk(many, "right-click a selected one"); ui.closeList();
    ui.contextAt(800, 500); d = ui.openList(); chk(d && !d->items.empty() && d->items[0] == "PASTE HERE", "right-click empty space"); ui.closeList();
    // delete asks, then takes them; a tap on empty space lets go
    const int pid = p->m->id, eid = e->m->id; ui.deletePicked(); d = ui.openList(); chk(d && d->items[0] == "DELETE 2 MODULES?", "asks"); if (d) d->pick(1); ui.closeList();
    chk(!ui.byId(pid) && !ui.byId(eid) && ui.picked.empty(), "deleted both");
    ui.picked = {l->m->id}; frame(); ui.pointerDown(850, 580); ui.pointerUp(850, 580); chk(ui.picked.empty(), "a tap on empty space lets go");
    ui.pickAll(); chk(ui.picked.size() == ui.mods.size(), "select all");
    ui.clearPatch(); run(eng, 0.2f); if (!ok) fails++; std::printf("selecting, copy and paste, groups:%s%s\n", ok ? " all fine" : "  WRONG", res.c_str()); }
  // the sound browser: back in a folder (reopened, or out of a folder inside it), the list is where you left it, the sound picked again
  { ui.onList = [](const std::string& d, std::vector<Ui::Browser::Entry>& v) { v.clear(); if (d == "/s/sub") { v.push_back({"a.wav", false}); return true; }
      v.push_back({"sub", true}); for (int i = 0; i < 200; i++) { char b[16]; std::snprintf(b, 16, "s%03d.wav", i); v.push_back({b, false}); } return true; };
    ui.clearPatch(); UiMod* sm = ui.add("sample", 40, 40); Canvas c; c.fine = true; c.resize(700, 400);
    ui.openBrowser(sm->m->id, 0, "/s"); c.beginFrame(); ui.draw(c, 0.016f); ui.browserScroll(120); ui.br.sel = 130; const float at = ui.br.scroll; ui.closeBrowser();
    ui.openBrowser(sm->m->id, 0, "/s"); const bool back = ui.br.scroll == at && ui.br.sel == 130 && at > 100;
    { const float keep = ui.br.scroll; ui.br.scroll = 0; c.beginFrame(); ui.draw(c, 0.016f); const float bx = (float)(ui.brX + ui.brW - 5), top = (float)(ui.brY + 22), bot = (float)(ui.brY + ui.brH - 40);   // the side handle: dragged down, then up, the list follows
      ui.pointerDown(bx, top + 2); ui.pointerMove(bx, bot); const float low = ui.br.scroll; ui.pointerMove(bx, top); const float high = ui.br.scroll; ui.pointerUp(bx, top);
      const bool ok2 = low > 150 && high == 0; if (!ok2) fails++; std::printf("sound browser: its side handle dragged down shows from row %.0f, up from row %.0f%s\n", low, high, ok2 ? "" : "  WRONG"); ui.br.scroll = keep; }
    ui.browseTo("/s/sub"); const bool inner = ui.br.scroll == 0; ui.browseTo("/s"); const bool out = ui.br.scroll == at && ui.br.sel == 130; ui.closeBrowser(); ui.onList = nullptr; ui.clearPatch();
    const bool ok = back && inner && out; if (!ok) fails++; std::printf("sound browser keeps its place:%s\n", ok ? " all fine" : "  WRONG"); }
  // SESSIONS: the app's own picker lists sessions (not sounds), shows a picked one's key from its name, and OPEN / BLEND TO hand it on
  { std::string res; bool ok = true; auto chk = [&](bool c, const std::string& w) { if (!c) { ok = false; res += " [" + w + "]"; } };
    ui.onList = [](const std::string&, std::vector<Ui::Browser::Entry>& v) { v = {{"amber dunes (f_yo).tmbnt", false}, {"kick.wav", false}, {"old", true}, {"moss ferry (c_yo).tmbnt", false}}; return true; };
    std::string got; bool blended = false; ui.onSessionPick = [&](const std::string& p, bool b) { got = p; blended = b; };
    Canvas c; c.fine = true; c.resize(700, 400); ui.openSessions("/s", true); c.beginFrame(); ui.draw(c, 0.016f);
    chk(ui.br.items.size() == 4 && ui.br.items[1].name == "old" && ui.br.items[2].name == "amber dunes (f_yo).tmbnt", "lists folders and sessions only");
    ui.browserPick(3); c.beginFrame(); ui.draw(c, 0.016f); bool key = false; for (auto& r : c.runs) if (r.s == "KEY C  SCALE YO") key = true; chk(key, "the key from its name");
    ui.browserLoad(); chk(got == "/s/moss ferry (c_yo).tmbnt" && blended && !ui.br.open, "ENTER: BLEND TO (opened from BLEND TO)");
    ui.openSessions("/s", false); ui.browserPick(2); ui.browserLoad(); chk(got == "/s/amber dunes (f_yo).tmbnt" && !blended, "ENTER: OPEN");
    ui.openBrowser(0, 0, "/s"); chk(ui.br.items.size() == 3 && ui.br.items[2].name == "kick.wav", "the sound browser still lists sounds"); ui.closeBrowser();
    ui.onList = nullptr; ui.onSessionPick = nullptr; if (!ok) fails++; std::printf("sessions picker:%s%s\n", ok ? " all fine" : "  WRONG", res.c_str()); }
  // ZOOM is the patch's alone: the patch on a canvas of its own (here zoomed out, its pixels half the size of the menus'), the top bar and
  // menus on theirs, clear over the patch. Taps, drags, right-clicks and help reach the modules where they're drawn
  { std::string res; bool ok = true; auto chk = [&](bool c, const std::string& w) { if (!c) { ok = false; res += " [" + w + "]"; } };
    ui.clearPatch(); ui.viewX = ui.viewY = 0; UiMod* lf = ui.add("lfo", 100, 100);
    Canvas mc, pc; mc.fine = pc.fine = true; mc.resize(400, 300); pc.resize(800, 600); ui.patchCv = &pc; ui.pz = 2;
    auto frame = [&] { mc.beginFrame(); pc.beginFrame(); ui.draw(mc, 0.016f); }; frame();
    chk(mc.buf[(size_t)150 * 400 + 200] == CLEAR_PX && mc.buf[(size_t)5 * 400 + 200] != CLEAR_PX, "the menus' canvas: the top bar, and clear below it");
    bool addOnMenus = false, lfoOnPatch = false, lfoOnMenus = false; for (auto& r : mc.runs) { if (r.s == "+ ADD" && r.y < 10) addOnMenus = true; if (r.s == "LFO") lfoOnMenus = true; }
    for (auto& r : pc.runs) if (r.s == "LFO" && r.y >= 100 && r.y < 110) lfoOnPatch = true;
    chk(addOnMenus && lfoOnPatch && !lfoOnMenus, "+ ADD drawn on the menus' canvas, the module's title on the patch's");
    ui.pointerDown(55, 51); ui.pointerMove(60, 56); ui.pointerMove(65, 61); ui.pointerUp(65, 61);
    chk(lf->x == 120 && lf->y == 120, "a drag of 10 menu pixels on its title moves it 20 patch pixels (to " + std::to_string(lf->x) + "," + std::to_string(lf->y) + ")");
    frame(); ui.pointerDown(5, 4); ui.pointerUp(5, 4); frame(); int mx = -1, my = -1; chk(ui.menuItemAt("reverb", mx, my) && mx < 400 && my < 300, "+ ADD opens the menu, at the menus' size"); ui.setAddMenu(false);
    frame(); ui.contextAt(62, 62); const Dropdown* l = ui.openList(); bool dup = false; if (l) for (auto& it : l->items) if (it.find("DUPLICATE") != std::string::npos) dup = true;
    chk(l && dup && l->x >= 60 && l->x <= 70, "a right-click on it: its own list, by the pointer"); ui.pointerDown(390, 290); ui.pointerUp(390, 290);
    frame(); chk(ui.helpAt(62, 62).find("LFO") != std::string::npos, "help: what's under the pointer");
    ui.centreView(); const Ui::Geom g = ui.geom(*lf); const int cx = lf->x - ui.viewX + g.w / 2; chk(cx > 380 && cx < 420, "centring: the middle of the patch's canvas (" + std::to_string(cx) + ")");
    ui.patchCv = nullptr; ui.pz = 1; if (!ok) fails++; std::printf("zoom only the patch's:%s%s\n", ok ? " all fine" : "  WRONG", res.c_str()); }
  // percentages: 1% a tap of + on every module, also those that go past 100% (CLUMP SEQ's MUTATE, to 300%, as ORBITS SEQ's)
  { ui.clearPatch(); UiMod* cl = ui.add("clump", 20, 40); UiMod* ob = ui.add("orbits", 200, 40); const int ck = cl->m->def->paramIndex("mutate"), ok2 = ob->m->def->paramIndex("mutate");
    ui.set(cl, "mutate", 0.5f); ui.set(ob, "mutate", 0.5f); ui.nudge(cl, ck, 1); ui.nudge(ob, ok2, 1);
    const float dc = cl->m->p[ck].load() - 0.5f, dob = ob->m->p[ok2].load() - 0.5f; const bool ok = std::fabs(dc - 0.01f) < 1e-4f && std::fabs(dob - 0.01f) < 1e-4f;
    if (!ok) fails++; std::printf("MUTATE: a tap of + is 1%% on CLUMP SEQ (%.3f) and ORBITS SEQ (%.3f)%s\n", dc, dob, ok ? "" : "  WRONG"); }
  // WALKER SEQ's TURNS: how often a push sends the head back the other way (none: long drifts, turning only at the ends)
  { int turns[2] = {0, 0}; for (int k = 0; k < 2; k++) { ui.clearPatch(); UiMod* w = ui.add("walker", 0, 20); ui.set(w, "push", 0.6f); ui.set(w, "turns", k ? 1.f : 0.f);
      float last = w->m->disp[0].load(), sgn = 0; for (int i = 0; i < 600; i++) { run(eng, 0.1f); const float h = w->m->disp[0].load(), d = h - last; last = h;
        if (std::fabs(d) > 1e-3f && h > 0.08f && h < 0.92f) { const float s1 = d > 0 ? 1.f : -1.f; if (sgn != 0 && s1 != sgn) turns[k]++; sgn = s1; } } }
    const bool ok = turns[1] > turns[0] * 3 + 5; if (!ok) fails++; std::printf("WALKER SEQ: TURNS none, %d turns in a minute; all, %d%s\n", turns[0], turns[1], ok ? "" : "  WRONG"); }
  // a list in groups: its headings are dim, can't be picked, and a tap on one leaves the list open
  { ui.clearPatch(); Canvas c2; c2.resize(400, 300); int picked = -1; Dropdown d; d.x = 50; d.y = 20; d.items = {"MUSIC", "  KEY", "SOUND", "  OUTPUT"}; d.heads = {0, 2}; d.pick = [&](int i) { picked = i; };
    ui.openDropdown(d); c2.beginFrame(); ui.draw(c2, 0.016f); const Dropdown* l = ui.openList(); const int ly = l ? l->y : 0;
    ui.pointerDown(60, ly + 1 + 2 * 8 + 3); ui.pointerUp(60, ly + 1 + 2 * 8 + 3); const bool stayed = ui.openList() != nullptr && picked == -1;
    ui.pointerDown(60, ly + 1 + 3 * 8 + 3); ui.pointerUp(60, ly + 1 + 3 * 8 + 3); const bool ok = stayed && picked == 3 && ui.openList() == nullptr;
    if (!ok) fails++; std::printf("a list's headings: a tap leaves it open, the row below picks (%d)%s\n", picked, ok ? "" : "  WRONG"); }
  // BLEND TO EMPTY: the session it blends to has only the OUTPUT (with its settings), at the same tempo and key
  { ui.clearPatch(); UiMod* o = ui.add("out", 300, 30); ui.set(o, "level", 0.7f); ui.add("lfo", 20, 30); ui.add("reverb", 120, 30);
    const Json e = emptyLike(serializePatch(ui)); ui.clearPatch(); loadPatch(ui, e); int outs = 0, others = 0; float lv = 0;
    for (auto& up : ui.mods) { if (up->m->def->type == "out") { outs++; lv = up->m->p[up->m->def->paramIndex("level")].load(); } else others++; }
    const bool ok = outs == 1 && others == 0 && std::fabs(lv - 0.7f) < 1e-4f && ui.cables.empty() && e.get("bpm");
    if (!ok) fails++; std::printf("BLEND TO EMPTY: %d OUTPUT (level %.2f), %d others%s\n", outs, lv, others, ok ? "" : "  WRONG"); }
  // BURSTS' MUTATE: none, the same figure every burst; full, a new one each time (as it always was)
  { int changes[2] = {0, 0}; for (int k = 0; k < 2; k++) { ui.clearPatch(); UiMod* b = ui.add("bursts", 0, 20); ui.set(b, "len", 0.4f); ui.set(b, "rest", 0.2f); ui.set(b, "mutate", (float)k);
      float last[9] = {}; bool first = true; for (int i = 0; i < 40; i++) { run(eng, 0.5f); bool diff = false; for (int j = 0; j < 9; j++) { const float v = b->m->disp[1 + j].load(); if (std::fabs(v - last[j]) > 1e-6f) diff = true; last[j] = v; }
        if (diff && !first && i > 3) changes[k]++; first = false; } }   // (from the 2nd second: the first burst is at 1 s)
    const bool ok = changes[0] == 0 && changes[1] > 10; if (!ok) fails++; std::printf("BURSTS: MUTATE none, %d new shapes in 20 s; full, %d%s\n", changes[0], changes[1], ok ? "" : "  WRONG"); }
  // CHANCE on NOTE GRID and QWERTY MIDI: what you play has that chance of sounding
  { int got[4] = {0, 0, 0, 0}; for (int k = 0; k < 4; k++) { ui.clearPatch(); UiMod* g = ui.add(k % 2 ? "qwerty" : "keys", 0, 20); ui.set(g, "chance", k < 2 ? 0.f : 1.f); run(eng, 0.05f);
      const int f0 = g->m->fires[0].load(); Event ev; ev.note = 60; ev.vel = 1; for (int i = 0; i < 20; i++) g->m->trig(-1, ev); got[k] = g->m->fires[0].load() - f0; }
    const bool ok = got[0] == 0 && got[1] == 0 && got[2] == 20 && got[3] == 20; if (!ok) fails++;
    std::printf("CHANCE: NOTE GRID and QWERTY MIDI at none play %d and %d of 20; at full, %d and %d%s\n", got[0], got[1], got[2], got[3], ok ? "" : "  WRONG"); }
  // a value too long for its name's place (MASTER's BRIGHTER 60%) shows whole, across the row, while it's moved
  { ui.clearPatch(); ui.viewX = ui.viewY = 0; UiMod* m = ui.add("master", 20, 30); const int k = m->m->def->paramIndex("tilt"); ui.set(m, "tilt", 0.59f); ui.nudge(m, k, 1);
    Canvas c2; c2.fine = true; c2.resize(400, 300); c2.beginFrame(); ui.draw(c2, 0.016f); bool whole = false; for (auto& r : c2.runs) if (r.s.rfind("BRIGHTER 6", 0) == 0 && r.s.back() == '%') whole = true; if (!whole) for (auto& r : c2.runs) if (r.y > 30) std::printf("  run %s\n", r.s.c_str());
    if (!whole) fails++; std::printf("MASTER: BRIGHTER 60%% shown whole while it's moved%s\n", whole ? "" : "  WRONG"); }
  // an effect put into a cable, fully dry, changes nothing: no dip as the cables cross over, no delay (TAPE held its dry sound back 12 ms)
  { std::string bad; for (const char* ty : {"amp", "tape", "comp", "ducker"}) { std::vector<float> L[2], R[2];
      for (int k = 0; k < 2; k++) { Engine e2; e2.setSampleRate(RATE); Ui u2(e2); UiMod* o = u2.add("out", 300, 20); UiMod* ck = u2.add("clock", 0, 20); u2.set(ck, "sync", 0); u2.set(ck, "bpm", 120);
        UiMod* v = u2.add("analog", 50, 20); u2.connect(ck, "PULSE", v, "TRIG"); u2.connect(v, "OUT", o, "IN"); UiMod* fx = u2.add(ty, 150, 20);
        std::vector<float> l(256), r(256); for (int b = 0; b < 200; b++) e2.render(l.data(), r.data(), 256);
        if (k) { UiCable c0{}; for (auto& cb : u2.cables) if (cb.from == v->m->id && cb.to == o->m->id) c0 = cb; u2.insertInto(c0, fx->m->id); }
        for (int b = 0; b < 400; b++) { e2.render(l.data(), r.data(), 256); L[k].insert(L[k].end(), l.begin(), l.end()); R[k].insert(R[k].end(), r.begin(), r.end()); } e2.collectGarbage(); }
      double s0 = 0, df = 0; for (size_t i = 0; i < L[0].size(); i++) { s0 += L[0][i] * L[0][i] + R[0][i] * R[0][i]; df += (L[0][i] - L[1][i]) * (L[0][i] - L[1][i]) + (R[0][i] - R[1][i]) * (R[0][i] - R[1][i]); }
      const double below = -10 * std::log10(df / (s0 + 1e-20) + 1e-30); if (below < 60) bad += std::string(" ") + ty + " (" + std::to_string((int)below) + " dB below)"; }
    if (!bad.empty()) fails++; std::printf("inserted fully dry, nothing changes:%s\n", bad.empty() ? " DRIVE, TAPE, COMPRESSOR, DUCKER" : (bad + "  WRONG").c_str()); }
  // MIXER: eight channels (5 to 8 shown with CHANNELS 8, or when plugged), MUTE, SEND B, SEND IN (only to the sends), RETURN; sends before LEVEL;
  // a session from before (one SEND) still finds its cable
  { std::string res; bool ok = true; auto chk = [&](bool c, const std::string& w) { if (!c) { ok = false; res += " [" + w + "]"; } };
    double lv3[3]; auto meas = [&](UiMod* m) { std::vector<float> l(BLOCK), r(BLOCK); double q[3] = {0, 0, 0}; int n = 0;
      for (int b = 0; b < 2000; b++) { eng.render(l.data(), r.data(), BLOCK); if (b < 200) continue; for (int p = 0; p < 3; p++) for (int i = 0; i < BLOCK; i++) q[p] += m->m->out[p][0][i] * m->m->out[p][0][i]; n += BLOCK; }
      eng.collectGarbage(); for (int p = 0; p < 3; p++) lv3[p] = std::sqrt(q[p] / n); };
    auto lvl = [&](UiMod* m, int port) { if (port == 0) meas(m); return lv3[port]; };
    auto src = [&] { UiMod* ck = ui.add("clock", 0, 100); ui.set(ck, "sync", 0); ui.set(ck, "bpm", 240); UiMod* v = ui.add("pad", 0, 20); ui.set(v, "sus", 1); ui.set(v, "hold", 30); ui.connect(ck, "PULSE", v, "TRIG"); return v; };
    auto frame = [&] { Canvas c3; c3.resize(400, 300); c3.beginFrame(); ui.draw(c3, 0.f); };
    ui.clearPatch(); UiMod* o = ui.add("out", 300, 20); UiMod* mx = ui.add("mixer", 100, 20); UiMod* n = src(); ui.connect(mx, "OUT", o, "IN");
    frame(); const Ui::Geom g4 = ui.geom(*mx); ui.connect(n, "OUT", mx, "6"); frame(); const Ui::Geom g8 = ui.geom(*mx); chk(g8.h > g4.h + 100, "something in 6 shows channels 5 to 8 (" + std::to_string(g4.h) + " to " + std::to_string(g8.h) + ")");
    ui.set(mx, "l6", 0); ui.set(mx, "s6", 1); ui.set(mx, "b6", 0.5f);
    chk(lvl(mx, 0) < 1e-4 && lvl(mx, 1) > 0.002 && std::fabs(lvl(mx, 2) / lvl(mx, 1) - 0.5) < 0.1, "LEVEL 6 at 0: only the sends, B half of A (" + std::to_string(lvl(mx, 0)) + " " + std::to_string(lvl(mx, 1)) + " " + std::to_string(lvl(mx, 2)) + ")");
    ui.set(mx, "m6", 1); meas(mx); chk(lvl(mx, 1) < 1e-4 && lvl(mx, 2) < 1e-4, "MUTE 6 silences its sends");
    ui.set(mx, "m6", 0); ui.connect(n, "OUT", mx, "2"); ui.set(mx, "o2", 1); ui.set(mx, "s2", 0); meas(mx); chk(lvl(mx, 1) < 1e-4, "SOLO 2: 6 isn't heard, even in the sends");
    ui.set(mx, "o2", 0); meas(mx); chk(lvl(mx, 1) > 0.002, "SOLO off: 6 back");
    ui.clearPatch(); o = ui.add("out", 300, 20); mx = ui.add("mixer", 100, 20); n = src(); ui.connect(n, "OUT", mx, "SEND IN"); ui.set(mx, "ina", 1);
    chk(lvl(mx, 0) < 1e-4 && lvl(mx, 1) > 0.002 && lvl(mx, 2) < 1e-4, "SEND IN: only SEND A (IN TO A)"); chk(mx->m->disp[16].load() > 0.002f && mx->m->disp[17].load() > 0.002f && mx->m->disp[18].load() < 1e-4f && mx->m->disp[20].load() < 1e-4f, "only IN TO A's meter moves");
    ui.clearPatch(); o = ui.add("out", 300, 20); mx = ui.add("mixer", 100, 20); n = src(); ui.connect(n, "OUT", mx, "RETURN"); ui.set(mx, "ret", 1);
    chk(lvl(mx, 0) > 0.002 && lvl(mx, 1) < 1e-4, "RETURN: into OUT, not the sends"); chk(mx->m->disp[20].load() > 0.002f && mx->m->disp[21].load() > 0.002f && mx->m->disp[16].load() < 1e-4f, "only RETURN's meter moves");
    { Canvas c2; c2.resize(400, 300); c2.beginFrame(); ui.draw(c2, 0.f); const Ui::Geom g = ui.geom(*mx); const int vy = mx->y - ui.viewY + g.vy;
      ui.pointerDown((float)(mx->x - ui.viewX + 1 + (g.w - 2) / 4 * 2 + 4), (float)(vy + 19)); ui.pointerUp((float)(mx->x - ui.viewX + 1 + (g.w - 2) / 4 * 2 + 4), (float)(vy + 19));
      ui.pointerDown((float)(mx->x - ui.viewX + 1 + (g.w - 2) / 4 * 1 + 4), (float)(vy + 29)); ui.pointerUp((float)(mx->x - ui.viewX + 1 + (g.w - 2) / 4 * 1 + 4), (float)(vy + 29));
      chk(mx->m->p[mx->m->def->paramIndex("o2")].load() > 0.5f, "a tap on the second S box solos 2");
      chk(mx->m->p[mx->m->def->paramIndex("m3")].load() > 0.5f, "a tap on the third box mutes 3"); }
    { Json old; Json::parse(R"({"v":2,"bpm":90,"mods":[{"id":1,"type":"mixer","x":0,"y":0,"p":{"l1":0.5}},{"id":2,"type":"reverb","x":100,"y":0,"p":{}},{"id":3,"type":"out","x":200,"y":0,"p":{}}],
        "cables":[{"f":1,"fp":"SEND","t":2,"tp":"IN"},{"f":1,"fp":"OUT","t":3,"tp":"IN"}]})", old); ui.clearPatch(); loadPatch(ui, old); bool sendA = false;
      for (auto& cb : ui.cables) if (cb.fromPort == 1 && cb.type == PType::Audio) sendA = true; chk(sendA, "an old session's SEND cable comes from SEND A"); }
    if (!ok) fails++; std::printf("MIXER: eight channels, mutes, two sends, SEND IN, RETURN:%s%s\n", ok ? " all fine" : "  WRONG", res.c_str()); }
  // RESONATOR's RINGS: every model in both channels, about as loud (it was all on the left: Rings' outputs are its two halves, not left and right)
  { std::string bad; for (int md = 0; md < 6; md++) { Engine e2; e2.setSampleRate(RATE); Ui u2(e2); UiMod* o = u2.add("out", 300, 20); UiMod* ck = u2.add("clock", 0, 20); u2.set(ck, "sync", 0); u2.set(ck, "bpm", 120);
      UiMod* v = u2.add("click", 50, 20); u2.connect(ck, "PULSE", v, "TRIG"); UiMod* r = u2.add("resonator", 150, 20); u2.set(r, "type", 3); u2.set(r, "rmodel", (float)md); u2.set(r, "mix", 1);
      u2.connect(v, "OUT", r, "IN"); u2.connect(r, "OUT", o, "IN"); std::vector<float> L(BLOCK), R(BLOCK); double l = 0, rr = 0;
      for (int b = 0; b < (int)(RATE * 4) / BLOCK; b++) { e2.render(L.data(), R.data(), BLOCK); for (int i = 0; i < BLOCK; i++) { l += r->m->out[0][0][i] * r->m->out[0][0][i]; rr += r->m->out[0][1][i] * r->m->out[0][1][i]; } }
      e2.collectGarbage(); const double db = 10 * std::log10((rr + 1e-12) / (l + 1e-12)); if (std::fabs(db) > 2 || l < 1e-3) bad += " " + std::to_string(md) + " (" + std::to_string((int)std::lround(db)) + " dB)"; }
    if (!bad.empty()) fails++; std::printf("RESONATOR RINGS: every model in both channels%s\n", bad.empty() ? "" : (bad + "  WRONG").c_str()); }
  // the master: a safety limiter at -1 dBFS (was a compressor from -18 dBFS that held a steady sound to about -8): quiet sounds pass untouched,
  // loud ones reach the ceiling and stop there
  { Compressor c; c.sr = 48000; std::string res; bool ok = true; const int N = 48000 * 2;
    for (float db : {-12.f, 0.f, 12.f}) { std::vector<float> L(N), R(N); const float amp = std::pow(10.f, db / 20); for (int i = 0; i < N; i++) L[i] = R[i] = amp * std::sin(i * 0.0573f);
      for (int b = 0; b < N; b += 256) c.process(&L[b], &R[b], std::min(256, N - b)); float pk = 0; for (int i = N / 2; i < N; i++) pk = std::max(pk, std::fabs(L[i]));
      const float out = 20 * std::log10(pk), want = std::min(db, -1.f); if (std::fabs(out - want) > 0.2f) ok = false; char b[48]; std::snprintf(b, 48, " %+.0f->%+.1f", db, out); res += b; }
    if (!ok) fails++; std::printf("master limiter (dBFS in->out):%s%s\n", res.c_str(), ok ? "" : "  WRONG"); }
  // STAGE's HIT: a flare in one corner of a still picture is one hit; steady movement and HIT SENS 0 none; and each comes out of HIT as a trigger
  { auto pic = [](float corner, float all) { std::vector<float> g(40 * 24, all); for (int y = 0; y < 8; y++) for (int x = 0; x < 8; x++) g[(size_t)y * 40 + x] = corner; return g; };
    int flare = 0, steady = 0, off = 0; { HitWatch h; for (int i = 0; i < 90; i++) if (h.look(pic(i >= 45 ? 0.8f : 0.2f, 0.2f), 1 / 30.f, 0.5f) > 0) flare++; }
    { HitWatch h; for (int i = 0; i < 90; i++) if (h.look(pic(i & 1 ? 0.3f : 0.2f, i & 1 ? 0.3f : 0.2f), 1 / 30.f, 0.5f) > 0 && i > 30) steady++; }
    { HitWatch h; for (int i = 0; i < 90; i++) if (h.look(pic(i >= 45 ? 1.f : 0.f, 0.f), 1 / 30.f, 0.f) > 0) off++; }
    ui.clearPatch(); UiMod* st = ui.add("stage", 0, 20); run(eng, 0.05f); const int f0 = st->m->fires[2].load(); for (int i = 0; i < 3; i++) { st->m->disp[14].store(0.7f); st->m->disp[13].store(st->m->disp[13].load() + 1); run(eng, 0.05f); }
    const int fired = st->m->fires[2].load() - f0; const bool ok = flare == 1 && steady == 0 && off == 0 && fired == 3; if (!ok) fails++;
    std::printf("STAGE HIT: a flare %d, steady movement %d, sens 0 %d; triggers out %d of 3%s\n", flare, steady, off, fired, ok ? "" : "  WRONG"); }
  // PULSAR and RADIO: by themselves with nothing patched in, and in tune when played; BOW in tune whatever it's made of; RADIO's NEXT and IN
  { bool ok = true; std::string say; char b[200]; auto chk = [&](const char* w, bool good) { if (!good) { ok = false; say += std::string("  (!) ") + w; } };
    auto grabIt = [&](float secs) { std::vector<float> x, L(256), R(256); for (int i = 0; i < (int)(secs * RATE / 256); i++) { eng.render(L.data(), R.data(), 256); for (int k = 0; k < 256; k++) x.push_back(L[k] + R[k]); } return x; }; auto level = [](const std::vector<float>& x) { double s = 0; for (float v : x) s += v * v; return (float)std::sqrt(s / std::max<size_t>(1, x.size())); };
    auto cents = [&](const std::vector<float>& x, float note) { const double per = RATE / mtof(note); const int m = std::max(1, (int)(1200 / per)), N = 12000; double bv = -1e9; int bl = 0; auto ac = [&](int lag) { double z = 0; for (int i = 0; i < N; i++) z += x[i] * x[i + lag]; return z; }; for (int lag = (int)(per * m * 0.97); lag <= per * m * 1.03 + 1; lag++) { const double z = ac(lag); if (z > bv) { bv = z; bl = lag; } } const double y0 = ac(bl - 1), y2 = ac(bl + 1); return (float)(-1200 * std::log2((bl + 0.5 * (y0 - y2) / (y0 - 2 * bv + y2)) / per / m)); };
    auto fresh = [&](const char* ty) { ui.clearPatch(); UiMod* o = ui.add("out", 300, 20); UiMod* v = ui.add(ty, 0, 20); ui.connect(v, "OUT", o, "IN"); return v; };
    for (const char* ty : {"pulsar", "radio"}) { fresh(ty); run(eng, 3); chk((std::string(ty) + " by itself").c_str(), level(grabIt(4)) > 0.004f); }
    float worst = 0; for (int k : {0, 2, 3, 4, 5}) for (float nt : {40.f, 57.f, 76.f}) { UiMod* v = fresh(k == 0 ? "pulsar" : k == 5 ? "complex" : "bow"); if (k == 0) { ui.set(v, "slow", 0); ui.set(v, "scat", 0); ui.set(v, "gaps", 0); } if (k > 1 && k < 5) { ui.set(v, "type", (float)(k - 2)); ui.set(v, "vib", 0); ui.set(v, "rub", 0); } UiMod* t = ui.add("tracker", 0, 200); ui.connect(t, "TRIG", v, "TRIG"); run(eng, 0.6f); Event ev; ev.note = nt; ev.vel = 1; ev.len = 4; eng.trigger(v->m->id, 0, ev); run(eng, 1.5f); const float c = cents(grabIt(1.2f), nt); worst = std::max(worst, std::fabs(c)); }
    chk("in tune", worst < 12); std::snprintf(b, 200, "furthest out of tune %.0f cents", worst); say += b;
    // a session saved with SCAN (0.64.0 only; gone since) still opens, without it
    { fresh("pulsar"); std::string S = serializePatch(ui).dump(); const size_t at = S.find("\"pulsar\""); if (at != std::string::npos) S.replace(at, 8, "\"scan\""); Json j; Json::parse(S, j); loadPatch(ui, j); bool out = false; for (auto& u : ui.mods) if (u->m->def->type == "out") out = true; run(eng, 0.2f); chk("a session with SCAN opens", at != std::string::npos && out && ui.cables.empty()); }
    { UiMod* v = fresh("radio"); ui.set(v, "seek", 0.05f); ui.set(v, "drift", 0); run(eng, 1); const float d0 = v->m->disp[0].load(); Event ev; ev.vel = 1; eng.trigger(v->m->id, 0, ev); run(eng, 1); const float d1 = v->m->disp[0].load(); chk("NEXT tunes on", std::fabs(d1 - d0 - 0.126f) < 0.01f); for (const char* k : {"stat", "whis", "crack", "hum", "fading"}) ui.set(v, k, 0); UiMod* tn = ui.add("tone", 0, 200); ui.connect(tn, "OUT", v, "IN"); run(eng, 1); const float a = level(grabIt(0.5f)); ev.note = 69; ev.len = 3; eng.trigger(tn->m->id, 0, ev); run(eng, 0.3f); const float c = level(grabIt(0.5f)); chk("IN is a station", c > a * 5 && c > 0.01f); std::snprintf(b, 200, "; RADIO: IN %.4f to %.4f", a, c); say += b; }
    // RADIO's music box: its own number, kept with the session, and another radio's is different
    { UiMod* v = fresh("radio"); UiMod* w = ui.add("radio", 0, 300); run(eng, 0.2f); auto sg = [](UiMod* u) { return u->m->p[u->m->def->paramIndex("sign")].load(); }; const float a = sg(v), b2 = sg(w); Json j; Json::parse(serializePatch(ui).dump(), j); loadPatch(ui, j); run(eng, 0.2f); std::vector<float> got; for (auto& u : ui.mods) if (u->m->def->type == "radio") got.push_back(sg(u.get())); chk("RADIO keeps its tune", a >= 1 && b2 >= 1 && a != b2 && got.size() == 2 && ((got[0] == a && got[1] == b2) || (got[0] == b2 && got[1] == a))); }
    // E-PIANO: in tune in each type; PREPARED changes it, SHUFFLE changes it again and a number always gives the same; WEAR puts keys out of tune; nothing runs away
    { std::string ps; for (int ty = 0; ty < 2; ty++) { float w0 = 0, w1 = 0; for (float nt : {40.f, 52.f, 60.f, 67.f, 76.f}) for (int wr = 0; wr < 2; wr++) { UiMod* v = fresh("epiano"); ui.set(v, "type", (float)ty); ui.set(v, "wear", (float)wr); UiMod* t = ui.add("tracker", 0, 200); ui.connect(t, "TRIG", v, "TRIG"); run(eng, 0.3f); Event ev; ev.note = nt; ev.vel = 0.7f; ev.len = 4; eng.trigger(v->m->id, 0, ev); run(eng, 0.3f); const float c = std::fabs(cents(grabIt(1.2f), nt)); (wr ? w1 : w0) = std::max(wr ? w1 : w0, c); } chk(ty ? "FELT in tune" : "ELECTRIC in tune", w0 < 8); chk("WEAR puts it out", w1 > 8 && w1 < 60); std::snprintf(b, 200, " %.0f, worn %.0f cents;", w0, w1); ps += b; }
      { auto jump = [&](bool sweep) { UiMod* v = fresh("epiano"); ui.set(v, "bark", 0.3f); UiMod* t = ui.add("tracker", 0, 200); ui.connect(t, "TRIG", v, "TRIG"); run(eng, 0.3f); Event ev; ev.note = 45; ev.vel = 0.7f; ev.len = 6; eng.trigger(v->m->id, 0, ev); run(eng, 0.5f); float w = 0, pv = 0; std::vector<float> L(256), R(256); for (int i = 0; i < 300; i++) { if (sweep) ui.set(v, "bark", (i / 6) % 2 ? 0.9f : 0.1f); eng.render(L.data(), R.data(), 256); for (float x : L) { w = std::max(w, std::fabs(x - pv)); pv = x; } } return w; }; const float still = jump(false), sw = jump(true); chk("BARK moved without a crackle", sw < still * 6); std::snprintf(b, 200, " BARK moving: biggest step %.4f (still %.4f);", sw, still); ps += b; }
      for (int ty = 0; ty < 3; ty++) { UiMod* v = fresh("epiano"); ui.set(v, "type", (float)ty); ui.set(v, "keys", 0); ui.set(v, "glide", 1); UiMod* t = ui.add("tracker", 0, 200); ui.connect(t, "TRIG", v, "TRIG"); run(eng, 0.3f); Event ev; ev.note = 48; ev.vel = 0.7f; ev.len = 0.2f; eng.trigger(v->m->id, 0, ev); run(eng, 1.5f); ev.note = 60; ev.len = 5; eng.trigger(v->m->id, 0, ev); run(eng, 0.42f); const float mid = std::fabs(cents(grabIt(0.4f), 60)); run(eng, 0.6f); const float end = std::fabs(cents(grabIt(0.8f), 60)); chk("GLIDE arrives", end < 12); chk("GLIDE slides", mid > 20); std::snprintf(b, 200, " glide %d: %.0f then %.0f;", ty, mid, end); ps += b; }
      { auto lev = [&](float k) { UiMod* v = fresh("epiano"); ui.set(v, "type", 1); ui.set(v, "knock", k); UiMod* t = ui.add("tracker", 0, 200); ui.connect(t, "TRIG", v, "TRIG"); run(eng, 0.3f); Event ev; ev.note = 81; ev.vel = 0.7f; ev.len = 1; eng.trigger(v->m->id, 0, ev); const auto x = grabIt(0.15f); float lp = 0, l2 = 0; double s = 0; for (float y : x) { lp += (y - lp) * 0.03f; l2 += (lp - l2) * 0.03f; s += l2 * l2; } return (float)std::sqrt(s / x.size()); }; const float a = lev(0), m = lev(0.3f), z = lev(1); chk("KNOCK gets louder", m > a * 1.02f && z > m * 1.5f); std::snprintf(b, 200, " knock %.4f %.4f %.4f;", a, m, z); ps += b; }
      { auto tail = [&](float k) { UiMod* v = fresh("epiano"); ui.set(v, "type", 1); ui.set(v, "knock", k); UiMod* t = ui.add("tracker", 0, 200); ui.connect(t, "TRIG", v, "TRIG"); run(eng, 0.3f); for (int nt : {57, 64, 69}) { Event ev; ev.note = nt; ev.vel = 0.7f; ev.len = 1; eng.trigger(v->m->id, 0, ev); } run(eng, 0.95f); return grabIt(0.4f); }; const auto a = tail(0), z = tail(1); double d = 0, s = 0; for (size_t i = 0; i < std::min(a.size(), z.size()); i++) { d += (a[i] - z[i]) * (a[i] - z[i]); s += a[i] * a[i]; } const float q = (float)std::sqrt(d / std::max(1e-12, s)); chk("no knocks as a chord is let go", q < 0.02f); std::snprintf(b, 200, " let go: knocks %.4f of the strings;", q); ps += b; }
      auto take = [&](float shuf, float keys, float obj) { UiMod* v = fresh("epiano"); ui.set(v, "type", 2); ui.set(v, "shuf", shuf); ui.set(v, "keys", keys); ui.set(v, "obj", obj); UiMod* t = ui.add("tracker", 0, 200); ui.connect(t, "TRIG", v, "TRIG"); run(eng, 0.3f); std::vector<float> all; for (float nt : {45.f, 52.f, 57.f, 64.f}) { Event ev; ev.note = nt; ev.vel = 0.9f; ev.len = 0.4f; eng.trigger(v->m->id, 0, ev); const auto x = grabIt(0.5f); all.insert(all.end(), x.begin(), x.end()); } std::vector<float> sp; for (float f = 60; f < 6000; f *= 1.03f) for (int q = 0; q < 4; q++) { const size_t n = all.size() / 4; double re = 0, im = 0; for (size_t i = 0; i < n; i += 1) { const double a = 6.283185307 * f * i / RATE; re += all[q * n + i] * std::cos(a); im += all[q * n + i] * std::sin(a); } sp.push_back((float)std::log10(1e-3 + std::sqrt(re * re + im * im) / n * 1000)); } return sp; };
      auto far = [](const std::vector<float>& a, const std::vector<float>& c) { double s = 0; for (size_t i = 0; i < a.size(); i++) s += std::fabs(a[i] - c[i]); return (float)(s / a.size()); }; const auto plain = take(1, 0, 3), one = take(1, 1, 3), same = take(1, 1, 3), two = take(2, 1, 3), rub = take(1, 1, 1); const float f0 = far(one, same), f1 = far(plain, one), f2 = far(one, two), f3 = far(plain, rub); std::snprintf(b, 200, " prepared: %.2f from plain, %.2f another SHUFFLE, %.2f the same again, rubber %.2f", f1, f2, f0, f3); ps += b; chk("PREPARED", f1 > 0.05f && f2 > 0.05f && f0 < f2 * 0.6f && f3 > 0.05f); say += "; E-PIANO out of tune by" + ps; }
    if (!ok) fails++; std::printf("NEW VOICES: %s%s\n", say.c_str(), ok ? "" : "  WRONG"); ui.clearPatch(); }
  // DISPLAYS: every module has one; the new ones move with the sound; the setting hides them (the voices', or all but those you use)
  { bool ok = true; std::string say; auto chk = [&](const char* w, bool good) { if (!good) { ok = false; say += std::string("  (!) ") + w; } }; int none = 0; for (auto* d : allDefs()) if (!d->vis && !d->fixed) { none++; say += " " + d->type; } chk("a module without one", none == 0);
    Canvas c; c.resize(700, 500); auto pic = [&](UiMod* u) { c.beginFrame(); ui.draw(c, 0.05f); const Ui::Geom g = ui.geom(*u); std::vector<uint8_t> v; for (int y = 0; y < g.vh; y++) for (int x = 3; x < g.w - 3; x++) v.push_back(c.buf[(size_t)(u->y - ui.viewY + g.vy + y) * c.W + u->x - ui.viewX + x]); return v; };
    int moved = 0, all = 0; for (auto* d : allDefs()) { if (!d->scope) continue; all++; ui.clearPatch(); ui.viewX = ui.viewY = 0; UiMod* o = ui.add("out", 400, 30); UiMod* u = ui.add(d->type, 20, 30); ui.connect(u, "OUT", o, "IN"); UiMod* tn = d->cat == Cat::Proc ? ui.add("tone", 200, 30) : nullptr; if (tn) ui.connect(tn, "OUT", u, "IN"); UiMod* t = ui.add("tracker", 300, 30); UiMod* tg = tn ? tn : u; ui.connect(t, "TRIG", tg, "TRIG"); if (d->type == "vca") ui.connect(t, "TRIG", u, "TRIG"); for (int i = 0; i < 6; i++) { run(eng, 0.05f); pic(u); }
      const auto quiet = pic(u); Event ev; ev.note = 57; ev.vel = 1; ev.len = 1; eng.trigger(tg->m->id, 0, ev); if (d->type == "vca") eng.trigger(u->m->id, 1, ev); if (d->type == "filter") ui.set(u, "cut", 300); bool ch = false; for (int i = 0; i < 20 && !ch; i++) { run(eng, 0.05f); if (pic(u) != quiet) ch = true; } if (ch) moved++; else say += " still:" + d->type; }
    chk("all of them move", moved == all && all >= 18); ui.clearPatch(); UiMod* p1 = ui.add("pluck", 20, 30); UiMod* e1 = ui.add("echo", 120, 30); UiMod* t1 = ui.add("tracker", 220, 30); const int hp = ui.geom(*p1).h, he = ui.geom(*e1).h, ht = ui.geom(*t1).h; ui.displays = 1; const int hp1 = ui.geom(*p1).h, he1 = ui.geom(*e1).h; ui.displays = 2; const int he2 = ui.geom(*e1).h, ht2 = ui.geom(*t1).h; pic(e1); ui.displays = 0; chk("hidden", hp1 == hp - 18 && he1 == he && he2 == he - 18 && ht2 == ht); say += " " + std::to_string(moved) + " of " + std::to_string(all) + " move; hidden, a module is " + std::to_string(hp - hp1) + " shorter";
    // the AUDIO %: what each module is using adds up to the lot, a heavy one more than a light one; the list goes to the one tapped
    { ui.clearPatch(); UiMod* o = ui.add("out", 400, 30); UiMod* a1 = ui.add("additive", 20, 30); UiMod* rv = ui.add("reverb", 1200, 900); UiMod* lf = ui.add("lfo", 200, 30); ui.connect(a1, 0, rv, 0); ui.connect(rv, 0, o, 0); std::vector<float> L(512), R(512); for (int i = 0; i < 300; i++) eng.render(L.data(), R.data(), 512); float sum = 0; for (auto& u : ui.mods) sum += u->m->cpu.load(); const float tot = eng.cpuLoad.load(), rc = rv->m->cpu.load(), lc = lf->m->cpu.load(); chk("module shares", sum > tot * 0.5f && sum <= tot * 1.05f && rc > lc && lc > 0); char b[120]; std::snprintf(b, 120, "; reverb %.2f%%, lfo %.3f%%, all modules %.2f%% of %.2f%%", rc * 100, lc * 100, sum * 100, tot * 100); say += b;
      c.beginFrame(); ui.draw(c, 0.05f); ui.openCpu(100, 12); const Dropdown* li = ui.openList(); const bool listed = li && li->items.size() == ui.mods.size() + 2 && li->items[1].find("REVERB") != std::string::npos; if (li) { auto pk = li->pick; ui.closeList(); pk(1); } const Ui::Geom g = ui.geom(*rv); chk("the list", listed && std::abs(rv->x + g.w / 2 - ui.viewX - ui.pW / 2) < 3); ui.picked.clear(); ui.viewX = ui.viewY = 0; chk("LENS width", findDef("lens")->width <= 77); }
    if (!ok) fails++; std::printf("DISPLAYS:%s%s\n", say.c_str(), ok ? "" : "  WRONG"); ui.clearPatch(); }
  // SCENES: settings drift from one saved way to another and arrive exactly; what you touch stays; still, it changes nothing; and it's all kept with the session
  { Canvas c; c.resize(900, 600); bool ok = true; std::string say; char b[200]; auto chk = [&](const char* w, bool good) { if (!good) { ok = false; say += std::string("  (!) ") + w; } };
    ui.clearPatch(); ui.viewX = ui.viewY = 0; UiMod* sc = ui.add("scenes", 10, 30); UiMod* fl = ui.add("filter", 200, 30); UiMod* rv = ui.add("reverb", 320, 30); UiMod* pl = ui.add("pad", 440, 30); UiMod* lf = ui.add("lfo", 560, 30); UiMod* o = ui.add("out", 660, 30); ui.connect(pl, 0, fl, 0); ui.connect(fl, 0, rv, 0); ui.connect(rv, 0, o, 0);
    auto P = [&](UiMod* u, const char* k) { return u->m->p[u->m->def->paramIndex(k)].load(); }; float worst = 0; bool watch = false; std::vector<float> was; int flips = 0;
    auto go = [&](float secs, std::function<void(int)> f = nullptr) { for (int i = 0; i < (int)(secs * 30); i++) { if (f) f(i); run(eng, 1 / 30.f); c.beginFrame(); ui.draw(c, 1 / 30.f); std::vector<float> now; for (UiMod* u : {fl, rv, pl, lf}) for (size_t k = 0; k < u->m->def->params.size(); k++) { const auto& q = u->m->def->params[k]; if (q.opts.empty() && q.step < 1) now.push_back(q.toNorm(u->m->p[k].load())); } if (watch && was.size() == now.size()) for (size_t k = 0; k < now.size(); k++) worst = std::max(worst, std::fabs(now[k] - was[k])); was = now; } };
    go(0.3f); ui.set(sc, "drift", 6); ui.set(sc, "stag", 0.6f); ui.set(fl, "cut", 200); ui.set(rv, "mix", 0.1f); ui.set(rv, "type", 1); ui.set(rv, "size", 0.2f); pl->m->mute.store(true); go(0.2f); ui.sceneAct(sc, "save");
    go(0.3f); ui.set(fl, "cut", 6000); ui.set(rv, "mix", 0.9f); ui.set(rv, "type", 6); ui.set(rv, "size", 0.8f); pl->m->mute.store(false); go(1); chk("still: the changes stay", P(fl, "cut") == 6000 && P(rv, "mix") == 0.9f && !pl->m->mute.load()); ui.sceneAct(sc, "save"); chk("two scenes", Ui::sceneCount(*sc) == 2); go(0.5f); chk("saving changes nothing", P(fl, "cut") == 6000 && P(rv, "type") == 6);
    const unsigned a0 = sc->m->fires[0].load(); watch = true; int ty = 6; ui.sceneAct(sc, "go1"); go(3); const float midCut = P(fl, "cut"), midMix = P(rv, "mix"), g = pl->m->sceneGain.load(); go(3.3f, [&](int) { if ((int)P(rv, "type") != ty) { ty = (int)P(rv, "type"); flips++; } });
    chk("half way", midCut > 200.1f && midCut < 5999 && midMix > 0.1001f && midMix < 0.8999f && g > 0.0005f && g < 0.9999f && (midCut < 5400 || midMix < 0.8f || g < 0.9f)   /* (STAGGER: some have hardly set off, others are nearly there) */); chk("arrives exactly", std::fabs(P(fl, "cut") - 200) < 0.1f && std::fabs(P(rv, "mix") - 0.1f) < 1e-4f && P(rv, "type") == 1 && pl->m->mute.load()); chk("a choice changes once", flips <= 1); chk("ARRIVED", sc->m->fires[0].load() - a0 == 1); std::snprintf(b, 200, "half way: cutoff %.0f, mix %.2f, a voice faded in %.2f; biggest jump %.3f", midCut, midMix, g, worst); say += b; chk("no jumps", worst < 0.03f);
    // touched on the way: it stays; then the next drift takes it along from there
    worst = 0; watch = false; ui.sceneAct(sc, "go2"); go(2.5f); ui.set(rv, "mix", 0.42f); go(4); chk("touched stays", P(rv, "mix") == 0.42f && std::fabs(P(fl, "cut") - 6000) < 1); watch = true; was.clear(); ui.sceneAct(sc, "go1"); go(6.5f); chk("taken along again", std::fabs(P(rv, "mix") - 0.1f) < 1e-4f && worst < 0.03f);
    // an undo in the middle: carries on, and still arrives
    { const Json before = serializePatch(ui); ui.sceneAct(sc, "go2"); go(2); std::vector<std::pair<UiMod*, int>> ch; watch = false; applyPatch(ui, before, ch); go(0.1f); watch = true; was.clear(); worst = 0; go(4.4f); chk("undo in the middle", std::fabs(P(fl, "cut") - 6000) < 1 && std::fabs(P(rv, "mix") - 0.9f) < 1e-3f && worst < 0.06f); }
    // by hand and by cable; left out; NEXT and WANDER
    ui.set(sc, "stag", 0); ui.set(sc, "movx", 0.27f); ui.set(sc, "movy", 0.5f); go(2); const float hand = P(fl, "cut"); chk("marker by hand", hand > 210 && hand < 5900); sc->scn->out.insert(lf->m->id); ui.set(lf, "shape", 0); ui.set(lf, "rate", 2); ui.set(lf, "depth", 0.6f); ui.modulate(lf, sc, sc->m->def->paramIndex("movx")); go(1); float lo = 1e9f, hi = 0; go(4, [&](int) { lo = std::min(lo, P(fl, "cut")); hi = std::max(hi, P(fl, "cut")); }); chk("by an LFO", hi > lo * 1.5f); std::snprintf(b, 200, "; an LFO sweeps cutoff %.0f to %.0f", lo, hi); say += b; ui.unplug(ui.cables.back());
    sc->scn->out.insert(rv->m->id); ui.set(sc, "drift", 1); const float rm = P(rv, "mix"); ui.sceneAct(sc, "go1"); go(1.3f); chk("left out", P(rv, "mix") == rm && std::fabs(P(fl, "cut") - 200) < 1); sc->scn->out.clear();
    Event ev; ev.vel = 1; eng.trigger(sc->m->id, 0, ev); go(1.4f); chk("NEXT", std::fabs(P(fl, "cut") - 6000) < 1); ui.set(sc, "then", 1); ui.set(sc, "rest", 0.5f); const unsigned a1 = sc->m->fires[0].load(); go(8); const int on = sc->m->fires[0].load() - a1; chk("GO ON", on >= 4 && on <= 6); ui.set(sc, "then", 2); go(6); ui.set(sc, "then", 0); go(2);
    // kept with the session, and a copy of the lot is about the copies
    { const std::string S = serializePatch(ui).dump(); int x0, y0; std::vector<int> all; for (auto& u : ui.mods) if (!u->m->def->fixed) all.push_back(u->m->id); const Json grp = groupOf(ui, all, x0, y0); Json j; Json::parse(S, j); loadPatch(ui, j); UiMod* s2 = nullptr; for (auto& u : ui.mods) if (u->m->def->type == "scenes") s2 = u.get(); const std::string S2 = serializePatch(ui).dump();
      const Json again = [&] { Json q; Json::parse(S2, q); return q; }(); bool same = s2 && Ui::sceneCount(*s2) == 2 && s2->scn->s[0].mods.size() == 4; if (same) for (auto& kv : s2->scn->s[0].mods) if (!ui.byId(kv.first)) same = false; chk("saved and loaded", same); std::snprintf(b, 200, "; session %zu bytes", S2.size()); say += b;
      std::vector<std::pair<UiMod*, int>> ch; bool unk; const auto made = addGroup(ui, grp, 50, 300, ch, unk); UiMod* s3 = nullptr; for (int id : made) if (UiMod* u = ui.byId(id)) if (u->m->def->type == "scenes") s3 = u; bool own = s3 && Ui::sceneCount(*s3) == 2 && s3->scn->s[1].mods.size() == 4; if (own) for (auto& kv : s3->scn->s[1].mods) if (std::find(made.begin(), made.end(), kv.first) == made.end()) own = false; chk("a copied group", own);
      // the pointer: a tap on a scene drifts there; a drag moves it; a tap on its title still moves the module
      for (auto& u : ui.mods) if (u->m->def->type == "scenes" && u.get() != s2) { ui.remove(u.get()); break; } c.beginFrame(); ui.draw(c, 0.03f); int mx, my, mw, mh; ui.sceneMap(*s2, mx, my, mw, mh); auto at = [&](int k, float& X, float& Y) { X = (float)(s2->x + mx + 5 + std::lround(s2->scn->s[k].x * (mw - 11))); Y = (float)(s2->y + my + 5 + std::lround((1 - s2->scn->s[k].y) * (mh - 11))); }; float X, Y; at(0, X, Y); ui.pointerDown(X, Y); ui.pointerUp(X, Y); c.beginFrame(); ui.draw(c, 0.03f); const bool tap = s2->scn->going && s2->scn->to == 0; const float ox = s2->scn->s[0].x; ui.pointerDown(X, Y); ui.pointerMove(X + 9, Y); ui.pointerUp(X + 9, Y); chk("tap and drag", tap && s2->scn->s[0].x > ox + 0.05f); }
    if (!ok) fails++; std::printf("SCENES: %s%s\n", say.c_str(), ok ? "" : "  WRONG"); ui.clearPatch(); }
  // DRONE: goes by itself, moves to a note and stays, goes back when unplugged. CHAOS: LOOP repeats every 8 steps; a CLOCK steps it; its notes are in the key
  { bool ok = true; std::string say; char b[160]; auto pitchOf = [&](UiMod* d) { std::vector<float> L(256), R(256), x; (void)d; for (int i = 0; i < 180; i++) { eng.render(L.data(), R.data(), 256); x.insert(x.end(), L.begin(), L.end()); } double bv = 0; int bl = 0; std::vector<double> ac(1600, 0.0); for (int lag = 60; lag < 1600; lag++) { for (size_t i = 0; i + lag < x.size(); i += 2) ac[lag] += x[i] * x[i + lag]; bv = std::max(bv, ac[lag]); } for (int lag = 61; lag < 1599 && !bl; lag++) if (ac[lag] > 0.93 * bv && ac[lag] >= ac[lag - 1] && ac[lag] >= ac[lag + 1]) bl = lag; return RATE / (float)std::max(1, bl); };
    ui.clearPatch(); UiMod* out = ui.add("out", 300, 20); UiMod* dr = ui.add("drone", 0, 20); ui.connect(dr, "OUT", out, "IN"); for (const char* k : {"push", "detune", "swell", "echo"}) ui.set(dr, k, 0); ui.set(dr, "voices", 1); ui.set(dr, "glide", 0.001f); ui.set(dr, "tuning", 0); run(eng, 2);
    const float root = mtof(dr->m->note(2, 0)), h0 = pitchOf(dr); UiMod* t = ui.add("tracker", 0, 200); ui.connect(t, "TRIG", dr, "TRIG"); run(eng, 0.1f); Event ev; ev.note = 57; ev.vel = 1; eng.trigger(dr->m->id, 0, ev); run(eng, 1); const float h1 = pitchOf(dr); ui.remove(t); run(eng, 1); const float h2 = pitchOf(dr);
    auto near = [](float a, float w) { return std::fabs(12 * std::log2(a / w)) < 0.4f; }; if (!near(h0, root) || !near(h1, 220) || !near(h2, root)) ok = false; std::snprintf(b, 160, "root %.0f Hz (wants %.0f), a note %.0f (220), unplugged %.0f", h0, root, h1, h2); say += b;
    ui.clearPatch(); UiMod* ch = ui.add("chaos", 0, 20); UiMod* o2 = ui.add("out", 300, 20); ui.connect(ch, "OUT", o2, "IN"); ui.set(ch, "loop", 1); ui.set(ch, "bb", 0); ui.set(ch, "fb", 8); run(eng, 1); std::vector<int> regs; int lastR = -1; std::vector<float> L(64), R(64); for (int i = 0; i < (int)(6 * RATE / 64); i++) { eng.render(L.data(), R.data(), 64); const int r = (int)ch->m->disp[0].load(); if (r != lastR) { regs.push_back(r); lastR = r; } }
    bool loops = regs.size() > 24; for (size_t i = 8; i + 1 < regs.size(); i++) if (regs[i] != regs[i - 8]) loops = false; std::set<int> kinds; ui.set(ch, "loop", 0); for (int i = 0; i < (int)(12 * RATE / 64); i++) { eng.render(L.data(), R.data(), 64); kinds.insert((int)ch->m->disp[0].load()); }
    UiMod* ck = ui.add("clock", 0, 200); ui.connect(ck, 0, ch, 0); run(eng, 0.3f); const unsigned c0 = ck->m->fires[0].load(), n0 = ch->m->fires[1].load(); run(eng, 8); const int pulses = ck->m->fires[0].load() - c0, notes = ch->m->fires[1].load() - n0;
    UiMod* rv = ui.add("reverb", 100, 20); const int mk = rv->m->def->paramIndex("mix"); ui.set(rv, "mix", 0.5f); const bool made = ui.modulate(ch, rv, mk, 2); float lo = 9, hi = -9; for (int i = 0; i < 400; i++) { eng.render(L.data(), R.data(), 64); run(eng, 0.02f); lo = std::min(lo, rv->m->eff[mk].load()); hi = std::max(hi, rv->m->eff[mk].load()); }
    if (!loops || kinds.size() < 12 || std::abs(pulses - notes) > 1 || pulses < 4 || !made || hi - lo < 0.2f) ok = false; std::snprintf(b, 160, "; chaos: LOOP repeats %d, without it %zu patterns in 12 s, %d pulses %d notes, STEPS moves a setting %.2f to %.2f", loops, kinds.size(), pulses, notes, lo, hi); say += b;
    { ui.unplug(ui.cables.back()); UiMod* pk = ui.add("pluck", 200, 200); ui.connect(ch, "NOTES", pk, "TRIG"); const int root = (int)std::lround(ch->m->note(4, 0)); auto hear = [&](float range, float chance, int& lo2, int& hi2, int& steps) { ui.set(ch, "range", range); ui.set(ch, "chance", chance); run(eng, 0.3f); lo2 = 999; hi2 = -1; steps = 0; int got = 0; unsigned f = ch->m->fires[1].load(), c = ck->m->fires[0].load(); for (int i = 0; i < 9000; i++) { eng.render(L.data(), R.data(), 64); if (ch->m->fires[1].load() != f) { f = ch->m->fires[1].load(); got++; const int n = (int)std::lround(ch->m->disp[2].load()); lo2 = std::min(lo2, n); hi2 = std::max(hi2, n); } } steps = ck->m->fires[0].load() - c; return got; };
      ui.set(ck, "sync", 0); ui.set(ck, "bpm", 240); ui.set(ck, "div", 1); int l1, h1, s1, l2, h2, s2, l3, h3, s3, l4, h4, s4; const int g1 = hear(8, 1, l1, h1, s1), g2 = hear(16, 1, l2, h2, s2), g3 = hear(1, 1, l3, h3, s3), g4 = hear(8, 0.5f, l4, h4, s4); std::snprintf(b, 160, "; RANGE 8 %d-%d, 16 %d-%d, 1 %d-%d from %d; CHANCE 50%% %d of %d", l1, h1, l2, h2, l3, h3, root, g4, s4); say += b;
      if (std::abs(g1 - s1) > 1 || std::abs(g2 - s2) > 1 || g3 < 5 || l3 != root || h3 != root || h1 > (int)std::lround(ch->m->note(4, 7)) || h2 > (int)std::lround(ch->m->note(4, 15)) || h2 <= h1 || g4 < s4 * 0.25f || g4 > s4 * 0.75f) ok = false; }
    if (!ok) fails++; std::printf("DRONE: %s%s\n", say.c_str(), ok ? "" : "  WRONG"); ui.clearPatch(); }
  // LENS: pulses along a cable under its frame play notes; a still patch, scrolling, dragging the module under it and its own cable don't
  { Canvas c; c.fine = true; c.resize(700, 400); bool ok = true; std::string say; ui.clearPatch(); ui.viewX = ui.viewY = 0;
    UiMod* ck = ui.add("clock", 10, 30); UiMod* vo = ui.add("pluck", 420, 30); UiMod* le = ui.add("lens", 150, 200); ui.connect(ck, 0, vo, 0);
    auto go = [&](float secs, std::function<void(int)> f = nullptr) { const int f0 = le->m->fires[0].load(); const int n = (int)(secs * 30); for (int i = 0; i < n; i++) { if (f) f(i); run(eng, 1 / 30.f); c.beginFrame(); ui.draw(c, 1 / 30.f); } return le->m->fires[0].load() - f0; };
    auto chk = [&](const char* w, int got, bool good) { say += std::string(" ") + w + " " + std::to_string(got); if (!good) { ok = false; say += "(!)"; } };
    go(0.1f); if (!le->lens || le->lens->num != 1) ok = false; else {
      LensUi& L = *le->lens; int y0 = 0, x0 = 260; { Canvas k; k.resize(700, 400); k.beginFrame(); ui.drawCables(k, 0, false); int lo = 999, hi = 0; for (int y = 0; y < 400; y++) if (k.buf[(size_t)y * 700 + x0 + 20] != 25) { lo = std::min(lo, y); hi = std::max(hi, y); } y0 = (lo + hi) / 2; }
      L.x = x0; L.y = y0 - 15; L.w = 40; L.h = 30; go(1); const int c0 = ck->m->fires[0].load(); const int pulses = go(8), sent = ck->m->fires[0].load() - c0; chk("pulses", sent, sent > 2); chk("notes", pulses, pulses >= sent - 1 && pulses <= sent * 3);
      ui.cableMotion = false; go(1); const int off = go(6); chk("motion off", off, off > 1); ui.cableMotion = true;
      ui.viewX = 3000; ui.viewY = 2000; go(1); const int away = go(6); chk("out of view", away, away > 1); ui.viewX = ui.viewY = 0;
      ck->m->mute.store(true); go(2); const int still = go(5); chk("| still", still, still == 0);
      const int scr = go(3, [&](int i) { ui.viewX = i * 3; ui.viewY = i; }); chk("scrolling", scr, scr == 0); ui.viewX = ui.viewY = 0; go(1);
      const int drg = go(3, [&](int i) { vo->x = 420 - i; }); chk("dragging", drg, drg == 0); go(1);
      const int fr = go(3, [&](int i) { L.x = 260 + i; }); chk("moving the frame", fr, fr == 0); L.x = 260;
      // SIZE and MOVE X going by themselves: nothing by itself (over a module and a still cable), and pulses still heard
      L.x = 230; L.y = 40; L.w = 60; L.h = 40; UiMod* lf = ui.add("lfo", 420, 200); ui.set(lf, "rate", 0.5f); ui.modulate(lf, le, le->m->def->paramIndex("size")); ui.modulate(lf, le, le->m->def->paramIndex("movx")); go(1); int wl = 999, wh = 0, xl = 9999, xh = 0;
      const int br = go(6, [&](int) { wl = std::min(wl, L.ew); wh = std::max(wh, L.ew); xl = std::min(xl, L.ex); xh = std::max(xh, L.ex); }); chk("| breathing over a still patch", br, br == 0); chk("size range", wh - wl, wh - wl > 30); chk("wander", xh - xl, xh - xl > 40);
      ck->m->mute.store(false); L.y = y0 - 15; L.h = 30; go(1); const int bp = go(8); chk("breathing over pulses", bp, bp > 3);
      // through a blend: the last session's lens plays on while it's put by. And hidden on the stage, its frame still shows there
      { Ui::Stash q; const int f0 = le->m->fires[0].load(); ui.stashPatch(q); q.held = true; q.eng = &eng; for (int i = 0; i < 240; i++) { run(eng, 1 / 30.f); { Canvas k; k.resize(700, 400); k.beginFrame(); ui.drawStashed(k, q, 1 / 30.f, false); } ui.lensStashed(q, 1 / 30.f); } const int bl = le->m->fires[0].load() - f0; ui.unstashPatch(q); chk("| in a blend", bl, bl > 3 && !ui.mods.empty()); }
      { le->stageHide = true; Canvas k; k.resize(700, 400); k.beginFrame(); ui.drawPatch(k, false); const int cx = L.ex - ui.viewX, cy = L.ey - ui.viewY; const int tab = k.buf[(size_t)(cy - 7) * 700 + cx - 1] == Ui::lensCol(L.num), title = k.buf[(size_t)(le->y - ui.viewY + 1) * 700 + le->x - ui.viewX + 1] == Ui::lensCol(L.num);
        chk("frame on the stage", tab, tab == 1); chk("module", title, title == 0); le->stageHide = false; }
      ui.clearPatch(); le = ui.add("lens", 60, 60); UiMod* v2 = ui.add("pluck", 420, 60); ui.connect(le, 0, v2, 0); go(0.1f); le->lens->x = 200; le->lens->y = 50; le->lens->w = 160; le->lens->h = 80; go(1);
      const int own = go(3, [&](int i) { if (i % 15 == 0) { le->m->disp[16 + (le->lens->sent % 8) * 2].store(2); le->m->disp[17 + (le->lens->sent % 8) * 2].store(1); le->lens->sent++; le->m->disp[15].store((float)le->lens->sent); } }); chk("own cable, 6 sent:", own, own == 6); }
    // the video: BOTH sees it only while the stage window is showing it; VIDEO always; PATCH never
    { ui.clearPatch(); ui.viewX = ui.viewY = 0; UiMod* z = ui.add("lens", 20, 60); c.beginFrame(); ui.draw(c, 0.03f); z->lens->x = 300; z->lens->y = 200; auto& B = ui.lensBack; B.W = 700; B.H = 400; B.ox = B.oy = 0; B.px.assign(700 * 400, 130); const bool so = ui.stageOpen; std::string got;
      for (int open = 0; open < 2; open++) for (int sees = 0; sees < 3; sees++) { ui.stageOpen = open; ui.set(z, "sees", (float)sees); c.beginFrame(); ui.draw(c, 0.03f); bool v = false; for (uint8_t q : z->lens->view) if (q == 130) v = true; const bool shown = c.buf[(size_t)(z->lens->ey + 10) * c.W + z->lens->ex + 10] == 130, out = c.buf[(size_t)(z->lens->ey + 10) * c.W + z->lens->ex + z->lens->ew + 20] == 130; got += v ? '1' : '0'; if (shown != v || out) { ok = false; got += "(!)"; } }
      ui.stageOpen = so; B = Ui::LensBack(); if (got != "010011") ok = false; say += " | video seen (window off, on) " + got; }
    // the pointer: its number moves the frame, a corner sizes it; and what looking costs
    { ui.clearPatch(); ui.viewX = ui.viewY = 0; UiMod* z = ui.add("lens", 60, 60); c.beginFrame(); ui.draw(c, 0.03f); LensUi& F = *z->lens; F.x = 300; F.y = 200; F.w = 60; F.h = 40;
      auto dragIt = [&](int x0, int y0, int x1, int y1) { ui.pointerDown((float)x0, (float)y0); ui.pointerMove((float)x1, (float)y1); ui.pointerUp((float)x1, (float)y1); };
      dragIt(302, 195, 322, 205); const bool moved = F.x == 320 && F.y == 210 && F.w == 60; dragIt(380, 250, 400, 270); const bool big = F.w == 80 && F.h == 60 && F.x == 320; dragIt(320, 270, 310, 280); const bool lft = F.x == 310 && F.w == 90 && F.h == 70 && F.y == 210;
      const int m0 = (int)ui.mods.size(); ui.pointerDown(350, 240); ui.pointerUp(350, 240); const bool through = (int)ui.mods.size() == m0 && F.x == 310; ui.lensHere(*z); const bool here = F.x != 310;
      if (!moved || !big || !lft || !through || !here) ok = false; say += " | pointer " + std::to_string(moved) + std::to_string(big) + std::to_string(lft) + std::to_string(through) + std::to_string(here);
      for (int i = 0; i < 20; i++) ui.add("orbits", 80 + (i % 5) * 60, 100 + i * 10); for (int i = 0; i < 3; i++) { UiMod* q = ui.add("lens", 20, 20); ui.fixLenses(); q->lens->x = 100; q->lens->y = 100; q->lens->w = 200; q->lens->h = 120; }
      Ui::LensBack none; const auto t0 = std::chrono::steady_clock::now(); for (int i = 0; i < 100; i++) ui.lensTick(1 / 30.f, none); const float ms = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - t0).count() / 100; char b[60]; std::snprintf(b, 60, " | 4 big frames over 20 modules %.2f ms a picture", ms); say += b; }
    // numbers and frames: three get 1, 2, 3; kept with the session; a copy gets the next free one, with its frame beside it
    ui.clearPatch(); UiMod* a = ui.add("lens", 20, 40); UiMod* b = ui.add("lens", 120, 40); ui.add("lens", 220, 40); ui.fixLenses(); b->lens->x = 300; b->lens->w = 77; ui.remove(a); ui.fixLenses();
    const std::string S = serializePatch(ui).dump(); Json j; Json::parse(S, j); ui.clearPatch(); loadPatch(ui, j); ui.fixLenses(); std::string nums; for (auto& u : ui.mods) if (u->lens) nums += std::to_string(u->lens->num) + "@" + std::to_string(u->lens->x) + "x" + std::to_string(u->lens->w) + " ";
    if (nums.find("2@300x77") == std::string::npos || nums.find("3@") == std::string::npos) ok = false; ui.add("lens", 20, 200); ui.fixLenses(); int n1 = 0; for (auto& u : ui.mods) if (u->lens && u->lens->num == 1) n1++; if (n1 != 1) ok = false;
    if (!ok) fails++; std::printf("LENS:%s; numbers %s%s\n", say.c_str(), nums.c_str(), ok ? "" : "  WRONG"); ui.clearPatch(); }
  // DROPOUTS: counted in the top bar until a tap clears them
  { Canvas c0; c0.fine = true; c0.resize(700, 400); ui.showDrops = false; ui.dropouts = 2; c0.beginFrame(); ui.draw(c0, 0.016f); bool hidden = true; for (auto& r : c0.runs) if (r.s == "2 DROPS") hidden = false;   // SHOW DROPOUTS off: not shown
    if (!hidden) { fails++; std::printf("dropout count shown with SHOW DROPOUTS off  WRONG\n"); } ui.showDrops = true; }
  { Canvas c; c.fine = true; c.resize(700, 400); ui.dropouts = 2; c.beginFrame(); ui.draw(c, 0.016f); int x = -1; for (auto& r : c.runs) if (r.s == "2 DROPS") x = r.x;
    if (x >= 0) { ui.pointerDown((float)x + 4, 4); ui.pointerUp((float)x + 4, 4); } c.beginFrame(); ui.draw(c, 0.016f); bool gone = true; for (auto& r : c.runs) if (r.s == "2 DROPS") gone = false;
    const bool ok = x >= 0 && ui.dropouts == 0 && gone; if (!ok) fails++; std::printf("dropout count:%s (x %d, left %d)\n", ok ? " all fine" : "  WRONG", x, ui.dropouts); }
  // LFO STEPS: jumps rather than a glide, on pitches (6s, fifths, the key), frequencies (the same, as intervals) and anything (4, 8, 16 levels)
  { std::string res; bool ok = true; auto chk = [&](bool c, const std::string& w) { if (!c) { ok = false; res += " [" + w + "]"; } };
    chk(pitchSteps(4, 1, 0) == 6 && pitchSteps(10, 1, 0) == 12 && pitchSteps(-2, 1, 0) == 0 && pitchSteps(-16, 1, 0) == -18, "6 & 12");
    chk(pitchSteps(5, 2, 0) == 7 && pitchSteps(10, 2, 0) == 12 && pitchSteps(-6, 2, 0) == -7 && pitchSteps(17, 2, 0) == 19, "fifths");
    int maj = -1; for (size_t i = 0; i < scales().size(); i++) if (std::string(scales()[i].name) == "MAJOR") maj = (int)i;
    chk(maj >= 0 && pitchSteps(1.2f, 3, maj) == 2 && pitchSteps(6.4f, 3, maj) == 7 && pitchSteps(-1.2f, 3, maj) == -1, "in key (major)");
    ui.clearPatch(); UiMod* sm = ui.add("sample", 40, 40); UiMod* lf = ui.add("lfo", 200, 40); const int pk = sm->m->def->paramIndex("pitch"), ck = sm->m->def->paramIndex("cut");
    ui.modulate(lf, sm, pk); ui.modulate(lf, sm, ck); ui.set(lf, "shape", 2); ui.set(lf, "depth", 0.5f); ui.set(lf, "steps", 1); ui.set(sm, "cut", 1500.f); bool on6 = true;
    for (int k = 0; k < 40; k++) { run(eng, 0.25f); const float pv = sm->m->eff[pk].load(); if (std::fabs(pv / 6 - std::round(pv / 6)) > 1e-3f) on6 = false; }
    chk(on6, "the sampler's PITCH in 6s");
    { const float b = sm->m->p[ck].load(); bool oct = true, moved = false; for (int k = 0; k < 40; k++) { run(eng, 0.25f); const float r = 12 * std::log2(sm->m->eff[ck].load() / b); if (std::fabs(r / 6 - std::round(r / 6)) > 0.05f) oct = false; if (std::fabs(r) > 1) moved = true; }
      chk(oct && moved, "CUTOFF in 6 semitone jumps"); }
    { ui.set(lf, "steps", 3); bool inKey = true; const auto& st = scales()[sm->m->scale()].steps; const int rt = sm->m->root();
      for (int k = 0; k < 40; k++) { run(eng, 0.25f); const float nt = 69 + 12 * std::log2(sm->m->eff[ck].load() / 440); const int ni = (int)std::lround(nt); if (std::fabs(nt - ni) > 0.02f) { inKey = false; continue; } bool hit = false; for (int x : st) if (((ni - rt - x) % 12 + 12) % 12 == 0) hit = true; if (!hit) inKey = false; }
      chk(inKey, "CUTOFF on notes of the key"); }
    { ui.set(lf, "steps", 5); ui.set(lf, "shape", 0); ui.set(sm, "width", 0.5f); const int vk = sm->m->def->paramIndex("width"); ui.modulate(lf, sm, vk); std::set<int> seen; bool fine = true;
      for (int k = 0; k < 600; k++) { run(eng, 0.05f); const float v = sm->m->eff[vk].load() - sm->m->p[vk].load(); const float lv = (v + 0.25f) / 0.5f * 7; if (std::fabs(lv - std::round(lv)) > 0.02f) fine = false; seen.insert((int)std::round(lv)); }
      chk(fine && seen.size() >= 5 && seen.size() <= 8, "8 STEPS on WIDTH (" + std::to_string(seen.size()) + " levels)"); }
    ui.clearPatch(); if (!ok) fails++; std::printf("lfo steps:%s%s\n", ok ? " all fine" : "  WRONG", res.c_str()); }
  // PITCH SHIFT's SHIFT jumps by octaves on a tap, like the other pitch settings
  { const bool ok = Ui::octaveJumps(findDef("pitchshift"), "shift") && Ui::octaveJumps(findDef("pad"), "pitch") && !Ui::octaveJumps(findDef("pitchshift"), "fine");
    if (!ok) fails++; std::printf("pitch shift octave jumps:%s\n", ok ? " all fine" : "  WRONG"); }
  // NOTE LENGTHS: a note that brings its own length is held that long (in place of HOLD), on a voice and on the sampler (ONCE)
  { std::string res; bool ok = true; auto chk = [&](bool c, const std::string& w) { if (!c) { ok = false; res += " [" + w + "]"; } };
    auto tail = [&](const char* ty, float len) { ui.clearPatch(); UiMod* o = ui.add("out", 300, 20); UiMod* v = ui.add(ty, 0, 20); ui.connect(v, "OUT", o, "IN");
      if (std::string(ty) == "pad") { ui.set(v, "hold", 3); ui.set(v, "rel", 0.05f); ui.set(v, "atk", 0.01f); }
      else { ui.set(v, "mode", 1); ui.set(v, "rel", 0.05f); ui.connect(ui.add("keys", 300, 200), "NOTE", v, "TRIG");   /* (TRIG patched: it plays when told) */ AudioBuf* b = new AudioBuf(); b->sr = RATE; b->d.resize((size_t)(RATE * 4)); for (size_t i = 0; i < b->d.size(); i++) b->d[i] = 0.5f * std::sin(i * 0.05f); eng.setBuffer(v->m->id, b); }
      run(eng, 0.1f); Event ev; ev.note = 60; ev.vel = 1; ev.len = len; eng.trigger(v->m->id, 0, ev); run(eng, 1.0f); return run(eng, 0.3f).rms; };
    const float padLong = tail("pad", 0), padShort = tail("pad", 0.2f), smpLong = tail("sample", 0), smpShort = tail("sample", 0.2f);
    chk(padLong > 0.01f && padShort < padLong * 0.05f, "pad " + std::to_string(padLong) + " / " + std::to_string(padShort));
    chk(smpLong > 0.01f && smpShort < smpLong * 0.05f, "sampler " + std::to_string(smpLong) + " / " + std::to_string(smpShort));
    ui.clearPatch(); if (!ok) fails++; std::printf("note lengths:%s%s\n", ok ? " all fine" : "  WRONG", res.c_str()); }
  // SIXTEEN: steps on and off, notes and lengths; directions; the grid (tap, drag, Shift-drag, the page marks); a controller learned and
  // used (turn: note; push: on or off; push and turn: length; the page following the knob, by number or by channel); kept with the session
  { std::string res; bool ok = true; auto chk = [&](bool c, const std::string& w) { if (!c) { ok = false; res += " [" + w + "]"; } };
    ui.clearPatch(); ui.viewX = ui.viewY = 0; UiMod* sx = ui.add("sixteen", 40, 40); UiMod* kk = ui.add("keys", 300, 40); ui.connect(kk, "NOTE", sx, "CLOCK");   // (a CLOCK patched: it steps only when told)
    Module* m = sx->m; auto on = [&](int i) { return m->seq[Module::si(i, 1)].load() >= 0.5f; }; auto deg = [&](int i) { return m->seq[Module::si(i, 0)].load(); }; auto len = [&](int i) { return m->seq[Module::si(i, 0) + 1].load(); };
    ui.set(sx, "steps", 4); ui.sixSet(*sx, 0, 2, 1); ui.sixSet(*sx, 0, 0, 2); ui.sixSet(*sx, 0, 1, 2); ui.sixSet(*sx, 2, 2, 1); run(eng, 0.05f);
    auto stepOnce = [&] { Event ev; eng.trigger(m->id, 0, ev); run(eng, 0.02f); return (int)m->disp[0].load(); };
    std::vector<int> seen; const float p0 = m->disp[1].load(); for (int k = 0; k < 8; k++) seen.push_back(stepOnce()); const int played = (int)(m->disp[1].load() - p0);
    chk(seen == std::vector<int>({0, 1, 2, 3, 0, 1, 2, 3}) && played == 4, "forward, and only the steps that are on play (" + std::to_string(played) + ")");
    ui.set(sx, "dir", 2); seen.clear(); for (int k = 0; k < 7; k++) seen.push_back(stepOnce()); chk(seen == std::vector<int>({2, 1, 0, 1, 2, 3, 2}), "back and forth");
    ui.set(sx, "dir", 1); seen.clear(); for (int k = 0; k < 3; k++) seen.push_back(stepOnce()); chk(seen.size() == 3 && seen[1] == (seen[0] + 3) % 4 && seen[2] == (seen[1] + 3) % 4, "backward"); ui.set(sx, "dir", 0);
    // the grid: tap a step, drag for its note, Shift-drag for its length, a page mark
    ui.set(sx, "follow", 0); Canvas c; c.fine = true; c.resize(700, 400); c.beginFrame(); ui.draw(c, 0.016f); const Ui::Geom g = ui.geom(*sx); const int cw = (g.w - 6) / 4;
    auto at = [&](int i, float& px, float& py) { px = (float)(sx->x + 3 + (i % 4) * cw + cw / 2); py = (float)(sx->y + g.vy + (i / 4) * 12 + 5); };
    float px, py; at(5, px, py); ui.pointerDown(px, py); ui.pointerUp(px, py); chk(on(5), "a tap switches it on");
    at(6, px, py); ui.pointerDown(px, py); ui.pointerMove(px, py - 12); ui.pointerUp(px, py - 12); chk(deg(6) == 3 && !on(6), "dragging up: its note, still off");
    ui.shiftHeld = true; ui.pointerDown(px, py); ui.pointerMove(px, py - 8); ui.pointerUp(px, py - 8); ui.shiftHeld = false; chk(len(6) == 2, "Shift-drag: its length");
    auto acc = [&](int i) { return m->seq[Module::si(i, 1) + 1].load() >= 1.5f; };
    at(7, px, py); ui.shiftHeld = true; ui.pointerDown(px, py); ui.pointerUp(px, py); ui.shiftHeld = false; chk(acc(7) && on(7), "Shift-click: its accent (and on)");
    ui.shiftHeld = true; ui.pointerDown(px, py); ui.pointerUp(px, py); ui.shiftHeld = false; chk(!acc(7) && on(7), "and off again");
    if (std::getenv("SHOT")) { ui.sixSet(*sx, 1, 3, 1); ui.sixSet(*sx, 3, 3, 1); ui.sixSet(*sx, 2, 2, 0); ui.sixSet(*sx, 2, 3, 1); ui.sixSet(*sx, 2, 2, 0); ui.sixSet(*sx, 4, 0, 7);
      Canvas sc; sc.fine = true; sc.resize(700, 400); sc.beginFrame(); ui.draw(sc, 0.016f); applyTheme(sc, presets()[0].second); sc.toRGBA();
      FILE* f = std::fopen("/tmp/six.ppm", "wb"); const int X0 = sx->x - 2, Y0 = sx->y - 2, W = g.w + 4, H = g.h + 4; std::fprintf(f, "P6 %d %d 255\n", W, H);
      for (int y = Y0; y < Y0 + H; y++) for (int x = X0; x < X0 + W; x++) { const uint32_t v = sc.rgba[(size_t)y * 700 + x]; unsigned char rgb[3] = {(unsigned char)(v >> 16), (unsigned char)(v >> 8), (unsigned char)v}; std::fwrite(rgb, 1, 3, f); } std::fclose(f);
      ui.sixSet(*sx, 1, 3, 0); ui.sixSet(*sx, 3, 3, 0); ui.sixSet(*sx, 2, 3, 0); }
    ui.pointerDown((float)(sx->x + 3 + cw + cw / 2), (float)(sx->y + g.vy + 4 * 12 + 2)); ui.pointerUp(0, 0); chk(sixV(*sx, "page") == 2, "a page mark");
    { sx->lit[0] = 0.15f; for (int k = 0; k < 20; k++) { c.beginFrame(); ui.draw(c, 0.016f); } chk(sx->lit[0] == 0, "a step's flash fades"); }
    c.beginFrame(); ui.draw(c, 0.016f); bool notes = false; for (auto& r : c.runs) if (r.s.size() >= 2 && r.s.size() <= 3) notes = true; chk(notes, "notes drawn in the grid");
    // a controller: learned from one knob of page 1 (turns and a push), then used
    ui.set(sx, "page", 1); ui.startSixLearn(sx); ui.midiIn(0, 0xB0, 20, 65); ui.midiIn(0, 0xB0, 20, 65); ui.midiIn(0, 0xB0, 20, 65); ui.midiFrame(0.7f); ui.midiIn(0, 0x90, 36, 127); ui.midiIn(0, 0x80, 36, 0);
    chk(sixV(*sx, "tcc") == 20 && sixV(*sx, "mch") == 0 && sixV(*sx, "tmode") == 1 && sixV(*sx, "pkind") == 0 && sixV(*sx, "pnum") == 36 && !ui.sixLearning(), "learned");
    const float d9 = std::max(0.f, deg(9)); ui.midiIn(0, 0xB0, 29, 65); chk(deg(9) == d9 + 1 && !on(9), "a turn: its note (still off)");
    ui.midiIn(0, 0x90, 45, 127); ui.midiIn(0, 0x80, 45, 0); chk(on(9), "a push: on");
    ui.midiIn(0, 0x90, 45, 127); sx->sixDownAt[9] -= 1; ui.midiIn(0, 0x80, 45, 0); chk(on(9) && acc(9), "a long push: its accent (still on)");
    ui.midiIn(0, 0x90, 46, 127); ui.midiIn(0, 0xB0, 30, 66); ui.midiIn(0, 0x80, 46, 0); chk(len(10) == 2 && !on(10), "push and turn: its length (not switched)");
    ui.midiIn(0, 0xB0, 20 + 16 + 3, 65); chk(sixV(*sx, "page") == 2 && deg(19) >= 1, "page 2 by number");
    ui.midiIn(0, 0xB2, 20 + 4, 65); chk(sixV(*sx, "page") == 3 && deg(36) >= 1, "page 3 by channel");
    // a knob sending positions (0 to 127): learned as such (even turned against its end), and moving a note by how far it turns, with no jump
    ui.set(sx, "page", 1); ui.startSixLearn(sx); ui.midiIn(0, 0xB0, 0, 127); ui.midiIn(0, 0xB0, 0, 127); ui.midiIn(0, 0xB0, 0, 127); ui.midiIn(0, 0xB0, 0, 127); ui.midiFrame(0.7f); ui.midiIn(0, 0x90, 0, 127); ui.midiIn(0, 0x80, 0, 0);
    chk(sixV(*sx, "tmode") == 0 && sixV(*sx, "tcc") == 0, "a position knob at its end: positions");
    ui.sixSet(*sx, 3, 0, 4); ui.midiIn(0, 0xB0, 3, 100); const float a0 = deg(3); ui.midiIn(0, 0xB0, 3, 103); ui.midiIn(0, 0xB0, 3, 106); const float a1 = deg(3); ui.midiIn(0, 0xB0, 3, 97);
    chk(a0 == 4 && a1 == 6 && deg(3) == 3, "positions move it by how far (" + std::to_string(a0) + " " + std::to_string(a1) + " " + std::to_string(deg(3)) + ")");
    // RANGE put up once a knob is at its end: it can still get to the new top, with nothing sent back; and with values going back, the knob is told where its note is
    { ui.set(sx, "sscale", 0); const int nsc = (int)scales()[eng.key.scale.load()].steps.size(); const bool fb0 = ui.midiFeedback; ui.midiFeedback = false; ui.set(sx, "range", 1); ui.sixSet(*sx, 5, 0, 0); for (int q = 0; q <= 127; q++) ui.midiIn(0, 0xB0, 5, q); const float t1 = deg(5); ui.set(sx, "range", 4); for (int q = 126; q > 110; q--) ui.midiIn(0, 0xB0, 5, q); const float lo = deg(5); for (int q = 111; q <= 127; q++) ui.midiIn(0, 0xB0, 5, q);
      chk(t1 == nsc && lo < t1 && deg(5) == 4 * nsc, "RANGE raised at the knob's end (" + std::to_string(t1) + " " + std::to_string(deg(5)) + ")"); for (int q = 126; q >= 0; q--) ui.midiIn(0, 0xB0, 5, q); chk(deg(5) == 0, "and to the bottom");
      auto was = ui.onMidiSend; int told = -1, count = 0; sx->dev = "EC4"; ui.onMidiSend = [&](const std::string&, const uint8_t* b, int n) { if (n == 3 && b[0] == 0xB0 && b[1] == 5) { told = b[2]; count++; } return true; }; ui.midiFeedback = true; ui.set(sx, "range", 1); ui.sixSet(*sx, 5, 0, (float)nsc); for (int q = 0; q < 60; q++) ui.midiFrame(0.04f); const int a = told; ui.set(sx, "range", 4); for (int q = 0; q < 60; q++) ui.midiFrame(0.04f); const int b2 = told, c2 = count; for (int q = 0; q < 60; q++) ui.midiFrame(0.04f);
      chk(a == 127 && b2 == 32 && count == c2, "told where its note is (" + std::to_string(a) + ", then " + std::to_string(b2) + ")"); for (int q = 33; q <= 42; q++) ui.midiIn(0, 0xB0, 5, q); chk(deg(5) > nsc && deg(5) <= nsc + 4, "and goes on up from there"); for (int q = 0; q < 60; q++) ui.midiFrame(0.04f);
      const float d0 = deg(5); ui.midiIn(0, 0xB0, 5, 120); ui.midiIn(0, 0xB0, 5, 120); chk(deg(5) < 4 * nsc + 0.5f, "a knob that doesn't listen"); (void)d0; ui.onMidiSend = was; ui.midiFeedback = fb0; sx->dev.clear(); ui.set(sx, "range", 2); }
    ui.set(sx, "tcc", 20); ui.set(sx, "tmode", 1); ui.set(sx, "pnum", 36);   // (back as it was learned above)
    // a step past STEPS: drawn (an outline, its note) and still set with a tap
    { ui.set(sx, "steps", 16); ui.set(sx, "page", 2); ui.set(sx, "follow", 0); c.beginFrame(); ui.draw(c, 0.016f); bool shown = false; for (auto& r : c.runs) if (r.s.size() >= 2 && r.s.size() <= 3 && r.y > sx->y + g.vy - 2 && r.y < sx->y + g.vy + 48) shown = true;
      const bool was = on(16); ui.pointerDown((float)(sx->x + 3 + cw / 2), (float)(sx->y + g.vy + 5)); ui.pointerUp((float)(sx->x + 3 + cw / 2), (float)(sx->y + g.vy + 5));
      chk(shown && on(16) != was, "past STEPS: shown and set"); ui.set(sx, "page", 1); ui.set(sx, "steps", 4); }
    // RANGE: how far a note reaches (a five-note scale: 2 octaves is 10 steps up, 4 octaves 20)
    { ui.set(sx, "sscale", 0); const int nsc = (int)scales()[eng.key.scale.load()].steps.size(); ui.sixSet(*sx, 7, 0, 999); const float r2 = deg(7); ui.set(sx, "range", 4); ui.sixSet(*sx, 7, 0, 999);
      chk(r2 == 2 * nsc && deg(7) == 4 * nsc, "RANGE (" + std::to_string(r2) + ", " + std::to_string(deg(7)) + ")"); ui.set(sx, "range", 2); }
    // kept with the session
    { Json j = serializePatch(ui); Json f; Json::parse(j.dump(), f); ui.clearPatch(); loadPatch(ui, f); UiMod* s2 = nullptr; for (auto& up : ui.mods) if (up->m->def->type == "sixteen") s2 = up.get();
      chk(s2 && s2->m->seq[Module::si(9, 1)].load() >= 0.5f && s2->m->seq[Module::si(6, 0)].load() == 3 && s2->m->seq[Module::si(6, 0) + 1].load() == 2 && s2->m->seq[Module::si(10, 1)].load() < 0.5f && sixV(*s2, "tcc") == 20 && s2->m->seq[Module::si(9, 1) + 1].load() >= 1.5f, "saved and loaded"); }
    ui.clearPatch(); if (!ok) fails++; std::printf("sixteen:%s%s\n", ok ? " all fine" : "  WRONG", res.c_str()); }
  // EXPORT WAV: on SAMPLER (always), GRAIN LOOPER (HELD) and STRETCH (FILE), and in the sound editor; SAVE TAKE has gone
  { std::string res; bool ok = true; auto chk = [&](bool c, const std::string& w) { if (!c) { ok = false; res += " [" + w + "]"; } };
    for (const char* ty : {"sample", "looper", "stretch"}) { const ModuleDef* d = findDef(ty); const int k = d->paramIndex("export"); chk(k >= 0 && d->params[k].act && d->params[k].label == "EXPORT WAV", ty); }
    chk(findDef("sample")->paramIndex("savetake") < 0, "save take gone");
    ui.clearPatch(); UiMod* gl = ui.add("looper", 40, 40); const auto rowsLive = ui.shownRows(*gl); ui.set(gl, "src", 1); const auto rowsHeld = ui.shownRows(*gl); const int ek = gl->m->def->paramIndex("export");
    chk(std::find(rowsLive.begin(), rowsLive.end(), ek) == rowsLive.end() && std::find(rowsHeld.begin(), rowsHeld.end(), ek) != rowsHeld.end(), "grain looper: only when HELD");
    UiMod* sm = ui.add("sample", 300, 40); const auto sr = ui.shownRows(*sm); chk(std::find(sr.begin(), sr.end(), sm->m->def->paramIndex("export")) != sr.end(), "sampler: always");
    std::string got; ui.onEditExport = [&](const std::string& n, const std::vector<float>& dd, const std::vector<float>&, float) { got = n + ":" + std::to_string(dd.size()); };
    Canvas c; c.fine = true; c.resize(700, 400); ui.openEditor(sm->m->id, 0, "KICK", std::vector<float>(4800, 0.1f), 48000); c.beginFrame(); ui.draw(c, 0.016f);
    for (auto& b : ui.edBtns) if (b.id == 16) { ui.pointerDown((float)b.x + 2, (float)b.y + 2); ui.pointerUp((float)b.x + 2, (float)b.y + 2); break; }   // (16: EXPORT WAV)
    chk(got == "KICK:4800", "the editor's EXPORT WAV (" + got + ")"); ui.closeEditor(); ui.onEditExport = nullptr;
    ui.clearPatch(); if (!ok) fails++; std::printf("export wav:%s%s\n", ok ? " all fine" : "  WRONG", res.c_str()); }
  // dragging a module over a sound cable offers to insert it, CROSSFADER and MIXER included (they have no IN/OUT by those names)
  { std::string res; bool ok = true;
    for (const char* ty : {"xfade", "mixer", "echo"}) { ui.clearPatch(); UiMod* o = ui.add("out", 300, 30); UiMod* v = ui.add("pad", 0, 30); ui.connect(v, "OUT", o, "IN");
      UiMod* m = ui.add(ty, 150, 400); Canvas c; c.fine = true; c.resize(1200, 900); c.beginFrame(); ui.draw(c, 0.016f);
      const float gx = (float)(m->x - ui.viewX + 8), gy = (float)(m->y - ui.viewY + 3); ui.statusT = 0; ui.pointerDown(gx, gy); bool offered = false;
      for (int y = 20; y < 500 && !offered; y += 2) for (int x = 20; x < 600 && !offered; x += 4) { ui.statusT = 0; ui.pointerMove((float)x, (float)y); if (ui.statusT > 0 && ui.statusMsg.find("DROP TO INSERT") == 0) offered = true; }
      ui.pointerUp(0, 0); const Dropdown* d = ui.openList(); const bool asked = offered && d && !d->items.empty() && d->items[0] == "INSERT INTO THIS CABLE?";
      if (asked) d->pick(1); bool through = false; for (auto& cb : ui.cables) if (cb.from == m->m->id && cb.to == o->m->id) through = true; ui.closeList();
      if (!(asked && through)) ok = false; res += std::string(" ") + ty + (asked && through ? " ok" : offered ? " (NOT INSERTED)" : " (NOT OFFERED)"); }
    ui.clearPatch(); run(eng, 1.f); if (!ok) fails++; std::printf("drag into a cable:%s%s\n", res.c_str(), ok ? "" : "  WRONG"); }
  // dropping a module into a cable: CROSSFADER goes in through A, all A and still (the sound is as it was); MIXER through 1; an
  // effect through IN, fully dry. In each case the sound arrives at OUTPUT about as loud as before
  { std::string res; bool ok = true;
    for (const char* ty : {"xfade", "mixer", "echo"}) { ui.clearPatch(); UiMod* o = ui.add("out", 300, 20); UiMod* v = ui.add("pad", 0, 20); ui.set(v, "sus", 1); ui.set(v, "hold", 30); ui.connect(v, "OUT", o, "IN");
      Event ev; ev.note = 57; ev.vel = 1; eng.trigger(v->m->id, 0, ev); run(eng, 2.f); auto meter = [&] { double t = 0; for (int i = 0; i < 80; i++) { run(eng, 0.05f); t += o->m->disp[0].load(); } return (float)(t / 80); }; const float before = std::max(meter(), 1e-6f);   // OUTPUT's meter (as linear peak)
      UiMod* m = ui.add(ty, 150, 20); if (std::string(ty) == "xfade") { ui.set(m, "fade", 0.5f); ui.set(m, "move", 1); }   // (it was left moving, in the middle: the insert should settle it)
      UiCable c0 = ui.cables[0]; ui.insertInto(c0, m->m->id); run(eng, 1.f); const float after = meter();
      int intoPort = -1, fromPort = -1; for (auto& cb : ui.cables) { if (cb.to == m->m->id) intoPort = cb.toPort; if (cb.from == m->m->id && cb.to == o->m->id) fromPort = cb.fromPort; }
      const ModuleDef* d = m->m->def; const int want = d->inIndex("IN") >= 0 ? d->inIndex("IN") : 0; const float db = 20 * std::log10(std::max(after, 1e-9f) / before);
      bool good = intoPort == want && fromPort >= 0 && std::fabs(db) < 1.5f;
      if (std::string(ty) == "xfade") good = good && m->m->p[d->paramIndex("fade")].load() == 0 && m->m->p[d->paramIndex("move")].load() == 0;
      if (!good) ok = false; char b[96]; std::snprintf(b, 96, " %s: in port %d, out %s, %+.1f dB%s;", ty, intoPort, fromPort >= 0 ? "on" : "MISSING", db, good ? "" : " (WRONG)"); res += b; }
    ui.clearPatch(); if (!ok) fails++; std::printf("insert into a cable:%s%s\n", res.c_str(), ok ? "" : "  WRONG"); }
  // MIDI LEARN: learning a knob (a position), an encoder (turns), a fine 14-bit pair, NRPN and a button; pickup; values going back
  // to the device; mappings kept with the session (onto the new module numbers) and EVERY SESSION ones kept through a new session
  { ui.clearPatch(); std::string res; bool ok = true; auto chk = [&](bool c, const char* what) { if (!c) { ok = false; res += std::string(" [") + what + "]"; } };
    std::vector<std::vector<unsigned char>> sent; bool hasOut = false;
    ui.midiDevNames = {"FADERFOX EC4"}; ui.onMidiSend = [&](const std::string&, const unsigned char* b, int n) { if (!hasOut) return false; sent.push_back(std::vector<unsigned char>(b, b + n)); return true; };
    UiMod* o = ui.add("out", 300, 20); UiMod* mx = ui.add("mixer", 0, 20); UiMod* rv = ui.add("reverb", 100, 20); UiMod* xf = ui.add("xfade", 200, 20); (void)o;
    auto cc = [&](int ch, int n, int v) { ui.midiIn(0, (unsigned char)(0xB0 | ch), (unsigned char)n, (unsigned char)v); };
    auto learn = [&](UiMod* u, const char* key, std::function<void()> send) { ui.startLearn(u, key); send(); ui.midiFrame(0.7f); };
    auto P = [&](UiMod* u, const char* k) { return u->m->p[u->m->def->paramIndex(k)].load(); };
    // a knob (positions): learnt; then it only takes over once it reaches where LEVEL 1 is (0.8)
    learn(mx, "l1", [&] { cc(0, 20, 10); cc(0, 20, 11); cc(0, 20, 12); });
    const Ui::MidiMap* m1 = ui.mapFor(*mx, "l1"); chk(m1 && m1->kind == 0 && m1->num == 20 && m1->mode == 0, "learn cc");
    cc(0, 20, 30); chk(std::fabs(P(mx, "l1") - 0.8f) < 0.001f, "pickup holds"); cc(0, 20, 120); chk(std::fabs(P(mx, "l1") - 120 / 127.f) < 0.01f, "pickup takes over"); cc(0, 20, 64); chk(std::fabs(P(mx, "l1") - 64 / 127.f) < 0.01f, "follows");
    // an encoder sending turns (1 up, 127 down): ten turns up raise MIX by about 10/128
    learn(rv, "mix", [&] { for (int i = 0; i < 4; i++) cc(1, 21, 1); }); const Ui::MidiMap* m2 = ui.mapFor(*rv, "mix"); chk(m2 && m2->mode == 2, "learn relative");
    const float mix0 = P(rv, "mix"); for (int i = 0; i < 10; i++) cc(1, 21, 1); chk(std::fabs(P(rv, "mix") - std::min(1.f, mix0 + 10 / 128.f)) < 0.02f, "turns up"); for (int i = 0; i < 10; i++) cc(1, 21, 127); chk(std::fabs(P(rv, "mix") - mix0) < 0.02f, "turns down");
    // 14-bit (CC 1 then 33) and NRPN (99, 98, 6, 38): fine positions
    learn(mx, "l2", [&] { cc(2, 1, 40); cc(2, 33, 5); cc(2, 1, 41); cc(2, 33, 9); }); const Ui::MidiMap* m3 = ui.mapFor(*mx, "l2"); chk(m3 && m3->mode == 4 && m3->num == 1, "learn 14-bit");
    ui.mapFor(*mx, "l2"); for (auto& m : ui.midiMaps) if (m.num == 1 && m.kind == 0) m.engaged = true; cc(2, 1, 64); cc(2, 33, 0); chk(std::fabs(P(mx, "l2") - 8192 / 16383.f) < 0.002f, "14-bit value");
    learn(mx, "l3", [&] { cc(3, 99, 2); cc(3, 98, 5); cc(3, 6, 10); cc(3, 38, 0); }); const Ui::MidiMap* m4 = ui.mapFor(*mx, "l3"); chk(m4 && m4->kind == 2 && m4->num == 2 * 128 + 5 && m4->lsbSeen, "learn nrpn");
    for (auto& m : ui.midiMaps) if (m.kind == 2) m.engaged = true; cc(3, 99, 2); cc(3, 98, 5); cc(3, 6, 32); cc(3, 38, 0); chk(std::fabs(P(mx, "l3") - 4096 / 16383.f) < 0.002f, "nrpn value");
    // a button (a note): BYPASS turns over on each press
    learn(rv, "#bypass", [&] { ui.midiIn(0, 0x94, 36, 100); ui.midiIn(0, 0x84, 36, 0); }); const Ui::MidiMap* m5 = ui.mapFor(*rv, "#bypass"); chk(m5 && m5->kind == 1 && m5->num == 36, "learn note");
    ui.midiIn(0, 0x94, 36, 100); ui.midiIn(0, 0x84, 36, 0); chk(rv->m->bypass.load(), "press bypasses"); ui.midiIn(0, 0x94, 36, 100); chk(!rv->m->bypass.load(), "press again");
    // a choice (CROSSFADER MOVE) from a knob, with values going back: no pickup; the device is told where it is
    hasOut = true; learn(xf, "move", [&] { cc(4, 22, 0); cc(4, 22, 1); }); ui.midiFrame(0.05f); sent.clear();
    cc(4, 22, 127); chk((int)std::lround(P(xf, "move")) == 5, "choice from a knob");
    ui.set(xf, "move", 2); ui.midiFrame(0.05f); bool told = false; for (auto& m : sent) if (m.size() == 3 && m[0] == 0xB4 && m[1] == 22 && m[2] == (int)std::lround(2 / 5.f * 127)) told = true; chk(told, "value sent back");
    // saved with the session; loaded onto new module numbers. EVERY SESSION ones stay through a new, empty session
    for (auto& m : ui.midiMaps) if (m.key == "l1") { m.global = true; m.gType = "mixer"; m.gNth = 0; }
    const std::string S = serializePatch(ui).dump(); Json j; Json::parse(S, j); const int nBefore = (int)ui.midiMaps.size();
    for (int i = 0; i < 5; i++) ui.add("lfo", 0, 400);   // (so the loaded modules get different numbers)
    loadPatch(ui, j); UiMod* mx2 = nullptr; UiMod* rv2 = nullptr; for (auto& up : ui.mods) { if (up->m->def->type == "mixer") mx2 = up.get(); if (up->m->def->type == "reverb") rv2 = up.get(); }
    chk(mx2 && rv2 && ui.mapFor(*rv2, "mix") && ui.mapFor(*mx2, "l3") && ui.mapFor(*mx2, "l1") && (int)ui.midiMaps.size() == nBefore, "kept with the session");
    ui.clearPatch(); chk(ui.midiMaps.size() == 1 && ui.midiMaps[0].global, "a new session keeps only EVERY SESSION ones");
    UiMod* mx3 = ui.add("mixer", 0, 20); chk(ui.mapFor(*mx3, "l1") != nullptr, "EVERY SESSION finds its module");
    ui.midiMaps.clear(); ui.onMidiSend = nullptr; ui.midiDevNames.clear(); ui.clearPatch();
    if (!ok) fails++; std::printf("midi learn:%s%s\n", ok ? " all fine" : res.c_str(), ok ? "" : "  WRONG"); }
  // SETTINGS > MIDI: the MONITOR puts what arrives into words; DEVICES lists inputs and outputs, lights the one sending, and a tap
  // switches an input off (through the app); the top bar counts the inputs being listened to
  { std::string res; bool ok = true; auto chk = [&](bool c, const char* what) { if (!c) { ok = false; res += std::string(" [") + what + "]"; } };
    ui.midiDevNames = {"Elektron Model:Cycles"}; ui.midiLog.clear();
    ui.midiIn(0, 0x91, 60, 100); ui.midiIn(0, 0xB0, 21, 64); ui.midiIn(0, 0xFA, 0, 0);
    chk(ui.midiLog.size() == 3 && ui.midiLog[0].find("NOTE C4 (60) VEL 100, CH 2") == 0 && ui.midiLog[1].find("CC 21 = 64, CH 1") == 0 && ui.midiLog[2].find("START") == 0 && ui.midiLog[0].find("MODEL:CYCLES") != std::string::npos, "monitor words");
    Ui::MidiDev a; a.name = "Elektron Model:Cycles"; a.open = true; a.seen = 0.1f; Ui::MidiDev b; b.name = "IAC Driver Bus 1"; b.open = false; b.on = false; Ui::MidiDev o; o.name = "Elektron Model:Cycles"; o.input = false; o.inUse = true;
    ui.midiDevs = {a, b, o}; std::string toggled; ui.onMidiDevToggle = [&](const std::string& n) { toggled = n; };
    ui.statusT = 0; ui.openMidiDevices(10, 20); Canvas c; c.fine = true; c.resize(1200, 600); c.beginFrame(); ui.draw(c, 0.016f);
    const Dropdown* d = ui.openList(); chk(d && d->items.size() == 5 && d->items[1].find("SENDING") != std::string::npos && d->items[2].find("OFF") != std::string::npos && d->items[4].find("IN USE") != std::string::npos && d->sw[1] == 4 && d->title2 == 3, "devices list");
    if (d) d->pick(1); chk(toggled == "Elektron Model:Cycles", "tap switches");
    bool count = false; for (auto& r : c.runs) if (r.s.find("MIDI 1") != std::string::npos) count = true; chk(count, "bar count"); if (!ok) for (auto& l : ui.midiLog) std::printf("  log: %s\n", l.c_str());
    ui.closeList(); ui.midiDevs.clear(); ui.midiDevNames.clear(); ui.onMidiDevToggle = nullptr; ui.midiLog.clear();
    if (!ok) fails++; std::printf("midi settings:%s%s\n", ok ? " all fine" : res.c_str(), ok ? "" : "  WRONG"); }
  // DUCKER: DEPTH in dB (-18 leaves 0.126 of the sound); VELOCITY ON dips a soft trigger less, OFF the full DEPTH; HOLD keeps it down;
  // an old session's DEPTH (a share: 0.6) becomes the same dip in dB (-8), and its KEY cable and DEPTH mod cable still connect
  { std::string res; bool ok = true; auto chk = [&](bool c, const char* w) { if (!c) { ok = false; res += std::string(" [") + w + "]"; } };
    auto dipAt = [&](float dip, int vel, float v, float hold, float t) { ui.clearPatch(); ui.add("out", 300, 20); UiMod* dk = ui.add("ducker", 100, 20); ui.set(dk, "dip", dip); ui.set(dk, "vel", (float)vel); ui.set(dk, "hold", hold); ui.set(dk, "rel", 0.5f); run(eng, 0.1f);
      Event ev; ev.vel = v; eng.trigger(dk->m->id, 1, ev); run(eng, t); return 1 - dk->m->disp[0].load(); };   // the gain it's at
    const float g18 = dipAt(18, 1, 1, 0.2f, 0.06f), soft = dipAt(18, 1, 0.5f, 0.2f, 0.06f), softOff = dipAt(18, 0, 0.5f, 0.2f, 0.06f), sil = dipAt(60, 1, 1, 0.2f, 0.06f);
    const float noHold = dipAt(18, 1, 1, 0, 0.3f), held = dipAt(18, 1, 1, 0.3f, 0.3f);
    chk(std::fabs(g18 - 0.126f) < 0.02f, "-18 dB"); chk(std::fabs(soft - (1 - 0.874f * 0.5f)) < 0.03f, "velocity on"); chk(std::fabs(softOff - g18) < 0.02f, "velocity off"); chk(sil < 0.01f, "silent");
    chk(held < 0.15f && noHold > 0.6f, "hold");
    const char* old = R"({"v":2,"w":2,"mods":[{"id":1,"type":"out","x":300,"y":20,"p":{}},{"id":2,"type":"clock","x":0,"y":20,"p":{}},{"id":3,"type":"ducker","x":100,"y":20,"p":{"depth":0.6}},{"id":4,"type":"lfo","x":0,"y":120,"p":{}}],"cables":[{"f":2,"fp":"PULSE","t":3,"tp":"KEY","ty":"trig"},{"f":4,"fp":"OUT","t":3,"tq":"depth","ty":"mod"}]})";
    Json j; Json::parse(old, j); ui.clearPatch(); loadPatch(ui, j); UiMod* dk = nullptr; for (auto& u : ui.mods) if (u->m->def->type == "ducker") dk = u.get();
    bool trigIn = false, modIn = false; float dip = -1; if (dk) { const ModuleDef* d = dk->m->def; dip = dk->m->p[d->paramIndex("dip")].load(); for (auto& cb : ui.cables) if (cb.to == dk->m->id) { if (cb.type == PType::Mod && cb.toParam == d->paramIndex("dip")) modIn = true; else if (cb.type != PType::Mod && cb.toPort == d->inIndex("TRIG")) trigIn = true; } }
    chk(std::fabs(dip - 7.96f) < 0.05f && trigIn && modIn, "old session");
    ui.clearPatch(); run(eng, 0.2f); if (!ok) fails++;
    std::printf("ducker: -18 dB %.3f, soft hit %.3f (velocity off %.3f), silent %.4f, at 0.3 s %.2f (held %.2f); old session %.2f dB, TRIG %s, mod %s%s%s\n", g18, soft, softOff, sil, noHold, held, dip, trigIn ? "on" : "LOST", modIn ? "on" : "LOST", ok ? "" : "  WRONG", res.c_str()); }
  // an old session whose cable went to SWELL (an input since renamed TRIG) still connects
  { const char* old = R"({"v":2,"w":2,"mods":[{"id":1,"type":"out","x":300,"y":20,"p":{}},{"id":2,"type":"clock","x":0,"y":20,"p":{}},{"id":3,"type":"pad","x":100,"y":20,"p":{}}],"cables":[{"f":2,"fp":"PULSE","t":3,"tp":"SWELL","ty":"trig"}]})";
    Json j; Json::parse(old, j); loadPatch(ui, j); bool in = false; for (auto& cb : ui.cables) if (cb.toPort == 0) in = true; ui.clearPatch();
    if (!in) fails++; std::printf("old SWELL cable: %s\n", in ? "connected" : "LOST  WRONG"); }
  // EVERY TYPE: each kind of each module with a TYPE (or MODE) list, played for 2 s (notes for a voice, a saw with noise bursts for an
  // effect): nothing that isn't a number, nothing wildly loud, and not silent
  { std::string res; bool ok = true;
    for (const char* ty : {"filter", "amp", "phaser", "pluck", "resonator", "pad", "analog", "breath", "formant", "fold", "tape", "comp"}) { Module* m0 = eng.create(ty, 980); const int tj = m0->def->paramIndex("type"); const int nt = (int)m0->def->params[tj].opts.size(); const bool voice = m0->def->cat == Cat::Voice; delete m0;
      for (int t = 0; t < nt; t++) { Module* m = eng.create(ty, 981 + t); const ModuleDef* d = m->def; m->e[tj] = t; m->p[tj].store(t); if (d->paramIndex("mix") >= 0) { m->e[d->paramIndex("mix")] = 1; m->p[d->paramIndex("mix")].store(1); } m->prepare();
        double s2 = 0, pk = 0; int bad = 0; double ph = 0; unsigned r = 7; const int B = 2 * 48000 / 64;
        for (int b = 0; b < B; b++) { if (voice && b % 150 == 0) { Event ev; ev.note = 55 + (b / 150) % 5 * 3; ev.vel = 0.9f; m->trig(0, ev); }
          for (int i = 0; i < 64; i++) { r = r * 1664525u + 1013904223u; const float nz = (r >> 8) / 8388608.f - 1; const float x = voice ? 0.f : 0.2f * (2 * (float)ph - 1) + ((b % 200) < 4 ? 0.4f * nz : 0.f); ph += 110.0 / 48000; if (ph >= 1) ph -= 1; m->in[0][0][i] = m->in[0][1][i] = x; }
          m->blockStart(64); m->render(0, 64); m->t += 64.0 / 48000;
          for (int i = 0; i < 64; i++) for (int c = 0; c < 2; c++) { const float y = m->out[0][c][i]; if (!std::isfinite(y)) bad++; else { s2 += y * y; pk = std::max(pk, (double)std::fabs(y)); } } }
        const double db = 10 * std::log10(s2 / (B * 128.0) + 1e-20); if (bad || pk > 3 || db < -60) { ok = false; char b2[96]; std::snprintf(b2, 96, " [%s %s: %d bad, peak %.1f, %.0f dB]", ty, d->params[tj].opts[t].c_str(), bad, pk, db); res += b2; }
        delete m; } }
    if (!ok) fails++; std::printf("every type plays:%s%s\n", ok ? " all fine" : res.c_str(), ok ? "" : "  WRONG"); }
  // NO ZIPPER: controls swept fast end to end (as an LFO cable would, 4 Hz) must glide, not jump once a block. A steady tone in; next to
  // nothing may appear away from its own family of frequencies
  { std::string res; bool ok = true;
    struct ZC { std::string ty, key; int typ; float hold = -1; };   // typ: which TYPE (-1: as it starts); hold: not swept, held there (the
    // drive amounts: sweeping how hard something distorts changes its harmonics fast by its nature, so those are checked held still, for aliasing)
    const std::vector<ZC> cases = {{"filter", "cut", -1}, {"filter", "res", -1}, {"comp", "thr", -1}, {"comp", "ratio", -1}, {"master", "tilt", -1}, {"master", "warmth", -1}, {"master", "glue", -1}, {"tape", "tone", -1}, {"tape", "sat", -1}, {"phaser", "fb", -1},
      {"filter", "res", 3}, {"filter", "vowel", 4}, {"filter", "cut", 4}, {"filter", "cut", 5}, {"filter", "res", 5}, {"filter", "drive", 5, 1}, {"filter", "drive", 6, 1}, {"filter", "cut", 6}, {"filter", "cut", 7}, {"filter", "shape", 7},
      {"amp", "amt", 1, 1}, {"amp", "amt", 2, 0.3f}, {"amp", "amt", 3, 1}, {"amp", "amt", 4, 1}, {"amp", "amt", 6, 1}, {"amp", "mix", 2}, {"amp", "mix", 6}, {"phaser", "fb", 2}, {"comp", "thr", 1}, {"comp", "thr", 2}, {"comp", "thr", 4}, {"comp", "ratio", 3}, {"tape", "tone", 1}, {"tape", "tone", 2}, {"tape", "tone", 3, 0.3f}, {"comp", "colour", 3, 1}, {"tape", "sat", 2, 1}};
    for (auto& [ty, key, typ, hold] : cases) { Module* m = eng.create(ty, 970); const ModuleDef* d = m->def; const int k = d->paramIndex(key); const float lo = d->params[k].min, hi = d->params[k].max;
      if (typ >= 0) { const int tj = d->paramIndex("type"); m->e[tj] = typ; m->p[tj].store(typ); }
      m->e[k] = lo; m->p[k].store(lo); if (ty == "tape") for (const char* z : {"wow", "flutter", "hiss", "age"}) { m->e[d->paramIndex(z)] = 0; m->p[d->paramIndex(z)].store(0); }   /* its own wobble and hiss would cloud it */
      m->prepare(); const int N = 65536; std::vector<float> rec; double ph = 0, ph2 = 0;
      for (int b = 0; b < (int)(5 * 48000 / 64); b++) { const float t = hold >= 0 ? hold : 0.5f + 0.5f * std::sin(TAU * 4.0 * b * 64 / 48000); const float v = d->params[k].exp && lo > 0 ? lo * std::pow(hi / lo, t) : lo + (hi - lo) * t; m->e[k] = v; m->p[k].store(v);
        m->blockStart(64); for (int i = 0; i < 64; i++) { const float x = 0.2f * std::sin(ph) + 0.12f * std::sin(ph2); ph += TAU * 220 / 48000; ph2 += TAU * 330 / 48000; m->in[0][0][i] = m->in[0][1][i] = x; }
        m->render(0, 64); for (int i = 0; i < 64; i++) rec.push_back(m->out[0][0][i]); }
      delete m; std::vector<float> re(N), im(N, 0); for (int i = 0; i < N; i++) re[i] = rec[rec.size() - N + i] * (0.5f - 0.5f * std::cos(TAU * i / N));
      FFT f(N); f.run(re.data(), im.data(), false); double tot = 1e-30, g = 0;
      for (int q = 1; q < N / 2; q++) { const double p = re[q] * re[q] + im[q] * im[q]; const float hz = q * 48000.f / N; tot += p; const float u = hz / 55; if (hz > 1000 && std::fabs(u - std::round(u)) * 55 > 12) g += p; }
      const double db = 10 * std::log10(g / tot + 1e-30); char b[64]; if (typ >= 0) std::snprintf(b, 64, " %s%d.%s %.0f", ty.c_str(), typ, key.c_str(), db); else std::snprintf(b, 64, " %s.%s %.0f", ty.c_str(), key.c_str(), db); res += b; if (db > -58) ok = false; }
    if (!ok) fails++; std::printf("no zipper (dB):%s%s\n", res.c_str(), ok ? "" : "  WRONG"); }
  // REVERB: no grit from movement. A steady note through every type with MOTION all the way up: next to nothing above 1 kHz that isn't near the
  // note's own family (the kind of roughness a wobble moving in steps once a block makes). The pitch-shifting types are left out
  { std::string res; bool ok = true;
    for (int ty : {0, 1, 2, 3, 5, 6, 7, 8, 9, 11}) { Module* m = eng.create("reverb", 960); const ModuleDef* d = m->def; auto set = [&](const char* k, float v) { m->e[d->paramIndex(k)] = v; m->p[d->paramIndex(k)].store(v); };
      set("type", (float)ty); set("mix", 1); set("decay", 4); set("motion", 1); if (ty == 9) set("wow", 1); m->prepare();
      const int N = 65536; std::vector<float> rec; double ph = 0;
      for (int b = 0; b < (int)(6 * 48000 / 64); b++) { for (int i = 0; i < 64; i++) { const float x = 0.25f * std::sin(ph); ph += TAU * 220 / 48000; m->in[0][0][i] = m->in[0][1][i] = x; } m->render(0, 64); for (int i = 0; i < 64; i++) rec.push_back(m->out[0][0][i]); }
      delete m; std::vector<float> re(N), im(N, 0); for (int i = 0; i < N; i++) re[i] = rec[rec.size() - N + i] * (0.5f - 0.5f * std::cos(TAU * i / N));
      FFT f(N); f.run(re.data(), im.data(), false); double tot = 1e-30, g = 0;
      for (int k = 1; k < N / 2; k++) { const double p = re[k] * re[k] + im[k] * im[k]; const float hz = k * 48000.f / N; tot += p; const float q = hz / 55; if (hz > 1000 && std::fabs(q - std::round(q)) * 55 > 12) g += p; }
      const double db = 10 * std::log10(g / tot + 1e-30); char b[24]; std::snprintf(b, 24, " %.0f", db); res += b; if (db > (ty == 7 ? -58 : -68)) ok = false; }   /* the old once-a-block wobble on PLATE and HALL came out about -63 */
    if (!ok) fails++; std::printf("reverb grit with MOTION full (dB):%s%s\n", res.c_str(), ok ? "" : "  WRONG"); }
  // REVERB TAPE SPACE: WOW only bends the pitch smoothly (no grit), SATURATE is what adds harmonics
  { auto measure = [&](float w, float dr, double& harm, double& grit) { Module* m = eng.create("reverb", 950); const ModuleDef* d = m->def; auto set = [&](const char* k, float v) { m->e[d->paramIndex(k)] = v; m->p[d->paramIndex(k)].store(v); };
      set("type", 9); set("mix", 1); set("decay", 5); set("wow", w); set("drive", dr); set("motion", 0); m->prepare();
      const int N = 65536; std::vector<float> rec; double ph = 0;
      for (int b = 0; b < (int)(9 * 48000 / 64); b++) { for (int i = 0; i < 64; i++) { const float x = 0.3f * std::sin(ph); ph += TAU * 220 / 48000; m->in[0][0][i] = m->in[0][1][i] = x; } m->render(0, 64); for (int i = 0; i < 64; i++) rec.push_back(m->out[0][0][i]); }
      delete m; std::vector<float> re(N), im(N, 0); for (int i = 0; i < N; i++) re[i] = rec[rec.size() - N + i] * (0.5f - 0.5f * std::cos(TAU * i / N));
      FFT f(N); f.run(re.data(), im.data(), false); double fund = 0, h = 0, g = 0;
      for (int k = 1; k < N / 2; k++) { const double p = re[k] * re[k] + im[k] * im[k]; const float hz = k * 48000.f / N; const int hn = (int)std::lround(hz / 220); const bool atH = std::fabs(hz - hn * 220) < 6;
        if (atH && hn == 1) fund += p; else if (atH && hn > 1) h += p; else if (hz > 1000) g += p; }
      harm = 10 * std::log10(h / fund); grit = 10 * std::log10(g / fund); };
    double wh, wg, sh, sg; measure(1, 0, wh, wg); measure(0, 1, sh, sg);
    const bool ok = wg < -60 && sh > -26 && sg < -60 && sh > wh + 15; if (!ok) fails++;
    std::printf("tape space: WOW grit %.0f dB, harmonics %.0f dB; SATURATE harmonics %.0f dB, grit %.0f dB%s\n", wg, wh, sh, sg, ok ? "" : "  WRONG"); }
  // THEMES: every module's text readable on every preset (what's quiet, too); dark text on lit fills is by design and left out
  { int poor = 0; std::string ex;
    auto lumOf = [](uint32_t p) { float o[3]; for (int i = 0; i < 3; i++) { const float u = ((p >> (8 * i)) & 255) / 255.f; o[i] = u <= 0.04045f ? u / 12.92f : std::pow((u + 0.055f) / 1.055f, 2.4f); } return 0.2126f * o[0] + 0.7152f * o[1] + 0.0722f * o[2]; };
    for (auto& pr : presets()) {
      Ui u2(eng); int x = 6, y = 14; std::vector<UiMod*> made;
      int rowH = 0; for (const ModuleDef* d : allDefs()) { made.push_back(u2.add(d->type, x, y)); rowH = std::max(rowH, u2.geom(*made.back()).h); x += u2.geom(*made.back()).w + 8; if (x > 1400) { x = 6; y += rowH + 10; rowH = 0; } }   // (each row below the tallest above it: none overlap)
      u2.helpOn = false;   // (the top bar's ? is quieter when help is off: check it that way)
      Canvas c; c.fine = true; c.resize(1500, y + 300); applyTheme(c, pr.second, 0); c.beginFrame(); u2.draw(c, 0.016f);
      for (auto& r : c.runs) { if ((r.c & 127) == 15) continue; std::map<uint8_t, int> cnt; const int tw = Canvas::tw(r.s);
        for (int yy = r.y; yy < r.y + 6; yy++) for (int xx = r.x; xx < r.x + tw; xx++) if (xx >= 0 && yy >= 0 && xx < c.W && yy < c.H) cnt[c.buf[(size_t)yy * c.W + xx]]++;
        uint8_t bg = 0; int best = -1; for (auto& kv : cnt) if (kv.second > best) { best = kv.second; bg = kv.first; }
        float a = lumOf(c.pal[r.c & 127]), b = lumOf(c.pal[bg]); if (a < b) std::swap(a, b);
        if ((a + 0.05f) / (b + 0.05f) < 2.5f) { poor++; if (ex.size() < 120) ex += std::string(" [") + pr.first + ": " + r.s.substr(0, 16) + "]"; } }
      for (UiMod* m : made) u2.remove(m); }
    for (auto& pr : presets()) for (int mn = 0; mn < 3; mn++) { Canvas c; applyTheme(c, pr.second, mn); float a = lumOf(c.pal[MENU_MID]), b = lumOf(c.pal[MENU_BG]); if (a < b) std::swap(a, b);   // the top bar's quiet text (the ? when off), with each MENUS setting
      if ((a + 0.05f) / (b + 0.05f) < 2.5f) { poor++; if (ex.size() < 160) ex += std::string(" [") + pr.first + " menus " + std::to_string(mn) + ": top bar quiet text]"; } }
    if (poor) fails++; std::printf("theme text: %d hard to read%s%s\n", poor, ex.c_str(), poor ? "  WRONG" : ""); }
  // ECHO: every TYPE repeats (a burst comes back), fades with FEEDBACK at 0.6, and stays in bounds at 0.95 with sound pouring in
  { std::string res; bool ok = true;
    for (int ty = 0; ty < 13; ty++) { double w[12] = {}; float mx = 0;
      for (int mode = 0; mode < 2; mode++) { Module* m = eng.create("echo", 980); const ModuleDef* d = m->def; auto set = [&](const char* k, float v) { m->e[d->paramIndex(k)] = v; m->p[d->paramIndex(k)].store(v); };
        set("type", (float)ty); set("mix", 1); set("time", 0.3f); set("fb", mode ? 0.95f : 0.6f); m->prepare(); Rng r(4);
        for (int k = 0; k < (int)(10 * 48000 / 64); k++) { for (int i = 0; i < 64; i++) { const int n = k * 64 + i; const float x = (mode || n < 4800) ? (r.uni() * 2 - 1) * 0.4f : 0; m->in[0][0][i] = m->in[0][1][i] = x; }
          m->render(0, 64); for (int i = 0; i < 64; i++) { const float y = m->out[0][0][i], z = m->out[0][1][i]; if (!std::isfinite(y) || !std::isfinite(z)) ok = false; if (mode) mx = std::max(mx, std::max(std::fabs(y), std::fabs(z))); else w[k * 64 / 48000] += y * y + z * z; } }
        delete m; }
      const double a = 10 * std::log10(w[0] / 96000 + 1e-30), b = 10 * std::log10(w[6] / 96000 + 1e-30);
      if (a < -40 || b > a - 20 || mx > 1.0f) ok = false; char bb[40]; std::snprintf(bb, 40, " %d:%.0f/%.0f/%.2f", ty, a, b, mx); res += bb; }
    if (!ok) fails++; std::printf("echo types (first second dB / at 6 s / peak at FB .95):%s%s\n", res.c_str(), ok ? "" : "  WRONG"); }
  // NO-INPUT MIXER: quiet with GAIN low, sings near FREQ with GAIN up, never past its ceiling
  { bool ok = true; double lv[2] = {}; float pkHz = 0, mx = 0;
    for (int g = 0; g < 2; g++) { Module* m = eng.create("noinput", 990); const ModuleDef* d = m->def; auto set = [&](const char* k, float v) { m->e[d->paramIndex(k)] = v; m->p[d->paramIndex(k)].store(v); };
      set("g1", g ? 0.6f : 0.2f); set("f1", 440); set("pulse", 0); m->prepare(); std::vector<float> rec;
      for (int k = 0; k < 4 * 48000 / 64; k++) { for (int i = 0; i < 64; i++) m->in[0][0][i] = m->in[0][1][i] = 0; m->render(0, 64); for (int i = 0; i < 64; i++) { rec.push_back(m->out[0][0][i]); mx = std::max(mx, std::fabs(m->out[0][0][i])); } }
      delete m; const int N = 65536; double s2 = 0; for (size_t i = rec.size() - N; i < rec.size(); i++) s2 += rec[i] * rec[i]; lv[g] = 10 * std::log10(s2 / N + 1e-30);
      if (g) { std::vector<float> re(N), im(N, 0); for (int i = 0; i < N; i++) re[i] = rec[rec.size() - N + i]; FFT f(N); f.run(re.data(), im.data(), false); double bp = 0; for (int k = 1; k < N / 2; k++) { const double p = re[k] * re[k] + im[k] * im[k]; if (p > bp) { bp = p; pkHz = k * 48000.f / N; } } } }
    if (lv[0] > -80 || lv[1] < -30 || std::fabs(pkHz - 440) > 30 || mx > 0.71f) ok = false; if (!ok) fails++;
    std::printf("no-input mixer: gain low %.0f dB, gain up %.0f dB singing at %.0f Hz (FREQ 440), peak %.2f%s\n", lv[0], lv[1], pkHz, mx, ok ? "" : "  WRONG"); }
  // NO-INPUT MIXER, PULSE: left alone, it chokes and builds again by itself, about SPEED times a second
  { bool ok = true; std::string res;
    for (float spd : {1.f, 3.f}) { Module* m = eng.create("noinput", 991); const ModuleDef* d = m->def; auto set = [&](const char* k, float v) { m->e[d->paramIndex(k)] = v; m->p[d->paramIndex(k)].store(v); };
      set("g1", 0.6f); set("pulse", 0.5f); set("prate", spd); m->prepare(); double acc = 0; int c = 0, rises = 0; bool up = false;
      for (int k = 0; k < 12 * 48000 / 64; k++) { for (int i = 0; i < 64; i++) m->in[0][0][i] = m->in[0][1][i] = 0; m->render(0, 64);
        for (int i = 0; i < 64; i++) { acc += m->out[0][0][i] * m->out[0][0][i]; if (++c == 480) { const bool u = 10 * std::log10(acc / 480 + 1e-30) > -30; if (k > 2 * 48000 / 64 && u && !up) rises++; up = u; acc = 0; c = 0; } } }
      delete m; if (rises < spd * 10 * 0.6f || rises > spd * 10 * 1.6f) ok = false; char b[32]; std::snprintf(b, 32, " %.0f Hz: %d", spd, rises); res += b; }
    if (!ok) fails++; std::printf("no-input pulse, pulses in 10 s at SPEED%s%s\n", res.c_str(), ok ? "" : "  WRONG"); }
  // EUCLID DRUMS: HITS spread evenly (3 in 8 is the tresillo), each lane plays its count every cycle, its trigger output agrees
  { bool ok = true; std::string pat; for (int k = 0; k < 8; k++) pat += euclidHit(k, 8, 3, 0) ? 'x' : '.'; if (pat != "x..x..x.") ok = false;
    std::string p2; for (int k = 0; k < 8; k++) p2 += euclidHit(k, 8, 5, 0) ? 'x' : '.';
    Module* m = eng.create("euclid", 995); const ModuleDef* d = m->def; auto set = [&](const char* k, float v) { m->e[d->paramIndex(k)] = v; m->p[d->paramIndex(k)].store(v); };
    set("sync", 0); set("bpm", 120); set("div", 1); set("chance", 1); set("mutate", 0); m->prepare(); float mx = 0; double e2 = 0;
    for (int k = 0; k < 4 * 48000 / 64; k++) { m->blockStart(64); m->render(0, 64); m->t += 64.0 / 48000; for (int i = 0; i < 64; i++) { mx = std::max(mx, std::fabs(m->out[0][0][i])); e2 += m->out[0][0][i] * m->out[0][0][i]; } }
    const float steps = m->disp[8].load(); delete m;
    if (steps < 30 || steps > 34 || mx > 1 || e2 < 1) ok = false;   // 120 BPM in sixteenths: 8 steps a second, 32 in 4 s
    if (!ok) fails++; std::printf("euclid drums: 3 in 8 %s, 5 in 8 %s, %d steps in 4 s, peak %.2f%s\n", pat.c_str(), p2.c_str(), (int)steps, mx, ok ? "" : "  WRONG"); }
  // TAP: three taps in rhythm set a speed row (and a drag doesn't count as a tap)
  { UiMod* ck = ui.add("clock", 10, 10); UiMod* ec = ui.add("echo", 100, 10); bool ok = true;
    const int bi = ck->m->def->paramIndex("bpm"), ti = ec->m->def->paramIndex("time");
    ck->m->p[ck->m->def->paramIndex("sync")].store(0);
    auto tapAt = [&](UiMod* u, int k, double gap, int n) { for (int i = 0; i < n; i++) { ui.tapRow(u, k); const auto t0 = std::chrono::steady_clock::now(); while (std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count() < gap) {} } };
    tapAt(ck, bi, 0.5, 4); const float b1 = ck->m->p[bi].load(); if (std::fabs(b1 - 120) > 2) ok = false;
    tapAt(ec, ti, 0.3, 3); const float t1 = ec->m->p[ti].load(); if (std::fabs(t1 - 0.3f) > 0.03f) ok = false;
    ui.remove(ck); ui.remove(ec); if (!ok) fails++;
    std::printf("tap tempo: 4 taps 0.5 s apart -> %.0f BPM; 3 taps 0.3 s apart -> echo %.2f s%s\n", b1, t1, ok ? "" : "  WRONG"); }
  // RANDOMISE: themes from one hue, every cable clear against the background, the modules and each other
  { std::mt19937 r(3); int bad = 0, kinds[4] = {}; for (int st = 0; st < 4; st++) for (int k = 0; k < 500; k++) { const Theme t = harmonyTheme(st, [&](int m) { return (int)(r() % (unsigned)m); });
      for (const std::string* c : {&t.audio, &t.trig, &t.modc}) if (contrast(*c, t.bg) < cableNeedBg(st) || contrast(*c, t.mod) < cableNeedMod(st)) bad++;
      const bool pb = lum(t.bg) > 0.45f, pm = lum(t.mod) > 0.45f; if (pb != (st == TH_PALE || st == TH_PALE_BG) || pm != (st == TH_PALE || st == TH_DARK_BG)) bad++; }
    for (int k = 0; k < 1000; k++) { const Theme t = randomTheme([&](int m) { return (int)(r() % (unsigned)m); }); kinds[(lum(t.bg) > 0.45f ? 0 : 2) + (lum(t.mod) > 0.45f ? 0 : 1)]++; }
    if (kinds[0] < 300 || kinds[3] < 300 || kinds[1] < 50 || kinds[2] < 50) bad++;   /* pale, dark and both mixed styles all turn up */
    if (bad) fails++; std::printf("random themes: %d of 2000 not clear enough (styles over 1000 presses: %d pale, %d dark, %d dark with pale modules, %d pale with deep modules)%s\n", bad, kinds[0], kinds[3], kinds[2], kinds[1], bad ? "  WRONG" : ""); }
  if (argc > 1) {
    Json f; if (!Json::parse(readFile(argv[1]), f)) { std::printf("could not read %s\n", argv[1]); return 1; }
    const Json* data = patchIn(f); const std::string note = loadPatch(ui, *data); std::printf("loaded: %s\n", note.empty() ? "everything" : note.c_str());
    const Result r = run(eng, 20); std::printf("SESSION: peak %.3f rms %.4f cost %.1f%%%s\n", r.peak, r.rms, r.cost, r.bad ? " NOT FINITE" : "");
    const std::string back = serializePatch(ui).dump(); std::printf("tracker steps kept: %s\n", back.find("\"seq\":[[93") != std::string::npos ? "yes" : "NO");
  }
  return fails ? 1 : 0;
}
