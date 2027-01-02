// Timbient native: the patch engine (see engine.h)
#include <cstring>
#include "engine.h"
#include "params.h"
#include <algorithm>
#include <cmath>
#include <chrono>
#include <set>

namespace tb {

const char* NOTE_NAMES[12] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
const char* KEY_NAMES[12] = {"C", "D\x02", "D", "E\x02", "E", "F", "F#", "G", "A\x02", "A", "B\x02", "B"};
const std::vector<ScaleDef>& scales() {
  static const std::vector<ScaleDef> s = {
    {"YO", {0, 2, 5, 7, 9}}, {"IN", {0, 1, 5, 7, 8}}, {"MIN PENTA", {0, 3, 5, 7, 10}}, {"MAJ PENTA", {0, 2, 4, 7, 9}},
    {"DORIAN", {0, 2, 3, 5, 7, 9, 10}}, {"LYDIAN", {0, 2, 4, 6, 7, 9, 11}}, {"HIRAJOSHI", {0, 2, 3, 7, 8}}, {"WHOLE TONE", {0, 2, 4, 6, 8, 10}},
    // added later: the first eight keep their places, so saved sessions open in the same scale
    {"MAJOR", {0, 2, 4, 5, 7, 9, 11}}, {"NAT MINOR", {0, 2, 3, 5, 7, 8, 10}}, {"PHRYGIAN", {0, 1, 3, 5, 7, 8, 10}}, {"MIXOLYDIAN", {0, 2, 4, 5, 7, 9, 10}},
    {"LOCRIAN", {0, 1, 3, 5, 6, 8, 10}}, {"HARM MINOR", {0, 2, 3, 5, 7, 8, 11}}, {"MEL MINOR", {0, 2, 3, 5, 7, 9, 11}},
    {"IWATO", {0, 1, 5, 6, 10}}, {"KUMOI", {0, 2, 3, 7, 9}}, {"INSEN", {0, 1, 5, 7, 10}}, {"EGYPTIAN", {0, 2, 5, 7, 10}}, {"BLUES", {0, 3, 5, 6, 7, 10}},
    {"PELOG", {0, 1, 3, 7, 8}}, {"BYZANTINE", {0, 1, 4, 5, 7, 8, 11}}, {"HUNGARIAN", {0, 2, 3, 6, 7, 8, 11}}, {"PROMETHEUS", {0, 2, 4, 6, 9, 10}},
    {"PERSIAN", {0, 1, 4, 5, 6, 8, 11}}, {"ENIGMATIC", {0, 1, 4, 6, 8, 10, 11}}, {"AUGMENTED", {0, 3, 4, 7, 8, 11}}, {"DIMINISHED", {0, 2, 3, 5, 6, 8, 9, 11}},
    {"CHROMATIC", {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11}}};
  return s;
}
float midiOf(int i, int root, int scale) {
  const auto& sc = scales()[scale].steps; const int n = (int)sc.size();
  const int o = (int)std::floor((float)i / n), d = ((i % n) + n) % n;
  return 36.f + root + 12.f * o + sc[d];
}

KeyMatch matchKey(const float chroma[12], const float* bass) {
  float bmx = 0; if (bass) for (int i = 0; i < 12; i++) bmx = std::max(bmx, bass[i]);
  KeyMatch k; float mean = 0; for (int i = 0; i < 12; i++) mean += chroma[i]; mean /= 12; float cv = 0; for (int i = 0; i < 12; i++) cv += (chroma[i] - mean) * (chroma[i] - mean);
  float best = -2, second = -2; int br = 0, bs = 0, sr2 = 0, ss = 0;
  if (cv > 1e-9f) for (int sc = 0; sc < (int)scales().size(); sc++) { const auto& st = scales()[sc].steps; if (st.size() >= 12) continue;
    for (int r = 0; r < 12; r++) { float t[12] = {0}; for (int d : st) t[(r + d) % 12] = 1; t[r] = 1.6f; t[(r + 7) % 12] *= (t[(r + 7) % 12] > 0 ? 1.15f : 1);
      float tm = 0; for (float x : t) tm += x; tm /= 12; float num = 0, tv = 0; for (int i = 0; i < 12; i++) { num += (chroma[i] - mean) * (t[i] - tm); tv += (t[i] - tm) * (t[i] - tm); }
      static const std::vector<char> rareOf = [] { static const char* RARE[] = {"IWATO", "KUMOI", "INSEN", "EGYPTIAN", "BLUES", "PELOG", "BYZANTINE", "HUNGARIAN", "PROMETHEUS", "PERSIAN", "ENIGMATIC", "AUGMENTED", "DIMINISHED", "WHOLE TONE", "LOCRIAN"};
        std::vector<char> v(scales().size(), 0); for (size_t k = 0; k < v.size(); k++) for (const char* rn : RARE) if (std::strcmp(scales()[k].name, rn) == 0) v[k] = 1; return v; }();   // (worked out once)
      const bool rare = rareOf[(size_t)sc] != 0;
      const float corr = num / std::sqrt(cv * tv) - 0.004f * st.size() - (rare ? 0.03f : 0.f) + (bmx > 0.05f ? 0.05f * bass[r] / bmx : 0.f);   // a nudge towards the smaller scale when two explain it equally; and towards the usual scales, when the notes don't clearly ask for an unusual one; and towards the bass note as home
      if (corr > best) { if (!(r == br && sc == bs)) { second = best; sr2 = br; ss = bs; } best = corr; br = r; bs = sc; }
      else if (corr > second && !(r == br && sc == bs)) { second = corr; sr2 = r; ss = sc; } } }
  k.root = br; k.scale = bs; k.root2 = sr2; k.scale2 = ss; k.conf = std::max(0.f, std::min(1.f, best)); k.conf2 = std::max(0.f, std::min(1.f, second)); return k;
}

std::vector<const ModuleDef*>& allDefs() { static std::vector<const ModuleDef*> v; return v; }
void registerDef(ModuleDef* d) {
  if (!d->vis && (d->cat == Cat::Voice || d->cat == Cat::Proc)) { d->vis = 16; d->scope = true; }   // every module shows something: those without a display of their own get one
  d->width += 8;   // room for the - and + beside every slider
  static const char* KEYED[] = {"clump", "orbits", "hops", "keys", "bursts", "walker", "tools", "sixteen", "lens", "drone", "chaos", "radio", "tracker"};   // sequencers that pick notes from a key (a TRACKER: with FOLLOW KEY on)
  for (const char* k : KEYED) if (d->type == k) {
    std::vector<std::string> keys = {"GLOBAL"}; for (int i = 0; i < 12; i++) keys.push_back(KEY_NAMES[i]);
    std::vector<std::string> sc = {"GLOBAL"}; for (auto& x : scales()) sc.push_back(x.name);
    ParamDef a = OP("skey", "KEY", keys, 0); ParamDef b = OP("sscale", "SCALE", sc, 0); if (d->type == "tracker") a.only = b.only = "never";   // (it follows the session's, or its KEY socket's)
    d->keyIdx = (int)d->params.size(); d->params.push_back(a); d->scaleIdx = (int)d->params.size(); d->params.push_back(b); }
  static const char* CHANNELLED[] = {"sample", "looper", "stretch"};   // CHANNELS: MONO, or STEREO (left and right kept)
  for (const char* k : CHANNELLED) if (d->type == k) d->params.push_back(OP("chan", "CHANNELS", {"MONO", "STEREO"}, 1));
  static const char* LOWPASSED[] = {"looper", "stretch", "click", "fold", "breaks"};
  for (const char* k : LOWPASSED) if (d->type == k) { d->lpCut = (int)d->params.size(); d->params.push_back(prHz("cut", "CUTOFF", 40, 20000, d->type == "fold" ? 6000.f : 20000.f)); d->lpRes = (int)d->params.size(); d->params.push_back(pct("res", "RES", 0)); }
  if (d->cat == Cat::Voice && d->type != "euclid" && d->type != "acid" && d->type != "breaks" && d->type != "drone" && d->type != "chaos" && d->type != "radio") {   /* (DRONE, CHAOS and RADIO play themselves; ACID: one note at a time, and its SLIDE is its glide; BREAKS plays slices, not notes) */   // VOICES: POLY (up to 12 notes at once) or MONO (one: a new note fades the last out); GLIDE slides from note to note (MONO or POLY)
    d->params.push_back(OP("poly", "VOICES", {"POLY", "MONO"}, 0));    // TONE has a GLIDE of its own; FORMANT's "glide" is its vowel's MOVE TO, so its pitch glide has another key
    if (d->type != "sample" && d->type != "tone") { d->params.push_back(fmt(T(d->type == "formant" ? "pglide" : "glide", "GLIDE", 0.001f, 2, 0.001f), [](float v) { return v < 0.0015f ? std::string("OFF") : fmtSecs(v); })); if (d->type == "pluck") d->params.back().only = "v:0,1,2,3,4"; } }   // (PLUCK's RINGS has no glide)   // GLIDE all the way left: OFF (a time slider can't start at 0)
  bool audio = false; for (auto& o : d->outs) if (o.type == PType::Audio) audio = true;
  if (audio && d->type != "mixer" && d->type != "level" && d->type != "spectrum" && d->cat != Cat::Out && d->paramIndex("pan") < 0) {   // (LEVEL: as small as it can be)
    ParamDef q = pr("pan", "PAN", -1, 1, 0); q.fmt = [](float v) { if (std::fabs(v) < 0.02f) return std::string("CENTRE"); return std::string(v < 0 ? "L " : "R ") + std::to_string((int)std::round(std::fabs(v) * 100)); };
    d->panIdx = (int)d->params.size(); d->params.push_back(q); }
  for (auto& q : d->params) if (q.opts.empty() && !q.act && q.step >= 1 && std::fabs(q.step - std::round(q.step)) < 1e-4f && (q.max - q.min) / q.step + 1 <= 16.5f) q.stepper = true;   // up to 16 whole numbers: a stepper
  { int end = 39; for (auto& q : d->params) if (q.opts.empty() && !q.act) end = std::max(end, 3 + (int)std::min<size_t>(11, q.label.size()) * 4 - 1 + 2 - (q.noMod ? 7 : 0));
    d->labelEnd = end; d->width += end - 39; }   // a long name widens the module rather than shortening its sliders
  d->glides.assign(d->params.size(), 0); d->dips.assign(d->params.size(), 0);
  if (d->cat == Cat::Voice || d->cat == Cat::Proc) for (size_t k = 0; k < d->params.size(); k++) { const ParamDef& q = d->params[k];   // sliders glide; pitches, times and whole numbers go straight there (they mean something exactly)
    if (q.opts.empty() && !q.act && !q.noMod && q.step == 0 && !q.time && q.key != "pitch" && q.key != "start" && q.key != "len" && q.key != "pos" && q.max > q.min) d->glides[k] = 1;
    static const std::set<std::string> DIP = {"filter type", "amp type", "comp type", "phaser type", "phaser stages", "pitchshift mode", "resonator type", "resonator rmodel", "resonator oct", "resonator notes", "tone wave", "analog type", "analog wave", "bow type", "breath type", "formant type", "echo pattern", "drone voices", "epiano type", "tape type"};
    if (DIP.count(d->type + " " + q.key)) d->dips[k] = (d->type == "phaser" || d->type == "pitchshift") && q.key != "stages" ? 2 : 1; }   // (2: a longer one, while its delay fills)
  allDefs().push_back(d);
}   // +8: room for the - and + beside every slider
const ModuleDef* findDef(const std::string& type) { for (auto* d : allDefs()) if (d->type == type) return d; return nullptr; }

Module* Engine::create(const std::string& type, int id) {
  const ModuleDef* d = findDef(type); if (!d) return nullptr;
  Module* m = d->make(); m->def = d; m->id = id; m->eng = this; m->sr = sr; m->rng = Rng(0x1234567u + id * 7919u);
  const size_t np = d->params.size();
  m->p.reset(new std::atomic<float>[np]); for (size_t i = 0; i < np; i++) m->p[i].store(d->params[i].def);
  m->e.assign(np, 0.f); for (size_t i = 0; i < np; i++) m->e[i] = d->params[i].def;
  m->eff.reset(new std::atomic<float>[np]); for (size_t i = 0; i < np; i++) m->eff[i].store(d->params[i].def);
  m->eN.assign(np, -1.f); m->gl.reserve(np); m->optWas.assign(np, -1e9f);
  m->in.resize(d->ins.size()); m->out.resize(d->outs.size());
  for (auto& b : m->in) for (auto& c : b) c.fill(0.f);
  for (auto& b : m->out) for (auto& c : b) c.fill(0.f);
  m->prepare();
  return m;
}

void Engine::collectGarbage() { Module* m; while (garbage.pop(m)) delete m; AudioBuf* b; while (bufGarbage.pop(b)) delete b; }

bool Module::patched(int inPort) const { for (auto& c : eng->cables) if (c.to == id && c.toPort == inPort && c.type != PType::Mod) return true; return false; }
int Module::root() const { { const int ki = keyIn.load(std::memory_order_relaxed); if (ki >= 0) return ki; } if (def->keyIdx >= 0) { const int k = (int)e[def->keyIdx]; if (k >= 1) return k - 1; } return eng->key.root.load(std::memory_order_relaxed); }
int Module::scale() const { { const int si = scaleIn.load(std::memory_order_relaxed); if (si >= 0 && si < (int)scales().size()) return si; } if (def->scaleIdx >= 0) { const int k = (int)e[def->scaleIdx]; if (k >= 1 && k <= (int)scales().size()) return k - 1; } return eng->key.scale.load(std::memory_order_relaxed); }
float Module::note(int oct, int step) const { return midiOf(degOf(oct, step, scale()), root(), scale()); }

void Module::emit(int port, Event ev) {
  if (mute.load(std::memory_order_relaxed)) return;
  if (!passing && bypass.load(std::memory_order_relaxed) && def->notesPass()) return;   // BYPASS: only what comes in goes out; its own notes wait
  // VELOCITY 0: a sequencer's note at no velocity isn't sent at all (so it's silent whatever the voice's VEL SENS); clock pulses still go
  if (def->cat == Cat::Trig && ev.sw < 0 && ev.vel <= 0.001f && def->outs[port].name != "PULSE" && def->outs[port].name != "BAR") return;
  // CHANCE: each note a sequencer plays has this chance of sounding (clock pulses always pass)
  if (def->cat == Cat::Trig && (def->outs[port].name == "TRIG" || def->type == "keys" || def->type == "qwerty") && def->type != "tools" && def->type != "tracker" && def->type != "sixteen") { const int ci = def->paramIndex("chance"); if (ci >= 0 && rng.uni() >= e[ci]) return; }
  // SOFT CHANGE: for a bar after a KEY JOURNEY moves, a keyed sequencer's notes keep to those the old and new keys share
  if (def->keyIdx >= 0 && inKey() && ev.sw < 0 && def->outs[port].name != "PULSE" && def->outs[port].name != "BAR") {
    const int sm = keyIn.load(std::memory_order_relaxed) >= 0 ? softIn : (e[def->keyIdx] < 1 ? eng->key.soft : 0);
    if (sm) { const int n0 = (int)std::lround(ev.note); for (int dd = 0; dd <= 6; dd++) { if (sm >> (((n0 - dd) % 12 + 12) % 12) & 1) { ev.note = (float)(n0 - dd); break; } if (sm >> (((n0 + dd) % 12 + 12) % 12) & 1) { ev.note = (float)(n0 + dd); break; } } } }
  flash.store(0.12f, std::memory_order_relaxed); if (port >= 0 && port < 8) fires[port].fetch_add(1, std::memory_order_relaxed);
  ev.offset = eng->pos;
  for (auto& c : eng->cables) {
    if (c.type != PType::Trig || c.from != id || c.fromPort != port) continue;
    Module* t = eng->byId(c.to); if (!t) continue;
    Event e2 = ev; if (t->processed == eng->blockNo) e2.offset = 0;   // already done this block: it plays at the start of the next one
    t->events.push(c.toPort, e2);
  }
}

void Engine::applyCommands() {
  Command c;
  while (cmds.pop(c)) {
    switch (c.kind) {
      case Command::ADD:   // (undo can bring a module back while its old self is still ringing out: that one goes now)
        for (size_t i = 0; i < mods.size(); i++) if (mods[i]->id == c.mod->id && mods[i]->retiring) { garbage.push(mods[i]); mods.erase(mods.begin() + i); cables.erase(std::remove_if(cables.begin(), cables.end(), [&](const Cable& k) { return k.from == c.mod->id || k.to == c.mod->id; }), cables.end()); break; }
        mods.push_back(c.mod); dirty = true; break;
      case Command::FADE: for (auto& k : cables) if (k.same(c.cable)) { k.gt = c.cable.gt; k.dieAtZero = c.cable.dieAtZero; } break;
      case Command::RETIRE: if (Module* m = byId(c.id)) { m->retiring = true; m->retireT = m->quietT = 0;
          cables.erase(std::remove_if(cables.begin(), cables.end(), [&](const Cable& k) { return (k.to == c.id || k.from == c.id) && k.type != PType::Audio; }), cables.end());
          for (auto& k : cables) if (k.to == c.id) { k.gt = 0; k.dieAtZero = true; }   // what comes in fades away; what goes out stays while it rings
          dirty = true; } break;
      case Command::REMOVE: {
        for (size_t i = 0; i < mods.size(); i++) if (mods[i]->id == c.id) { garbage.push(mods[i]); mods.erase(mods.begin() + i); break; }
        cables.erase(std::remove_if(cables.begin(), cables.end(), [&](const Cable& k) { return k.from == c.id || k.to == c.id; }), cables.end());
        dirty = true; break; }
      case Command::CONNECT: { bool revived = false; for (auto& k : cables) if (k.same(c.cable) && k.dieAtZero) { k.gt = 1; k.dieAtZero = false; revived = true; }   // plugged back in while still fading out
        if (!revived) cables.push_back(c.cable); dirty = true; break; }
      case Command::DISCONNECT:
        cables.erase(std::remove_if(cables.begin(), cables.end(), [&](const Cable& k) { return k.same(c.cable); }), cables.end());
        dirty = true; break;
      case Command::ACTION: if (Module* m = byId(c.id)) m->action(c.key); break;
      case Command::PREVIEW: if (prevBuf) bufGarbage.push(prevBuf); prevBuf = c.buf; prevPos = std::max(0.0, prevA.load(std::memory_order_relaxed)); previewAt.store(c.buf ? 0.f : -1.f, std::memory_order_relaxed); break;
      case Command::SETBUF: if (Module* m = byId(c.id)) { AudioBuf* old = m->swapBuf(c.buf, c.port); if (old && !bufGarbage.push(old)) {} } else if (c.buf) bufGarbage.push(c.buf); break;
      case Command::TRIGGER: if (Module* m = byId(c.id)) { Event e = c.ev; e.offset = 0; m->events.push(c.port, e); } break;
      case Command::CLEAR: for (auto* m : mods) garbage.push(m); mods.clear(); cables.clear(); dirty = true; break;
    }
  }
  // cables that have faded right out go; a module ringing out goes once it has no cables left
  const size_t nc = cables.size(); cables.erase(std::remove_if(cables.begin(), cables.end(), [](const Cable& k) { return k.dieAtZero && k.g <= 0 && k.gt <= 0; }), cables.end()); if (cables.size() != nc) dirty = true;
  for (size_t i = 0; i < mods.size(); i++) if (mods[i]->retiring) { bool has = false; for (auto& k : cables) if (k.from == mods[i]->id) has = true;
    if (!has) { garbage.push(mods[i]); mods.erase(mods.begin() + i); i--; dirty = true; } }
}

// processing order: anything feeding a module runs before it (loops are broken with a one-block delay)
float pitchSteps(float semis, int mode, int scale) {
  if (mode == 1) return std::round(semis / 6) * 6;
  if (mode == 2) { const float a = std::fabs(semis); float best = 0, bd = 1e9f; for (float c : {0.f, 7.f, 12.f, 19.f, 24.f, 31.f, 36.f}) if (std::fabs(c - a) < bd) { bd = std::fabs(c - a); best = c; } return semis < 0 ? -best : best; }   // (the same both ways: down a fifth is -7)
  const auto& st = scales()[std::clamp(scale, 0, (int)scales().size() - 1)].steps;
  float best = 0, bd = 1e9f; for (int o = -4; o <= 3; o++) for (int x : st) { const float c = (float)(o * 12 + x); if (std::fabs(c - semis) < bd) { bd = std::fabs(c - semis); best = c; } }
  return best; }
void Engine::orderVisit(int i) {
  if (ordState[i]) return; ordState[i] = 1;
  for (auto& c : cables) { if (c.to != mods[i]->id || c.type == PType::Mod) continue;
    for (size_t j = 0; j < mods.size(); j++) if (mods[j]->id == c.from && !ordState[j]) orderVisit((int)j); }
  order.push_back(mods[i]); ordState[i] = 2;
}
void Engine::reorder() {
  order.clear(); ordState.assign(mods.size(), 0);
  for (size_t i = 0; i < mods.size(); i++) orderVisit((int)i);
  soloGates(); dirty = false;
}

// SOLO (as in SunVox): only sound-making modules (voices) can be soloed. While any voice is soloed, the other voices
// fall silent; effects, mixers and the rest keep working on whatever still reaches them
void Engine::soloGates() {
  anySolo = false; for (auto* m : mods) if (m->def->cat == Cat::Voice && m->solo.load()) anySolo = true;
  for (auto& c : cables) c.open = true;
}

void Engine::render(float* L, float* R, int n) {
  const auto t0 = std::chrono::steady_clock::now();
  int done = 0;
  while (done < n) { const int k = std::min(BLOCK, n - done); block(L + done, R + done, k); done += k; }
  const double used = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(), avail = n / (double)sr;
  for (Module* m : order) { m->cpu.store(m->cpu.load(std::memory_order_relaxed) * 0.95f + (float)(m->busy / avail) * 0.05f, std::memory_order_relaxed); m->busy = 0; }
  cpuLoad.store(cpuLoad.load() * 0.95f + (float)(used / avail) * 0.05f, std::memory_order_relaxed);
}

double wallSeconds() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

void Engine::block(float* L, float* R, int n) {
  at.store("A CHANGE", std::memory_order_relaxed); applyCommands();
  // MIDI arriving from the devices: clock ticks become pulses (24 per beat, passed on as eighth notes); the rest is kept for MIDI IN modules
  midiN = 0; midiClock = false;
  for (auto& q : midiInQ) { MidiMsg mm; while (q.pop(mm)) {
    if (mm.st == 0xF8) { if (midiLastT >= 0) { const double dt = now - midiLastT; if (dt > 0.001 && dt < 0.5) midiPer = (float)(midiPer * 0.9 + dt * 12 * 0.1); } midiLastT = now;
      midiTick = (midiTick + 1) % 12; if (midiTick == 0) midiClock = true; }
    else if (mm.st == 0xFA) midiTick = -1;
    else if (midiN < 256) midiNow[midiN++] = mm; } }
  now += n / sr;
  if (dirty) reorder();
  { int s = 0; for (auto* m : mods) if (m->def->cat == Cat::Voice && m->solo.load(std::memory_order_relaxed)) s += m->id; if (s != soloSig) { soloSig = s; soloGates(); } }   // re-gate only when solo changes
  blockNo++;
  std::fill(masterL, masterL + n, 0.f); std::fill(masterR, masterR + n, 0.f);
  auto clock = std::chrono::steady_clock::now();   // (each module's share of the work: read once as each one ends)
  for (Module* m : order) { at.store(m->def->name.c_str(), std::memory_order_relaxed);
    struct Lap { std::chrono::steady_clock::time_point& c; Module* m; ~Lap() { const auto t = std::chrono::steady_clock::now(); m->busy += std::chrono::duration<double>(t - c).count(); c = t; } } lap{clock, m};
    const ModuleDef* d = m->def;
    // effective settings: base value plus any modulation cables
    m->gl.clear(); bool dipping = false; const bool quiet = m->outLev[0].load(std::memory_order_relaxed) < 0.002f;   // nothing coming out: settings go straight there
    for (size_t k = 0; k < d->params.size(); k++) {
      const ParamDef& q = d->params[k]; float b = m->p[k].load(std::memory_order_relaxed);
      if (d->dips[k]) { float& w = m->optWas[k]; if (w < -1e8f) w = b; if (w != b) { if (m->dip > 0) { dipping = true; b = w; } else { w = b; m->dipRest = (int)((d->dips[k] == 2 ? 0.045f : 0.0065f) * sr / BLOCK); } } }   // the old choice until the dip is at its bottom
      if (!q.opts.empty() || q.act) { m->e[k] = b; m->eff[k].store(b, std::memory_order_relaxed); continue; }   // (eff too: the screen reads choices from it, as STAGE's COLOUR)
      float nn = q.toNorm(b); bool modded = false;
      const bool semis = (q.key == "pitch" || q.key == "shift" || q.key == "trans") && !q.exp && q.max - q.min == 48;   // a pitch in semitones, +-24
      for (auto& c : cables) if (c.type == PType::Mod && c.to == m->id && c.toParam == (int)k) {
        Module* s = byId(c.from); if (!s || s->turns || s->mute.load(std::memory_order_relaxed)) continue;
        const int md = s->def->paramIndex("moddepth"), mr = s->def->paramIndex("moddir");   // (a module whose own DEPTH and DIRECTION mean something else names them so)
        const int di = md >= 0 ? md : s->def->paramIndex("depth"), ri = mr >= 0 ? mr : s->def->paramIndex("dir"), si = s->def->paramIndex("steps");
        const float depth = di >= 0 ? s->e[di] : 0.5f, dir = ri >= 0 ? s->e[ri] : 0.f, v = s->modPorts && c.fromPort >= 0 && c.fromPort < 8 ? s->modOut[c.fromPort] : s->modv;
        float add = (dir < 0.5f ? v * 0.5f : dir < 1.5f ? (v + 1.f) / 2.f : -(v + 1.f) / 2.f) * depth;
        const int sm = si >= 0 ? (int)(s->e[si] + 0.5f) : 0;   // an LFO's STEPS: jumps rather than a glide
        if (sm >= 4 && depth > 1e-4f) {   // 4, 8 or 16 STEPS: that many levels across the LFO's swing, on anything
          const int lv = sm == 4 ? 4 : sm == 5 ? 8 : 16; const float lo = dir < 0.5f ? -0.5f * depth : dir < 1.5f ? 0.f : -depth;
          add = lo + std::round((add - lo) / depth * (lv - 1)) / (lv - 1) * depth;
        } else if (sm >= 1 && sm <= 3) {
          if (semis) add = pitchSteps(add * 48, sm, m->scale()) / 48;   // whole jumps of pitch
          else if (q.exp && q.hz) {   // a frequency (CUTOFF and the like): the same jumps, as musical intervals of it
            const float span = 12.f * std::log2(q.max / q.min);
            if (sm < 3) add = pitchSteps(add * span, sm, 0) / span;
            else {   // IN KEY: the frequency lands on a note of the module's key
              const float f = q.fromNorm(nn + add), note = 69.f + 12.f * std::log2(std::max(f, 1.f) / 440.f); const int rt = m->root(), sc = std::clamp(m->scale(), 0, (int)scales().size() - 1);
              float best = note, bd = 1e9f; for (int o = -1; o <= 12; o++) for (int x : scales()[sc].steps) { const float c = (float)(o * 12 + rt + x); if (std::fabs(c - note) < bd) { bd = std::fabs(c - note); best = c; } }
              add = q.toNorm(440.f * std::pow(2.f, (best - 69.f) / 12.f)) - nn;
            }
          }
        }
        nn += add; modded = true;
      }
      m->e[k] = modded ? q.fromNorm(nn) : b;
      if (d->glides[k]) { const float to = clampf(q.toNorm(m->e[k]), 0, 1); float& at = m->eN[k]; if (at < 0 || quiet) at = to; const float dn = to - at;   // at most a tenth of the way across in a block (so end to end in about 13 ms)
        if (std::fabs(dn) > 0.004f) { const float n1 = std::fabs(dn) <= 0.1f ? to : at + (dn > 0 ? 0.1f : -0.1f); m->gl.push_back({(int)k, at, n1, m->e[k]}); at = n1; } else at = to; }
      m->eff[k].store(m->e[k], std::memory_order_relaxed);
    }
    // audio inputs: the sum of every open cable into each input
    for (size_t i = 0; i < d->ins.size(); i++) { if (d->ins[i].type != PType::Audio) continue; for (auto& ch : m->in[i]) std::fill(ch.begin(), ch.begin() + n, 0.f); }
    for (auto& c : cables) {
      if (c.type != PType::Audio || c.to != m->id || !c.open || c.toPort < 0) continue;
      Module* s = byId(c.from); if (!s || c.fromPort >= (int)s->out.size()) continue;
      if (c.g == 1 && c.gt == 1) { for (int ch = 0; ch < 2; ch++) { float* dst = m->in[c.toPort][ch].data(); const float* src = s->out[c.fromPort][ch].data(); for (int i = 0; i < n; i++) dst[i] += src[i]; } }
      else {   // a cable fading in or out: about a tenth of a second end to end
        const float g0 = c.g, step = n / sr / 0.1f, g1 = c.gt > g0 ? std::min(c.gt, g0 + step) : std::max(c.gt, g0 - step);
        for (int ch = 0; ch < 2; ch++) { float* dst = m->in[c.toPort][ch].data(); const float* src = s->out[c.fromPort][ch].data(); for (int i = 0; i < n; i++) dst[i] += src[i] * (g0 + (g1 - g0) * (i + 1) / n); }
        const_cast<Cable&>(c).g = g1; }
    }
    for (size_t i = 0; i < d->ins.size(); i++) if (d->ins[i].type == PType::Audio) for (auto& ch : m->in[i]) for (int k = 0; k < n; k++) if (const float x = ch[k]; !(std::fabs(x) < 64.f)) ch[k] = x > 0 ? 64.f : x < 0 ? -64.f : 0.f;   // feedback running away stops here (36 dB over full), so nothing downstream is left roaring
    if (d->keyIdx >= 0) {   // the KEY socket: the key of whatever KEY JOURNEY is patched in (it ran first)
      int kr = -1, ks = -1, sm = 0; for (auto& c : cables) if (c.to == m->id && c.toPort == KEY_PORT && c.type == PType::Trig) if (Module* s = byId(c.from)) if (s->keyOut >= 0) { kr = s->keyOut; ks = s->scaleOut; sm = s->softOut; }
      m->keyIn.store(kr, std::memory_order_relaxed); m->scaleIn.store(ks, std::memory_order_relaxed); m->softIn = sm; }
    m->blockStart(n);
    // render, stopping at each trigger so notes start on the exact sample
    EventQueue q = m->events; m->events.n = 0;
    int idx[MAX_EVENTS]; for (int i = 0; i < q.n; i++) { int j = i; while (j > 0 && q.ev[idx[j - 1]].offset > q.ev[i].offset) { idx[j] = idx[j - 1]; j--; } idx[j] = i; }   // in time order
    int at = 0;
    auto part = [&](int a, int b) {   // (settings on the move: in short runs, a little further each time)
      if (m->gl.empty()) { pos = a; m->render(a, b); return; }
      for (int i = a; i < b;) { const int j = std::min(b, (i / 8 + 1) * 8); for (auto& g : m->gl) { const float u = (float)j / n; m->e[g.k] = u >= 1 && std::fabs(g.n1 - clampf(d->params[g.k].toNorm(g.to), 0, 1)) < 1e-6f ? g.to : d->params[g.k].fromNorm(g.n0 + (g.n1 - g.n0) * u); } pos = i; m->render(i, j); i = j; } };
    for (int ii = 0; ii < q.n; ii++) { const int i = idx[ii]; const int off = std::min(std::max(q.ev[i].offset, 0), n - 1);
      if (off > at) { part(at, off); at = off; }
      pos = at;
      if (q.port[i] == KEY_PORT) continue;   // the KEY socket's pulses only show on the cable
      if (q.port[i] == SWITCH_PORT) { const int a = q.ev[i].sw >= 0 ? q.ev[i].sw : 2; m->mute.store(a == 0 ? true : a == 1 ? false : !m->mute.load()); continue; }   // the SWITCH socket: on, off, or over; any other trigger turns it over
      if (q.port[i] == 0 && q.ev[i].vel > 0 && q.ev[i].note > 0) m->waveHz = std::max(30.f, mtof(q.ev[i].note));
      for (auto& g : m->gl) m->e[g.k] = g.to;   // (a note starts with the settings as they've been set, not part way there)
      if (q.port[i] == 0 && m->bypass.load(std::memory_order_relaxed) && d->notesPass()) { m->passing = true; m->emit(0, q.ev[i]); m->passing = false; }
      m->trig(q.port[i], q.ev[i]); }
    if (at < n) part(at, n);
    for (auto& g : m->gl) m->e[g.k] = d->params[g.k].fromNorm(g.n1);
    if (d->lpCut >= 0 && !m->out.empty()) {   // CUTOFF and RES (fully open: nothing)
      const float fc = m->e[d->lpCut], rs = m->e[d->lpRes];
      if (fc < 19500 || rs > 0.01f) {   // moved from where it was to where it is now across the block, re-tuned every 8 samples (it jumped once a block: a zipper when swept)
        const float f0 = m->lpSig[0] > 0 ? m->lpSig[0] : fc, r0 = m->lpSig[0] > 0 ? m->lpSig[1] : rs; m->lpSig[0] = fc; m->lpSig[1] = rs;
        for (int j = 0; j < n; j += 8) { const float t = (float)std::min(n, j + 8) / n;
          if (f0 != fc || r0 != rs || j == 0) m->postLp.set(Biquad::LP, f0 * std::pow(fc / f0, t), 0.7f + (r0 + (rs - r0) * t) * (r0 + (rs - r0) * t) * 9, sr);
          for (int ch = 0; ch < 2; ch++) { float* o = m->out[0][ch].data(); for (int i = j; i < std::min(n, j + 8); i++) o[i] = (float)m->postLp.run(o[i], ch); } } }
      else m->lpSig[0] = -1; }
    { const float b1 = m->bypass.load(std::memory_order_relaxed) ? 1.f : 0.f, b0 = m->byNow;   // BYPASS: fade over to the dry sound
      if ((b0 > 0 || b1 > 0) && !d->ins.empty() && d->ins[0].type == PType::Audio && !m->out.empty()) { const float step = n / sr / 0.08f, bb = b1 > b0 ? std::min(b1, b0 + step) : std::max(b1, b0 - step); m->byNow = bb;
        for (int ch = 0; ch < 2; ch++) { float* o = m->out[0][ch].data(); const float* x = m->in[0][ch].data(); for (int i = 0; i < n; i++) { const float t = b0 + (bb - b0) * (i + 1) / n; o[i] = o[i] * (1 - t) + x[i] * t; } } } }
    if (d->panIdx >= 0) {   // PAN, ramped across the block so an LFO can sweep it smoothly. Voices move across; effects balance
      const float p1 = clampf(m->e[d->panIdx], -1, 1), p0 = m->panNow; m->panNow = p1;
      if (std::fabs(p0) > 1e-4f || std::fabs(p1) > 1e-4f) { const bool voice = d->cat == Cat::Voice;
        for (auto& o : m->out) { float* L = o[0].data(); float* R = o[1].data();
          for (int i = 0; i < n; i++) { const float pp = p0 + (p1 - p0) * (i + 1) / n, a = std::fabs(pp), l = L[i], r = R[i];
            if (pp > 0) { L[i] = l * (1 - a); R[i] = voice ? r + l * a * 0.5f : r; } else { R[i] = r * (1 - a); L[i] = voice ? l + r * a * 0.5f : l; } } } } }
    { const float g1 = m->sceneGain.load(std::memory_order_relaxed); if (g1 < 0.9999f || m->sceneNow < 0.9999f) { const float k = 1 - std::exp(-1.f / (0.03f * sr)); float g = m->sceneNow;   // SCENES: faded part way
      for (int i = 0; i < n; i++) { g += (g1 - g) * k; for (auto& o : m->out) { o[0][i] *= g; o[1][i] *= g; } } m->sceneNow = g > 0.9999f && g1 >= 0.9999f ? 1.f : g; } }
    for (size_t op = 0; op < d->outs.size() && op < 8; op++) if (d->outs[op].type == PType::Audio && op < m->out.size()) {
      float pk = 0; for (int ch = 0; ch < 2; ch++) { const float* o = m->out[op][ch].data(); for (int i = 0; i < n; i += 4) pk = std::max(pk, std::fabs(o[i])); }
      const float was = m->outLev[op].load(std::memory_order_relaxed); m->outLev[op].store(std::max(pk, was * 0.97f), std::memory_order_relaxed); }
    m->t += n / sr; m->processed = blockNo;
    if (m->retiring) {   // ringing out: once it's quiet (or after 20 s), fade its cables away; when none are left, it goes
      float pk = 0; for (auto& op : m->out) for (auto& ch : op) for (int i = 0; i < n; i++) pk = std::max(pk, std::fabs(ch[i]));
      m->retireT += n / sr; m->quietT = pk < 1e-4f ? m->quietT + n / sr : 0;
      // voices, and modules that hold a sound (which could loop for ever), get a second for their release; effects ring out
      const bool holds = d->cat == Cat::Voice || d->type == "looper" || d->type == "stretch";
      if (m->quietT > 0.3f || m->retireT > (holds ? 1.f : 20.f)) for (auto& k : cables) if (k.from == m->id && !k.dieAtZero) { k.gt = 0; k.dieAtZero = true; } }
    const bool silent = (m->mute.load(std::memory_order_relaxed) && d->cat != Cat::Out) || (anySolo && d->cat == Cat::Voice && !m->solo.load(std::memory_order_relaxed));
    if (dipping || m->dip < 1) { const bool rest = !dipping && m->dipRest > 0; if (rest) m->dipRest--; const float d0 = m->dip, d1 = rest ? 0.f : clampf(d0 + (dipping ? -1.f : 1.f) * n / sr / 0.004f, 0, 1); m->dip = d1; for (auto& o : m->out) for (auto& ch : o) for (int i = 0; i < n; i++) ch[i] *= d0 + (d1 - d0) * (i + 1) / n; }
    if (m->t <= n / sr * 1.5) m->muteNow = silent ? 0.f : 1.f;   // (its first block: as it is, at once)
    if (m->muteNow != (silent ? 0.f : 1.f)) { const float g0 = m->muteNow, g1 = clampf(g0 + (silent ? -1.f : 1.f) * n / sr / 0.008f, 0, 1); m->muteNow = g1; for (auto& o : m->out) for (auto& ch : o) for (int i = 0; i < n; i++) ch[i] *= g0 + (g1 - g0) * (i + 1) / n; }
    else if (silent) { for (auto& o : m->out) for (auto& ch : o) std::fill(ch.begin(), ch.begin() + n, 0.f); for (auto& lv : m->outLev) lv.store(0, std::memory_order_relaxed); }
    if (d->scope && !m->out.empty()) { if (m->waveAt >= 60 && m->waveWait < -12000 && m->wavePk < 2e-4f && m->waveWait > -1000000) { for (auto& q : m->wave) q.store(0, std::memory_order_relaxed); m->waveWait = -1000001; }   // gone quiet: flat, and ready for the next sound
      if (m->waveWait < -2000000) m->waveWait = -1000001;
      // the displays: starts where the sound rises past a fifth of its height, so the picture holds still, and clicks far apart are caught rather than the silence between; about 20 a second
      const bool hasIn = d->cat == Cat::Proc && !m->in.empty(); const float *L = m->out[0][0].data(), *R = m->out[0][1].data(); const int skip = std::max(1, (int)(2 * sr / m->waveHz / 60)); float pk = 0; { float o = 0; for (int i = 0; i < n; i++) o = std::max(o, std::fabs(L[i] + R[i]) * 0.5f); m->wavePk = std::max(o, m->wavePk * std::exp(-n / sr / 0.6f)); } const float th = m->wavePk * 0.2f;
      for (int i = 0; i < n; i++) { const float x = 0.5f * (L[i] + R[i]), xi = hasIn ? 0.5f * (m->in[0][0][i] + m->in[0][1][i]) : 0; pk = std::max(pk, std::fabs(xi));
        if (m->waveAt >= 60) { if (--m->waveWait < 0 && ((m->wavePrev <= th && x > th) || (m->waveWait < -1500 && std::fabs(x) > th && th > 1e-5f))) { m->waveAt = 0; m->waveN = 0; m->waveTop = m->waveTopIn = 0; } }
        if (m->waveAt < 60) { if (std::fabs(x) > std::fabs(m->waveTop)) m->waveTop = x; if (std::fabs(xi) > std::fabs(m->waveTopIn)) m->waveTopIn = xi; }   // (the furthest it gets in each step, so not even a single click is missed)
        if (m->waveAt < 60 && ++m->waveN >= skip) { m->waveN = 0; m->wave[m->waveAt].store(m->waveTop, std::memory_order_relaxed); m->wave[60 + m->waveAt].store(m->waveTopIn, std::memory_order_relaxed); m->waveTop = m->waveTopIn = 0; if (++m->waveAt >= 60) m->waveWait = (int)(sr * 0.045f); }
        m->wavePrev = x; }
      m->inLev.store(std::max(pk, m->inLev.load(std::memory_order_relaxed) * 0.97f), std::memory_order_relaxed); }
    const float f = m->flash.load(std::memory_order_relaxed); if (f > 0) m->flash.store(std::max(0.f, f - n / sr), std::memory_order_relaxed);
  }
  // BLEND TO: the session being left plays on in its own engine, fading out as this one fades in, keeping the loudness level
  // (an engine played inside another, as the one being left, doesn't blend itself: so CANCEL can turn a blend round seamlessly)
  if (Engine* src = nested ? nullptr : blendSrc.load(std::memory_order_acquire)) {
    if (!blendBegun) { blendBegun = true; src->recOn.store(false, std::memory_order_release);   // its recording carries on here,
      comp = src->comp; }   // and its limiter, just as it was, the sound it was holding back too (so the switch itself changes nothing)
    src->nested = true; src->block(blendL, blendR, n); src->nested = false;
    const double to = blendTo.exchange(-1); if (to >= 0) blendLen = blendPos + std::max(0.05, to) * sr;   // NOW
    const float set = blendSetTo.exchange(-1); if (set >= 0) blendAim = std::min(1.0, (double)set) * blendLen;   // by hand: glides there (a sweep end to end in 0.15 s at most), so no clicks
    const bool run = blendRun.load(std::memory_order_relaxed);
    for (int i = 0; i < n; i++) { const double u = std::min(1.0, blendPos / blendLen); const float a = (float)(u * (PI / 2));
      masterL[i] = masterL[i] * std::sin(a) + blendL[i] * std::cos(a); masterR[i] = masterR[i] * std::sin(a) + blendR[i] * std::cos(a); if (blendAim >= 0) { const double st = blendLen / (0.15 * sr); if (std::fabs(blendAim - blendPos) <= st) { blendPos = blendAim; blendAim = -1; } else blendPos += blendAim > blendPos ? st : -st; } else if (run && blendPos < blendLen) blendPos += 1; }
    blendAt.store((float)std::min(1.0, blendPos / blendLen), std::memory_order_relaxed); }
  else if (blendBegun && !nested) { blendBegun = false; blendAt.store(-1, std::memory_order_relaxed); }
  // the master: a gentle compressor and a safety limit, then out to the sound card
  comp.sr = sr; if (!nested) comp.process(masterL, masterR, n);   // (one played inside another goes through that one's compressor, not twice)
  float pk = 0;
  for (int i = 0; i < n; i++) { L[i] = masterL[i]; R[i] = masterR[i]; pk = std::max(pk, std::max(std::fabs(L[i]), std::fabs(R[i]))); }
  if (recOn.load(std::memory_order_acquire) && !recBuf.empty()) {   // RECORD: copy the master into the ring the screen thread empties
    const long N = (long)recBuf.size() / 2; long w = recW.load(std::memory_order_relaxed);
    for (int i = 0; i < n; i++, w++) { recBuf[(w % N) * 2] = L[i]; recBuf[(w % N) * 2 + 1] = R[i]; }
    recW.store(w, std::memory_order_release); }
  if (prevBuf) {   // the sound browser's (and editor's) preview, added after the recorder so it never ends up in a recording
    const AudioBuf& b = *prevBuf; const double step = b.sr / sr; const long len = (long)b.d.size();
    const std::vector<float>& br = b.R();   // a stereo sound: its right; mono: the same again
    const bool loop = prevLoop.load(std::memory_order_relaxed); const double A = std::max(0.0, std::min((double)len - 2, prevA.load(std::memory_order_relaxed)));
    double E = prevE.load(std::memory_order_relaxed); E = E < 0 ? (double)len - 1 : std::max(A + 1, std::min((double)len - 1, E));
    bool done = len < 2; if (prevPos < A) prevPos = A;
    for (int i = 0; i < n && !done; i++) {
      if (prevPos >= E) { if (loop && E - A > 8 * step) prevPos = A + std::fmod(prevPos - A, E - A); else { done = true; break; } }
      const long k = (long)prevPos; if (k + 1 >= len) { done = true; break; }
      const float fr = (float)(prevPos - k), x = (b.d[k] + (b.d[k + 1] - b.d[k]) * fr) * 0.7f, xr = (br[k] + (br[k + 1] - br[k]) * fr) * 0.7f;
      const float fade = std::min(1.f, (float)std::min(prevPos - A, E - prevPos) / 64.f);   // no clicks at the ends (or going round)
      L[i] = clampf(L[i] + x * fade, -1, 1); R[i] = clampf(R[i] + xr * fade, -1, 1); prevPos += step; }
    if (done) { bufGarbage.push(prevBuf); prevBuf = nullptr; previewAt.store(-1, std::memory_order_relaxed); }
    else previewAt.store((float)(prevPos / len), std::memory_order_relaxed); }
  outPeak.store(std::max(pk, outPeak.load(std::memory_order_relaxed) * 0.995f), std::memory_order_relaxed);
}

}  // namespace tb
