#include <map>
#include <set>
// Timbient native: drawing the patch and handling the pointer (see ui.h)
#include "ui.h"
#include <chrono>
#include "help.h"
#include "../engine_mi/mi_labels.h"
#include "../engine/params.h"
#include <cmath>
#include <ctime>
#include <cstdio>

namespace tb {
static inline bool modulatable(const ParamDef& q) { return q.opts.empty() && !q.act && !q.noMod; }   // levels can be moved by mod cables; choices and buttons cannot


static const int HEAD = 8, ROW = 7, FOOT = 9;
#define TOP topH   // the top bar: one row, or two when it all won't fit on one (Ui::topH)
static int catCol(Cat c) { switch (c) { case Cat::Trig: return 24; case Cat::Voice: return 7; case Cat::Proc: return 17; case Cat::Mod: return 11; case Cat::Misc: return 54; default: return 9; } }
// TRACKER, NOTE LOOPER: moving BPM while TEMPO is SHARED makes it OWN, starting from the session's tempo
static void takeOwnTempo(UiMod* u, int k, Engine& eng) { const ModuleDef* d = u->m->def; if (d->params[k].key != "bpm") return;   /* (CLOCK too: its BPM never moves the session's tempo) */ const int si = d->paramIndex("sync");
  if (si < 0 || u->m->p[si].load() < 0.5f || u->m->clockedIn.load()) return; u->m->p[si].store(0); u->m->p[k].store(roundBpm(eng.tempo.bpm.load())); }
static void clockToTempo(UiMod* u, int k, Engine& eng);
// TAP: the speed controls follow taps in rhythm (three or more). What a tap gap means for each:
// 0 not tappable, 1 BPM, 2 steps a second (shown as BPM), 3 seconds, 4 Hz
static int tapKind(const ModuleDef* d, const ParamDef& q) {
  if (q.key == "bpm") return 1;
  if ((d->type == "clump" && q.key == "speed") || (d->type == "hops" && q.key == "rate")) return 2;
  if ((d->type == "echo" && q.key == "time") || (d->type == "lfo" && q.key == "rate") || (d->type == "rand" && q.key == "rate")) return 3;
  if (d->type == "phaser" && q.key == "rate") return 4;
  return 0; }
bool Ui::tapRow(UiMod* u, int k) {
  const ModuleDef* d = u->m->def; const ParamDef& q = d->params[k]; const int kind = tapKind(d, q); if (!kind) return false;
  const double now = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
  if (tapM != u || tapK != k) { tapTimes.clear(); tapM = u; tapK = k; }
  if (!tapTimes.empty() && now - tapTimes.back() > 4) tapTimes.clear();   // a long pause: starting again
  tapTimes.push_back(now); if (tapTimes.size() > 5) tapTimes.erase(tapTimes.begin());
  if (tapTimes.size() < 3) return false;   // the first two taps behave as before
  std::vector<double> gaps; for (size_t i = 1; i < tapTimes.size(); i++) gaps.push_back(tapTimes[i] - tapTimes[i - 1]);
  std::vector<double> srt = gaps; std::sort(srt.begin(), srt.end()); const double med = srt[srt.size() / 2];
  double sum = 0; int nn = 0; for (double g : gaps) if (g > med * 0.6 && g < med * 1.6) { sum += g; nn++; }   // a stray slow (or quick) tap is left out
  if (nn < 2 || med < 0.05) return false;
  const double gap = sum / nn; float v = 0;
  switch (kind) { case 1: v = (float)(60 / gap); break; case 2: v = (float)(1 / gap); break; case 3: v = (float)gap; break; default: v = (float)(1 / gap); break; }
  v = clampf(v, q.min, q.max); if (kind == 1) v = roundBpm(v); else if (kind == 2) v = roundBpm(v * 60) / 60;   // tempos in tenths
  takeOwnTempo(u, k, *eng); u->m->p[k].store(v); clockToTempo(u, k, *eng);
  char b[48]; if (kind <= 2) std::snprintf(b, 48, "TAP %s BPM", bpmText(kind == 1 ? v : v * 60).c_str()); else if (kind == 3) std::snprintf(b, 48, "TAP %.2f S", v); else std::snprintf(b, 48, "TAP %.2f HZ", v);
  status(d->name + "  " + q.label + "  " + b, 1.5f); changed(); return true;
}
static bool euclidHit(int i, int steps, int hits, int rot) { if (steps < 1 || hits < 1) return false; if (hits >= steps) return true; const int k = ((i - rot) % steps + steps) % steps; return (k * hits) % steps < hits; }   // as EUCLID DRUMS plays it
// modules whose TYPE (or MODE) list has light kinds then heavier ones: the key, where the heavy ones start (past the end: none) and the help prefix
struct TypeInfo { const char* type; const char* key; int from; const char* prefix; };
static const TypeInfo TYPE_INFO[] = {{"reverb", "type", 8, "VERB "}, {"echo", "type", 6, "ECHO "}, {"pitchshift", "mode", 3, "PITCH "}, {"filter", "type", 5, "FILTER "}, {"amp", "type", 6, "DRIVE "}, {"phaser", "type", 4, "MOVE "}, {"pluck", "type", 5, "PLUCK "}, {"resonator", "type", 3, "RES "}, {"pad", "type", 2, "PAD "}, {"analog", "type", 2, "ANALOG "}, {"breath", "type", 3, "BREATH "}, {"formant", "type", 1, "FORMANT "}, {"fold", "type", 1, "FOLD "}, {"tape", "type", 4, "TAPE "}, {"comp", "type", 4, "COMP "}};
static const TypeInfo* typeInfo(const std::string& ty, const std::string& key) { for (const TypeInfo& t : TYPE_INFO) if (ty == t.type && key == t.key) return &t; return nullptr; }
// REVERB: a new TYPE brings its usual DECAY (a ROOM doesn't ring for 6 seconds); INFINITE stays INFINITE
static const float VERB_DEC[13] = {0.9f, 2.5f, 6, 10, 10, 8, 8, 1.5f, 12, 5, 10, 14, 14};   // each TYPE's usual DECAY
// where a setting starts out (REVERB's DECAY: its TYPE's usual length)
static float defaultOf(const UiMod& u, int k) { const ModuleDef* d = u.m->def; if (d->type == "reverb" && d->params[k].key == "decay") return VERB_DEC[std::max(0, std::min(12, (int)std::lround(u.m->p[d->paramIndex("type")].load())))]; return d->params[k].def; }
static void verbTypeSet(UiMod* u, int k, float old, float v) {
  const ModuleDef* d = u->m->def; if (d->params[k].key == "fkey" && old < 0.5f && v > 0.5f) { u->m->p[d->paramIndex("home")].store((float)u->m->eng->key.root.load()); u->m->p[d->paramIndex("homesc")].store((float)u->m->eng->key.scale.load()); }   // TRACKER's FOLLOW KEY: the notes were written in the key it's in as this goes on
  if (d->type != "reverb" || d->params[k].key != "type" || std::lround(old) == std::lround(v)) return;
  const int di = d->paramIndex("decay"), t = std::max(0, std::min(12, (int)std::lround(v)));
  if (di >= 0 && u->m->p[di].load() < 99.f) u->m->p[di].store(VERB_DEC[t]); }
static int typeCol(PType t) { return t == PType::Audio ? 43 : t == PType::Trig ? 44 : 45; }

// the ADD menu, in the web version's order (types not built yet are skipped)
static const std::vector<std::pair<std::string, std::vector<std::string>>> MENU = {
  {"RHYTHM", {"clock", "tracker", "sixteen", "keys", "clump", "bursts", "orbits", "hops", "walker", "tombola", "tools", "nloop", "journey", "midi", "midiout", "qwerty"}},
  {"VOICES", {"tone", "pluck", "epiano", "mi", "click", "euclid", "analog", "acid", "pad", "formant", "breath", "additive", "fold", "sample", "breaks", "bow", "complex", "pulsar", "drone", "chaos", "radio", "noinput", "audioin"}},
  {"PROCESS", {"amp", "vca", "filter", "phaser", "echo", "reverb", "pitchshift", "stretch", "resonator", "ducker", "looper", "tape", "comp", "limit", "mixer", "xfade", "level", "listen", "pitchnotes", "spectrum"}},
  {"MOD", {"lfo", "env", "rand", "follow", "knobs"}},
  {"MISC", {"notes", "stage", "lens", "scenes"}}};

// ---------------- building ----------------
UiMod* Ui::add(const std::string& type, int x, int y, int id) {
  if (id <= 0 || byId(id)) id = nextId++; else nextId = std::max(nextId, id + 1);
  Module* m = eng->create(type, id); if (!m) return nullptr;
  auto u = std::make_unique<UiMod>(); u->m = m; u->x = x; u->y = y; u->cables = &cables; UiMod* r = u.get(); mods.push_back(std::move(u)); eng->add(m); return r;
}
void Ui::remove(UiMod* u) {
  const int id = u->m->id;
  cables.erase(std::remove_if(cables.begin(), cables.end(), [&](const UiCable& c) { return c.from == id || c.to == id; }), cables.end());
  eng->remove(id);   // the engine frees the module once it has stopped using it
  mods.erase(std::remove_if(mods.begin(), mods.end(), [&](const std::unique_ptr<UiMod>& p) { return p.get() == u; }), mods.end());
  drag = Drag(); picked.erase(std::remove(picked.begin(), picked.end(), id), picked.end());
}
// the pitch settings a tap (not a drag) opens octave jumps on: PITCH everywhere, TRANSPOSE on MIDI OUT and NOTE LOOPER, PITCH SHIFT's SHIFT
bool Ui::octaveJumps(const ModuleDef* d, const std::string& k) { return k == "pitch" || ((d->type == "midiout" || d->type == "nloop") && k == "trans") || (d->type == "pitchshift" && k == "shift"); }
// ---- the selection ----
void Ui::pickToggle(int id) { if (isPicked(id)) picked.erase(std::remove(picked.begin(), picked.end(), id), picked.end()); else picked.push_back(id);
  status(picked.empty() ? std::string("NOTHING SELECTED") : std::to_string(picked.size()) + " SELECTED: DRAG A TITLE TO MOVE THEM, RIGHT-CLICK FOR MORE", 2.5f); }
void Ui::pickAll() { picked.clear(); for (auto& u : mods) picked.push_back(u->m->id); status(std::to_string(picked.size()) + " SELECTED", 1.5f); }
std::vector<int> Ui::pickedOrTouched() const { if (!picked.empty()) return picked; if (byId(lastTouched) && lastTouched != PAD_ID) return {lastTouched}; return {}; }
void Ui::deletePicked() {
  std::vector<int> ids; for (int id : picked) if (const UiMod* u = byId(id)) if (!u->m->def->fixed) ids.push_back(id); if (ids.empty()) return;
  Dropdown q; q.items = {"DELETE " + std::to_string(ids.size()) + (ids.size() > 1 ? " MODULES?" : " MODULE?"), "YES, DELETE", "NO, KEEP THEM"}; q.title = 0; q.danger = 1; q.x = (int)lastPX + 4; q.y = (int)lastPY + 4;
  q.pick = [this, ids](int i) { if (i != 1) return; for (int id : ids) if (UiMod* u = byId(id)) removeGently(u); picked.clear(); status("REMOVED " + std::to_string(ids.size()) + (ids.size() > 1 ? " MODULES" : " MODULE")); changed(); }; openDropdown(q); }
bool Ui::connect(UiMod* a, int fp, UiMod* b, int tp) {
  if (!a || !b || a == b || fp < 0 || tp < 0 || fp >= (int)a->m->def->outs.size()) return false;
  if (tp != SWITCH_PORT && tp != KEY_PORT && (tp >= (int)b->m->def->ins.size() || a->m->def->outs[fp].type != b->m->def->ins[tp].type)) return false;   // (sound to sound, notes to notes: whatever a file says)
  if (tp == SWITCH_PORT && (a->m->def->outs[fp].type != PType::Trig || !hasSwitch(*b))) return false;
  if (tp == KEY_PORT && (a->m->def->outs[fp].name != "KEY" || !hasKey(*b))) { status("THE KEY SOCKET TAKES A KEY JOURNEY'S KEY", 3); return false; }
  for (auto& c : cables) if (c.from == a->m->id && c.fromPort == fp && c.to == b->m->id && c.toPort == tp) return false;
  Cable c; c.from = a->m->id; c.fromPort = fp; c.to = b->m->id; c.toPort = tp; c.type = a->m->def->outs[fp].type; if (c.type == PType::Audio && !fullAtOnce) c.g = 0;   // audio fades in
  eng->connect(c);
  cables.push_back({c.from, fp, c.to, tp, -1, c.type}); return true;
}
bool Ui::connect(UiMod* a, const std::string& op, UiMod* b, const std::string& ip) { return a && b && connect(a, a->m->def->outIndex(op), b, b->m->def->inIndex(ip)); }
bool Ui::modulate(UiMod* s, UiMod* d, int pk, int port) {
  const int op = port >= 0 && port < (int)s->m->def->outs.size() && s->m->def->outs[(size_t)port].type == PType::Mod ? port : s->m->def->outIndex("MOD") >= 0 ? s->m->def->outIndex("MOD") : s->m->def->outIndex("CC"); if (pk < 0 || op < 0 || s == d || !modulatable(d->m->def->params[pk])) return false;
  for (auto& c : cables) if (c.type == PType::Mod && c.from == s->m->id && c.fromPort == op && c.to == d->m->id && c.toParam == pk) return false;
  Cable c; c.from = s->m->id; c.fromPort = op; c.to = d->m->id; c.toParam = pk; c.type = PType::Mod; eng->connect(c);
  cables.push_back({c.from, op, c.to, -1, pk, PType::Mod}); cables.back().turns = s->m->turns; if (s->m->turns) knobSync(*s); return true;
}
void Ui::unplug(const UiCable& k) {
  Cable c; c.from = k.from; c.fromPort = k.fromPort; c.to = k.to; c.toPort = k.toPort; c.toParam = k.toParam; c.type = k.type;
  if (c.type == PType::Audio) eng->fade(c, 0, true); else eng->disconnect(c);   // audio fades out (no click)
  cables.erase(std::remove_if(cables.begin(), cables.end(), [&](const UiCable& x) { return x.from == k.from && x.fromPort == k.fromPort && x.to == k.to && x.toPort == k.toPort && x.toParam == k.toParam && x.type == k.type; }), cables.end());
}
// the × on a module: it goes without a gap in the music. An effect in the middle of a chain is bridged (what fed it now
// goes straight on to where it went, fading in), and anything that makes sound rings out before it's gone
void Ui::removeGently(UiMod* u) {
  const int id = u->m->id; const ModuleDef* d = u->m->def;
  const bool fx = !d->ins.empty() && d->ins[0].type == PType::Audio && !d->outs.empty() && d->outs[0].type == PType::Audio;
  if (fx) { std::vector<UiCable> ins, outs; for (auto& c : cables) { if (c.to == id && c.type == PType::Audio && c.toPort == 0) ins.push_back(c); if (c.from == id && c.type == PType::Audio && c.fromPort == 0) outs.push_back(c); }
    for (auto& a : ins) for (auto& b : outs) { UiMod *s = byId(a.from), *t = byId(b.to); if (s && t) connect(s, a.fromPort, t, b.toPort); } }
  if (const int ni = d->inIndex("NOTES IN"), no = d->outIndex("NOTES OUT"); ni >= 0 && no >= 0) {   // TRIG TOOLS and NOTE LOOPER: what they stood between is joined up again
    std::vector<UiCable> ins, outs; for (auto& c : cables) { if (c.to == id && c.type == PType::Trig && c.toPort == ni) ins.push_back(c); if (c.from == id && c.type == PType::Trig && c.fromPort == no) outs.push_back(c); }
    for (auto& a : ins) for (auto& b : outs) { UiMod *s = byId(a.from), *t = byId(b.to); if (s && t) connect(s, a.fromPort, t, b.toPort); } }
  cables.erase(std::remove_if(cables.begin(), cables.end(), [&](const UiCable& c) { return c.from == id || c.to == id; }), cables.end());
  eng->retire(id);
  mods.erase(std::remove_if(mods.begin(), mods.end(), [&](const std::unique_ptr<UiMod>& p) { return p.get() == u; }), mods.end());
  drag = Drag(); selOn = false; picked.erase(std::remove(picked.begin(), picked.end(), id), picked.end());
}
void Ui::set(UiMod* m, const std::string& k, float v) { const int i = m->m->def->paramIndex(k); if (i >= 0) m->m->p[i].store(v); }
void Ui::clearPatch() { for (auto& u : mods) eng->remove(u->m->id); mods.clear(); cables.clear(); drag = Drag(); picked.clear(); dd.reset(); menuOpen = false;
  midiMaps.erase(std::remove_if(midiMaps.begin(), midiMaps.end(), [](const MidiMap& m) { return !m.global; }), midiMaps.end()); for (auto& m : midiMaps) { m.mod = 0; m.engaged = false; m.fb = -1; } cancelLearn(); }   // (EVERY SESSION mappings stay)

void Ui::stashPatch(Stash& s) {
  s.mods = std::move(mods); s.cables = std::move(cables); mods.clear(); cables.clear(); picked.clear(); s.viewX = viewX; s.viewY = viewY; s.nextId = nextId; s.eng = eng; s.held = true;
  s.maps.clear(); for (auto& m : midiMaps) if (!m.global) s.maps.push_back(m);
  midiMaps.erase(std::remove_if(midiMaps.begin(), midiMaps.end(), [](const MidiMap& m) { return !m.global; }), midiMaps.end()); for (auto& m : midiMaps) { m.mod = 0; m.engaged = false; m.fb = -1; }
  drag = Drag(); dd.reset(); menuOpen = false; cancelLearn(); }
void Ui::unstashPatch(Stash& s) {
  if (!s.held) return; picked.clear(); mods = std::move(s.mods); cables = std::move(s.cables); s.mods.clear(); s.cables.clear(); viewX = s.viewX; viewY = s.viewY; nextId = s.nextId; if (s.eng) eng = s.eng;
  for (auto& m : midiMaps) { m.mod = 0; m.engaged = false; m.fb = -1; } for (auto& m : s.maps) midiMaps.push_back(m); s.maps.clear(); s.held = false;
  drag = Drag(); dd.reset(); menuOpen = false; cancelLearn(); }

// a patch in the spirit of your session, so there's something to listen to straight away
void Ui::demoPatch() {
  auto col = [&](int x, std::vector<std::string> types) { std::vector<UiMod*> v; int y = 16; for (auto& t : types) { UiMod* u = add(t, x, y); v.push_back(u); y += geom(*u).h + 5; } return v; };
  auto c1 = col(6, {"clump", "orbits", "clock"}), c2 = col(86, {"pluck", "tone"}), c3 = col(166, {"pad", "additive"}), c4 = col(246, {"echo", "filter", "lfo"}), c5 = col(326, {"mixer"}), c6 = col(406, {"reverb", "ducker"}), c7 = col(486, {"out"});
  UiMod *clump = c1[0], *orb = c1[1], *clk = c1[2], *pl = c2[0], *fm = c2[1], *pad = c3[0], *bell = c3[1], *echo = c4[0], *filt = c4[1], *lfo = c4[2], *mix = c5[0], *verb = c6[0], *duck = c6[1], *out = c7[0];
  set(clump, "oct", 5); set(clump, "mutate", 1); set(clump, "speed", 2.5f); set(pl, "tone", 0.08f); set(pad, "cut", 420); set(verb, "decay", 10); set(verb, "mix", 0.5f);
  set(duck, "dip", 20); set(duck, "curve", 1); set(duck, "rbeats", 3); set(clk, "bpm", 60); set(clk, "sync", 0); set(fm, "decay", 1.6f);
  set(lfo, "rate", 20); set(pad, "air", 0.05f);
  connect(clump, "TRIG", pl, "TRIG"); connect(clump, "TRIG", fm, "TRIG"); connect(orb, "TRIG", pad, "TRIG"); connect(orb, "TRIG", bell, "TRIG");
  connect(pl, "OUT", echo, "IN"); connect(fm, "OUT", echo, "IN"); connect(echo, "OUT", mix, "1"); connect(pad, "OUT", filt, "IN"); connect(filt, "OUT", mix, "2"); connect(bell, "OUT", mix, "3");
  connect(mix, "OUT", verb, "IN"); connect(verb, "OUT", duck, "IN"); connect(duck, "OUT", out, "IN"); connect(clk, "BAR", duck, "TRIG");
  modulate(lfo, filt, filt->m->def->paramIndex("cut"));
}

// ---------------- geometry and hit testing ----------------
static int trLen(Module* m) { return std::max(1, std::min(Module::SEQ_MAX, (int)m->p[3].load())); }
static int trCols(Module*) { return 4; }   // the TRACKER always has four
static int trShown(Module* m) { return trLen(m); }   // only its STEPS (notes past the end are kept, but out of sight until STEPS reaches them)
static constexpr int TR_VIS = 4;   // columns on show at once
static int trHead(Module* m) { return trCols(m) > 1 ? 7 : 0; }   // with more than one column: a strip numbering those on show, with < and > to move along
static int trRows(Module* m) { return std::min(16, trShown(m)); }   // the Tracker grows with its STEPS, up to 16; beyond that it scrolls
// THE ORDER OF THE ROWS (only how they're shown: sessions keep the stored order, by name). Every module reads the same:
// VOICES; a big RECORD button; the settings that change what the others do (SOURCE, SYNC with BPM, KEY and SCALE...);
// its buttons (CLEAR last); what it does (PITCH with GLIDE under it...); tone (CUTOFF, RES); setup (CHANNELS); and
// PAN, WIDTH, LEVEL last. A thin line between the parts.
static const std::set<std::string> REC_BUTTON_TYPES = {"sample", "nloop", "tracker", "out"};
static bool recButton(const ModuleDef* d, const ParamDef& q) { return (q.key == "rec" && REC_BUTTON_TYPES.count(d->type)) || (q.key == "live" && d->type == "tracker"); }
struct Layout { std::vector<int> order; std::vector<int> part; std::vector<std::string> name; };   // part: which part each row is in; name: what each part is called (a SECTION, which folds), or nothing (a plain line)
static const Layout& layoutOf(const ModuleDef* d) {
  static std::map<const ModuleDef*, Layout> cache; auto it = cache.find(d); if (it != cache.end()) return it->second;
  Layout L; const int n = (int)d->params.size(); std::vector<char> used(n, 0);
  auto put = [&](int j, int part) { if (j >= 0 && j < n && !used[j]) { used[j] = 1; L.order.push_back(j); L.part.push_back(part); } };
  auto key = [&](const char* k) { return d->paramIndex(k); };
  static const std::map<std::string, std::vector<std::string>> SPEC = {   // modules laid out by hand ("|": a line; "|NAME": a section)
    {"sample", {"poly", "run", "restart", "fin", "fout", "|", "rec", "|RECORDING", "reclen", "recmode", "keep", "mon", "|SOUND", "load", "edit", "export", "kind", "slices", "|PLAYING", "mode", "notes", "every", "start", "len", "snap", "pitch", "rev", "fade", "drift", "|FILTER", "cut", "res", "|ENVELOPE", "atk", "rel", "vsens", "|OUTPUT", "chan", "pan", "width", "level"}},
    {"drone", {"tuning", "voices", "skey", "sscale", "|PITCH", "pitch", "glide", "oct", "detune", "|SOUND", "push", "edge", "tone", "swell", "echo", "|OUTPUT", "pan", "width", "level"}},
    {"chaos", {"fa", "fb", "ba", "bb", "loop", "|FILTER", "cut", "res", "sweep", "|NOTES", "chance", "range", "oct", "skey", "sscale", "|MOD OUT", "moddepth", "moddir", "|OUTPUT", "pan", "width", "level"}},
    {"scenes", {"save", "leave", "|", "drift", "then", "rest", "stag", "|", "movx", "movy"}},
    {"radio", {"dial", "seek", "drift", "|NOISES", "stat", "whis", "crack", "hum", "|STATIONS", "sig", "fading", "skey", "sscale", "|OUTPUT", "pan", "width", "level"}},
    {"epiano", {"poly", "type", "|PITCH", "pitch", "glide", "|SOUND", "tone", "bark", "bell", "felt", "knock", "obj", "amt", "keys", "shuf", "|WEAR AND TREM", "wear", "trem", "trate", "|ENVELOPE", "hold", "rel", "vsens", "|OUTPUT", "pan", "width", "level"}},
    {"tools", {"chance", "div", "|RATCHET", "rat", "hits", "vary", "shape", "climb", "swell", "|REPEATS", "rep", "gap", "fall", "|PITCH", "steps", "oct", "quant", "skey", "sscale"}},
    {"walker", {"vel", "chance", "push", "turns", "|PITCH", "glide", "range", "oct", "skey", "sscale"}},
    {"lens", {"sees", "sens", "space", "|PLACE", "size", "movx", "movy", "|NOTES", "vel", "chance", "range", "oct", "skey", "sscale", "|MOD OUT", "moddepth", "moddir"}},
    {"mixer", {"chans", "|RETURN", "ina", "inb", "ret", "|LEVELS", "l1", "l2", "l3", "l4", "l5", "l6", "l7", "l8", "|SEND A", "s1", "s2", "s3", "s4", "s5", "s6", "s7", "s8", "|SEND B", "b1", "b2", "b3", "b4", "b5", "b6", "b7", "b8", "|PANS", "p1", "p2", "p3", "p4", "p5", "p6", "p7", "p8"}},
    {"keys", {"vel", "chance", "oct", "size"}},
    {"qwerty", {"vel", "chance", "oct", "reset"}},
    {"bursts", {"vel", "chance", "hits", "clump", "mutate", "len", "rest", "|PITCH", "range", "oct", "skey", "sscale"}},
    {"tracker", {"len", "|STEP", "estp", "ecol", "enote", "evel", "elen", "eon", "|RECORD", "live", "rec", "estep", "|PITCH", "shift", "fkey", "home", "|PLAYING", "sync", "bpm", "div", "swing", "chance", "|CLEAR", "ins", "delrow", "del", "clear"}},   // (STEPS on top, above its steps: see trackerGap)
    {"sixteen", {"|STEP", "estp", "enote", "evel", "echn", "elen", "eon", "|KEY AND TEMPO", "skey", "sscale", "sync", "bpm", "div", "swing", "|PLAYING", "steps", "dir", "chance", "vel", "oct", "range", "|SETUP", "page", "follow", "learn", "clear"}},
    {"stage", {"open", "rec", "|VIDEO", "source", "clip", "clipb", "mix", "|NEXT VIDEO", "next", "nextdoes", "startat", "|PLAYBACK", "pix", "pixb", "mosh", "fade", "speed", "dir", "ends", "|COLOURS", "colour", "hue", "sat", "bright", "contrast", "|MOVEMENT", "moddepth", "moddir", "hitsens", "|", "folder"}},
    {"out", {"rec", "level", "|EQ", "low", "mid", "high", "|FINISH", "mas", "louder", "glue", "warmth", "width", "lowcut", "ceil"}},
    {"nloop", {"rec", "thru", "sync", "bpm", "|CHANGES", "undo", "rrhythm", "rorder", "urand", "clear", "|PLAYING", "start", "lenb", "dir", "trans", "quant", "drift", "vel", "chance"}},
    {"breaks", {"load", "edit", "export", "|TIMING", "sync", "bpm", "beats", "slices", "keep", "|CHOPPING", "chop", "stut", "rev", "|SOUND", "pitch", "gate", "|FILTER", "cut", "res", "|OUTPUT", "chan", "pan", "level"}},
    {"acid", {"pitch", "wave", "cut", "res", "envmod", "env", "dec", "decay", "accent", "acc", "slide", "drive", "|OUTPUT", "pan", "level"}},
  };
  auto sp = SPEC.find(d->type);
  if (sp != SPEC.end()) { int part = 0; L.name.push_back(""); for (auto& k : sp->second) { if (k[0] == '|') { if (L.order.empty() && part == 0) L.name[0] = k.substr(1); else { part++; L.name.push_back(k.substr(1)); } continue; } put(key(k.c_str()), part); } for (int j = 0; j < n; j++) put(j, part); }   // anything not named: at the end
  else {
    static const std::map<std::string, std::vector<std::string>> MODES = {
      {"looper", {"src", "freeze"}}, {"stretch", {"src", "freeze"}}, {"filter", {"type", "cut", "res", "vowel", "shape", "drive"}}, {"amp", {"type", "gain", "amt", "rate", "tone", "mix"}}, {"phaser", {"type", "rate", "depth", "time", "centre", "stages", "fb"}}, {"pluck", {"type", "rmodel", "rstruct", "rpos", "body", "symp"}}, {"resonator", {"type", "rmodel", "rstruct", "rpos"}}, {"pad", {"type", "wave", "scan", "tilt", "even", "shim", "spread"}}, {"analog", {"type", "shape", "drive"}}, {"breath", {"type", "blow", "jet", "stiff"}}, {"formant", {"type", "size"}}, {"fold", {"type"}}, {"tape", {"type", "age"}}, {"comp", {"type", "colour"}}, {"mi", {"voice", "env"}}, {"clock", {"sync", "bpm"}}, {"sixteen", {"skey", "sscale", "sync", "bpm", "div", "swing"}}, {"tracker", {"sync", "bpm"}},
      {"lfo", {"sync"}}, {"bow", {"type"}}, {"journey", {"steps", "order", "moves"}}, {"noinput", {"route", "pulse", "prate"}}, {"euclid", {"lane", "st1", "hi1", "ro1", "tu1", "de1", "ch1", "lv1", "st2", "hi2", "ro2", "tu2", "de2", "ch2", "lv2", "st3", "hi3", "ro3", "tu3", "de3", "ch3", "lv3", "st4", "hi4", "ro4", "tu4", "de4", "ch4", "lv4"}}, {"pitchshift", {"mode", "shift", "fine", "inkey", "sub", "sub2", "up", "detune", "h1", "h2", "h3"}}, {"echo", {"type", "wow", "drive", "age", "pattern", "shift", "bend", "sweep", "smear", "crush", "scatter", "density"}}, {"reverb", {"type", "shift", "amount", "fall", "spread", "blur", "tilt", "hold", "drive", "wow", "density", "scatter", "lowdec", "hidec", "freeze"}}};
    const bool keyed = d->keyIdx >= 0;
    put(key("poly"), 0); for (int j = 0; j < n; j++) if (recButton(d, d->params[j])) put(j, 0);
    if (auto m = MODES.find(d->type); m != MODES.end()) for (auto& k : m->second) put(key(k.c_str()), 0);
    if (keyed) { put(d->keyIdx, 0); put(d->scaleIdx, 0); }
    const int ld = key("load"), ed = key("edit");   // the buttons, together: EDIT SOUND under LOAD FILE, the ones that wipe things last
    const int ex = key("export");   // (EXPORT WAV after them)
    for (int j = 0; j < n; j++) if (d->params[j].act && d->params[j].key != "clear" && d->params[j].key != "del" && j != ed && j != ex) { put(j, 1); if (j == ld) { put(ed, 1); put(ex, 1); } }
    put(ed, 1); put(ex, 1); put(key("del"), 1); put(key("clear"), 1);
    std::set<int> tail = {key("chan"), key("pan"), key("width"), key("level"), d->lpCut, d->lpRes}; const int gl = std::max(key("glide"), key("pglide"));
    if (d->type != "tone") tail.insert(gl);   // TONE's own GLIDE stays where it is (after WAVE)
    const int pitch = key("pitch");
    // the same names on every module: a voice's FILTER, its ENVELOPE, and PAN, WIDTH and LEVEL as its OUTPUT
    L.name = {"", "ACTIONS", d->cat == Cat::Trig || d->type == "euclid" ? "PLAYING" : "SOUND", "FILTER", "ENVELOPE", "OUTPUT"}; std::vector<int> env, flt;
    if (d->cat == Cat::Voice) { for (const char* k : {"atk", "dec", "sus", "hold", "rel", "vsens"}) if (key(k) >= 0 && !used[key(k)]) env.push_back(key(k)); if (env.size() < 4) env.clear(); for (const char* k : {"cut", "res", "fenv", "fdec"}) if (key(k) >= 0 && !used[key(k)]) flt.push_back(key(k)); if (flt.size() < 2) flt.clear(); for (int j : env) tail.insert(j); for (int j : flt) tail.insert(j); }
    for (int j = 0; j < n; j++) if (!tail.count(j)) { put(j, 2); if (j == pitch && d->type != "tone") put(gl, 2); }
    if (pitch < 0 && d->type != "tone") put(gl, 0);
    for (int j : flt) put(j, 3); put(d->lpCut, 3); put(d->lpRes, 3); for (int j : env) put(j, 4); put(key("chan"), 5); put(key("pan"), 5); put(key("width"), 5); put(key("level"), 5);
  }
  // a section needs two rows to be worth folding, and a module nine: shorter ones keep their plain lines. What a module starts with always shows (unless it's been given a name)
  { int all = 0; std::map<int, int> in; for (size_t k = 0; k < L.order.size(); k++) { const std::string& o = d->params[L.order[k]].only; if (o == "never" || o == "touch") continue; all++; in[L.part[k]]++; }
    const int first = L.part.empty() ? 0 : L.part[0]; for (size_t q = 0; q < L.name.size(); q++) if (all < 9 || in[(int)q] < 2 || ((int)q == first && sp == SPEC.end())) L.name[q].clear(); }
  return cache[d] = L;
}
// rows that don't apply, given this module's own settings, fold away (the module grows shorter); rows waiting on a cable stay, dimmed
static bool touchOn = false;   // TOUCH CONTROLS, as the rows see it (set from Ui::touchControls as it draws)
static bool hiddenRow(const UiMod& u, int j, const std::vector<UiCable>* cables = nullptr) {
  const ModuleDef* d = u.m->def; const ParamDef& q = d->params[j]; const auto P = [&](const char* k) { const int i = d->paramIndex(k); return i >= 0 ? u.m->p[i].load() : 0.f; };
  if (q.only == "file" && P("src") < 0.5f) return true;                 // STRETCH: only for a loaded file
  if (q.only == "chords" && (P("mode") < 0.5f || P("mode") > 1.5f)) return true;   // PITCH TO NOTES: VOICES is for CHORDS
  if (q.only == "wander" && P("path") < 4.5f) return true;              // KEY JOURNEY: HOME PULL is for WANDER
  if (q.only == "held" && P("src") < 0.5f) return true;                 // GRAIN LOOPER LIVE: nothing held to edit
  if (q.only == "overdub" && P("recmode") < 0.5f) return true;          // SAMPLER: KEEP is for OVERDUB
  if (q.only == "adsr" && u.m->p[6].load() < 0.5f && !(q.key == "hold" && std::lround(u.m->p[0].load()) == 4)) return true;   // (SIX-OP FM holds its key for HOLD, ADSR or not)
  if (q.only == "never") return true;
  if (q.only == "fkey") return P("fkey") < 0.5f;
  if (q.only == "mas" && P("mas") < 0.5f) return true;                  // OUTPUT: its MASTER's, while it's on
  if (q.only == "ch8" && d->type == "mixer" && P("chans") < 0.5f) { bool plugged = false; if (cables) for (auto& c : *cables) if (c.to == u.m->id && c.type != PType::Mod && c.toPort >= 4 && c.toPort <= 7) plugged = true; if (!plugged) return true; }   // MIXER: channels 5 to 8 only with CHANNELS 8 (or something plugged in)
  if (q.only == "touch" && !touchOn) return true;   // TOUCH CONTROLS only (a setting)   // kept with the session, but set somewhere else (the Tracker's RANDOM NOTE: on its column numbers)
  if (q.only.rfind("l:", 0) == 0) return std::to_string(std::lround(P("lane"))) != q.only.substr(2);   // EUCLID DRUMS: only the chosen LANE's settings
  if (q.only.rfind("v:", 0) == 0) {   // shown for some TYPEs only ("v:4,12": types 4 and 12)
    const std::string want = "," + q.only.substr(2) + ",", t = "," + std::to_string(std::lround(P(d->paramIndex("type") >= 0 ? "type" : d->paramIndex("move") >= 0 ? "move" : "mode"))) + ",";   /* TYPE, or PITCH SHIFT's MODE */ return want.find(t) == std::string::npos; }         // MI VOICES: the envelope is only used in ADSR
  if (d->type == "mi" && (q.key == "decay" || q.key == "colour") && miEngines()[std::max(0, std::min(MI_ENGINES - 1, (int)u.m->p[0].load()))].selfEnv) return true;   // models that shape themselves: Plaits skips its gate
  if (d->type == "xfade" && (q.key == "sync" || q.key == "bpm") && std::lround(P("move")) == 0) return true;   // CROSSFADER: its tempo only matters while it moves
  if (q.only == "own") { const int si = d->paramIndex("sync"); if (si >= 0 && d->params[si].tog && u.m->p[si].load() > 0.5f) return true; }   // BPM: not while it follows the session's tempo
  if (d->type == "sample") { const int kind = (int)P("kind"); const bool once = P("mode") > 0.5f;   // what doesn't apply to this kind of sound or way of playing
    if ((q.only == "slices" && kind != 1) || (q.only == "one" && kind != 0) || (q.only == "region" && kind == 1) || (q.only == "once" && !once) || (q.only == "loop" && once)) return true;
    if (q.only == "long" && P("run") > 0.5f) { double most = 0; for (auto& s : u.snd) most = std::max(most, (double)s.secs); if (most < 10) return true; }   // START / STOP and its fades: for long sounds (or while it's stopped)
    static const std::set<std::string> REC = {"rec", "reclen", "recmode", "keep", "mon"};   // recording: once something comes into IN (or REC), or while it records
    if (REC.count(q.key) && cables && P("rec") < 0.5f && u.m->disp[40].load() < 0.5f) { bool in = false; for (auto& c : *cables) if (c.to == u.m->id && (c.toPort == 2 || c.toPort == 3)) in = true; if (!in) return true; } }
  return false; }
static constexpr int LINE_GAP = 3, SEC_H = 8;   // the room a line between parts takes, and a section's name
static bool recRow(const UiMod& u, int j) { return j >= 0 && recButton(u.m->def, u.m->def->params[j]); }
static int trackerGap(const UiMod& u) { return u.m->def->type == "tracker" && u.m->def->vis && !u.fold ? trRows(u.m) * 6 + 1 + trHead(u.m) + 3 : 0; }   // TRACKER: its STEPS row on top, then its steps, then the rest
// where everything on a module goes, from the first row's top: the rows on show, and the sections' names (a folded one's rows are left out)
struct Rows { std::vector<int> order, top; std::vector<char> line; std::vector<Ui::Section> secs; int h = 0; std::map<int, int> in; };   // line: a plain line above it; in: a folded row's section
static Rows layRows(const UiMod& u) {
  Rows R; const Layout& L = layoutOf(u.m->def); int y = 0, was = -1; bool shut = false; const int gap = trackerGap(u);
  for (size_t k = 0; k < L.order.size(); k++) { const int j = L.order[k], p = L.part[k]; if (hiddenRow(u, j, u.cables)) continue; bool line = false;
    if (p != was) { const std::string& nm = L.name[(size_t)p]; shut = false; if (!nm.empty()) { shut = u.secFold.count(nm) > 0; R.secs.push_back({nm, y, 0, shut, {}}); y += SEC_H; } else if (was >= 0) { y += LINE_GAP; line = true; } was = p; }
    if (!L.name[(size_t)p].empty()) { R.secs.back().n++; R.secs.back().rows.push_back(j); } if (shut) { R.in[j] = (int)R.secs.size() - 1; continue; }
    const int rec = recRow(u, j) ? 2 : 0; R.order.push_back(j); R.top.push_back(y + rec); R.line.push_back(line); y += ROW + 2 * rec; if (R.order.size() == 1) y += gap; }
  R.h = y; return R; }
static std::vector<int> rowOrder(const UiMod& u) { return layRows(u).order; }
static int rowsHeight(const UiMod& u) { return layRows(u).h; }
static int rowPx(const UiMod& u, int j) { const Rows R = layRows(u); for (size_t r = 0; r < R.order.size(); r++) if (R.order[r] == j) return R.top[r]; const auto f = R.in.find(j); return f != R.in.end() ? R.secs[(size_t)f->second].y : 0; }   // in a folded section: its name. A hidden row: where the first is
std::vector<Ui::Section> Ui::sections(const UiMod& u) const { return u.fold ? std::vector<Section>() : layRows(u).secs; }
int Ui::sectionAt(UiMod* u, int ly) { if (u->fold) return -1; const int py = geom(*u).py; const auto S = sections(*u); for (size_t k = 0; k < S.size(); k++) if (ly - py >= S[k].y && ly - py < S[k].y + SEC_H) return (int)k; return -1; }
void Ui::foldSection(UiMod* u, const std::string& name, bool shut) { if (shut) u->secFold.insert(name); else u->secFold.erase(name); lastFolds[u->m->def->type] = u->secFold; foldsDirty = true; }   // (the next one of its kind starts out the same)
void Ui::foldSections(UiMod* u, bool shut) { const Layout& L = layoutOf(u->m->def); u->secFold.clear(); if (shut) for (auto& n : L.name) if (!n.empty()) u->secFold.insert(n); lastFolds[u->m->def->type] = u->secFold; foldsDirty = true; }
// a session from before sections: its modules are a little taller now, so any that stood clear of the one above still do
void Ui::makeRoom() {
  struct B { UiMod* u; int y0, h0, h, w; }; std::vector<B> v; for (auto& m : mods) { const Geom g = geom(*m); int more = 0; for (auto& s : sections(*m)) { (void)s; more += SEC_H - LINE_GAP; } v.push_back({m.get(), m->y, g.h - more, g.h, g.w}); }
  std::stable_sort(v.begin(), v.end(), [](const B& a, const B& b) { return a.y0 < b.y0; });
  for (size_t i = 0; i < v.size(); i++) { int y = v[i].y0; for (size_t k = 0; k < i; k++) { const B& a = v[k]; if (a.u->x < v[i].u->x + v[i].w && v[i].u->x < a.u->x + a.w && v[i].y0 >= a.y0 + a.h0 - 8) y = std::max(y, a.u->y + a.h + std::max(1, std::min(5, v[i].y0 - a.y0 - a.h0))); }
    if (v[i].u->lens) v[i].u->lens->y += y - v[i].u->y; v[i].u->y = y; } }
std::vector<int> Ui::shownRows(const UiMod& u) const { return rowOrder(u); }
std::vector<std::string> Ui::cutOff() const {   // rows whose name, or one of whose choices, wouldn't fit on its module
  std::vector<std::string> v;
  for (auto* d : allDefs()) for (auto& q : d->params) { if (q.play) continue; /* (a button: START or STOP) */ if (q.act) { if (Canvas::tw(q.label) > d->width - 12) v.push_back(d->type + " " + q.label); continue; }
    if (q.label.size() > 11) v.push_back(d->type + " " + q.label + " (NAME)");
    const size_t room = (size_t)std::max(6, (d->width - Canvas::tw(q.label.substr(0, 11)) - 10 - (jacksIn ? 7 : 0)) / 4);
    for (auto& o : q.opts) if (o.size() > room) v.push_back(d->type + " " + q.label + ": " + o); }
  return v; }
static int rowOf(const UiMod& u, int j) { const auto o = rowOrder(u); for (int r = 0; r < (int)o.size(); r++) if (o[r] == j) return r; return -1; }
static int paramOfRow(const UiMod& u, int r) { const auto o = rowOrder(u); return r >= 0 && r < (int)o.size() ? o[r] : -1; }
static int rowY(const UiMod& u, int j) { return std::max(0, rowOf(u, j)); }   // a cable to a hidden row lands on the first one
// effects can be bypassed: a straight audio IN to an audio OUT (not MIXER, which has four)
static bool bypassable(const ModuleDef* d) { return d->cat == Cat::Proc && d->type != "mixer" && !d->ins.empty() && d->ins[0].type == PType::Audio && !d->outs.empty() && d->outs[0].type == PType::Audio; }
bool Ui::hasSwitch(const UiMod& u) const { return !u.m->def->fixed && u.m->def->type != "notes"; }
bool Ui::hasKey(const UiMod& u) const { return u.m->def->keyIdx >= 0; }   // sequencers that play in a key: a KEY socket beside the SWITCH
int Ui::kyX(const UiMod& u) const { return swX(u) + 8; }
bool Ui::feedsBack(int id, int port) const {
  std::set<int> seen{id}; std::vector<int> todo{id};
  while (!todo.empty()) { const int at = todo.back(); todo.pop_back();
    for (auto& c : cables) if (c.from == at && c.type == PType::Audio && c.toParam < 0) { if (c.to == id && c.toPort == port) return true; if (seen.insert(c.to).second) todo.push_back(c.to); } }
  return false; }
int Ui::swX(const UiMod& u) const { const ModuleDef* d = u.m->def; const bool onOff = d->cat == Cat::Trig || d->cat == Cat::Mod;
  return u.x + (d->notesPass() ? 34 : onOff ? 23 : (d->cat == Cat::Voice || bypassable(d)) ? 28 : 17); }
int Ui::swY(const UiMod& u) const { return u.y + geom(u).h - FOOT + 4; }
// a sequencer's own KEY and SCALE, or the session's when set to GLOBAL
static int keyOf(const UiMod& u, const Engine& eng) { if (u.m->keyIn.load() >= 0) return u.m->keyIn.load(); const int k = u.m->def->keyIdx; const int v = k >= 0 ? (int)u.m->p[k].load() : 0; return v >= 1 ? v - 1 : eng.key.root.load(); }
static int scaleOf(const UiMod& u, const Engine& eng) { if (u.m->scaleIn.load() >= 0) return u.m->scaleIn.load(); const int k = u.m->def->scaleIdx; const int v = k >= 0 ? (int)u.m->p[k].load() : 0; return v >= 1 && v <= (int)scales().size() ? v - 1 : eng.key.scale.load(); }
// NOTE GRID's SIZE: bigger buttons (and a wider module) so long note names sit comfortably
void keysCell(const UiMod& u, int& cw, int& ch) { cw = 15; ch = 9; if (u.m->def->type != "keys") return; const int k = u.m->def->paramIndex("size"); const int z = k >= 0 ? (int)u.m->p[k].load() : 0;
  static const int W[3] = {15, 19, 24}, H[3] = {9, 11, 13}; cw = W[std::max(0, std::min(2, z))]; ch = H[std::max(0, std::min(2, z))]; }
static float sixV(const UiMod& u, const char* k); static std::string sixSay(const UiMod& u, int st, const Engine& eng, int sc, int root);   // (SIXTEEN's, below)
bool Ui::mixWide(const UiMod& u) const { const ModuleDef* d = u.m->def; if (d->type != "mixer") return true; const int c = d->paramIndex("chans"); if (c >= 0 && u.m->p[c].load() > 0.5f) return true;
  for (auto& cb : cables) if (cb.to == u.m->id && cb.type != PType::Mod && cb.toPort >= 4 && cb.toPort <= 7) return true; return false; }
int Ui::inRow(const UiMod& u, int k) const { if (u.m->def->type != "mixer" || mixWide(u)) return k; return k < 4 ? k : k >= 8 ? k - 4 : -1; }
// SETTINGS > DISPLAYS: how tall a module's display is, or 0 with it hidden. Those you tap or drag, or that are what the module's for, always show
int Ui::visOf(const ModuleDef* d) const { if (displays == 0 || !d->vis) return d->vis;
  static const std::set<std::string> KEEP = {"keys", "qwerty", "sixteen", "tracker", "nloop", "journey", "tombola", "scenes", "knobs", "lens", "stage", "notes", "xfade", "mixer", "listen", "spectrum", "out", "sample", "euclid"}; if (KEEP.count(d->type)) return d->vis;
  return displays == 2 || d->cat == Cat::Voice || d->type == "noinput" || d->type == "audioin" ? 0 : d->vis; }   // (the last two are in the menu with the voices)
Ui::Geom Ui::geom(const UiMod& u) const {
  const ModuleDef* d = u.m->def; const int jr = (int)std::max(d->type == "mixer" && !mixWide(u) ? d->ins.size() - 4 : d->ins.size(), outInHead(u) || u.m->turns ? (size_t)0 : d->type == "tracker" ? std::min((size_t)2, d->outs.size()) : d->outs.size()),   /* (TRACKER: CHN 1 to 4 sit on its column numbers) */ np = u.fold ? 0 : rowsHeight(u);
  int cw = 15, ch = 9; keysCell(u, cw, ch);
  const int vh = d->type == "tracker" && d->vis ? trRows(u.m) * 6 + 1 + trHead(u.m) : d->type == "keys" ? ch * 4 : visOf(d) + (d->type == "out" && u.m->p[d->paramIndex("mas")].load() > 0.5f ? 15 : 0);   // (OUTPUT's MASTER: two more readings)
  Geom g; g.jr = jr; g.vh = vh; g.vy = HEAD + jr * ROW + (vh ? 1 : 0); g.py = HEAD + jr * ROW + (vh ? vh + 2 : 0); g.h = g.py + np + (np ? 2 : 0) + FOOT;   // a little room under the last row (for the tails of g, p, y)
  if (trackerGap(u) && np) { g.py = HEAD + jr * ROW + 1; g.vy = g.py + ROW + 2; g.h = g.py + np + 2 + FOOT; }   // TRACKER: STEPS above its steps, so it stays put as they grow and shrink
  g.w = d->width + (d->type == "keys" ? 8 * (cw - 15) : 0);
  if (d->type == "notes") { g.vh = u.fold ? 8 : u.noteH; g.vy = HEAD + 1; g.py = HEAD + g.vh + 2; g.h = g.py + FOOT; g.w = u.noteW; }
  return g;
}
UiMod* Ui::hit(int wx, int wy, int& lx, int& ly) {
  for (int i = (int)mods.size() - 1; i >= 0; i--) { UiMod& u = *mods[i]; const Geom g = geom(u);
    if (wx >= u.x && wx < u.x + g.w && wy >= u.y && wy < u.y + g.h) { lx = wx - u.x; ly = wy - u.y; return &u; } }
  return nullptr;
}
Ui::JackHit Ui::jackAt(int wx, int wy, int tol) {
  // a jack only counts where it can be seen: not when another module sits on top of it, or of the pointer
  auto covered = [this](int i, int x, int y) { for (size_t j = (size_t)i + 1; j < mods.size(); j++) { const UiMod& o = *mods[j]; const Geom g = geom(o);
      if (x >= o.x && x < o.x + g.w && y >= o.y && y < o.y + g.h) return true; } return false; };
  for (int i = (int)mods.size() - 1; i >= 0; i--) { UiMod& u = *mods[i]; const ModuleDef* d = u.m->def;
    if (covered(i, wx, wy)) continue;
    for (size_t k = 0; k < d->ins.size(); k++) { if (inRow(u, (int)k) < 0) continue; const int jx = inJackX(u), jy = u.y + inY(u, (int)k); if (std::abs(wx - jx) <= tol && std::abs(wy - jy) <= tol && !covered(i, jx, jy)) return {&u, false, (int)k, d->ins[k].type, jx, jy}; }
    for (size_t k = 0; k < d->outs.size(); k++) { const int jx = outJackX(u, (int)k), jy = u.y + outJackY(u, (int)k); if (std::abs(wx - jx) <= tol && std::abs(wy - jy) <= tol && !covered(i, jx, jy)) return {&u, true, (int)k, d->outs[k].type, jx, jy}; }
    if (hasSwitch(u)) { const int jx = swX(u), jy = swY(u); if (std::abs(wx - jx) <= std::min(tol, 3) && std::abs(wy - jy) <= std::min(tol, 3) && !covered(i, jx, jy)) return {&u, false, SWITCH_PORT, PType::Trig, jx, jy}; }
    if (hasKey(u)) { const int jx = kyX(u), jy = swY(u); if (std::abs(wx - jx) <= std::min(tol, 3) && std::abs(wy - jy) <= std::min(tol, 3) && !covered(i, jx, jy)) return {&u, false, KEY_PORT, PType::Trig, jx, jy}; }
    if (!u.fold) { const Geom g = geom(u); const int st = std::min(tol, 3);   // the mod socket beside each setting that can be moved
      for (size_t k = 0; k < d->params.size(); k++) { if (!modulatable(d->params[k]) || rowOf(u, (int)k) < 0) continue; const int jx = sockX(u), jy = u.y + g.py + rowPx(u, (int)k) + 3;
        if (std::abs(wx - jx) <= st && std::abs(wy - jy) <= st && !covered(i, jx, jy)) { JackHit h{&u, false, -1, PType::Mod, jx, jy}; h.param = (int)k; return h; } } } }
  return {};
}
int Ui::paramAt(UiMod* u, int ly) { const Geom g = geom(*u); if (u->fold || ly < g.py) return -1; const Rows R = layRows(*u);
  for (size_t r = 0; r < R.order.size(); r++) { const int t = R.top[r]; if (ly - g.py >= t && ly - g.py < t + ROW) return R.order[r]; } return -1; }

// ---------------- drawing ----------------
// a cable hangs as a curve that sags between its ends (the same shape as the web version)
static inline void cablePt(float ax, float ay, float bx, float by, float t, float& x, float& y) {
  const float sag = std::min(28.f, std::hypot(bx - ax, by - ay) * 0.3f + 4), mx = (ax + bx) / 2, my = (ay + by) / 2 + sag;
  x = (1 - t) * (1 - t) * ax + 2 * (1 - t) * t * mx + t * t * bx; y = (1 - t) * (1 - t) * ay + 2 * (1 - t) * t * my + t * t * by;
}
void Ui::drawCable(Canvas& c, int ax, int ay, int bx, int by, int col, int flowCol, float flow, float period, float dash, int tailCol) {
  // two pixels thick, so what flows along it can be seen. Flowing: dashes moving from the output towards the input, a bright head at the front
  int px0 = ax, py0 = ay; float run = 0;
  for (int i = 1; i <= 20; i++) { float x, y; cablePt((float)ax, (float)ay, (float)bx, (float)by, i / 20.f, x, y); const int xi = (int)std::lround(x), yi = (int)std::lround(y);
    const int dx = xi - px0, dy = yi - py0, n = std::max(1, std::max(std::abs(dx), std::abs(dy))); const float step = std::hypot((float)dx, (float)dy) / n;
    const int ox = std::abs(dx) > std::abs(dy) ? 0 : 1, oy = 1 - ox;
    for (int s2 = 0; s2 <= n; s2++) { int cc = col;
      if (flowCol >= 0) { float ph = std::fmod(run + s2 * step - flow, period); if (ph < 0) ph += period; if (ph < dash) cc = ph >= dash - 1 ? flowCol : tailCol >= 0 ? tailCol : col; }
      const int qx = px0 + (int)std::lround((float)dx * s2 / n), qy = py0 + (int)std::lround((float)dy * s2 / n); c.px(qx, qy, cc); c.px(qx + ox, qy + oy, cc); }
    run += n * step; px0 = xi; py0 = yi; }
}
bool Ui::cableEnds(const UiCable& cb, float& ax, float& ay, float& bx, float& by) {
  UiMod *a = byId(cb.from), *b = byId(cb.to); if (!a || !b) return false;
  ax = (float)outJackX(*a, cb.fromPort); ay = (float)(a->y + outJackY(*a, cb.fromPort));
  if (cb.type == PType::Mod) { const Geom g = geom(*b); bx = (float)sockX(*b); by = (float)(b->y + (b->fold ? g.h - FOOT : g.py + rowPx(*b, cb.toParam) + 3)); }
  else if (cb.toPort == SWITCH_PORT) { bx = (float)swX(*b); by = (float)swY(*b); }
  else if (cb.toPort == KEY_PORT) { bx = (float)kyX(*b); by = (float)swY(*b); }
  else { bx = (float)inJackX(*b); by = (float)(b->y + inY(*b, cb.toPort)); }
  return true;
}
int Ui::cableAt(int wx, int wy, float maxD, const std::function<bool(const UiCable&)>& ok) {   // the nearest cable (of those that will do) within maxD pixels, or -1
  int best = -1; float bd = maxD;
  for (size_t k = 0; k < cables.size(); k++) { const UiCable& cb = cables[k]; if (ok && !ok(cb)) continue; float ax, ay, bx, by; if (!cableEnds(cb, ax, ay, bx, by)) continue;
    float x0 = ax, y0 = ay;
    for (int i = 1; i <= 20; i++) { float x1, y1; cablePt(ax, ay, bx, by, i / 20.f, x1, y1);
      const float vx = x1 - x0, vy = y1 - y0, l = std::max(1e-6f, vx * vx + vy * vy), t = clampf(((wx - x0) * vx + (wy - y0) * vy) / l, 0, 1), d = std::hypot(wx - x0 - t * vx, wy - y0 - t * vy);
      if (d < bd) { bd = d; best = (int)k; } x0 = x1; y0 = y1; } }
  return best;
}
std::string Ui::cableName(const UiCable& cb) {
  UiMod *a = byId(cb.from), *b = byId(cb.to); if (!a || !b) return "";
  std::string s = a->m->def->name + " > " + b->m->def->name;
  if (cb.type == PType::Mod) s += " " + b->m->def->params[cb.toParam].label; else if (cb.toPort == SWITCH_PORT) s += " SWITCH"; else if (cb.toPort == KEY_PORT) s += " KEY"; else if (b->m->def->ins[cb.toPort].name != "IN") s += " " + b->m->def->ins[cb.toPort].name;
  return s;
}
static bool sameCable(const UiCable& x, const UiCable& k) { return x.from == k.from && x.fromPort == k.fromPort && x.to == k.to && x.toPort == k.toPort && x.toParam == k.toParam && x.type == k.type; }
void Ui::drawJack(Canvas& c, int jx, int jy, PType t, bool conn, bool lit) {
  const int col = lit ? 46 : typeCol(t);
  if (t == PType::Trig) { for (int k = -2; k <= 2; k++) { const int s = 2 - std::abs(k); c.px(jx + k, jy - s, col); c.px(jx + k, jy + s, col); if (conn) for (int q = -s; q <= s; q++) c.px(jx + k, jy + q, col); } }
  else if (t == PType::Mod) {   // round
    for (int k = -1; k <= 1; k++) { c.px(jx + k, jy - 2, col); c.px(jx + k, jy + 2, col); c.px(jx - 2, jy + k, col); c.px(jx + 2, jy + k, col); }
    if (conn) c.rect(jx - 1, jy - 1, 3, 3, col); }
  else { if (conn) c.rect(jx - 2, jy - 2, 5, 5, col); else c.frame(jx - 2, jy - 2, 5, 5, col); }   // audio: square
}


// each module's own little display
// a stereo level meter, the same everywhere: L and R bars (-48 dB to 0 dB), each with its loudest moment held for a second
// ---------------- SPECTRUM: where things sit, and the shading behind ----------------
static inline float specHz(float k) { return 10.f * std::pow(2400.f, k / 64.f); }   // the edge of band k: 10 Hz to 24 kHz (as the engine's)
static int specZone(float hz) { return hz < 20 || hz > 20000 ? 2 : hz < 30 || hz > 16000 ? 1 : 0; }   // 2: no one can hear it; 1: the edges of hearing
static const char* specBuild(float hz) { return hz >= 200 && hz <= 500 ? "MUD" : hz >= 2000 && hz <= 5000 ? "HARSHNESS" : hz > 5000 && hz <= 9000 ? "SIBILANCE" : nullptr; }
// a ringing peak: far above the bands a little either side, the top of its own hill, and among the loudest things in the sound
// (a note in a chord stands out a little; a whistling resonance stands out a lot, and dominates). Shown once it has lasted a moment
static bool specPeakNow(const std::vector<float>& v, int k) {
  if (k < 3 || k > 60 || v[k] < -60) return false; float a = 0, top = -200; int n = 0; for (int j : {k - 5, k - 4, k + 4, k + 5}) if (j >= 0 && j < 64) { a += v[j]; n++; } for (float x : v) top = std::max(top, x);
  return v[k] - a / std::max(1, n) > 24 && v[k] >= v[k - 1] && v[k] >= v[k + 1] && v[k] > top - 6; }
static bool specPeak(const UiMod& u, int k) { return u.specRing.size() == 64 && u.specRing[k] > 1.5f; }
static std::string hzText(float hz) { char b[16]; if (hz >= 1000) std::snprintf(b, 16, hz >= 10000 ? "%.0fKHZ" : "%.1fKHZ", hz / 1000); else std::snprintf(b, 16, "%.0fHZ", hz); return b; }
static void stereoMeter(Canvas& c, UiMod& u, int x, int y, int w, float linL, float linR, float dt) {
  for (int s = 0; s < 2; s++) {
    const float lin = s ? linR : linL, n = clampf((20 * std::log10(lin + 1e-6f) + 48) / 48, 0, 1); const int bx = x + 5, bw = w - 5, fw = (int)(n * bw), by = y + 2 + s * 7;
    float& hold = s ? u.holdR : u.holdL; float& ht = s ? u.holdRT : u.holdLT; if (n >= hold) { hold = n; ht = 1; } else if ((ht -= dt) <= 0) hold = std::max(n, hold - dt * 0.6f);
    c.text(s ? "R" : "L", x, by - 1, 18);
    for (int i = 0; i < bw; i += 2) c.px(bx + i, by + 3, 21);
    for (int i = 0; i < fw; i++) { const int col = i > bw * 0.92f ? 14 : i > bw * 0.7f ? 12 : 3; c.px(bx + i, by, col); c.px(bx + i, by + 1, col); }
    const int hx = bx + std::min(bw - 1, (int)(hold * bw)); if (hold > 0.02f) { c.px(hx, by, hold > 0.92f ? 14 : 9); c.px(hx, by + 1, hold > 0.92f ? 14 : 9); } }
}
void Ui::drawDisplay(Canvas& c, UiMod& u, int x, int y, int w, float dt) {
  Module* m = u.m; const std::string& ty = m->def->type; auto D = [&](int i) { return m->disp[i].load(std::memory_order_relaxed); };
  const int vh = geom(u).vh;
  if (ty == "notes") {
    const auto L = noteLines(u); const bool ed = noteEdit == m->id && !viewOnly; const int lh = 8, rows = std::max(1, vh / lh);
    int curL = 0; size_t curC = 0; if (ed) { for (size_t i = 0; i < L.size(); i++) if (noteCur >= L[i].start && noteCur <= L[i].start + L[i].len) { curL = (int)i; curC = noteCur - L[i].start; } }
    int first = (int)u.noteScroll; if (u.fold) first = 0; else if (ed && noteFollow) { if (curL < first) first = curL; if (curL >= first + rows) first = curL - rows + 1; }
    first = std::max(0, std::min(first, std::max(0, (int)L.size() - rows))); u.noteScroll = (float)first;
    c.rect(x, y, w, vh, ed ? 21 : 27);   // (a frame of its own while typing)
    if (ed) c.rect(x + 1, y + 1, w - 2, vh - 2, 27);
    if (u.text.empty() && !ed) c.text("CLICK TO TYPE", x + 2, y + 1, 21);
    if (ed && noteCur != noteAnc) { const size_t sa = std::min(noteCur, noteAnc), sb = std::max(noteCur, noteAnc);   // the selection, behind the text
      for (int r = 0; r < rows && first + r < (int)L.size(); r++) { const NoteLine& nl = L[first + r]; const size_t la = std::max(sa, nl.start), lb = std::min(sb, nl.start + nl.len + (sb > nl.start + nl.len ? 1 : 0));
        if (la < lb) c.rect(x + 2 + (int)(la - nl.start) * 4 - 1, y + r * lh, (int)(lb - la) * 4, 8, 21); } }
    for (int r = 0; r < rows && first + r < (int)L.size(); r++) c.text(u.text.substr(L[first + r].start, L[first + r].len), x + 2, y + 1 + r * lh, 4);
    if (!u.fold && (int)L.size() > rows) { const int bh = std::max(3, vh * rows / (int)L.size()), by = y + (vh - bh) * first / std::max(1, (int)L.size() - rows); c.rect(x + w - 2, by, 1, bh, 18); }   // a little scroll mark
    if (ed && std::fmod(blink, 1.f) < 0.6f && curL >= first && curL < first + rows) c.rect(x + 2 + (int)curC * 4 - 1, y + (curL - first) * lh, 1, 7, 4);
    return; }
  if (ty == "clump") {   // the loop as a line; each step a bar, taller when stronger, lit when it fires
    const int base = y + vh - 3;
    for (int i = 0; i < w; i += 2) c.px(x + i, base + 1, 18);
    const int n = (int)D(1); for (int k = 0; k < n && k < 16; k++) { const int sx = x + (int)std::lround(D(2 + k) * (w - 3)), h = 2 + (int)std::lround(D(18 + k) * (vh - 6)); c.rect(sx, base + 1 - h, 3, h, D(34 + k) > 0 ? 4 : 24); }
    const int hx = x + (int)std::lround(D(0) * (w - 1)); for (int j = 0; j < vh - 1; j++) if (j % 2 == 0 || j > vh - 5) c.px(hx, y + j, 17);
  } else if (ty == "orbits") {   // points of light going round (the rings themselves aren't drawn)
    const float cx = x + w / 2.f, cy = y + vh / 2.f - 0.5f; const int n = std::max(1, (int)D(0));
    const float RX = w / 2.f - 2, RY = vh / 2.f - 2;
    for (int i = 0; i < n && i < 8; i++) { const float f = (i + 1.f) / n, rx = 3 + (RX - 3) * f, ry = 2 + (RY - 2) * f, a0 = D(1 + i);
      const bool lit = D(9 + i) > 0; const int px = (int)std::lround(cx + rx * std::cos(a0)), py = (int)std::lround(cy + ry * std::sin(a0));
      c.rect(px - 1, py - 1, lit ? 3 : 2, lit ? 3 : 2, lit ? 4 : std::fabs(D(17 + i)) > 0.5f ? 11 : 24); }   // green: MUTATE has moved its note
  } else if (ty == "audioin") {   // where it's coming from, and a meter for each side (red near the top)
    const int st = (int)D(2); std::string l = st == 0 ? "NO INPUT DEVICE" : st == 2 ? "NOT ON THIS DEVICE" : (inputName.empty() ? std::string("DEFAULT INPUT") : inputName);
    l = l.substr(0, (size_t)std::max(4, w / 4)); c.text(l, x + 1, y + 1, st == 1 ? 18 : 14);
    for (int k = 0; k < 2; k++) { const float pkv = D(k); const float db = pkv > 1e-5f ? 20 * std::log10(pkv) : -60; const int fw = (int)std::lround(clampf((db + 60) / 60, 0, 1) * (w - 2));
      c.rect(x + 1, y + 9 + k * 3, w - 2, 2, 21); for (int i = 0; i < fw; i++) c.px(x + 1 + i, y + 9 + k * 3, i > (w - 2) * 0.9f ? 14 : 11), c.px(x + 1 + i, y + 10 + k * 3, i > (w - 2) * 0.9f ? 14 : 11); }
  } else if (ty == "tombola") {   // the turning drum and its balls
    const float cx = x + w / 2.f, cy = y + vh / 2.f, R = std::min(w, vh) / 2.f - 1.5f, ang = D(0); const int S = std::max(3, (int)D(1)), n = (int)D(2);
    const int wm = (int)D(51);
    for (int s = 0; s < S; s++) { const float a0 = ang + s * TAU / S, a1 = ang + (s + 1) * TAU / S; const bool plays = wm == 0 || (wm == 1 && s % 2 == 0) || (wm == 2 && s == 0);   // walls that play are brighter
      c.line((int)std::lround(cx + R * std::cos(a0)), (int)std::lround(cy + R * std::sin(a0)), (int)std::lround(cx + R * std::cos(a1)), (int)std::lround(cy + R * std::sin(a1)), plays ? 9 : 21); }
    for (int i = 0; i < n && i < 12; i++) { const int bx = (int)std::lround(cx + D(3 + i * 4) * R), by = (int)std::lround(cy + D(4 + i * 4) * R); const float vel = D(5 + i * 4); const bool hitNow = D(6 + i * 4) > 0;
      const int col = hitNow ? 12 : vel > 0.75f ? 4 : vel > 0.5f ? 24 : vel > 0.25f ? 44 : 19; c.rect(bx - 1, by - 1, 3, 3, col); }   // brighter = louder (dissolving balls dim)
  } else if (ty == "hops") {   // each hop a stepping stone, placed by pitch, drifting left and fading
    const int fired = (int)D(0); if (fired != u.hopSeen) { u.hopSeen = fired; if (u.dots.size() > 40) u.dots.erase(u.dots.begin()); u.dots.push_back({0.f, D(1)}); }
    for (auto& dt2 : u.dots) dt2.first += dt; u.dots.erase(std::remove_if(u.dots.begin(), u.dots.end(), [](const std::pair<float, float>& q) { return q.first > 4; }), u.dots.end());
    for (int i = 0; i < w; i += 4) c.px(x + i, y + vh - 1, 21);
    for (auto& q : u.dots) { const int px = x + w - 3 - (int)(q.first * (w - 4) / 4), py = y + vh - 3 - (int)std::lround(q.second * (vh - 5)), col = q.first < 0.15f ? 4 : q.first < 1 ? 24 : q.first < 2.5f ? 44 : 18;
      c.rect(px, py, q.first < 0.15f ? 3 : 2, 2, col); }
  } else if (ty == "ducker") {   // how far the sound is being pushed down, over the last few seconds
    u.ht += dt; if (u.ht > 0.03f) { u.ht = 0; u.hist[u.hi] = D(0); u.hi = (u.hi + 1) % 48; }
    for (int k = 0; k < 48; k++) { const float v = clampf(u.hist[(u.hi + k) % 48], 0, 1); const int xx = x + (int)std::lround(k * (w - 2) / 47.f), hh = (int)std::lround(v * (vh - 2));
      c.px(xx, y + vh - 2, 21); c.px(xx + 1, y + vh - 2, 21); if (hh > 0) c.rect(xx, y, 2, hh, k == 47 ? 4 : 12); }
  } else if (ty == "clock") {
    for (int i = 0; i < 4; i++) c.rect(x + 4 + i * 12, y + 1, 8, 3, D(1) > 0.5f && i == (int)D(0) ? 4 : 21);
  } else if (ty == "lfo" || ty == "env" || ty == "rand" || ty == "follow") {   // the modulation's recent path
    float every = ty == "lfo" ? 0.05f : 0.03f; if (ty == "rand") every = std::min(0.08f, m->p[0].load() / 12);
    u.ht += dt; if (u.ht > every) { u.ht = 0; u.hist[u.hi] = D(0); u.hi = (u.hi + 1) % 48; }
    int py = -1; for (int k = 0; k < 48; k++) { const float v = u.hist[(u.hi + k) % 48]; const int yy = y + 3 - (int)std::lround(v * 3), xx = x + (int)std::lround(k * (w - 1) / 47.f); if (py >= 0) c.line(xx - 1, py, xx, yy, 11); py = yy; }
  } else if (ty == "bursts") {   // the burst's notes along a line, and where it has got to
    for (int i = 0; i < w; i += 2) c.px(x + i, y + 5, 18);
    const int n = (int)D(0); for (int i = 0; i < n && i < 9; i++) c.rect(x + (int)std::lround(D(1 + i) * (w - 2)), y + 1, 2, 5, 7);
    const float k = D(10); if (k >= 0 && k <= 1) for (int j = 0; j < 7; j++) c.px(x + (int)std::lround(k * (w - 2)), y + j, 24);
  } else if (ty == "walker") {
    const int range = std::max(1, (int)m->p[4].load());
    for (int i = 0; i < w; i++) c.px(x + i, y + 4, 21); for (int i = 0; i < range; i++) c.px(x + (int)std::lround((float)i / range * (w - 1)), y + 5, 18);
    c.rect(x + (int)std::lround(D(0) * (w - 3)), y + 2, 3, 2, 24);
  } else if (ty == "tools") {   // which of the last triggers got through
    const int n = (int)D(0); const unsigned h = (unsigned)D(1);
    for (int i = 0; i < 14; i++) c.rect(x + 1 + i * 4, y + 1, 3, 2, i < n ? (((h >> (n - 1 - i)) & 1u) ? 24 : 18) : 21);
    const unsigned r = (unsigned)D(2); for (int i = 0; i < n && i < 14; i++) if ((r >> (n - 1 - i)) & 1u) { c.rect(x + 2 + i * 4, y + 1, 1, 2, 15); c.px(x + 1 + i * 4, y, 24); c.px(x + 3 + i * 4, y, 24); }   // (a ratcheted one: split in two, and taller)
  } else if (ty == "phaser") {
    for (int i = 0; i < w; i += 2) c.px(x + i, y + 2, 18);
    const float k = 0.5f + 0.5f * std::sin(D(0) * TAU) * m->p[1].load(); c.rect(x + (int)std::lround(k * (w - 3)), y, 3, 5, 17);
    if (m->p[5].load() > 0.5f) c.rect(x + (int)std::lround((1 - k) * (w - 3)), y + 1, 3, 3, 3);
  } else if (ty == "sample" || ty == "looper" || ty == "stretch" || ty == "breaks") {   // the sound's outline; the region or slices (Sample); playheads and grains
    const bool smp = ty == "sample"; const int kind = smp ? (int)m->p[1].load() : 0, multi = kind >= 2; int top = y;
    if (multi) {   // KIT / MULTI: a numbered place for each sound; tap one to load, replace, set its ROOT or remove it
      for (int k = 0; k < UiMod::SLOTS; k++) { const int bx = x + k * 6; const bool has = !u.snd[k].id.empty(), sel = k == u.shown;
        if (sel) c.rect(bx, y, 5, 5, has ? 24 : 18); else c.frame(bx, y, 5, 5, has ? 24 : 21); c.text(std::to_string(k + 1), bx + 1, y, sel ? 15 : has ? 9 : 18); }
      top = y + 6; }
    const UiMod::Snd& sd = u.snd[multi ? u.shown : 0]; const int mid = multi ? top + 3 : y + 6, amp = multi ? 2 : 5;
    auto tag = [&](const std::string& l, int col) { c.rect(x, y, Canvas::tw(l) + 2, 7, 25); c.text(l, x + 1, y, col); };   // a little label in the corner
    if (ty == "stretch") {   // the stretched sound's spectrum (low on the left), gliding from one window to the next; green and still when frozen
      const bool fz = D(40) > 0.5f; if ((int)u.spec.size() != 32) u.spec.assign(32, 0.f);
      for (int k = 0; k < 32; k++) u.spec[k] += (D(64 + k) - u.spec[k]) * std::min(1.f, dt * (fz ? 20.f : 3.f));
      for (int i = 0; i < w; i++) { const float f = (float)i / std::max(1, w - 1) * 31; const int k0 = (int)f; const float v = u.spec[k0] + (u.spec[std::min(31, k0 + 1)] - u.spec[k0]) * (f - k0);
        const int h = std::max(0, (int)std::lround(v * 11)); for (int j = 0; j < h; j++) c.px(x + i, y + 11 - j, fz ? 11 : j > 7 ? 4 : 48); c.px(x + i, y + 11, 21); }
      tag(m->p[0].load() < 0.5f ? (fz ? "FROZEN" : "LIVE") : (sd.peaks.empty() ? "TAP LOAD FILE" : fz ? "FROZEN" : "FILE"), fz ? 11 : 18);
      if (m->p[0].load() > 0.5f && D(0) >= 0) { const int hx = x + (int)std::lround(clampf(D(0), 0, 1) * (w - 1)); c.rect(hx - 1, y + 11, 3, 1, 12); } }   // FILE: where it is
    else if (ty == "looper" && m->p[0].load() < 0.5f) {   // LIVE: the window it listens to scrolling by (new on the right), the grains on it; green and still when frozen
      const bool fz = D(40) > 1.5f;
      for (int i = 0; i < w; i++) { const int k = std::min(63, i * 64 / std::max(1, w)); const int h = (int)std::lround(std::min(1.f, D(64 + k) * 1.4f) * 5);
        for (int j = -h; j <= h; j++) c.px(x + i, y + 6 + j, fz ? 11 : 48); if (!h) c.px(x + i, y + 6, 21); }
      char b[32]; std::snprintf(b, 32, fz ? "FROZEN" : "LIVE %dS", (int)m->p[3].load()); tag(b, fz ? 11 : 18); }
    else if (sd.peaks.empty()) { c.text(sd.missing ? "LOAD IT AGAIN" : multi ? (u.snd[u.shown].id.empty() ? "TAP A NUMBER" : "") : smp ? "LOAD OR RECORD" : ty == "stretch" ? "TAP LOAD FILE" : ty == "breaks" ? "LOAD A BREAK" : "LISTENING", x + (multi ? 2 : 2), multi ? top : y + 4, sd.missing ? 14 : 18); }
    else {
      const float a0 = smp && kind != 1 ? m->p[5].load() : 0, b0 = smp && kind != 1 ? a0 + m->p[6].load() * (1 - a0) : 1;
      for (int i = 0; i < w; i++) { const float fx = (float)i / w; const int h = (int)std::lround(sd.peaks[std::min(sd.peaks.size() - 1, (size_t)(fx * sd.peaks.size()))] * amp), col = fx >= a0 && fx <= b0 ? 48 : 21;
        for (int j = -h; j <= h; j++) c.px(x + i, mid + j, col); }
      if (smp && kind == 1) { const int N = std::max(1, (int)m->p[2].load()); for (int k = 1; k < N; k++) { const int sx = x + (int)std::lround((float)k / N * (w - 1)); for (int j = 0; j < 12; j += 2) c.px(sx, y + j, 24); } }   // where the slices are cut
      else if (smp) for (float xx : {a0, b0}) for (int j = top - y; j < 12; j += 2) c.px(x + (int)std::lround(xx * (w - 1)), y + j, 24);
      if (ty == "breaks") {   // BREAKS: where the slices are cut, the one playing lit, and where it is
        const int N = std::max(1, (int)std::lround(m->p[m->def->paramIndex("slices")].load())), sl = (int)D(2);
        if (D(0) > 0.5f && sl >= 0 && sl < N) { const int x0 = x + (int)std::lround((float)sl / N * (w - 1)), x1 = x + (int)std::lround((float)(sl + 1) / N * (w - 1)); c.rect(x0, y + 11, std::max(1, x1 - x0), 1, 17); }
        for (int k = 1; k < N; k++) { const int sx = x + (int)std::lround((float)k / N * (w - 1)); for (int j = 0; j < 11; j += 2) c.px(sx, y + j, 24); }
        if (D(0) > 0.5f) { const int px = x + (int)std::lround(clampf(D(1), 0, 1) * (w - 1)); for (int j = 0; j < 11; j++) c.px(px, y + j, 12); } }
      if (smp) { const int n = (int)D(0); for (int k = 0; k < n && k < 12; k++) { if (multi && (int)D(20 + k) != u.shown) continue; const int px = x + (int)std::lround(clampf(D(1 + k), 0, 1) * (w - 1)); for (int j = top - y; j < 12; j++) c.px(px, y + j, 12); } }
    }
    const int monK = smp ? m->def->paramIndex("mon") : -1; const int monV = monK >= 0 ? (int)std::lround(m->p[monK].load()) : 0;
    const bool fbShow = smp && D(45) > 0.5f && (monV == 2 || (monV == 1 && D(40) >= 1.5f));   // the loop warning only when it would have been monitoring
    if (smp && fbShow) {   // SAMPLER recording: what it's doing, in red, over the sound
      const int st = (int)std::lround(D(40)); char b[40]; const bool od = m->p[m->def->paramIndex("recmode")].load() > 0.5f && !u.snd[0].peaks.empty();   // OVERDUB needs a sound to lay over
      if (st == 1) std::snprintf(b, 40, "WAITING FOR THE BAR"); else if (st == 3) std::snprintf(b, 40, "FINISHING");
      else if (st == 2) { if (D(44) > 0) std::snprintf(b, 40, "%s %.1F/%.0FS", od ? "OVERDUB" : "REC", D(41), D(44)); else std::snprintf(b, 40, "%s %.1FS", od ? "OVERDUB" : "REC", D(41)); }
      else std::snprintf(b, 40, "LOOP: NO MONITOR");
      std::string l = b; l = l.substr(0, (size_t)std::max(4, (w - 2) / 4)); if (sd.peaks.empty()) c.rect(x, y, w, 12, 25); else c.rect(x, y, Canvas::tw(l) + 2, 7, 25); c.text(l, x + 1, y + (sd.peaks.empty() ? 3 : 1), st ? 14 : 18); }
    if (!smp && ty != "breaks" && D(0) >= 0) { const int hx = x + (int)std::lround(clampf(D(0), 0, 1) * (w - 1)); for (int j = ty == "looper" && m->p[0].load() < 0.5f ? 8 : 0; j < 12; j++) c.px(hx, y + j, 12);   // LIVE: below its words
      const int n = (int)D(1); for (int k = 0; k < n && k < 30; k++) c.px(x + (int)std::lround(clampf(D(2 + k), 0, 1) * (w - 1)), y + 6 + (int)(std::rand() % 9) - 4, 4); }
  } else if (ty == "comp" || ty == "limit" || ty == "master") {   // how loud it is (top) and how much it's turning down (red, from the right)
    stereoMeter(c, u, x, y, w, std::pow(10.f, D(1) / 20), std::pow(10.f, D(3) / 20), dt);   // L and R: how loud
    const int bx = x + 10, bw = w - 10;
    const float gr = clampf(-D(0) / 18, 0, 1); const int gy = y + 16;   // GR: how much it's turning down (red, from the right)
    c.text("GR", x, gy - 1, 18); c.rect(bx, gy, bw, 2, 21); if (gr > 0.003f) c.rect(bx + bw - (int)std::lround(gr * bw), gy, (int)std::lround(gr * bw), 2, 14);
    if (ty == "master") { const float gg = clampf(-D(2) / 12, 0, 1); if (gg > 0.003f) c.rect(bx + bw - (int)std::lround(gg * bw), gy + 1, (int)std::lround(gg * bw), 1, 12); }
  } else if (ty == "qwerty") {   // the 36 notes, an octave a row (C-0 at the bottom), each with its key. Tap one, then press a key to put it there
    const int qRoot = eng->key.root.load(std::memory_order_relaxed); const auto& qSc = scales()[std::clamp(eng->key.scale.load(std::memory_order_relaxed), 0, (int)scales().size() - 1)]; const auto& qSteps = qSc.steps;
    const int cw = (w - 6) / 12; static const char* NN = "C#D#EF#G#A#B"; for (int k = 0; k < 12; k++) { const std::string l(1, NN[k]); c.text(l, x + 6 + k * cw + (cw - 1 - Canvas::tw(l)) / 2, y, NN[k] == '#' ? 21 : 18); }   // C # D # E F # G # A # B
    for (int r = 0; r < 3; r++) { const int ry = y + 7 + (2 - r) * 8; c.text(std::to_string(r), x, ry + 1, 18);
      for (int k = 0; k < 12; k++) { const int i = r * 12 + k, cx = x + 6 + k * cw; u.lit[i] = std::max(0.f, u.lit[i] - dt);
        const bool learn = qwLearn == i && std::fmod(blink, 0.5f) < 0.3f, lit = u.lit[i] > 0, sharp = NN[k] == '#';
        const int deg = ((k - qRoot) % 12 + 12) % 12; bool in = false; for (int st : qSteps) if (st == deg) in = true;   // in the session's key and scale: the accent colour, as on NOTE GRID
        if (lit || learn) c.rect(cx, ry, cw - 1, 7, learn ? 12 : 4); else c.rect(cx, ry, cw - 1, 7, in ? 24 : sharp ? 26 : 21);
        std::string s = qwKeys[i]; if (s.size() > 2) s = s.substr(0, 2); if (qwLearn == i) s = "?";
        if (!s.empty()) c.text(s, cx + (cw - 1 - Canvas::tw(s)) / 2, ry + 1, lit || learn || in ? 15 : 9); } }
  } else if (ty == "euclid") {   // EUCLID DRUMS: each lane's rhythm as a ring (its hits filled in, where it's got to lit), the chosen lane brighter
    static const char* NM[4] = {"KICK", "SNARE", "HAT", "PERC"}; const int lane = (int)std::lround(m->p[m->def->paramIndex("lane")].load());
    const int r = std::max(6, std::min(14, w / 8 - 2));
    for (int l = 0; l < 4; l++) {
      const int cx = x + w * (2 * l + 1) / 8, cy = y + r + 1; const int st = std::max(1, std::min(32, (int)std::lround(m->p[m->def->paramIndex("st" + std::to_string(l + 1))].load())));
      const int pk = (int)D(4 + l), hits = pk / 64, rot = pk % 64 - 32, at = (int)D(l); const bool sel = l == lane;
      for (int k = 0; k < st; k++) { const float an = -PI / 2 + TAU * k / st; const int px = cx + (int)std::lround(std::cos(an) * r), py = cy + (int)std::lround(std::sin(an) * r);
        const bool hit = euclidHit(k, st, hits, rot), now = k == at;
        if (hit) c.rect(px - 1, py - 1, 2, 2, now ? 4 : sel ? 9 : 18); else c.px(px, py, now ? 4 : sel ? 18 : 21); }
      const std::string t = NM[l]; c.text(t, cx - Canvas::tw(t) / 2, y + 2 * r + 4, D(9 + l) > 0.5f ? 4 : sel ? 9 : 21); }
  } else if (ty == "nloop") {   // everything recorded (time along, pitch up), the part that plays round (START to its LENGTH) lit, the playhead
    const int H = vh, n = m->evN.load(); const int st = (int)D(1); const float S = D(6), L = std::max(0.01f, D(2));
    float lo = 200, hi = -1, tmax = 0; for (int i = 0; i < n; i++) { const float nt = m->ev[i * 4 + 1].load(); lo = std::min(lo, nt); hi = std::max(hi, nt); tmax = std::max(tmax, m->ev[i * 4].load()); }
    if (hi < lo) { lo = 48; hi = 72; } if (hi - lo < 12) { const float mid = (hi + lo) / 2; lo = mid - 6; hi = mid + 6; }
    const float span = st == 1 ? std::max(1.f, D(3)) : std::max(S + L, tmax + 0.25f); const int top = (int)D(5);
    auto X = [&](float tt) { return x + (int)std::lround(tt / span * (w - 2)); };
    c.rect(x, y, w, H, 26); if (st != 1) c.rect(X(S), y, std::max(1, X(S + L) - X(S)), H, 25);   // the part that plays
    for (float bt = 0; bt <= span && span / std::max(1.f, 1.f) < 600; bt += span > 32 ? 4 : 1) { const int gx = X(bt); for (int j = 0; j < H; j += (std::fmod(bt, 4.f) < 0.01f ? 1 : 3)) c.px(gx, y + j, 21); }   // beats (bars brighter)
    for (int i = 0; i < n; i++) { const float tt = m->ev[i * 4].load(); const float nt = m->ev[i * 4 + 1].load(), vel = m->ev[i * 4 + 2].load(); const int ly = (int)m->ev[i * 4 + 3].load();
      const bool in = st == 1 || (tt >= S && tt < S + L); const int px0 = X(tt), py0 = y + H - 2 - (int)std::lround((nt - lo) / (hi - lo) * (H - 3));
      c.rect(px0, py0, 2, 2, !in ? 21 : ly == top ? (vel > 0.6f ? 4 : 9) : ly == top - 1 ? 24 : 44); }
    auto label = [&](const std::string& t, int col) { c.rect(x + 1, y + 1, Canvas::tw(t) + 3, 7, 25); c.text(t, x + 2, y + 2, col); };   // on its own patch (the inset colour), clear of the grid
    if (st == 1) { char b[32]; std::snprintf(b, 32, "RECORDING %.1f BEATS", D(3)); label(b, 14); }
    else if (n == 0) label("RECORD SOME NOTES", 18);
    else { const int hx = X(D(0)); for (int j = 0; j < H; j++) c.px(hx, y + j, st == 2 ? 14 : 9);
      for (int e2 = 0; e2 < 2; e2++) { const int lx = std::min(x + w - 2, X(e2 ? S + L : S)), col = drag.kind == D_NLOOP && drag.m == &u && drag.dir == e2 ? 4 : 12;   // the start and end lines: drag them
        for (int j = 0; j < H; j += 2) c.px(lx, y + j, col); c.rect(lx - 1, y, 3, 3, col); c.rect(lx - 1, y + H - 3, 3, 3, col); } }
  } else if (m->def->scope) { drawScope(c, u, x, y, w, vh, dt);
  } else if (ty == "pulsar" || ty == "complex" || ty == "bow" || ty == "epiano") {   // the wave it's making
    const int iw = w - 4, mid = y + vh / 2; int py = mid; c.rect(x + 2, mid, iw, 1, 21); for (int i = 0; i < iw; i++) { const int v = mid - (int)std::lround(clampf(D(i * 60 / iw) * 0.9f, -1, 1) * (vh / 2 - 1)); const int a = std::min(v, py), b = std::max(v, py); c.rect(x + 2 + i, a, 1, b - a + 1, catCol(m->def->cat)); py = v; }
  } else if (ty == "radio") {   // the dial, its stations and the needle
    const int iw = w - 6, ly = y + vh - 5; for (int i = 0; i <= 20; i++) c.rect(x + 3 + i * (iw - 1) / 20, ly, 1, i % 5 ? 2 : 4, 21); for (int k = 0; k < 8; k++) { const int X = x + 3 + (int)((0.06f + k * 0.126f) * (iw - 1)); const bool on = (int)D(2) == k && D(1) > 0.3f; c.rect(X - 1, ly - 5, 3, 3, on ? 14 : catCol(m->def->cat)); }
    c.rect(x + 3 + (int)(clampf(D(0), 0, 1) * (iw - 1)), y, 1, vh - 1, 14);
  } else if (ty == "scenes") { drawScenes(c, u, x, y, w, vh);
  } else if (ty == "drone") {   // its oscillators: each a bar as tall as it's loud, shivering as the others push it
    const int bw = std::max(2, (w - 8) / 8), mid = y + vh / 2;
    for (int k = 0; k < 8; k++) { const float lv = clampf(D(k), 0, 1.2f), sh = D(k + 8); const int h = (int)std::lround(lv * (vh / 2 - 2)), X = x + 4 + k * bw, off = (int)std::lround(sh * lv * 1.6f);
      if (lv < 0.02f) { c.px(X + bw / 2 - 1, mid, 21); continue; } c.rect(X, mid - h + off, bw - 2, std::max(1, h * 2), catCol(m->def->cat)); c.rect(X, mid - h + off, bw - 2, 1, 4); }
  } else if (ty == "chaos") {   // the register's eight bits, moving along; and the steps they make
    const int reg = (int)D(0), bw = std::max(3, (w - 6) / 8); u.ht += dt; if (u.ht > 0.05f) { u.ht = 0; u.hist[u.hi] = D(1); u.hi = (u.hi + 1) % 48; }
    for (int k = 0; k < 8; k++) c.rect(x + 3 + k * bw, y + 1, bw - 1, 4, (reg >> k) & 1 ? 14 : 21);
    for (int i = 0; i < w - 6; i++) { const float v = u.hist[(u.hi + i * 48 / (w - 6)) % 48]; c.px(x + 3 + i, y + 7 + (int)std::lround((1 - v) * 0.5f * (vh - 9)), 4); }
  } else if (ty == "lens") {   // what its frame sees, as big as fits; the cells that just played, and the rows (each a note) down the right
    if (u.lens && u.lens->vw > 0 && u.lens->vh > 0) { const LensUi& L = *u.lens; const int bw = w - 5, bh = vh - 2; const float z = std::min(bw / (float)L.vw, bh / (float)L.vh);
      const int dw = std::max(1, (int)(L.vw * z)), dh = std::max(1, (int)(L.vh * z)), x0 = x + (bw - dw) / 2, y0 = y + (bh - dh) / 2; const uint8_t* ik = c.ink; c.ink = nullptr;
      for (int j = 0; j < dh; j++) for (int i = 0; i < dw; i++) c.px(x0 + i, y0 + j, L.view[(size_t)std::min(L.vh - 1, (int)(j / z)) * L.vw + std::min(L.vw - 1, (int)(i / z))]);
      const int rows = std::max(1, L.watch.rows), col = lensCol(L.num);
      for (int r = 0; r < rows; r++) { const int ya = y0 + (rows - 1 - r) * dh / rows, yb = y0 + (rows - r) * dh / rows; float lit = 0;
        for (int q = 0; q < LensWatch::COLS; q++) { const float f = L.watch.lit[r * LensWatch::COLS + q]; lit = std::max(lit, f); if (f > 0.25f) { const int xa = x0 + q * dw / LensWatch::COLS, xb = x0 + (q + 1) * dw / LensWatch::COLS; c.frame(xa, ya, std::max(3, xb - xa), std::max(3, yb - ya), col); } }
        c.rect(x + w - 3, ya, 2, std::max(1, yb - ya - 1), lit > 0.25f ? col : 21); }
      c.ink = ik; }
  } else if (ty == "stage") {   // the video, small, as the stage window shows it; and its name
    auto it = stagePrev.find(m->id); const int ph = vh - 9;
    if (it != stagePrev.end() && it->second.w > 0 && it->second.h > 0 && ph > 4) { const StagePrev& sp = it->second;
      for (int j = 0; j < ph; j++) for (int i = 0; i < w - 2; i++) { const int sx = i * sp.w / (w - 2), sy = j * sp.h / ph; c.px(x + 1 + i, y + j, sp.px[(size_t)sy * sp.w + sx]); }
      stagePrevAt.push_back({x + 1, y, w - 2, ph}); if (!lensCv || &c != lensCv.get()) { Rect& r = stagePrevAt.back(); r.id = u.m->id; if (x >= 0 && x < c.W && y + ph > 0 && y < c.H) r.panel = c.buf[(size_t)std::max(0, y) * c.W + x]; r.px.assign((size_t)r.w * r.h, 255); for (int j = 0; j < r.h; j++) for (int i = 0; i < r.w; i++) if (r.x + i >= 0 && r.x + i < c.W && r.y + j >= 0 && r.y + j < c.H) r.px[(size_t)j * r.w + i] = c.buf[(size_t)(r.y + j) * c.W + r.x + i]; }
      std::string nm = sp.name; while (!nm.empty() && Canvas::tw(nm) > w - 2) nm.pop_back(); c.text(nm, x + 1, y + ph + 2, 9); }
    else { const std::string n = it != stagePrev.end() && !it->second.note.empty() ? it->second.note : std::string("NO VIDEO");
      std::string line, rest = n; int yy = y + 1; while (!rest.empty() && yy < y + vh - 6) { size_t cut = rest.size(); while (cut > 0 && Canvas::tw(rest.substr(0, cut)) > w - 2) { const size_t sp2 = rest.rfind(' ', cut - 1); cut = sp2 == std::string::npos || sp2 == 0 ? cut - 1 : sp2; }
        c.text(rest.substr(0, cut), x + 1, yy, 18); rest = cut < rest.size() ? rest.substr(cut + (rest[cut] == ' ' ? 1 : 0)) : std::string(); yy += 7; } }
  } else if (ty == "pitchnotes") {   // the pitch it hears over the last moments (C2 at the foot to C6 at the top), and the note it last sent
    u.ht += dt; if (u.ht > 0.03f) { u.ht = 0; u.hist[u.hi] = D(0); u.hi = (u.hi + 1) % 48; }
    const int gw = w; for (int k = 0; k < 48; k++) { const float v = u.hist[(u.hi + k) % 48]; if (v < 0) continue;
      const int yy = y + 13 - (int)std::lround(clampf((v - 36) / 48, 0, 1) * 6), xx = x + (int)std::lround(k * (gw - 1) / 47.f); c.rect(xx, yy, 1, 1, 11); }
    const int cn = (int)D(2); const int mk = m->def->paramIndex("mode"); std::string nt = cn >= 0 ? "NOTE " + noteName(cn) : "NO NOTE";
    if (mk >= 0 && m->p[mk].load() > 0.5f && m->p[mk].load() < 1.5f && D(7) > 0.5f) { nt.clear(); for (int i = 0; i < (int)D(7) && i < 4; i++) nt += (i ? " " : "") + noteName((int)D(3 + i)); }   // CHORDS: the notes it sent c.text(nt, x + w - 1 - Canvas::tw(nt), y + 1, cn >= 0 ? 4 : 18);
  } else if (ty == "listen") {   // what key and scale it hears, how sure it is, the runner-up, and the 12 notes it's hearing
    const int r = (int)D(0), sc = std::max(0, std::min((int)scales().size() - 1, (int)D(1))), r2 = (int)D(3), sc2 = std::max(0, std::min((int)scales().size() - 1, (int)D(4)));
    if (D(2) <= 0 && D(18) < 1e-6f) c.text("LISTENING...", x + 1, y + 1, 18);
    else { const std::string b1 = std::string(KEY_NAMES[r % 12]) + " " + scales()[sc].name, p1 = std::to_string((int)std::lround(D(2) * 100)) + "%";
      c.text(b1.substr(0, 12), x + 1, y + 1, 4); c.text(p1, x + w - 1 - Canvas::tw(p1), y + 1, 9);
      const std::string b2 = std::string("OR ") + KEY_NAMES[r2 % 12] + " " + scales()[sc2].name; c.text(b2.substr(0, 15), x + 1, y + 8, 18); }
    bool inSc[12] = {false}; for (int st : scales()[sc].steps) inSc[(r + st) % 12] = true;
    const int bw = std::max(2, (w - 2) / 12);
    for (int i = 0; i < 12; i++) { const int h = (int)std::lround(clampf(D(6 + i), 0, 1) * 9), bx = x + 1 + i * bw; c.px(bx, y + 25, 21);
      if (h > 0) c.rect(bx, y + 25 - h, bw - 1, h, inSc[i] ? (i == r ? 4 : 11) : 21); }
    { const float bp = D(19); const std::string t = bp > 0 ? "TEMPO " + std::to_string((int)std::lround(bp)) + " BPM" : "NO CLEAR TEMPO", pc = bp > 0 ? std::to_string((int)std::lround(D(20) * 100)) + "%" : "";   // the tempo it hears
      c.text(t, x + 1, y + 28, bp > 0 ? 4 : 18); if (!pc.empty()) c.text(pc, x + w - 1 - Canvas::tw(pc), y + 28, 9); }
  } else if (ty == "journey") {   // the steps (tap one to choose its key; below it, its own scale), coloured by how smooth the change into each is
    const int N = std::max(1, std::min(8, (int)std::lround(m->p[0].load()))), sw = std::min(16, (w + 1) / N), cur = (int)D(8), nxt = (int)D(9), hsc = (int)D(10), nsc = (int)scales().size();
    auto keyAt = [&](int i) { return (int)std::lround(m->seq[Module::si(i, 0)].load()); };
    auto scAt = [&](int i) { const float v = m->seq[Module::si(i, 0) + 1].load(); return std::max(0, std::min(nsc - 1, v >= 10 ? (int)std::lround(v) - 10 : hsc)); };
    auto mask = [&](int r, int sc) { int mm = 0; for (int st : scales()[sc].steps) mm |= 1 << ((r + st) % 12); return mm; };
    for (int i = 0; i < N; i++) { const int bx = x + i * sw, k = keyAt(i); const int bw = sw - 1;
      int col = 21; if (k >= 0) { int pj = -1; for (int j = 1; j <= N; j++) { const int q = ((i - j) % N + N) % N; if (keyAt(q) >= 0) { pj = q; break; } }   // the step before (round the end)
        if (pj >= 0) { int dd = 0; for (int xm = mask(keyAt(pj), scAt(pj)) ^ mask(k, scAt(i)); xm; xm &= xm - 1) dd++; dd /= 2; col = dd <= 1 ? 11 : dd == 2 ? 4 : 14; } else col = 11; }
      if (i == cur && k >= 0) c.rect(bx, y, bw, 9, 9); c.frame(bx, y, bw, 9, col);
      const std::string kt = k >= 0 ? std::string(KEY_NAMES[k % 12]) : std::string("-"); c.text(kt, bx + (bw - Canvas::tw(kt) + 1) / 2, y + 1, i == cur && k >= 0 ? 27 : k >= 0 ? 9 : 21);   /* the step's key in the module's own text colour (it was black, lost on dark themes) */
      if (i == nxt && i != cur) c.rect(bx + 1, y + 7, bw - 2, 1, 4);   // the next step: a line along its foot
      const float sv = m->seq[Module::si(i, 0) + 1].load(); if (k >= 0 && sv >= 10) { std::string ab = scales()[std::max(0, std::min(nsc - 1, (int)std::lround(sv) - 10))].name; ab = ab.substr(0, 2); c.text(ab, bx + (bw - Canvas::tw(ab) + 1) / 2, y + 10, 18); } }
    auto kn = [&](float r, float sc) { return std::string(KEY_NAMES[((int)r % 12 + 12) % 12]) + " " + scales()[std::max(0, std::min(nsc - 1, (int)sc))].name; };
    const int room = std::max(4, w / 4); c.text(kn(D(0), D(1)).substr(0, room), x + 1, y + 18, D(6) > 0.5f ? 11 : 4);
    const int bl = (int)D(4); std::string when = u.m->mute.load() ? "STOPPED" : D(2) < 0 ? "NO STEPS" : D(5) > 0.5f ? "NEXT ON THE BAR" : bl < 0 ? "WAITING FOR NEXT" : bl == 1 ? "NEXT IN 1 BAR" : "NEXT IN " + std::to_string(bl) + " BARS";
    if (D(6) > 0.5f && !u.m->mute.load()) when += " (SOFT)"; c.text(when.substr(0, room), x + 1, y + 25, 21);
    if (D(7) >= 0) { const int bw = (int)std::lround(clampf(D(7), 0, 1) * (w - 2)); c.rect(x + 1, y + 32, w - 2, 1, 21); c.rect(x + 1, y + 32, bw, 1, 9); }
  } else if (ty == "tracker") {
    drawTracker(c, u, x, y, w, dt);
  } else if (ty == "sixteen") { drawSixteen(c, u, x, y, w, dt);
  } else if (ty == "knobs") { drawKnobs(c, u, x, y, w, dt);
  } else if (ty == "keys") {
    const int root = keyOf(u, *eng), sc = scaleOf(u, *eng), n = (int)scales()[sc].steps.size();
    const int oct = (int)m->p[1].load(), rowStep = 8;   // each row carries on up the scale from the row below
    int kcw, kch; keysCell(u, kcw, kch);
    for (int i = 0; i < 32; i++) { const int deg = (i / 8) * rowStep + (i % 8), note = (int)midiOf(degOf(oct, deg, sc), root, sc), cx = (i % 8) * kcw, cy = (3 - i / 8) * kch;
      u.lit[i] = std::max(0.f, u.lit[i] - dt);
      const bool lit = u.lit[i] > 0, isRoot = deg % n == 0;
      c.rect(x + cx, y + cy, kcw - 1, kch - 1, lit ? 4 : isRoot ? 24 : 21); const std::string t = noteName(note); c.text(t, x + cx + kcw / 2 - Canvas::tw(t) / 2, y + cy + (kch - 5) / 2, lit || isRoot ? 15 : 9); }
  } else if (ty == "mixer") {   // a meter for each channel showing (L and R, after its level and pan), its number over it, its M (mute) and S (solo) boxes under it, lit when on
    const int n = mixWide(u) ? 8 : 4, cw = (w - 2) / n; bool anySolo = false;
    for (int k = 0; k < n; k++) { const int si = m->def->paramIndex(("o" + std::to_string(k + 1)).c_str()); if (si >= 0 && m->p[si].load() > 0.5f) anySolo = true; }
    for (int k = 0; k < n; k++) { const int cx = x + 1 + k * cw + (cw - 8) / 2; const float v = clampf((20 * std::log10(D(k) + 1e-6f) + 48) / 48, 0, 1), vr = clampf((20 * std::log10(D(8 + k) + 1e-6f) + 48) / 48, 0, 1);
      const int mk = m->def->paramIndex(("m" + std::to_string(k + 1)).c_str()), sk = m->def->paramIndex(("o" + std::to_string(k + 1)).c_str());
      const bool muted = mk >= 0 && m->p[mk].load() > 0.5f, solo = sk >= 0 && m->p[sk].load() > 0.5f, quiet = muted || (anySolo && !solo);
      c.text(std::to_string(k + 1), cx + 2, y + 1, quiet ? 21 : 18);
      for (int j = 0; j < 9; j++) for (int sd = 0; sd < 2; sd++) { const bool on = !quiet && j < (int)std::lround((sd ? vr : v) * 9); c.rect(cx + 2 + sd * 3, y + 15 - j, 2, 1, on ? (j > 7 ? 14 : j > 5 ? 12 : 9) : 21); }
      for (int b = 0; b < 2; b++) { const bool lit = b ? solo : muted; const int by = y + 17 + b * 9; const char* t = b ? "S" : "M";
        if (lit) c.rect(cx, by, 8, 8, 4); else c.frame(cx, by, 8, 8, 18); c.text(t, cx + 2, by + 1, lit ? 25 : 18); } }   // (its letter in the middle)
    // under them, lying down: what SEND IN gives each send, and what RETURN brings into OUT (left over right, after their levels)
    static const char* NM[3] = {"IN TO A", "IN TO B", "RETURN"}; const int bx = x + 31, bw = w - 31;
    for (int k = 0; k < 3; k++) { const int by = y + 37 + k * 7; c.text(NM[k], x, by, 18);
      for (int sd = 0; sd < 2; sd++) { const int on = (int)std::lround(clampf((20 * std::log10(D(16 + k * 2 + sd) + 1e-6f) + 48) / 48, 0, 1) * bw); for (int i = 0; i < bw; i++) c.rect(bx + i, by + sd * 3, 1, 2, i < on ? (i * 9 >= bw * 8 ? 14 : i * 9 >= bw * 6 ? 12 : 9) : 21); } }
  } else if (ty == "spectrum") {   // 64 bars, low on the left; behind them the shading (GUIDE); a mark over narrow peaks; the frequencies along the bottom
    if (u.spec.size() != 64) { u.spec.assign(64, -120.f); u.specPk.assign(64, -120.f); u.specPkT.assign(64, 0.f); u.specRing.assign(64, 0.f); }
    for (int k = 0; k < 64; k++) { const float v = D(k); u.spec[k] = v > u.spec[k] ? v : std::max(v, u.spec[k] - dt * 30);   // up at once, down 30 dB a second
      if (u.spec[k] >= u.specPk[k]) { u.specPk[k] = u.spec[k]; u.specPkT[k] = 1.5f; } else if ((u.specPkT[k] -= dt) <= 0) u.specPk[k] = std::max(u.spec[k], u.specPk[k] - dt * 15); }
    for (int k = 0; k < 64; k++) u.specRing[k] = specPeakNow(u.spec, k) ? std::min(5.f, u.specRing[k] + dt) : std::max(0.f, u.specRing[k] - dt * 2);   // how long it has been ringing
    const int guide = (int)std::lround(m->p[0].load()), H = 36, top = y + 2, base = top + H; const float sr = std::max(8000.f, D(64));
    auto hAt = [&](float db) { return (int)std::lround(clampf((db + 72) / 72, 0, 1) * H); };
    for (int i = 0; i < w; i++) { const float k = (float)i / w * 64; const int kb = std::min(63, (int)k); const float hz = specHz(k + 0.5f / w * 64); const int z = guide ? specZone(hz) : 0;
      for (int j = 0; j < H; j++) { const int py = base - 1 - j; if ((z == 2 && ((i + j) & 1) == 0) || (z == 1 && (i & 1) == 0 && (j & 1) == 0) || (z == 0 && j % 12 == 11 && (i & 1) == 0)) c.px(x + i, py, 21); }   // shading; and faint lines every 24 dB
      if (hz > sr / 2) continue;
      const int h = hAt(u.spec[kb]), col = guide && specZone(hz) == 2 && u.spec[kb] > -60 ? 14 : guide && specZone(hz) == 1 ? 12 : 3;
      for (int j = 0; j < h; j++) c.px(x + i, base - 1 - j, col);
      const int ph = hAt(u.specPk[kb]); if (ph > 0 && ph > h) c.px(x + i, base - ph, 9);
      if (specPeak(u, kb) && (int)((float)(i + 1) / w * 64) != kb) { const int ty2 = base - h - 3; c.px(x + i, ty2, 14); c.px(x + i - 1, ty2 - 1, 14); c.px(x + i + 1, ty2 - 1, 14); } }   // over the middle of a peak's bar
    if (guide == 2) for (auto zr : {std::pair<float, float>{200, 500}, {2000, 5000}, {5000, 9000}}) {   // ALL: where sound often piles up, marked along the top
      const int a0 = x + (int)std::lround(std::log(zr.first / 10) / std::log(2400.f) * w), a1 = x + (int)std::lround(std::log(zr.second / 10) / std::log(2400.f) * w);
      for (int i = a0; i < a1; i++) if ((i & 1) == 0) c.px(i, top - 1, 18); c.px(a0, top, 18); c.px(a1 - 1, top, 18); }
    for (auto l : {std::pair<float, const char*>{20, "20"}, {100, "100"}, {1000, "1K"}, {10000, "10K"}}) { const int lx2 = x + (int)std::lround(std::log(l.first / 10) / std::log(2400.f) * w);
      c.px(lx2, base, 18); c.text(l.second, std::max(x, std::min(x + w - Canvas::tw(l.second), lx2 - Canvas::tw(l.second) / 2)), base + 2, 18); }
  } else if (ty == "amp" || ty == "level") {
    stereoMeter(c, u, x, y, w, D(0), D(1), dt);
  } else if (ty == "xfade") {   // the fader: where it is now (the handle) and where FADE sits (a mark under the track); drag it to set FADE
    const int sy = y + 5, tx0 = x + 6, tw0 = w - 12; const float now = clampf(D(0), 0, 1), fd = clampf(m->p[0].load(), 0, 1); const int hx = tx0 + (int)std::lround(now * tw0);
    c.text("A", x, sy - 2, now < 0.5f ? 9 : 18); c.text("B", x + w - 3, sy - 2, now > 0.5f ? 9 : 18);
    for (int i = 0; i <= tw0; i++) { c.px(tx0 + i, sy, 21); c.px(tx0 + i, sy + 1, 21); }
    const int fx = tx0 + (int)std::lround(fd * tw0); c.px(fx, sy + 5, 9); c.px(fx - 1, sy + 6, 9); c.px(fx, sy + 6, 9); c.px(fx + 1, sy + 6, 9);
    c.rect(hx - 2, sy - 3, 5, 8, 4); c.px(hx, sy - 2, 15); c.px(hx, sy + 3, 15);
  } else if (ty == "out") {
    stereoMeter(c, u, x, y, w, D(0), D(3), dt);
    if (m->disp[1].load() > 0.5f) { const int sec = (int)m->disp[2].load(); char b[24]; std::snprintf(b, 24, "REC %d:%02d", sec / 60, sec % 60);
      if (((int)(blink * 2)) % 2) c.rect(x + 2, y + 16, 3, 3, 14); c.text(b, x + 8, y + 15, 14); }
    else c.text("NOT RECORDING", x + 2, y + 15, 18);
    if (m->p[m->def->paramIndex("mas")].load() > 0.5f) {   // MASTER: how much CEILING is holding down (and GLUE, a thin line under it), and how loud it all is
      const int bx = x + 10, bw = w - 10, gy = y + 24; const float gr = clampf(-D(5) / 18, 0, 1), gg = clampf(-D(4) / 12, 0, 1); c.text("GR", x, gy - 1, 18); c.rect(bx, gy, bw, 2, 21);
      if (gr > 0.003f) c.rect(bx + bw - (int)std::lround(gr * bw), gy, (int)std::lround(gr * bw), 2, 14); if (gg > 0.003f) c.rect(bx + bw - (int)std::lround(gg * bw), gy + 1, (int)std::lround(gg * bw), 1, 12);
      const std::string t = (D(6) < -69 ? std::string("--") : std::to_string((int)std::lround(D(6)))) + " LUFS"; c.text("LOUD", x, y + 31, 18); c.text(t, x + w - Canvas::tw(t), y + 31, 9); }
  }
}

// ---------------- the Tracker's list of steps ----------------
static void trClamp(UiMod& u) { u.scroll = clampf(std::round(u.scroll), 0, (float)std::max(0, trShown(u.m) - trRows(u.m))); }
static void trShow(UiMod& u, int row) { if (row < u.scroll) u.scroll = (float)row; else if (row >= u.scroll + trRows(u.m)) u.scroll = (float)(row - trRows(u.m) + 1); trClamp(u); }
void Ui::drawTracker(Canvas& c, UiMod& u, int x, int y0, int w, float dt) {
  Module* m = u.m; const int TR_ROWS = trRows(m), len = trLen(m), shown = trShown(m), pos = (int)m->disp[0].load(), div = std::max(1, (int)m->disp[1].load()), cur = m->cursor.load();
  const int nc = trCols(m), curC = std::min(nc - 1, m->cursorCol.load()), head = trHead(m), y = y0 + head;
  u.colScroll = std::max(0, std::min(std::max(0, nc - TR_VIS), u.colScroll)); const int vis = std::min(TR_VIS, nc), cw = (w - 16) / vis;
  u.hold = std::max(0.f, u.hold - dt);
  if (u.hold <= 0 && pos >= 0 && (pos < u.scroll || pos >= u.scroll + TR_ROWS)) u.scroll = (float)pos;   // follows the playhead, except for a few seconds after you touch it
  trClamp(u); const int sc = (int)u.scroll;
  if (head) {   // which columns are on show, and < > to move along
    if (u.colScroll > 0) c.text("<", x + 1, y0, 9);
    if (u.colScroll + TR_VIS < nc) c.text(">", x + w - 4, y0, 9);
    for (int k = 0; k < vis; k++) { const int col = u.colScroll + k; const std::string t = std::to_string(col + 1); c.text(t, x + 16 + k * cw, y0, col == curC ? 4 : 18); } }
  auto num = [](int r) { char b[16]; std::snprintf(b, 16, "%03d", r + 1); return std::string(b); };
  for (int i = 0; i < TR_ROWS; i++) { const int r = sc + i, ry = y + 1 + i * 6; if (r >= shown) break;
    if (r >= len) { if (r == len) { for (int k = 0; k < w; k += 2) c.px(x + k, ry - 1, 18); c.text("OFF", x + w - 13, ry, 18); }
      c.text(num(r), x + 1, ry, 21);
      for (int k = 0; k < vis; k++) { const float nt = m->seq[Module::si(r, u.colScroll + k)].load(); c.text(nt >= 0 ? noteName((int)nt) : "---", x + 16 + k * cw, ry, 21); } continue; }
    const bool play = r == pos, isCur = r == cur, beat = r % div == 0;
    if (play) c.rect(x, ry - 1, w, 7, 17);
    c.text(num(r), x + 1, ry, play ? 15 : beat ? 9 : 18);
    for (int k = 0; k < vis; k++) { const int col = u.colScroll + k, cx = x + 16 + k * cw; const float nt = m->seq[Module::si(r, col)].load(); const bool has = nt >= 0;
      const bool here = isCur && col == curC && !play; if (here) c.rect(cx - 1, ry - 1, cw, 7, 21);   // the cursor: this step, this column
      bool on = false; if (!has) for (int k2 = 1; k2 <= len; k2++) { const int r0 = ((r - k2) % len + len) % len; if (m->seq[Module::si(r0, col)].load() >= 0) { on = m->lenAt(r0, col).load() > k2 + 0.5f; break; } }   // still sounding from a note above: a line down the steps it lasts
      if (on) c.rect(cx + 5, ry - 1, 1, 7, play ? 15 : 9); else c.text(has ? noteName((int)nt) : "---", cx, ry, play ? 15 : has || here ? 9 : 18);
      { const int wn = (int)std::lround(m->seq[Module::si(r, col + 4)].load()); if (wn > 0) c.text(std::to_string(wn), cx + 12, ry, play ? 15 : has ? 4 : 18); }   // its RANDOM NOTE: how far it can wander
      if (has) { const int vh = std::max(1, (int)std::lround(m->seq[Module::si(r, col) + 1].load() * 5)); c.rect(cx + 16, ry + 5 - vh, 2, vh, play ? 15 : here ? 9 : 18); }   // its velocity: a little bar, taller for louder
    }
    if (isCur) { c.px(x - 2, ry + 1, 4); c.px(x - 2, ry + 2, 4); c.px(x - 2, ry + 3, 4); c.px(x - 1, ry + 2, 4); }
  }
  if (shown > TR_ROWS) {   // where the view is, along the right edge
    const int H = TR_ROWS * 6, h = std::max(3, (int)std::lround((float)TR_ROWS / shown * H)), sy = (int)std::lround(u.scroll / (shown - TR_ROWS) * (H - h));
    for (int j = 0; j < H; j++) c.px(x + w + 1, y + j - 1, j >= sy && j < sy + h ? 9 : 21);
    if (pos >= 0) { const int py = (int)std::lround((float)pos / std::max(1, shown - 1) * (H - 2)); c.px(x + w + 1, y + py - 1, 17); c.px(x + w + 1, y + py, 17); c.px(x + w, y + py, 17); }
  }
}
void Ui::trWander(UiMod& u, int r, int c, int by, float to) {   // a note's RANDOM NOTE: up or down by one (or set), 0 to 7
  std::atomic<float>& w = u.m->seq[Module::si(r, c + 4)]; const float now = std::max(0.f, w.load());
  const float v = to >= 0 ? to : std::max(0.f, std::min(7.f, now + by)); if (v == now) return; w.store(v > 0 ? v : -1.f); u.m->seqVer.fetch_add(1);
  char b[80]; if (v > 0) std::snprintf(b, 80, "STEP %03d COLUMN %d RANDOM NOTE: UP TO %d STEP%s OF THE SCALE EITHER WAY", r + 1, c + 1, (int)v, v > 1 ? "S" : ""); else std::snprintf(b, 80, "STEP %03d COLUMN %d RANDOM NOTE OFF", r + 1, c + 1);
  status(b, 1.5f); }
void Ui::trVel(UiMod& u, int r, int c, float v) {   // a note's velocity: 01 to 99 as shown
  if (u.m->seq[Module::si(r, c)].load() < 0) { status("NO NOTE THERE: ITS VELOCITY COMES WITH ONE", 1.5f); return; }
  const float q = std::max(1.f, std::min(99.f, std::round(v * 99))) / 99; if (q == u.m->seq[Module::si(r, c) + 1].load()) return; u.m->seq[Module::si(r, c) + 1].store(q); u.m->seqVer.fetch_add(1);
  char b[64]; std::snprintf(b, 64, "STEP %03d COLUMN %d VELOCITY %02d", r + 1, c + 1, (int)std::lround(q * 99)); status(b, 1.5f); }
// the keyboard on the Tracker last touched: arrows move the cursor between steps and columns; Delete empties the step
bool Ui::trackerKey(int key) {
  UiMod* u = byId(trFocus); if (!u || u->m->def->type != "tracker") return false; Module* m = u->m;
  const int nc = trCols(m), len = trLen(m); int r = m->cursor.load(), c = std::min(nc - 1, m->cursorCol.load());
  if (key == 1) r = (r + len - 1) % len; else if (key == 2) r = (r + 1) % len; else if (key == 3) c = std::max(0, c - 1); else if (key == 4) c = std::min(nc - 1, c + 1);
  else if (key == 5) { eng->action(m->id, "del"); status("CLEARED THE STEP", 1); u->hold = 6; return true; }
  else if (key == 6) { eng->action(m->id, "ins"); char b[48]; std::snprintf(b, 48, "COLUMN %d: A GAP AT %03d, THE REST DOWN", c + 1, r + 1); status(b, 1.5f); u->hold = 6; return true; }   // RETURN
  else if (key == 7) { eng->action(m->id, "delrow"); char b[48]; std::snprintf(b, 48, "COLUMN %d: %03d TAKEN OUT, THE REST UP", c + 1, r + 1); status(b, 1.5f); u->hold = 6; return true; }   // BACKSPACE
  else if (key == 8 || key == 9) { trWander(*u, r, c, key == 9 ? 1 : -1); u->hold = 6; return true; }   // [ and ]: this note's RANDOM NOTE
  else if (key == 10 || key == 11) { trVel(*u, r, c, u->m->seq[Module::si(r, c) + 1].load() + (key == 11 ? 5 : -5) / 99.f); u->hold = 6; return true; }   // , and .: its velocity
  else return false;
  m->cursor.store(r); m->cursorCol.store(c); u->hold = 6; trShow(*u, r);
  if (c < u->colScroll) u->colScroll = c; else if (c >= u->colScroll + TR_VIS) u->colScroll = c - TR_VIS + 1;
  char b[40]; std::snprintf(b, 40, "STEP %03d  COLUMN %d", r + 1, c + 1); status(b, 1); return true;
}
void Ui::trackerWatch(UiMod& u) {   // notes typed in through ENTER arrive from the audio side: show and save them
  const int v = u.m->seqVer.load(); if (v == u.seqVer) return; u.seqVer = v;
  const int en = (int)u.m->disp[4].load();
  if (en != u.entered) { u.entered = en; char b[32]; std::snprintf(b, 32, "STEP %03d  ", (int)u.m->disp[2].load() + 1); status(b + noteName((int)u.m->disp[3].load()), 1.2f); }
  if (u.m->disp[5].load() > 1.5f) { u.hold = 0; changed(); return; }   // LIVE RECORD: the view stays with what's playing
  u.hold = 6; trShow(u, u.m->cursor.load()); changed();
}

// a setting's name for the status line. MI VOICES: Plaits' names, plus what HARMONICS / TIMBRE / MORPH do in this model
// a time as the screen shows it: 0:02.40, or 12.4S
static std::string timeText(double t) { char b[24]; if (t >= 60) std::snprintf(b, 24, "%d:%05.2f", (int)(t / 60), t - 60 * (int)(t / 60)); else std::snprintf(b, 24, t < 10 ? "%.2fS" : "%.1fS", t); return b; }
// a setting's value for the status line. SAMPLE's START and LENGTH: as times in the loaded sound
static const std::vector<std::string>* gClipNames = nullptr;   // (the Ui's stageClipNames, for valueText)
static std::string valueText(const UiMod& u, int j, float v, int root) {
  const ParamDef& q = u.m->def->params[j];
  if (q.key == "enote") return u.edNote; if (q.key == "echn" || (q.key == "evel" && u.m->def->type == "sixteen")) return std::to_string((int)std::lround(v)) + "%"; if (q.key == "elen") { const int i = (int)std::lround(v); if (i < 1) return "VOICE"; if (u.m->def->type == "tracker") return i == 1 ? "1/4" : i == 2 ? "1/2" : std::to_string(i - 2); }
  if (u.m->def->type == "sample" && (q.key == "start" || q.key == "len")) { const double dur = u.snd[std::max(0, std::min(UiMod::SLOTS - 1, u.shown))].secs;
    if (dur > 0) { const bool slices = u.m->p[1].load() > 0.5f && u.m->p[1].load() < 1.5f; const float st = u.m->p[u.m->def->paramIndex("start")].load();
      if (q.key == "start") return timeText(v * dur);
      if (slices) { const int n = std::max(1, (int)u.m->p[2].load()); return timeText(dur / n * v); }
      return timeText(std::max(0.05, v * (dur - st * dur))); } }
  if (j == u.m->def->keyIdx && u.m->keyIn.load() >= 0) return std::string(KEY_NAMES[u.m->keyIn.load() % 12]) + " (JOURNEY)";   // a patched KEY socket: the key it's being sent
  if (j == u.m->def->scaleIdx && u.m->scaleIn.load() >= 0 && u.m->scaleIn.load() < (int)scales().size()) return std::string(scales()[u.m->scaleIn.load()].name);
  if (u.m->def->type == "stage" && (q.key == "clip" || q.key == "clipb") && gClipNames && !gClipNames->empty()) {   // VIDEO and VIDEO B: the clip's name
    const int c = (int)std::lround(v); if (c < 1) return "OFF"; std::string n = (*gClipNames)[(size_t)((c - 1) % (int)gClipNames->size())]; if (n.size() > 11) n = n.substr(0, 10) + "."; return n; }   /* (cut short to fit) */
  if (u.m->def->type == "nloop" && (q.key == "lenb" || q.key == "start")) { const float bs = u.m->disp[7].load(); if (bs > 0) return fmtParam(q, v, root) + " (" + timeText(v * bs) + ")"; }   // beats, and how long that is now
  return fmtParam(q, v, root);
}
// ---- rows that pick from a list ----
// SPEECH's TYPE is both: a blend up to a third of the way (2 of Plaits' 6), then the spoken sounds and five banks of words
enum { PK_NONE, PK_SIXOP, PK_CHORD, PK_SPEECH, PK_RINGS, PK_PAIRS, PK_ORBITS };
static int pickKind(const UiMod& u, int k) { const ModuleDef* d = u.m->def; const std::string& key = d->params[k].key; auto P = [&](const char* n) { const int i = d->paramIndex(n); return i >= 0 ? (int)std::lround(u.m->p[i].load()) : -1; };
  if (d->type == "mi" && key == "harm") { const int v = P("voice"); return v == 4 ? PK_SIXOP : v == 10 || v == 11 ? PK_CHORD : v == 12 ? PK_SPEECH : PK_NONE; }
  if (key == "rstruct" && P("rmodel") == 4) return d->type == "pluck" && P("poly") < 1 ? PK_PAIRS : PK_RINGS;   // (with VOICES on POLY each string has just two notes)
  if (d->type == "orbits" && key == "speed" && u.m->clockedIn.load()) return PK_ORBITS;
  return PK_NONE; }
int Ui::picks(const UiMod& u, int k) const { switch (pickKind(u, k)) { case PK_SIXOP: return 32; case PK_CHORD: case PK_RINGS: case PK_PAIRS: return 11; case PK_SPEECH: return 6; case PK_ORBITS: return 8; } return 0; }
int Ui::pickOf(const UiMod& u, int k, float v) const { const int n = picks(u, k), kind = pickKind(u, k); if (!n) return -1; if (kind == PK_SPEECH && v * 6 <= 2.0001f) return -1;
  const float i = kind == PK_SPEECH ? (v * 6 - 2) * 1.65f : kind == PK_ORBITS ? v * 8 : kind == PK_RINGS || kind == PK_PAIRS ? v * 10 + 0.5f : v * 1.02f * n; return std::max(0, std::min(n - 1, (int)i)); }
float Ui::pickAt(const UiMod& u, int k, int i) const { const int n = picks(u, k), kind = pickKind(u, k); i = std::max(0, std::min(n - 1, i)); return kind == PK_SPEECH ? std::min(1.f, (2 + (i + 0.5f) / 1.65f) / 6) : kind == PK_ORBITS ? (i + 0.5f) / 8 : kind == PK_RINGS || kind == PK_PAIRS ? i / 10.f : (i + 0.5f) / (1.02f * n); }
float Ui::pickMove(const UiMod& u, int k, float v, int by) const { const int i = pickOf(u, k, v);
  if (i < 0) { const float to = v + by * 0.01f; return by > 0 && to * 6 > 2 ? pickAt(u, k, 0) : clampf(to, 0, 1.f / 3); }   // SPEECH's blend
  if (i + by < 0 && pickKind(u, k) == PK_SPEECH) return 1.f / 3; return pickAt(u, k, i + by); }
std::string Ui::pickName(const UiMod& u, int k, int i) const {
  static const char* CH[11] = {"OCTAVE", "FIFTH", "SUS 4", "MINOR", "MINOR 7", "MINOR 9", "MINOR 11", "6/9", "MAJOR 9", "MAJOR 7", "MAJOR"}; static const char* PR[11] = {"OCT DOWN", "2ND", "MINOR 3RD", "MAJOR 3RD", "4TH", "5TH", "6TH", "MINOR 7TH", "MAJOR 7TH", "OCT UP", "2 OCTAVES"};
  static const char* OR[8] = {"32 STEPS", "16 STEPS", "12 STEPS", "8 STEPS", "6 STEPS", "4 STEPS", "3 STEPS", "2 STEPS"};
  switch (pickKind(u, k)) { case PK_SIXOP: return sixOpPreset(i); case PK_CHORD: case PK_RINGS: return CH[i]; case PK_PAIRS: return PR[i]; case PK_SPEECH: return i < 1 ? "SPOKEN" : "WORDS " + std::to_string(i); case PK_ORBITS: return OR[i]; } return ""; }
static std::string statusLabel(const UiMod& u, const ParamDef& q) {
  if (u.m->def->type != "mi") return q.label;
  const int w3 = q.key == "harm" ? 0 : q.key == "timb" ? 1 : q.key == "morph" ? 2 : -1; if (w3 < 0) return q.label;
  const MiEngine& e = miEngines()[std::max(0, std::min(MI_ENGINES - 1, (int)u.m->p[0].load()))];
  return e.k[w3];
}
int Ui::minusX(const UiMod& u, int j) const {   // after the name: normally at 39, further for a long name or an inside socket
  const ParamDef& q = u.m->def->params[j]; std::string lab = q.label;
  const int ins = jacksIn && (modulatable(q) || q.noMod) ? 7 : 0;   // a clear gap after the socket (kept on a row without one, so its slider lines up), so the name doesn't look like it starts with O
  (void)lab; return u.m->def->labelEnd + ins;   // the same for every row of a module, so all its sliders are the same length
}
// ---------------- LENS ----------------
int Ui::lensCol(int num) { static const int C[6] = {14, 11, 7, 24, 12, 17}; return C[((num - 1) % 6 + 6) % 6]; }
void Ui::fixLenses() {
  for (size_t i = 0; i < mods.size(); i++) { UiMod& u = *mods[i]; if (u.m->def->type != "lens") continue; if (!u.lens) u.lens = std::make_shared<LensUi>();
    auto taken = [&](int n, size_t upTo) { for (size_t k = 0; k < upTo; k++) if (k != i && mods[k]->lens && mods[k]->lens->num == n) return true; return false; };
    const bool fresh = u.lens->num < 1; if (fresh || taken(u.lens->num, i)) { int n = 1; while (taken(n, mods.size())) n++; u.lens->num = n; }   // (a copy: the next free number)
    if (fresh) lensHere(u); lensPlace(u); } }
void Ui::lensPlace(UiMod& u) { if (!u.lens) return; LensUi& L = *u.lens; const ModuleDef* d = u.m->def; auto E = [&](const char* k) { return u.m->eff[d->paramIndex(k)].load(std::memory_order_relaxed); };
  const float z = clampf(E("size"), 0.25f, 4), cx = L.x + L.w * 0.5f + clampf(E("movx"), -1, 1) * LENS_FAR, cy = L.y + L.h * 0.5f - clampf(E("movy"), -1, 1) * LENS_FAR;
  L.ez = z; L.ew = std::max(8, std::min(480, (int)std::lround(L.w * z))); L.eh = std::max(6, std::min(320, (int)std::lround(L.h * z))); L.ex = (int)std::lround(cx - L.ew * 0.5f); L.ey = (int)std::lround(cy - L.eh * 0.5f); }
void Ui::lensHere(UiMod& u) { if (!u.lens) return; LensUi& L = *u.lens; const Geom g = geom(u); L.x = u.x + g.w + 10; L.y = u.y + 12;
  if (pW > 0 && L.x + L.w > viewX + pW - 4 && u.x - 10 - L.w > viewX) L.x = u.x - 10 - L.w;
  const ModuleDef* d = u.m->def; L.x -= (int)std::lround(u.m->p[d->paramIndex("movx")].load() * LENS_FAR); L.y += (int)std::lround(u.m->p[d->paramIndex("movy")].load() * LENS_FAR); lensPlace(u); }   // (here with MOVE as it's set)
UiMod* Ui::lensAt(int wx, int wy, int& part) { const int t = touchOn ? 6 : 4;
  for (int i = (int)mods.size() - 1; i >= 0; i--) { UiMod& u = *mods[i]; if (!u.lens || u.lens->num < 1) continue; lensPlace(u); const LensUi& L = *u.lens; const int tw = Canvas::tw(std::to_string(L.num)) + 4;
    if (wx >= L.ex - 3 && wx < L.ex + tw + 1 && wy >= L.ey - 10 && wy < L.ey + 3) { part = 0; return &u; }
    const int cx[3] = {L.ex + L.ew, L.ex, L.ex + L.ew}, cy[3] = {L.ey, L.ey + L.eh, L.ey + L.eh};
    for (int k = 2; k >= 0; k--) if (std::abs(wx - cx[k]) <= t && std::abs(wy - cy[k]) <= t) { part = k + 1; return &u; } }
  return nullptr; }
// each lens looks at the patch under its frame, drawn for it alone (so it works out of view and at any zoom): the cables always
// moving, its own left out (it would only hear itself), no frames. What shifts because you moved something isn't movement
void Ui::lensTick(float dt, const LensBack& back) {
  if (!hasLens()) return;
  if (!lensCv) lensCv = std::make_unique<Canvas>(); Canvas& c = *lensCv; c.fine = false; const uint32_t* pal = patchCv ? patchCv->pal : c.pal;
  if (!cableMotion) { if (c.W < 1) c.resize(1, 1); drawCables(c, dt, true); }   // (CABLE MOTION off: they move on unseen)
  const auto prevAt = stagePrevAt; const int vx = viewX, vy = viewY; std::vector<uint32_t> cols;
  for (auto& up : mods) { UiMod& u = *up; if (!u.lens || u.lens->num < 1) continue; LensUi& L = *u.lens; L.wait += dt; lensPlace(u);
    Module* m = u.m; const ModuleDef* d = m->def; auto P = [&](const char* k) { return m->p[d->paramIndex(k)].load(std::memory_order_relaxed); }; auto E = [&](const char* k) { return m->eff[d->paramIndex(k)].load(std::memory_order_relaxed); };
    const int sees = (int)std::lround(P("sees")), W = L.ew, H = L.eh; const bool vid = (sees == 1 || (sees == 2 && stageOpen)) && back.W > 0 && (int)back.px.size() == back.W * back.H;   L.vid = vid;   // (BOTH: what is there to be seen, so no video unless the stage window is showing it)
    uint64_t sig = 1469598103934665603ull; auto mix = [&](int v) { sig = (sig ^ (uint64_t)(uint32_t)v) * 1099511628211ull; };
    for (int v : {sees, (int)vid, (int)cables.size(), (int)pal[25]}) mix(v); if (vid) for (int v : {vx, vy, back.W, back.H}) mix(v);
    if (sees != 1) for (auto& q : mods) { mix(q->m->id); mix(q->x); mix(q->y); mix(q->fold); mix(geom(*q).h); mix(geom(*q).w); }
    if (c.W != W || c.H != H) c.resize(W, H); c.beginFrame(); c.ink = nullptr; c.textInk = nullptr; c.rect(0, 0, W, H, 25);
    if (sees != 1) { viewX = L.ex; viewY = L.ey; drawCables(c, 0, true, m->id);
      for (auto& q : mods) if (q.get() != &u) { const Geom g = geom(*q); if (q->x < L.ex + W && q->x + g.w + 2 > L.ex && q->y < L.ey + H && q->y + g.h + 2 > L.ey) drawModule(c, *q, 0); }
      viewX = vx; viewY = vy; }
    if (vid) for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) { uint8_t& p = c.buf[(size_t)y * W + x]; const int X = L.ex - vx + x + back.ox, Y = L.ey - vy + y + back.oy; if (p == 25 && X >= 0 && Y >= 0 && X < back.W && Y < back.H) p = back.px[(size_t)Y * back.W + X]; }
    L.view = c.buf; L.vw = W; L.vh = H; if (sig != L.sig || (drag.kind == D_PAN && vid)) { L.sig = sig; L.watch.restart(); }
    if (L.wait < LensWatch::EVERY) continue; const float el = std::min(0.25f, L.wait); L.wait = 0;   // (seen every frame, compared a little less often)
    cols.resize(c.buf.size()); for (size_t i = 0; i < cols.size(); i++) cols[i] = pal[c.buf[i]];
    LensWatch::Note nt[LensWatch::MOST]; const int n = L.watch.look(cols, W, H, L.ex, L.ey, (int)std::lround(E("range")), el, clampf(E("sens"), 0, 1), E("space"), nt);
    m->disp[0].store(L.watch.movement); m->disp[1].store(L.watch.height);
    for (int i = 0; i < n; i++) { const int k = 16 + (L.sent % 8) * 2; m->disp[k].store((float)nt[i].row); m->disp[k + 1].store(nt[i].vel); L.sent++; } if (n) m->disp[15].store((float)L.sent, std::memory_order_release); }
  stagePrevAt = prevAt; }
void Ui::lensStashed(Stash& s, float dt) { if (!s.held) return; bool any = false; for (auto& u : s.mods) if (u->lens) any = true; if (!any) return;
  std::swap(mods, s.mods); std::swap(cables, s.cables); std::swap(viewX, s.viewX); std::swap(viewY, s.viewY); Engine* e0 = eng; if (s.eng) eng = s.eng; auto d0 = drag; drag = decltype(drag)();
  lensTick(dt, lensBackOld); drag = d0; eng = e0; std::swap(mods, s.mods); std::swap(cables, s.cables); std::swap(viewX, s.viewX); std::swap(viewY, s.viewY); }
// inside each frame that sees the video, the video itself, under the cables and modules: so you can see what you're aiming at
void Ui::drawLensVideo(Canvas& c) { const LensBack& B = lensBack; if (B.W < 1 || (int)B.px.size() != B.W * B.H) return;
  for (auto& u : mods) { if (!u->lens || u->lens->num < 1 || !u->lens->vid) continue; const LensUi& L = *u->lens; const int x0 = std::max({0, L.ex - viewX, -B.ox}), x1 = std::min({c.W, L.ex - viewX + L.ew, B.W - B.ox}), y0 = std::max({0, L.ey - viewY, -B.oy}), y1 = std::min({c.H, L.ey - viewY + L.eh, B.H - B.oy});
    for (int y = y0; y < y1 && x1 > x0; y++) std::memcpy(&c.buf[(size_t)y * c.W + x0], &B.px[(size_t)(y + B.oy) * B.W + x0 + B.ox], (size_t)(x1 - x0)); } }
// the frames: four corners and a number, in the colour of the module's title. Pointed at (either of them): the whole outline, and a line between the two
void Ui::drawLensFrames(Canvas& c) {
  std::vector<UiMod*> ls; for (auto& u : mods) if (u->lens) ls.push_back(u.get()); for (UiMod* u : lensExtra) ls.push_back(u); if (ls.empty()) return;
  int hotId = -1; if (!patchOnly) { if (drag.kind == D_LENS && drag.m) hotId = drag.m->m->id; else if (drag.kind == D_NONE || drag.kind == D_MOVE) { const int wx = (int)(lastPX * pz) + viewX, wy = (int)(lastPY * pz) + viewY; int part, lx, ly; UiMod* h = lensAt(wx, wy, part); if (!h) h = hit(wx, wy, lx, ly); if (h && h->lens) hotId = h->m->id; } }
  c.ink = nullptr; c.textInk = nullptr;
  for (UiMod* u : ls) { const LensUi& L = *u->lens; if (L.num < 1) continue; const int x = L.ex - viewX - 1, y = L.ey - viewY - 1, w = L.ew + 2, h = L.eh + 2, col = lensCol(L.num); const bool hot = u->m->id == hotId;
    if (hot) { const Geom g = geom(*u); const int mx = u->x - viewX, my = u->y - viewY; for (int i = 0; i < w; i += 3) { c.px(x + i, y, col); c.px(x + i, y + h - 1, col); } for (int j = 0; j < h; j += 3) { c.px(x, y + j, col); c.px(x + w - 1, y + j, col); }
      c.frame(mx - 1, my - 1, g.w + 2, g.h + 2, col); const float ax = clampf(x + w * 0.5f, (float)mx, (float)(mx + g.w)), ay = clampf(y + h * 0.5f, (float)my, (float)(my + g.h)), bx = clampf(ax, (float)x, (float)(x + w)), by = clampf(ay, (float)y, (float)(y + h));
      const float len = std::hypot(bx - ax, by - ay); for (float t = 2; t < len; t += 4) c.px((int)std::lround(ax + (bx - ax) * t / len), (int)std::lround(ay + (by - ay) * t / len), col); }
    const int n = std::max(3, std::min(6, std::min(w, h) / 3));
    for (int q = 0; q < 4; q++) { const int cx = q & 1 ? x + w - 1 : x, cy = q & 2 ? y + h - 1 : y, sx = q & 1 ? -1 : 1, sy = q & 2 ? -1 : 1;
      for (int k = -1; k < n; k++) { if (k >= 0) { c.px(cx + sx * k, cy - sy, 26); c.px(cx - sx, cy + sy * k, 26); } } for (int k = 0; k < n; k++) { c.px(cx + sx * k, cy, col); c.px(cx, cy + sy * k, col); } }
    c.rect(x + w - 2, y + h - 2, 3, 3, col);   // (the corner to size it by; the other two do too)
    const std::string t = std::to_string(L.num); c.rect(x, y - 8, Canvas::tw(t) + 4, 8, col); c.text(t, x + 2, y - 7, 15); } }

// the AUDIO % tapped: every module and what it's using, the heaviest first when it opens; the figures keep up, the order stays (so it can be tapped)
void Ui::openCpu(int x, int y) {
  std::vector<std::pair<float, int>> v; for (auto& u : mods) v.push_back({u->m->cpu.load(std::memory_order_relaxed), u->m->id}); std::sort(v.begin(), v.end(), [](auto& a, auto& b) { return a.first > b.first; }); std::vector<int> ids; for (auto& q : v) ids.push_back(q.second);
  auto pc = [](float f) { char b[16]; std::snprintf(b, 16, "%4.1f%%", std::min(99.9f, f * 100)); std::string t = b; return t; };
  auto fill = [this, ids, pc](Dropdown& z) { const float tot = eng->cpuLoad.load(std::memory_order_relaxed); float sum = 0; z.items[0] = pc(tot) + "  ALTOGETHER"; for (size_t i = 0; i < ids.size(); i++) { UiMod* u = byId(ids[i]); if (!u) { z.items[i + 1] = "   -   (GONE)"; continue; } int n = 0, at = 0; for (auto& o : mods) if (o->m->def == u->m->def) { n++; if (o->m->id <= u->m->id) at++; } const float f = u->m->cpu.load(std::memory_order_relaxed); sum += f; z.items[i + 1] = pc(f) + "  " + (u->lens ? "LENS " + std::to_string(u->lens->num) : u->m->def->name + (n > 1 ? " " + std::to_string(at) : "")); } z.items.back() = pc(std::max(0.f, tot - sum)) + "  THE REST (CABLES, LIMITER...)"; };
  Dropdown q; q.items.assign(ids.size() + 2, ""); q.title = 0; q.title2 = (int)ids.size() + 1; fill(q); auto last = std::make_shared<std::chrono::steady_clock::time_point>(std::chrono::steady_clock::now());
  q.live = [fill, last](Dropdown& z) { const auto t = std::chrono::steady_clock::now(); if (std::chrono::duration<float>(t - *last).count() < 0.5f) return; *last = t; fill(z); };
  q.pick = [this, ids](int i) { if (i < 1 || i > (int)ids.size()) return; if (UiMod* u = byId(ids[(size_t)i - 1])) { const Geom g = geom(*u); viewX = u->x + g.w / 2 - pW / 2; viewY = u->y - pTop() - std::max(6, std::min(40, (pH - pTop() - g.h) / 2)); picked = {u->m->id}; char b[120]; std::snprintf(b, 120, "%s IS USING %.1f%% OF THE TIME THERE IS FOR SOUND", u->m->def->name.c_str(), u->m->cpu.load() * 100); status(b, 4); } };
  q.x = x; q.y = y; openDropdown(q); }

// ---------------- the displays every other voice and effect has: what it's doing, not only that it's doing something ----------------
void Ui::drawScope(Canvas& c, UiMod& u, int x, int y, int w, int vh, float dt) {
  Module* m = u.m; const ModuleDef* d = m->def; const std::string& ty = d->type; const int col = catCol(d->cat), iw = w - 4, x0 = x + 2, base = y + vh - 1; auto D = [&](int k) { return m->disp[k].load(std::memory_order_relaxed); }; auto E = [&](const char* k) { return m->eff[d->paramIndex(k)].load(std::memory_order_relaxed); };
  float gain = 1; if (ty != "filter") { float pk = 0; for (int k = 0; k < (ty == "pitchshift" ? 120 : 60); k++) pk = std::max(pk, std::fabs(m->wave[k].load(std::memory_order_relaxed))); if (ty != "echo" && ty != "reverb") { u.lvOut = std::max(pk, u.lvOut * std::exp(-dt * 1.5f)); if (u.lvOut > 1e-3f) gain = std::min(1.f, std::pow(u.lvOut / 0.35f, 0.4f)) / u.lvOut; } }   // drawn to fit: a quiet sound smaller than a loud one, but still to be seen
  auto line = [&](int from, int cl) { const int mid = y + vh / 2; int py = mid; for (int i = 0; i < iw; i++) { const float v = m->wave[from + i * 60 / iw].load(std::memory_order_relaxed), q = v * gain; const int at = mid - (int)std::lround(clampf(q, -1, 1) * (vh / 2 - 1)); if (!i) py = at; const int a = std::min(at, py), b = std::max(at, py); c.rect(x0 + i, a, 1, b - a + 1, cl); py = at; } };
  if (ty == "filter") {   // how much of each frequency gets through, low on the left (30 Hz to 18 kHz): 24 dB up to 36 down
    const int t = (int)std::lround(E("type")); const float fc = E("cut"), rs = E("res"), mx = E("mix"), sh = E("shape"), vo = E("vowel"); int py = -1; c.rect(x0, base - (int)std::lround(36 / 54.f * (vh - 2)), iw, 1, 21);
    for (int i = 0; i < iw; i++) { const float f = 30 * std::pow(600.f, i / (float)(iw - 1)), r = f / fc; float H = 1; auto two = [&](float q, int k) { const float dn = std::sqrt((1 - r * r) * (1 - r * r) + r * r / (q * q)); return (k == 0 ? 1.f : k == 1 ? r * r : r / q) / std::max(1e-4f, dn); };
      if (t <= 1) H = two(std::max(0.5f, rs * 16), t); else if (t == 2) H = two(0.6f + rs * 14, 2);
      else if (t == 3) { const float g = 0.5f + rs * 0.49f, a = TAU * r; H = 0.6f * std::sqrt((1 + (1 - g) * (1 - g) + 2 * (1 - g) * std::cos(a)) / std::max(1e-3f, 1 + g * g - 2 * g * std::cos(a))); }
      else if (t == 4) { static const float V[5][6] = {{800, 1150, 2900, 1, 0.5f, 0.25f}, {400, 1600, 2700, 1, 0.35f, 0.25f}, {350, 2300, 3000, 1, 0.2f, 0.2f}, {450, 800, 2830, 1, 0.45f, 0.15f}, {325, 700, 2530, 1, 0.3f, 0.1f}}; const float p = clampf(vo * 4, 0, 3.999f); const int k = (int)p; const float fr = p - k, sc = std::pow(fc / 1800, 0.35f), q = 6 + rs * 14; H = 0; for (int j = 0; j < 3; j++) { const float ff = (V[k][j] + (V[k + 1][j] - V[k][j]) * fr) * sc, gg = V[k][3 + j] + (V[k + 1][3 + j] - V[k][3 + j]) * fr, rr = f / ff; H += 3 * gg * (rr / q) / std::max(1e-4f, std::sqrt((1 - rr * rr) * (1 - rr * rr) + rr * rr / (q * q))); } }
      else if (t == 7) { const float k = 2 - 1.9f * rs, q = 1 / k, t3 = sh * 2; H = t3 < 1 ? two(q, 0) * (1 - t3) + two(q, 2) * t3 : two(q, 2) * (2 - t3) + two(q, 1) * (t3 - 1); }
      else { float re = 1, im = 0; for (int k = 0; k < 4; k++) { const float a = re - im * r, b = re * r + im; re = a; im = b; } const float k = rs * 4; H = (1 + rs * 1.5f) / std::max(1e-3f, std::hypot(re + k, im)); }
      const float db = 20 * std::log10(std::max(1e-3f, 1 - mx + mx * H)); const int h = (int)std::lround(clampf((db + 36) / 54, 0, 1) * (vh - 2)), at = base - h; if (py < 0) py = at; if (((i + (base & 1)) & 1) == 0) for (int j = at + 2; j <= base; j += 2) c.px(x0 + i, j, 21); const int a = std::min(at, py), b = std::max(at, py); c.rect(x0 + i, a, 1, b - a + 1, col); py = at; }
  } else if (ty == "echo" || ty == "reverb") {   // the last few seconds going by: how loud it is, and (a line) how loud what's coming in is: where the line drops away, that's the echoes or the tail
    u.lvIn = std::max(u.lvIn, m->inLev.load(std::memory_order_relaxed)); u.lvOut = std::max(u.lvOut, m->outLev[0].load(std::memory_order_relaxed)); u.ht += dt; if (u.ht > (ty == "echo" ? 0.07f : 0.13f)) { u.ht = 0; u.hist[u.hi] = u.lvOut; u.histB[u.hi] = u.lvIn; u.hi = (u.hi + 1) % 48; u.lvIn = u.lvOut = 0; }
    auto H = [&](float v) { return (int)std::lround(clampf((20 * std::log10(std::max(1e-4f, v)) + 60) / 56, 0, 1) * (vh - 1)); }; for (int i = 0; i < iw; i++) { const int k = (u.hi + i * 48 / iw) % 48, a = H(u.hist[k]), b = H(u.histB[k]); if (a > 0) c.rect(x0 + i, base - a, 1, a, col); if (b > 0) c.px(x0 + i, base - b, a > b ? 4 : 18); } c.rect(x0, base, iw, 1, 21);
  } else if (ty == "resonator" && E("type") < 2.5f) {   // a bar for each of its strings (or pipes), as loud as it's ringing, lowest first
    static const int ORD[6] = {0, 2, 1, 3, 4, 5}; const int n = std::max(1, std::min(6, (int)E("notes"))); int k2[6], cnt = 0; for (int q : ORD) if (q < n) k2[cnt++] = q; const int bw = iw / std::max(1, cnt); for (int i = 0; i < cnt; i++) { const float v = D(k2[i]); const int h = (int)std::lround(clampf((20 * std::log10(std::max(1e-4f, v)) + 44) / 54, 0, 1) * (vh - 2)); c.rect(x0 + i * bw, base, bw - 1, 1, 21); if (h > 0) c.rect(x0 + i * bw, base - h, bw - 1, h, col); }
  } else if (ty == "vca") {   // the envelope's shape, and where it has got to
    const float at = E("atk"), de = std::max(0.01f, E("dec")), su = E("sus"), ho = std::max(at, E("hold")), re = std::max(0.01f, E("rel")), T = ho + re * 1.3f; auto env = [&](float t) { auto on = [&](float s) { return s < at ? s / std::max(1e-4f, at) : su + (1 - su) * std::exp(-(s - at) * 3 / de); }; return t < ho ? on(t) : on(ho) * std::exp(-(t - ho) * 3 / re); }; int py = base; c.rect(x0, base, iw, 1, 21);
    for (int i = 0; i < iw; i++) { const int h = base - (int)std::lround(clampf(env(T * i / (iw - 1)), 0, 1) * (vh - 3)); const int a = std::min(h, py), b = std::max(h, py); c.rect(x0 + i, a, 1, b - a + 1, col); py = h; } const float tt = D(1), g = clampf(D(0), 0, 1); const int px = tt < T ? (int)(tt / T * (iw - 1)) : iw - 1; const int gy = base - (int)std::lround(g * (vh - 3)); c.rect(x0 + px - 1, gy - 1, 3, 3, 14);
  } else if (ty == "tape") {   // a stretch of tape going by: it bends with WOW and FLUTTER, thins where AGE has worn it, and is as thick as it's loud
    u.ht += dt; if (u.ht > 0.035f) { u.ht = 0; u.hist[u.hi] = D(3); u.histB[u.hi] = D(4) * clampf((20 * std::log10(std::max(1e-4f, m->outLev[0].load(std::memory_order_relaxed))) + 60) / 56, 0, 1); u.hi = (u.hi + 1) % 48; }
    for (int i = 0; i < iw; i++) { const int k = (u.hi + i * 48 / iw) % 48, h = (int)std::lround(u.histB[k] * 3), cy = y + vh / 2 - (int)std::lround(clampf(u.hist[k], -1, 1) * (vh / 2 - 4)); c.rect(x0 + i, cy - h, 1, h * 2 + 1, col); if (h > 1) c.px(x0 + i, cy, 4); }
  } else { c.rect(x0, y + vh / 2, iw, 1, 21); if (ty == "pitchshift") line(60, 18); line(0, col); } }   // the wave it's making (PITCH SHIFT: over the one going in)

void Ui::drawModule(Canvas& c, UiMod& u, float dt) {
  if (u.m->seq) trackerWatch(u);
  const ModuleDef* d = u.m->def; const Geom g = geom(u); const int x = u.x - viewX, y = u.y - viewY, w = g.w;
  if (x > c.W || y > c.H || x + w < 0 || y + g.h < 0) return;
  static uint8_t inkTbl[128]; static bool init = false; if (!init) { for (int i = 0; i < 128; i++) inkTbl[i] = (uint8_t)i; inkTbl[9] = 28; inkTbl[18] = 29; inkTbl[21] = 30; inkTbl[4] = 47; init = true; }
  static uint8_t txtTbl[128]; static bool tInit = false; if (!tInit) { for (int i = 0; i < 128; i++) txtTbl[i] = inkTbl[i]; txtTbl[21] = 31; tInit = true; }   // text: quiet text has its own colour
  c.textInk = txtTbl;
  if (shadows) c.rect(x + 2, y + 2, w, g.h, 26);   // THEME > SHADOWS
  c.ink = inkTbl; c.rect(x, y, w, g.h, 27); if (borders) c.frame(x, y, w, g.h, 21);
  c.ink = nullptr; const bool fl = false, mu = u.m->mute.load();
  c.rect(x, y, w, HEAD, fl ? 4 : mu ? 18 : u.lens ? lensCol(u.lens->num) : catCol(d->cat)); c.text(u.lens ? d->name + " " + std::to_string(u.lens->num) : d->name, x + 2, y + 2, 15); if (!d->fixed) c.text("x", x + w - 6 - (outInHead(u) && !jacksIn ? 4 : 0), y + 2, 15);   // out of the way of an OUT on the edge
  c.ink = inkTbl;
  for (size_t k = 0; k < d->ins.size(); k++) { if (inRow(u, (int)k) < 0) continue; bool conn = false; for (auto& cb : cables) if (cb.to == u.m->id && cb.toPort == (int)k) conn = true;
    drawJack(c, inJackX(u) - viewX, y + inY(u, (int)k), d->ins[k].type, conn, false); const int lx0 = x + 4 + (jacksIn ? 5 : 0), ly0 = y + inY(u, (int)k) - 2;
    if (d->type == "tombola" && d->ins[k].name == "SHAKE") {   // TOMBOLA: its SHAKE input's name is also the button (lit for a moment when tapped)
      const int bw = Canvas::tw("SHAKE") + 4; const bool lit = u.shakeT > 0; u.shakeT = std::max(0.f, u.shakeT - dt);
      if (lit) c.rect(lx0 - 2, ly0 - 1, bw, 8, 9); else c.frame(lx0 - 2, ly0 - 1, bw, 8, 9); c.text("SHAKE", lx0, ly0, lit ? 27 : 9); continue; }
    c.text(d->ins[k].name, lx0, ly0, 9); }
  for (size_t k = 0; k < d->outs.size() && !u.m->turns; k++) { bool conn = false; for (auto& cb : cables) if (cb.from == u.m->id && cb.fromPort == (int)k) conn = true;
    const int ojx = outJackX(u, (int)k) - viewX, ojy = y + outJackY(u, (int)k);
    if (trChnJack(u, (int)k)) { drawJack(c, ojx, ojy, d->outs[k].type, conn, false); continue; }   // TRACKER: a column's output, beside its number (no name)
    if (outInHead(u)) { c.rect(ojx - 3, ojy - 3, 7, 7, 27); drawJack(c, ojx, ojy, d->outs[k].type, conn, false); continue; }   // in the title bar: on a patch of the module's own colour, no name
    drawJack(c, ojx, ojy, d->outs[k].type, conn, fl && d->outs[k].type == PType::Trig); c.text(d->outs[k].name, x + w - 4 - (jacksIn ? 5 : 0) - Canvas::tw(d->outs[k].name), ojy - 2, 9); }
  if (visOf(d)) drawDisplay(c, u, x + 3, y + g.vy, w - 6, dt);
  if (d->type == "clock" && u.m->p[0].load() > 0.5f) u.m->p[1].store(eng->tempo.bpm.load());   // SHARED: BPM follows the session's tempo
  const int root = eng->key.root.load(); const bool clocked = u.m->clockedIn.load();
  const Rows lay = u.fold ? Rows() : layRows(u); const std::vector<int>& ord = lay.order;
  for (auto& S : lay.secs) {   // a section: - and its name, or folded, + and how many settings it has (brighter when any has been changed)
    const int ry = y + g.py + S.y + 1; bool diff = false, mod = false, midi = false; if (S.folded) for (int j : S.rows) { const ParamDef& q = d->params[j]; if (!q.act && !isStepEdit(q.key) && !recButton(d, q) && std::fabs(u.m->p[j].load() - defaultOf(u, j)) > 1e-4f * std::max(1.f, std::fabs(q.max - q.min))) diff = true; for (auto& cb : cables) if (cb.type == PType::Mod && cb.to == u.m->id && cb.toParam == j) mod = true; if (mapFor(u, q.key)) midi = true; }
    if (mod) drawJack(c, sockX(u) - viewX, ry + 3, PType::Mod, true, false); else c.text(S.folded ? "+" : "-", x + 3, ry + 1, 9);   // (something inside is moved by a cable: it ends here)
    if (midi) for (int i = 1; i < 5; i++) c.px(x + 1, ry + i, 4);
    c.text(S.name, x + 9, ry + 1, 9); const std::string t = S.folded ? std::to_string(S.n) : std::string(); if (S.folded) c.text(t, x + w - 3 - Canvas::tw(t), ry + 1, diff ? 4 : 18);
    for (int i = x + 9 + Canvas::tw(S.name) + 3; i < x + w - 3 - (S.folded ? Canvas::tw(t) + 2 : 0); i += 2) c.px(i, ry + 3, 21); }
  u.clearAsk = std::max(0.f, u.clearAsk - dt); u.valT = std::max(0.f, u.valT - dt);
  for (size_t r = 0; r < ord.size(); r++) { const size_t j = (size_t)ord[r];
    const ParamDef& q = d->params[j]; const int ry = y + g.py + lay.top[r]; const float v = u.m->p[j].load(); const bool active = drag.kind == D_PARAM && drag.m == &u && drag.k == (int)j;
    if (lay.line[r]) for (int i = x + 3; i < x + w - 3; i += 2) c.px(i, ry - 2, 21);   // where one part gives way to the next
    if (learningRow(u, q.key) && std::fmod(blink, 0.6f) < 0.35f) c.frame(x + 2, ry - 1, w - 4, 9, 12);   // MIDI LEARN: waiting for a knob or button
    if (mapFor(u, q.key)) { c.px(x + 1, ry + 1, 4); c.px(x + 1, ry + 2, 4); c.px(x + 1, ry + 3, 4); c.px(x + 1, ry + 4, 4); }   // moved by MIDI: a mark at the left edge
    if (recButton(d, q)) {   // RECORD: a big red button (filled while it records)
      const bool outMod = d->type == "out"; const float st = d->type == "sample" ? u.m->disp[40].load() : q.key == "live" && v > 0.5f ? u.m->disp[5].load() : 0; const bool waiting = st > 0.5f && st < 1.5f;
      const bool on = outMod ? u.m->disp[1].load() > 0.5f : (v > 0.5f || st > 0.5f); const bool lit = on && !(waiting && std::fmod(blink, 1.f) > 0.5f);
      std::string t = outMod ? (on ? "STOP + SAVE" : "RECORD") : q.key == "live" ? (!on ? "LIVE RECORD OFF" : waiting ? "WAITING FOR A NOTE" : "LIVE RECORDING") : d->type == "tracker" ? (on ? "STEP RECORD ON" : "STEP RECORD OFF") : on ? "RECORDING" : "RECORD";
      if (d->type == "sample" && on) { char b[32]; const bool od = u.m->p[d->paramIndex("recmode")].load() > 0.5f && !u.snd[0].peaks.empty();
        if (waiting) std::snprintf(b, 32, "WAITING FOR THE BAR"); else if (st > 2.5f) std::snprintf(b, 32, "FINISHING"); else std::snprintf(b, 32, "%s %.1fS", od ? "OVERDUB" : "REC", u.m->disp[41].load()); t = b; }
      if (lit) c.rect(x + 3, ry - 1, w - 6, 9, 14); else c.frame(x + 3, ry - 1, w - 6, 9, 14);
      c.rect(x + 6, ry + 2, 3, 3, lit ? 15 : 14); c.text(t.substr(0, (size_t)std::max(4, (w - 16) / 4)), x + 12, ry + 1, lit ? 15 : 14); continue; }
    if (q.key == "clear" && q.act && u.clearAsk > 0) { c.text("TAP AGAIN: CLEAR", x + 3, ry + 1, 14); continue; }   // asked once
    if (q.act && d->type == "stage" && (q.key == "open" || q.key == "rec")) {   // STAGE WINDOW and RECORD STAGE: on/off switches, lit while the window's open, or recording
      const bool on = q.key == "rec" ? stageRec : stageOpen; const int bw = 15, bx = x + w - bw - 2;
      c.text(q.label, x + 3, ry + 1, on ? 9 : 18);
      if (on) { c.rect(bx, ry, bw, 7, 24); c.text("ON", bx + (bw - Canvas::tw("ON") + 1) / 2, ry + 1, 15); } else { c.frame(bx, ry, bw, 7, 18); c.text("OFF", bx + (bw - Canvas::tw("OFF") + 1) / 2, ry + 1, 18); }
      continue; }
    if (q.act) { const bool recOn = d->type == "out" && q.key == "rec" && u.m->disp[1].load() > 0.5f; c.text(recOn ? "STOP + SAVE" : q.label, x + 3, ry + 1, recOn ? 14 : 9); c.text(">", x + w - 6, ry + 1, 9); continue; }
    if (q.play) { const bool on = v > 0.5f; c.rect(x + 3, ry, w - 6, 7, on ? 17 : 21); const int ix = x + 6, iy = ry + 1;
      if (on) c.rect(ix, iy + 1, 3, 3, 15); else   /* (says what a tap does, as RECORD's square and dot do) */ for (int k = 0; k < 3; k++) for (int jj = k; jj < 5 - k; jj++) c.px(ix + k, iy + jj, 9);
      c.text(on ? "STOP" : "START", x + 13, ry + 1, on ? 15 : 9); continue; }
    int syncI = d->paramIndex("sync"); const bool syncOn = syncI >= 0 && d->params[syncI].tog && u.m->p[syncI].load() > 0.5f;
    // rows that wait on a cable: dimmed (the ones that don't apply to this module's own settings are folded away)
    bool idle = (q.only == "free" && clocked) || (q.only == "clock" && !clocked) || (q.only == "own" && clocked);
    if (q.only == "side") { bool sp = false; for (auto& cb : cables) if (cb.to == u.m->id && cb.toPort == 2) sp = true; if (!sp) idle = true; }   // DUCKER: THRESHOLD is for SIDE
    std::string lab = d->type == "mi" ? statusLabel(u, q) : q.label;   // MI VOICES: the chosen model's own names for its three controls
    const bool showVal = (active || (u.valK == (int)j && u.valT > 0)) && q.opts.empty() && !q.stepper;
    if (showVal && !isStepEdit(q.key) && !picks(u, (int)j)) lab = fmtParam(q, v, root);   // while it's dragged (or just after - or +): its value where its name was
    const int lx0 = x + 3 + (jacksIn && modulatable(q) ? 7 : 0);
    if (showVal && lx0 + Canvas::tw(lab) > x + minusX(u, (int)j) - 2) {   // a value too long for the name's place (BRIGHTER 60%): across the row, for as long as it shows, the bar hidden
      bool modded = false; for (auto& cb : cables) if (cb.type == PType::Mod && cb.to == u.m->id && cb.toParam == (int)j) modded = true;
      if (modulatable(q)) drawJack(c, sockX(u) - viewX, ry + 3, PType::Mod, modded, false);
      c.text(lab.substr(0, (size_t)std::max(4, (x + w - 9 - lx0) / 4)), lx0, ry + 1, active ? 4 : 18); c.text("+", x + w - 6, ry + 1, 9); continue; }
    c.text(lab.substr(0, 11), lx0, ry + 1, active ? 4 : idle ? 21 : 18);
    bool modded = false, plugged = false; for (auto& cb : cables) if (cb.type == PType::Mod && cb.to == u.m->id && cb.toParam == (int)j) { plugged = true; if (!cb.turns) modded = true; }   // (a KNOBS cable moves the slider itself)
    if (modulatable(q)) drawJack(c, sockX(u) - viewX, ry + 3, PType::Mod, plugged, false);   // its mod socket: filled when something moves it
    const int kIn = u.m->keyIn.load(), sIn = u.m->scaleIn.load(); const bool fromJ = kIn >= 0 && ((int)j == d->keyIdx || (int)j == d->scaleIdx);   // a KEY JOURNEY patched in: its key, in green
    if (d->type == "stage" && (q.key == "clip" || q.key == "clipb") && !stageClipNames.empty()) {   // VIDEO and VIDEO B: the clip's name, like a choice (a tap lists them; a drag or a cable still moves it)
      std::string s = valueText(u, (int)j, modded ? u.m->eff[j].load(std::memory_order_relaxed) : v, root); const size_t fit = (size_t)std::max(4, (w - Canvas::tw(lab.substr(0, 11)) - 10 - (jacksIn ? 7 : 0)) / 4); if (s.size() > fit) s = s.substr(0, fit);
      c.text(s, x + w - 3 - Canvas::tw(s), ry + 1, active ? 4 : idle ? 21 : 9); c.px(x + w - 3 - Canvas::tw(s) - 3, ry + 3, idle ? 21 : 18); continue; }
    if (!q.opts.empty()) { std::string s = (fromJ ? ((int)j == d->keyIdx ? std::string(KEY_NAMES[kIn % 12]) : std::string(scales()[std::max(0, std::min((int)scales().size() - 1, sIn))].name)) : fmtParam(q, v, root)).substr(0, (size_t)std::max(6, (w - Canvas::tw(lab.substr(0, 11)) - 10 - (jacksIn ? 7 : 0)) / 4)); /* as much of the choice as fits beside its name */ c.text(s, x + w - 3 - Canvas::tw(s), ry + 1, active ? 4 : idle ? 21 : fromJ ? 11 : 9); c.px(x + w - 3 - Canvas::tw(s) - 3, ry + 3, idle ? 21 : 18); continue; }
    const bool stepping = drag.kind == D_STEP && drag.m == &u && drag.k == (int)j;
    const int mx = x + minusX(u, (int)j); c.text("-", mx, ry + 1, stepping && drag.dir < 0 ? 4 : idle ? 21 : 9); c.text("+", x + w - 6, ry + 1, stepping && drag.dir > 0 ? 4 : idle ? 21 : 9);   // nudge it a little at a time
    if (picks(u, (int)j)) {   // a slider that picks from a list: - E.PIANO 1 +
      const float sv = modded ? u.m->eff[j].load(std::memory_order_relaxed) : v; const int pi = pickOf(u, (int)j, sv); const int l = mx + 5, r = x + w - 7; std::string t = pi >= 0 ? pickName(u, (int)j, pi) : fmtParam(q, sv, root); if (Canvas::tw(t) > r - l) t = t.substr(0, (size_t)std::max(1, (r - l + 1) / 4));
      c.text(t, l + (r - l - Canvas::tw(t)) / 2, ry + 1, active ? 4 : idle ? 21 : modded ? 11 : 9); continue; }
    if (q.stepper) {   // a small whole number: - 3 + (what it's moved to, when something modulates it)
      const float sv = modded ? std::round(u.m->eff[j].load(std::memory_order_relaxed) / q.step) * q.step : v; const std::string t = isStepEdit(q.key) ? valueText(u, (int)j, v, root) : fmtParam(q, clampf(sv, q.min, q.max), root);
      const int l = mx + 5, r = x + w - 8; c.text(t, l + (r - l - Canvas::tw(t)) / 2, ry + 1, active ? 4 : idle ? 21 : modded ? 11 : 9); continue; }
    const int bx = mx + 5, bw = x + w - 8 - bx; const float nb = clampf(q.toNorm(v), 0, 1), n = modded ? clampf(q.toNorm(u.m->eff[j].load(std::memory_order_relaxed)), 0, 1) : nb;
    for (int i = 0; i < bw; i += 2) c.px(bx + i, ry + 4, 18);
    const int fw = (int)std::lround(n * bw); for (int i = 0; i < fw; i++) { c.px(bx + i, ry + 4, active ? 4 : idle ? 21 : modded ? 11 : 7); if (active) c.px(bx + i, ry + 3, 4); }   // modulated: green, and moving with it
    if (modded) { const int bxm = bx + (int)std::lround(nb * (bw - 1)); c.px(bxm, ry + 2, 9); c.px(bxm, ry + 3, 9); c.px(bxm, ry + 5, 9); }   // where you set it
  }
  if (d->type == "notes") { const int fy = y + g.h - FOOT + 1; for (int i = 3; i < w - 3; i += 2) c.px(x + i, fy - 2, 21);
    c.frame(x + 3, fy, 9, 7, 18); c.text(u.fold ? "+" : "-", x + 6, fy + 1, 9);
    for (int k = 0; k < 6; k++) for (int j = 0; j <= k; j += 2) c.px(x + w - 2 - k + j, fy + 6 - j, 18);   // the corner: drag to resize
    c.ink = nullptr; c.textInk = nullptr; return; }
  if (d->type == "out") { const int fy = y + g.h - FOOT + 1; for (int i = 3; i < w - 3; i += 2) c.px(x + i, fy - 2, 21);   // OUTPUT: folds like the rest; folded, a small REC (filled while it records)
    c.frame(x + w - 12, fy, 9, 7, 18); c.text(u.fold ? "+" : "-", x + w - 9, fy + 1, 9);
    if (u.fold) { const bool on = u.m->disp[1].load() > 0.5f; if (on) c.rect(x + 3, fy, 17, 7, 14); else c.frame(x + 3, fy, 17, 7, 14); c.text("REC", x + 6, fy + 1, on ? 15 : 14); } }
  if (!d->fixed) { const int fy = y + g.h - FOOT + 1; for (int i = 3; i < w - 3; i += 2) c.px(x + i, fy - 2, 21);
    auto box = [&](int bx, bool on, const char* l, int col) { if (on) c.rect(bx, fy, 9, 7, col); else c.frame(bx, fy, 9, 7, 18); c.text(l, bx + 3, fy + 1, on ? 15 : 9); };
    if (d->cat == Cat::Trig || d->cat == Cat::Mod) {   // sequencers and mod sources: simply on or off
      const bool on = !mu; if (on) c.rect(x + 3, fy, 15, 7, 17); else c.frame(x + 3, fy, 15, 7, 18); c.text(on ? "ON" : "OFF", x + (on ? 7 : 5), fy + 1, on ? 15 : 9); if (d->notesPass()) box(x + 20, u.m->bypass.load(), "B", 12); }
    else { box(x + 3, mu, "M", 14); if (d->cat == Cat::Voice) box(x + 14, u.m->solo.load(), "S", 4); else if (bypassable(d)) box(x + 14, u.m->bypass.load(), "B", 12); }   // only sound makers can be soloed; effects can be bypassed
    { bool conn = false; for (auto& cb : cables) if (cb.to == u.m->id && cb.toPort == SWITCH_PORT) conn = true;
      drawJack(c, swX(u) - viewX, swY(u) - viewY, PType::Trig, conn, false); }
    if (hasKey(u)) { bool conn = false; for (auto& cb : cables) if (cb.to == u.m->id && cb.toPort == KEY_PORT) conn = true;   // the KEY socket, named
      const int kx = kyX(u) - viewX; drawJack(c, kx, swY(u) - viewY, PType::Trig, conn, false); if (!clocked || kx + 18 < x + w - 15 - Canvas::tw("CLOCKED")) c.text("KEY", kx + 5, fy + 1, conn ? 9 : 21); }
    box(x + w - 12, false, u.fold ? "+" : "-", 9);
    if (clocked) c.text("CLOCKED", x + w - 15 - Canvas::tw("CLOCKED"), fy + 1, 24); }
  c.ink = nullptr; c.textInk = nullptr;
}

// after loading: the view goes to the middle of the session (or its top-left corner, if it's bigger than the screen)
void Ui::centreView() {
  if (mods.empty() || pW <= 0) { viewX = viewY = 0; return; }
  int x0 = 1 << 30, y0 = 1 << 30, x1 = -(1 << 30), y1 = -(1 << 30);
  for (auto& u : mods) { const Geom g = geom(*u); x0 = std::min(x0, u->x - 4); y0 = std::min(y0, u->y); x1 = std::max(x1, u->x + g.w + 4); y1 = std::max(y1, u->y + g.h); }
  const int vw = pW, vh = pH - pTop();   // (on the patch's canvas: below the top bar)
  viewX = x1 - x0 <= vw ? (x0 + x1) / 2 - vw / 2 : x0 - 4;
  viewY = (y1 - y0 <= vh ? (y0 + y1) / 2 - vh / 2 : y0 - 4) - pTop();
}
void Ui::drawStageOnly(Canvas& c, float dt, bool folded) {
  std::vector<UiMod*> all; for (auto& u : mods) all.push_back(u.release()); mods.clear();
  std::vector<UiMod*> out; for (UiMod* u : all) { if (u->stageHide) out.push_back(u); else mods.emplace_back(u); }
  std::vector<UiCable> cb0; std::vector<size_t> keep;   // (the cables to them left out too; the rest put back afterwards, moving as they were)
  if (!out.empty()) { std::set<int> gone; for (UiMod* u : out) gone.insert(u->m->id); cb0.swap(cables); for (size_t k = 0; k < cb0.size(); k++) if (!gone.count(cb0[k].from) && !gone.count(cb0[k].to)) { cables.push_back(cb0[k]); keep.push_back(k); } }
  std::vector<char> f0; for (auto& u : mods) { f0.push_back(u->fold); if (folded) u->fold = true; }
  lensExtra.clear(); for (UiMod* u : out) if (u->lens) lensExtra.push_back(u);
  patchOnly = true; draw(c, dt); patchOnly = false; lensExtra.clear();
  { size_t i = 0; for (auto& u : mods) u->fold = f0[i++] != 0; }
  for (auto& u : mods) u.release(); mods.clear(); for (UiMod* u : all) mods.emplace_back(u);   // (back as they were, in order)
  if (!out.empty()) { for (size_t k = 0; k < keep.size(); k++) cb0[keep[k]] = cables[k]; cables.swap(cb0); }
}

void Ui::drawPatch(Canvas& c, bool folded) {
  auto d0 = drag; drag = decltype(drag)(); auto p0 = picked; picked.clear(); const float sel0 = selT, b0 = blink; selT = 0; const bool cp = centrePending; centrePending = false;
  drawStageOnly(c, 0, folded);
  blink = b0; selT = sel0; centrePending = cp; picked = p0; drag = d0;
}

void Ui::drawStashed(Canvas& c, Stash& s, float dt, bool folded) {
  if (!s.held) return;
  std::swap(mods, s.mods); std::swap(cables, s.cables); std::swap(viewX, s.viewX); std::swap(viewY, s.viewY); Engine* e0 = eng; if (s.eng) eng = s.eng;
  auto d0 = drag; drag = decltype(drag)(); auto p0 = picked; picked.clear(); const float sel0 = selT, b0 = blink; selT = 0; const bool cp = centrePending; centrePending = false;
  drawStageOnly(c, dt, folded);
  blink = b0; selT = sel0; centrePending = cp; picked = p0; drag = d0; eng = e0;
  std::swap(mods, s.mods); std::swap(cables, s.cables); std::swap(viewX, s.viewX); std::swap(viewY, s.viewY);
}

void Ui::draw(Canvas& c, float dt) {
  const bool two = patchCv && !patchOnly;   // the patch on a canvas of its own (at the zoom's scale), the rest on this one
  Canvas& P = two ? *patchCv : c;
  if (!patchOnly) { lastW = c.W; lastH = c.H; pW = P.W; pH = P.H; }
  if (!patchOnly) { scenesTick(dt); fixLenses(); lensTick(dt, lensBack); }
  drawPatchLayer(P, dt);
  if (patchOnly) return;
  if (onPatchDrawn) onPatchDrawn(P);
  if (two) { P.toRGBA(); std::fill(c.buf.begin(), c.buf.end(), (uint8_t)CLEAR_PX); }   // (where nothing's drawn, the patch shows through)
  drawMenusLayer(c, dt); }

void Ui::drawCables(Canvas& c, float dt, bool motion, int skip) {
  for (auto& cb : cables) {
    UiMod *a = byId(cb.from), *b = byId(cb.to); if (!a || !b || cb.from == skip || cb.to == skip) continue;
    const int ax = outJackX(*a, cb.fromPort) - viewX, ay = a->y + outJackY(*a, cb.fromPort) - viewY;
    int bx, by; if (cb.type == PType::Mod) { const Geom g = geom(*b); bx = sockX(*b) - viewX; by = b->y + (b->fold ? g.h - FOOT : g.py + rowPx(*b, cb.toParam) + 3) - viewY; } else if (cb.toPort == SWITCH_PORT) { bx = swX(*b) - viewX; by = swY(*b) - viewY; } else if (cb.toPort == KEY_PORT) { bx = kyX(*b) - viewX; by = swY(*b) - viewY; } else { bx = inJackX(*b) - viewX; by = b->y + jackY(cb.toPort) - viewY; }
    if (cb.turns && !(selT > 0 && sameCable(cb, sel))) {   // KNOBS: a quiet dotted line, until its knob is turned
      if (cb.fromPort < 64 && a->lit[cb.fromPort] > 0) { cb.flow += dt * 24; drawCable(c, ax, ay, bx, by, typeCol(cb.type), 4, cb.flow, 7, 3, 21); continue; }
      int lx = -99999, ly = 0; for (int i = 0; i <= 400; i++) { float fx, fy; cablePt((float)ax, (float)ay, (float)bx, (float)by, i / 400.f, fx, fy); const int px = (int)std::lround(fx), py = (int)std::lround(fy); if (px == lx && py == ly) continue; lx = px; ly = py; if (((px + viewX + py + viewY) & 1) == 0) c.px(px, py, typeCol(cb.type)); } continue; }
    const bool hi = (selT > 0 && sameCable(cb, sel)) || (drag.kind == D_MOVE && drag.splice >= 0 && drag.splice < (int)cables.size() && sameCable(cb, cables[drag.splice]));
    if (!motion) { drawCable(c, ax, ay, bx, by, hi ? 4 : typeCol(cb.type)); continue; }   // still: nothing moves or flashes
    if (cb.type == PType::Audio && !hi) {   // audio: dashes that run faster, longer and brighter the louder it is; still when silent
      const float lin = cb.fromPort < 8 ? a->m->outLev[cb.fromPort].load(std::memory_order_relaxed) : 0, n = clampf((20 * std::log10(lin + 1e-6f) + 48) / 48, 0, 1);
      if (n < 0.03f) drawCable(c, ax, ay, bx, by, typeCol(cb.type));
      else { cb.flow += dt * (5 + 40 * n); drawCable(c, ax, ay, bx, by, typeCol(cb.type), n > 0.25f ? 4 : 9, cb.flow, 12, 2 + std::lround(4 * n), n > 0.5f ? 9 : 21); } }
    else if (cb.type == PType::Mod && !hi) {   // mod: little arrows that speed up as the signal changes faster, brighter the further it's moving the setting
      float v = 0;
      if (b && cb.toParam >= 0 && cb.toParam < (int)b->m->def->params.size()) { const ParamDef& q = b->m->def->params[cb.toParam];
        v = q.toNorm(b->m->eff[cb.toParam].load(std::memory_order_relaxed)) - q.toNorm(b->m->p[cb.toParam].load()); }
      if (dt > 0) { cb.rate += (std::fabs(v - cb.lastV) / dt - cb.rate) * std::min(1.f, dt * 4); cb.lastV = v; }
      const float amt = std::fabs(v); cb.flow += dt * (3 + std::min(60.f, cb.rate * 120));
      drawCable(c, ax, ay, bx, by, typeCol(cb.type), amt > 0.05f ? 4 : 9, cb.flow, 7, 3, 21); }
    else drawCable(c, ax, ay, bx, by, hi ? 4 : typeCol(cb.type));
    if (cb.type == PType::Trig) {   // each trigger sent: a pulse that runs along the cable to where it's going
      const unsigned n = cb.fromPort < 8 ? a->m->fires[cb.fromPort].load(std::memory_order_relaxed) : 0;
      if (n != cb.seen) { if (cb.seen != 0) for (unsigned k = 0; k < std::min(3u, n - cb.seen); k++) cb.pulses.push_back(-0.08f * k); cb.seen = n; }
      const float len = std::max(20.f, std::hypot((float)(bx - ax), (float)(by - ay)) * 1.2f), sp = 260.f / len * dt;   // about 260 pixels a second
      for (auto& t : cb.pulses) { t += sp; if (t < 0 || t > 1) continue; float x, y; cablePt((float)ax, (float)ay, (float)bx, (float)by, t, x, y);
        for (int k = 3; k >= 1; k--) { const float tt = t - k * 0.025f; if (tt < 0) continue; float tx, ty; cablePt((float)ax, (float)ay, (float)bx, (float)by, tt, tx, ty);   // a fading tail behind it
          c.px((int)std::lround(tx), (int)std::lround(ty), k == 1 ? 46 : k == 2 ? 9 : 18); }
        const int xi = (int)std::lround(x), yi = (int)std::lround(y); c.rect(xi - 1, yi - 1, 3, 3, 46); c.px(xi, yi, 4); }
      cb.pulses.erase(std::remove_if(cb.pulses.begin(), cb.pulses.end(), [](float t) { return t > 1; }), cb.pulses.end());
      if (cb.pulses.size() > 24) cb.pulses.erase(cb.pulses.begin(), cb.pulses.end() - 24); }
  }
}

void Ui::drawPatchLayer(Canvas& c, float dt) {
  stagePrevAt.clear(); gClipNames = &stageClipNames;
  touchOn = touchControls;
  if (centrePending && !patchOnly) { centrePending = false; centreView(); }
  blink += dt;
  c.rect(0, 0, c.W, c.H, 25);
  if (!patchOnly) drawLensVideo(c);
  // cables first, so modules sit on top of them
  drawCables(c, dt, cableMotion);
  flowT += dt * 7.f;
  for (auto& u : mods) { drawModule(c, *u, dt);
    if (!picked.empty() && isPicked(u->m->id)) { const Geom g = geom(*u); const int x = u->x - viewX, y = u->y - viewY; c.frame(x - 3, y - 3, g.w + 6, g.h + 6, 12); c.frame(x - 2, y - 2, g.w + 4, g.h + 4, 12); } }   // selected: a bright line round it
  drawLensFrames(c);
  if (drag.kind == D_BOX) {   // the box being drawn (dotted)
    const int x0 = std::min(drag.vx0, drag.wx) - viewX, x1 = std::max(drag.vx0, drag.wx) - viewX, y0 = std::min(drag.vy0, drag.wy) - viewY, y1 = std::max(drag.vy0, drag.wy) - viewY;
    for (int x = x0; x <= x1; x += 2) { c.px(x, y0, 4); c.px(x, y1, 4); } for (int y = y0; y <= y1; y += 2) { c.px(x0, y, 4); c.px(x1, y, 4); } }
  if (selOn) { selT = 1;   // a picked cable: its UNPLUG button, until you tap anywhere else
    bool alive = false; for (auto& cb : cables) if (sameCable(cb, sel)) alive = true; if (!alive) selOn = false; }
  selT = std::max(0.f, selT - dt);
  if (selOn) { const int bw = Canvas::tw("UNPLUG") + 6; ubx = std::max(2, std::min(c.W - bw - 2, ubx)); uby = std::max(pTop() + 2, std::min(c.H - 11, uby));
    c.rect(ubx + 1, uby + 1, bw, 9, 26); c.rect(ubx, uby, bw, 9, 14); c.text("UNPLUG", ubx + 3, uby + 2, 15); }
  // holding - or + keeps nudging: a short wait, then steadily
  if (drag.kind == D_STEP) { drag.holdT += dt; drag.holdSum += dt;   // held: it repeats; with many steps (STRETCH's 1000) it speeds up the longer it's held
    const ParamDef& hq = drag.m->m->def->params[drag.k]; const bool many = hq.step > 0 && (hq.max - hq.min) / hq.step > 64;
    const int by = !many || drag.holdSum < 1.5f ? 1 : drag.holdSum < 3 ? 5 : drag.holdSum < 5 ? 20 : 50;
    while (drag.holdT > 0.45f) { drag.holdT -= 0.06f; nudge(drag.m, drag.k, drag.dir * by); } }
  // a modulation cable held over a folded section a moment: it opens, so the cable can go to what's inside
  if (drag.kind == D_CABLE && drag.from.type == PType::Mod) { int lx, ly; UiMod* u = hit(drag.wx, drag.wy, lx, ly); const int sc = u ? sectionAt(u, ly) : -1; if (sc >= 0 && sections(*u)[(size_t)sc].folded) { drag.holdT += dt; if (drag.holdT > 0.35f) { drag.holdT = 0; foldSection(u, sections(*u)[(size_t)sc].name, false); } } else drag.holdT = 0; }
  // a cable being dragged, and the jacks it could go to
  if (drag.kind == D_CABLE) {
    drawCable(c, drag.from.x - viewX, drag.from.y - viewY, drag.wx - viewX, drag.wy - viewY, 4);
    for (auto& up : mods) { UiMod& u = *up; const auto& list = drag.rev ? u.m->def->outs : u.m->def->ins;
      for (size_t k = 0; k < list.size(); k++) if (list[k].type == drag.from.type && &u != drag.from.u && (drag.rev || inRow(u, (int)k) >= 0)) drawJack(c, (drag.rev ? outJackX(u, (int)k) : inJackX(u)) - viewX, u.y + (drag.rev ? outJackY(u, (int)k) : inY(u, (int)k)) - viewY, list[k].type, true, true); }
  }
}

void Ui::drawMenusLayer(Canvas& c, float dt) {
  // top bar, menus and panels: drawn in the MENUS colours (light text on black, or text to suit a pale shade)
  static uint8_t menuInk[128]; static bool mInit = false; if (!mInit) { for (int i = 0; i < 128; i++) menuInk[i] = (uint8_t)i; menuInk[4] = MENU_HI; menuInk[9] = MENU_TEXT; menuInk[18] = MENU_MID; menuInk[21] = MENU_LINE; mInit = true; }
  c.ink = menuInk;
  barHits.clear();
  // what fits: the words along the bar, and MIDI, AUDIO, DROPS and the blend at the right. When they won't all fit (a narrow window,
  // or zoomed in), there's a second row below: for MIDI, AUDIO and the blend, the session's name, and any words the first has no room for; then the words get shorter too
  const bool fsOn = !viewOnly; const std::string fs = isFullscreen ? "WINDOW" : "FULLSCREEN";
  int nIn = 0; for (auto& d : midiDevs) if (d.input && d.open) nIn++;
  cpuSum += eng->cpuLoad.load() * dt; if ((cpuFor += dt) >= 0.75f) { cpuShown = cpuSum / cpuFor; cpuSum = cpuFor = 0; }   // (the average of each three quarters of a second, so it can be read)
  const int cpuPc = (int)std::lround(cpuShown * 100); char info[64]; if (phone) std::snprintf(info, sizeof info, "AUDIO %d%%", cpuPc); else std::snprintf(info, sizeof info, "MIDI %d  AUDIO %d%%", nIn, cpuPc);   // (how many MIDI inputs are listened to: SETTINGS > MIDI > DEVICES)
  const std::string drops = showDrops && dropouts > 0 ? std::to_string(dropouts) + (dropouts == 1 ? " DROP" : " DROPS") : std::string();   // DROPOUTS since last cleared (a tap clears them)
  const int dw = drops.empty() ? 0 : Canvas::tw(drops) + 8;
  std::string bA = "BLEND"; const std::string bPs = blendPaused ? "GO" : "PAUSE", bN = "NOW", bK = "CANCEL"; int bBw = 60, bPw = Canvas::tw("100%") + 6; const int bg = phone ? 10 : 6;   // (bPw: how far, in percent; room for the widest, so nothing shifts as it counts)
  auto blendWidth = [&] { return blendAt >= 0 ? (bA.empty() ? 0 : Canvas::tw(bA) + 4) + bBw + 6 + bPw + Canvas::tw(bPs) + bg + Canvas::tw(bN) + bg + Canvas::tw(bK) + 12 : 0; }; int blendW = blendWidth();
  bool open = false; for (auto& u : mods) if (!u->fold) open = true;
  auto shortOf = [](const std::string& l) -> std::string { if (l == "+ ADD") return "+"; if (l == "SESSIONS") return "SESS"; if (l == "SETTINGS") return "SET"; if (l == "NOTEPAD") return "NOTES";
    if (l == "FOLD ALL") return "FOLD"; if (l == "OPEN ALL") return "OPEN"; if (l == "SHIFT ON") return "SHFT+"; if (l == "SHIFT") return "SHFT"; if (l == "FULLSCREEN") return "FULL"; if (l == "WINDOW") return "WIN"; return l; };
  std::vector<std::string> words = {"+ ADD"}; for (auto& b : bar) words.push_back(b.label); words.push_back(open ? "FOLD ALL" : "OPEN ALL"); if (touchControls) words.push_back(stickyShift == 2 ? "SHIFT ON" : "SHIFT"); words.push_back("NOTEPAD"); words.push_back("?");
  auto wordW = [&](size_t k, bool sh) { return Canvas::tw(sh ? shortOf(words[k]) : words[k]) + 8; };
  auto leftW = [&](bool sh) { int w = 3; for (size_t k = 0; k < words.size(); k++) w += wordW(k, sh); return w; };
  auto rightW = [&](bool sh) { return Canvas::tw(sh ? shortOf(fs) : fs) + 4 + (onZoom ? 24 : 0); };
  auto infoTw = [&] { return Canvas::tw(info) + (cpuPc < 10 ? 4 : 0); };   // (room for two figures, so the words don't change as AUDIO goes from 9% to 10%)
  const int infoW = infoTw() + 10 + dw + blendW, minName = std::max(48, std::min(112, Canvas::tw(sessionTitle) + (sessionChanged ? 24 : 16)));   // (room for the name, unless it's a very long one)
  bool sh = false, two = false, three = false; size_t n1 = words.size(); int w2 = 0;   // n1: how many words the first row takes; w2: how wide the rest are, on the second
  if (!viewOnly && leftW(false) + rightW(false) + infoW + minName > c.W) { two = true;
    auto need = [&] { return infoTw() + 10 + dw + blendW; };
    auto split = [&] { n1 = 0; w2 = 0; int w = 3; for (size_t k = 0; k < words.size(); k++) { const int ww = wordW(k, sh); if (n1 == k && w + ww + rightW(sh) <= c.W) { n1++; w += ww; } else w2 += ww; } };   // as many as fit, and the rest go on below
    split(); three = (phone && c.W < 300) || w2 + need() + minName > c.W - 6;   // no room for them there either: a third row, for the name, or the blend (always, on a phone held upright, so nothing moves about)
    auto fits2 = [&] { return w2 + (three ? infoTw() + 10 + dw : need()) <= c.W - 6; };   // (with a third row, the second has only MIDI and AUDIO beside its words)
    if (!fits2()) { if (three) std::snprintf(info, sizeof info, "AUDIO %d%%", cpuPc); if (!fits2()) { sh = true; split(); } }   // shorter words
    if (three && blendAt >= 0) {   // the blend has the third row to itself, and its bar what's left of it
      const int rest = blendWidth() - bBw; if (c.W - 2 - rest < 40) bA.clear(); bBw = std::max(30, std::min(160, c.W - 2 - (blendWidth() - bBw))); if (blendWidth() > c.W + 6) bPw = 0; blendW = blendWidth(); }
    // still too narrow for it all: the blend comes first (never left out); MIDI and AUDIO, then the blend, get shorter
    if (!fits2()) std::snprintf(info, sizeof info, "AUDIO %d%%", cpuPc);
    if (!fits2()) std::snprintf(info, sizeof info, "%d%%", cpuPc);
    if (!three && !fits2()) { bA.clear(); bBw = 36; blendW = blendWidth(); }
    if (!three && !fits2()) { bPw = 0; blendW = blendWidth(); } }
  topH = three ? 30 : two ? 20 : 10;
  c.rect(0, 0, c.W, TOP, MENU_BG); for (int x = 0; x < c.W; x += 2) c.px(x, TOP, 21);
  if (two) for (int x = 0; x < c.W; x += 4) { c.px(x, 10, 21); if (three) c.px(x, 20, 21); }   // (between the rows)
  int bx = 3, row1 = 3, brow = 0; size_t nb = 0;   // (bx: where the next word goes; row1: where the first row's words end; brow: which row)
  auto btn = [&](const std::string& l0, int col, std::function<void()> fn) { if (nb++ == n1) { row1 = bx; bx = 3; brow = 1; } const std::string l = sh ? shortOf(l0) : l0; c.text(l, bx, brow * 10 + 3, col); barHits.push_back({bx, bx + Canvas::tw(l), fn, l0, brow}); bx += Canvas::tw(l) + 8; };
  if (viewOnly) {   // the web player: the session's name, and how hard the sound is working
    std::string t = viewTitle; const std::string inf = "AUDIO " + std::to_string((int)std::lround(eng->cpuLoad.load() * 100)) + "%"; const int room = (c.W - Canvas::tw(inf) - 16) / 4;
    if ((int)t.size() > room) t = t.substr(0, std::max(0, room)); c.text(t, 3, 3, 9); c.text(inf, c.W - Canvas::tw(inf) - 4, 3, 18);
    if (statusT > 0) statusT -= dt; c.ink = nullptr; c.textInk = nullptr; return; }
  (void)fsOn;
  btn("+ ADD", 4, [this] { if (phone) { phoneAdd(-1); return; } menuOpen = !menuOpen; dd.reset(); });
  for (auto& b : bar) { const int x0 = nb == n1 ? 3 : bx; auto fn = b.fn; btn(b.label, b.col, [fn, x0] { fn(x0); }); }
  btn(open ? "FOLD ALL" : "OPEN ALL", 9, [this, open] { for (auto& u : mods) u->fold = open; changed(); });
  if (touchControls) btn(stickyShift == 2 ? "SHIFT ON" : "SHIFT", stickyShift ? 4 : 9, [this] { stickyShift = (stickyShift + 1) % 3;   // a tap: SHIFT for the next touch; again: kept on; again: off
    status(stickyShift == 1 ? "SHIFT FOR THE NEXT TOUCH (TAP AGAIN TO KEEP IT ON)" : stickyShift == 2 ? "SHIFT KEPT ON (TAP AGAIN FOR OFF)" : "SHIFT OFF", 2); });
  btn("NOTEPAD", padOpen ? 4 : 9, [this] { padOpen = !padOpen; if (!padOpen && noteEdit == PAD_ID) noteEdit = 0; padDirty = true; });
  btn("?", helpOn ? 4 : 18, [this] { helpOn = !helpOn; hoverT = -1; if (onHelpToggle) onHelpToggle(helpOn); status(helpOn ? "HELP ON: REST THE POINTER ON ANYTHING FOR A NOTE ON IT" : "HELP OFF (THE ? BRINGS IT BACK)", 3); });
  if (!brow) row1 = bx; const int row2 = brow ? bx : 3;
  const std::string fsl = sh ? shortOf(fs) : fs; const int fx = c.W - Canvas::tw(fsl) - 4; c.text(fsl, fx, 3, 9); barHits.push_back({fx, fx + Canvas::tw(fsl), [this] { wantFullscreen = !isFullscreen; }, fs, 0});
  int ix0 = fx;
  if (onZoom) {   // zoom out / in
    const int zx = fx - 24; for (int i = 0; i < 5; i++) c.px(zx + i, 5, 9); for (int i = 0; i < 5; i++) { c.px(zx + 10 + i, 5, 9); c.px(zx + 12, 3 + i, 9); }
    barHits.push_back({zx - 1, zx + 5, [this] { onZoom(-1); }, "ZOOM", 0}); barHits.push_back({zx + 9, zx + 15, [this] { onZoom(1); }, "ZOOM", 0}); ix0 = zx;
  }
  // MIDI, AUDIO, DROPS and the blend: on the first row's right, or the second's; the blend on the third if there is one
  int rr = two ? 1 : 0, ry = rr * 10;   // (their row: its top, and which)
  int ix = (two ? c.W - 4 : ix0 - 10) - Canvas::tw(info) - dw; infoX0 = ix; infoX1 = ix + Canvas::tw(info); infoRow = rr;
  c.text(info, ix, ry + 3, 18);
  if (!viewOnly) { const int ax = infoX1 - Canvas::tw("AUDIO " + std::to_string(cpuPc) + "%"), a0 = std::max(infoX0, ax); barHits.push_back({a0 - 2, infoX1 + 2, [this, a0, ry] { openCpu(a0, ry + 10); }, "AUDIO", rr}); }   // a tap: what each module is using
  if (dw) { const int dx = infoX1 + 8; c.text(drops, dx, ry + 3, 14); barHits.push_back({dx - 2, dx + Canvas::tw(drops) + 2, [this] { dropouts = 0; status(dropLast.empty() ? std::string("DROPOUT COUNT CLEARED") : "LAST: " + dropLast + " (COUNT CLEARED; SETTINGS > DROPOUT LOG HAS THEM ALL)", 5); }, "DROPS", rr}); }
  if (three) { rr = 2; ry = 20; }
  blendBarX0 = blendBarX1 = 0; blendRow = rr;
  if (blendAt >= 0) {   // BLEND TO: how far it has got, and NOW (finish it in a few seconds) or CANCEL (back to where it came from)
    int x = three ? 4 : ix - blendW; if (x > (three ? 1 : two ? row2 - 1 : row1 + 20)) {
      c.text(bA, x, ry + 3, 4); barHits.push_back({x, x + Canvas::tw(bA), [] {}, "BLEND", rr}); x += Canvas::tw(bA) + 4;
      for (int i = 0; i < bBw; i += 2) c.px(x + i, ry + 6, 21); const int f = (int)std::lround(clampf(blendAt, 0, 1) * bBw); c.rect(x, ry + 5, f, 3, 4);
      c.rect(x + std::min(bBw - 1, f), ry + 3, 1, 7, 9);   // the handle: drag it
      if (learnMod == -1 && std::fmod(blink, 0.6f) < 0.35f) c.frame(x - 2, ry + 1, bBw + 4, 10, 12);   // MIDI LEARN: waiting for a knob
      blendBarX0 = x; blendBarX1 = x + bBw; barHits.push_back({x, x + bBw, [] {}, "BLEND BAR", rr}); x += bBw + 6;
      if (bPw) { const std::string pc = std::to_string((int)std::floor(clampf(blendAt, 0, 1) * 100 + 0.001f)) + "%"; c.text(pc, x + bPw - 6 - Canvas::tw(pc), ry + 3, 4); x += bPw; }   // (never 100 before it's there)
      c.text(bPs, x, ry + 3, 9); barHits.push_back({x, x + Canvas::tw(bPs), [this] { if (onBlendPause) onBlendPause(); }, "BLEND PAUSE", rr}); x += Canvas::tw(bPs) + bg;
      c.text(bN, x, ry + 3, 9); barHits.push_back({x, x + Canvas::tw(bN), [this] { if (onBlendNow) onBlendNow(); }, "BLEND NOW", rr}); x += Canvas::tw(bN) + bg;
      c.text(bK, x, ry + 3, 9); barHits.push_back({x, x + Canvas::tw(bK), [this] { if (onBlendCancel) onBlendCancel(); }, "BLEND CANCEL", rr}); } }
  // the session's name and messages: in the middle of the first row, or of whichever has more room
  const int end2 = ix - (blendAt >= 0 ? blendW : 0); int nx0 = row1, nameEnd = two ? ix0 - 10 : end2, nrow = 0;
  if (two && !three && end2 - row2 > nameEnd - nx0) { nx0 = row2; nameEnd = end2; nrow = 1; }
  if (three) { nx0 = -4; nameEnd = blendAt >= 0 ? -4 : c.W - 4; nrow = 2; }   // (the name: all of the third row, unless there's a blend)
  if (three && blendAt >= 0 && !phone) { nx0 = row2; nameEnd = infoX0; nrow = 1; }   // (then beside the second row's words)
  const int ny = nrow * 10;
  if (statusT <= 0 && !sessionTitle.empty()) {   // the session's name, in the middle (shortened if the bar is crowded), a • for unsaved changes
    std::string t = sessionTitle; for (auto& ch : t) ch = (char)std::toupper((unsigned char)ch); const std::string dot = sessionChanged ? "  " : "";   // (room for the dot)
    const int room = nameEnd - nx0 - 16; while (!t.empty() && Canvas::tw(t + dot) > room) t.pop_back(); if (t.size() < sessionTitle.size() && t.size() > 2) { t.resize(t.size() - 2); t += ".."; }
    if (t.size() >= 3) { const int w = Canvas::tw(t + dot); int x = nrow == 2 ? 4 : c.W / 2 - w / 2; x = std::max(nx0 + 8, std::min(x, nameEnd - 8 - w)); c.text(t, x, ny + 3, 4);
      if (sessionChanged) c.rect(x + Canvas::tw(t) + 3, ny + 5, 2, 2, 9); barHits.push_back({x, x + w, [] {}, "SESSION NAME", nrow}); } }
  phoneNoteH = 0;
  if (phone && (statusT > 0 || !phoneNote.empty())) { const std::string said = phoneNote.empty() ? statusMsg : phoneNote + (statusT > 0 && !statusMsg.empty() ? ". " + statusMsg : ""); statusT -= dt; const int per = std::max(8, (c.W - 10) / 4); std::vector<std::string> ls(1); std::string w;   // a phone: under the bar, in as many lines as it needs
    for (char ch : said + " ") { if (ch != ' ') { w += ch; continue; } if (!ls.back().empty() && (int)(ls.back().size() + 1 + w.size()) > per) ls.emplace_back(); ls.back() += (ls.back().empty() ? "" : " ") + w; w.clear(); }
    if (!said.empty()) { const int h = (int)ls.size() * 8 + 4; if (!phoneNote.empty()) phoneNoteH = h; c.rect(0, TOP + 1, c.W, h, MENU_BG); for (int x = 0; x < c.W; x += 2) c.px(x, TOP + 1 + h, 21); for (size_t i = 0; i < ls.size(); i++) c.text(ls[i], 4, TOP + 4 + (int)i * 8, 17); } }
  else if (statusT > 0) { statusT -= dt; std::string s = statusMsg; const int room = (nameEnd - nx0 - 4) / 4; if ((int)s.size() > room) s = s.substr(0, std::max(0, room)); c.text(s, nx0 + 4, ny + 3, 17); }
  // the NOTEPAD: drawn as a module is (so it suits every theme), with a title of its own, kept on screen
  if (padOpen) if (UiMod* p = padMod()) {
    const Geom g = geom(*p); if (padX == PAD_UNSET || padY == PAD_UNSET) { padX = c.W - g.w - 8; padY = TOP + 8; }
    padX = std::max(24 - g.w, std::min(padX, c.W - 24)); padY = std::max(TOP + 1, std::min(padY, c.H - 12));   // it can go off an edge, like a module, as long as 24 pixels of it stay in reach
    const uint8_t* ink0 = c.ink; const uint8_t* tink0 = c.textInk; p->x = padX + viewX; p->y = padY + viewY; drawModule(c, *p, dt);
    c.ink = nullptr; c.textInk = nullptr; c.rect(padX, padY, g.w, HEAD, catCol(Cat::Misc)); c.text("NOTEPAD", padX + 2, padY + 2, 15); c.text("x", padX + g.w - 6, padY + 2, 15);
    c.ink = ink0; c.textInk = tink0; }
  // the ADD menu
  menuItems.clear();
  if (menuOpen) {
    // five columns, RHYTHM, VOICES, PROCESS, MOD, MISC, each A to Z
    std::vector<std::vector<const ModuleDef*>> colsD; std::vector<int> ws; int tot = 4;
    for (auto& cat : MENU) { std::vector<const ModuleDef*> v; for (auto& t : cat.second) if (const ModuleDef* d = findDef(t)) v.push_back(d);
      std::sort(v.begin(), v.end(), [](const ModuleDef* a, const ModuleDef* b) { return a->name < b->name; }); int w = Canvas::tw(cat.first);
      for (auto* d : v) w = std::max(w, Canvas::tw(d->name) + 6); if (&cat == &MENU.back()) w = std::max(w, Canvas::tw("GROUPS...") + 6); ws.push_back(w + 8); tot += w + 8; colsD.push_back(v); }
    size_t most = 0; for (auto& v : colsD) most = std::max(most, v.size()); const int mh = (int)most * 8 + 16;
    c.rect(1, TOP + 1, tot, mh, MENU_BG); c.frame(1, TOP + 1, tot, mh, 21);
    int x = 4; for (size_t k = 0; k < colsD.size(); k++) { c.text(MENU[k].first, x, TOP + 4, 18);
      for (size_t r = 0; r < colsD[k].size(); r++) { const ModuleDef* d = colsD[k][r]; const int y = TOP + 13 + (int)r * 8; c.rect(x, y + 1, 3, 3, catCol(d->cat)); c.text(d->name, x + 6, y, 9); menuItems.push_back({d->type, x, y, ws[k] - 6}); }
      if (k + 1 == colsD.size() && onGroups) { const int y = TOP + 13 + (int)colsD[k].size() * 8; c.text("GROUPS...", x + 6, y, 9); menuItems.push_back({"#groups", x, y, ws[k] - 6}); }   // saved groups of modules
      x += ws[k]; }
  }
  // a dropdown list
  if (dd) {
    if (dd->live) dd->live(*dd);
    // a long list wraps into columns so it always fits on screen
    int cw = 0; for (auto& it : dd->items) cw = std::max(cw, Canvas::tw(it)); cw += dd->sw.empty() ? 8 : 16;
    const int n = (int)dd->items.size(), RH = rowH(), rowsFit = std::max(1, (c.H - TOP - 8) / RH), cols = (n + rowsFit - 1) / rowsFit, rows = (n + cols - 1) / cols;
    const int w = cw * cols, h = rows * RH + 4;
    dd->x = std::max(2, std::min(dd->x, c.W - w)); dd->y = std::max(TOP + 1, std::min(dd->y, c.H - h - 1)); dd->w = w; dd->rows = rows; dd->colW = cw;
    c.rect(dd->x, dd->y + 2, w, h, 26); c.rect(dd->x - 2, dd->y, w, h, MENU_BG); c.frame(dd->x - 2, dd->y, w, h, 21);
    for (int i = 0; i < n; i++) { const int cx = dd->x + (i / rows) * cw, y = dd->y + 2 + (i % rows) * RH + (RH - 8) / 2; if (i == dd->cur) c.rect(cx - 1, y - 1, cw - 2, 7, 21);
      const int sw = i < (int)dd->sw.size() ? dd->sw[i] : -1, tx = dd->sw.empty() ? cx + 1 : cx + 9;   // a colour swatch in front, in the theme menus
      if (sw >= 0) { c.rect(cx + 1, y, 6, 5, sw); c.frame(cx + 1, y, 6, 5, 21); }
      c.text(dd->items[i], tx, y, dd->isHead(i) ? 18 : i == dd->danger ? 14 : i == dd->cur ? 4 : 9); }
  }
  // the tempo panel
  if (tp.open) {
    tp.x = std::max(2, std::min(tp.x, c.W - TPW - 2)); tp.y = std::max(TOP + 1, std::min(tp.y, c.H - TPH - 2)); const int x = tp.x, y = tp.y; const float bpm = roundBpm(eng->tempo.bpm.load());
    c.rect(x + 2, y + 2, TPW, TPH, 26); c.rect(x, y, TPW, TPH, MENU_BG); c.frame(x, y, TPW, TPH, 21);
    c.text("SHARED TEMPO", x + 4, y + 3, 18); const std::string v = bpmText(bpm) + " BPM"; c.text(v, x + TPW - 4 - Canvas::tw(v), y + 3, 4);
    auto btn = [&](int bx, int by, int w, const char* l) { c.frame(bx, by, w, 7, 18); c.text(l, bx + (w - Canvas::tw(l)) / 2, by + 1, 9); };
    btn(x + 4, y + 11, 9, "-"); btn(x + TPW - 13, y + 11, 9, "+");
    const int tx = x + 17, tw = TPW - 34, fx = tx + (int)std::lround((bpm - 20) / 220.f * (tw - 1));
    for (int i = 0; i < tw; i += 2) c.px(tx + i, y + 14, 18); for (int i = tx; i < fx; i++) c.px(i, y + 14, 7); c.rect(fx - 1, y + 12, 3, 5, 4);
    btn(x + 4, y + 21, 21, "TAP"); btn(x + 29, y + 21, 17, "-10"); btn(x + 50, y + 21, 17, "+10");
  }
  drawBrowser(c);
  drawEditor(c);
  // the name box
  if (ask) {
    const int cb = ask->check >= 0 ? 10 : 0, w = std::min(c.W - 10, 150), h = 34 + cb, x = (c.W - w) / 2, y = TOP + 30;
    c.rect(x + 2, y + 2, w, h, 26); c.rect(x, y, w, h, MENU_BG); c.frame(x, y, w, h, 21);
    c.text(ask->title, x + 4, y + 4, 18); c.rect(x + 4, y + 12, w - 8, 9, 21);
    std::string t = ask->text; const int room = (w - 14) / 4; if ((int)t.size() > room) t = t.substr(t.size() - room);
    c.text(t, x + 6, y + 14, 4); if (std::fmod(blink, 1.f) < 0.5f) c.rect(x + 6 + Canvas::tw(t) + 2, y + 13, 1, 7, 4);
    if (cb) { c.frame(x + 6, y + 24, 7, 7, 18); if (ask->check > 0) { c.rect(x + 8, y + 26, 3, 3, 4); } c.text(ask->checkLabel, x + 17, y + 25, 18); }   // the tick box
    c.text("OK", x + 6, y + 25 + cb, 9); c.text("CANCEL", x + 24, y + 25 + cb, 9);
    if (ask->dice) { const int dx = x + w - 52; c.frame(dx, y + 24 + cb, 7, 7, 9); for (int k : {0, 2, 4}) c.px(dx + 1 + k, y + 25 + cb + k, 4);   // a dice: another name
      c.text("NEW NAME", dx + 10, y + 25 + cb, 9); }
  }
  drawHelp(c, dt);
  c.ink = nullptr;
  c.toRGBA();
}
// HELP: what's under the pointer, as "TITLE|text"
std::string Ui::helpAt(float sx, float sy) {
  auto withRange = [&](const ModuleDef* d, int j) {   // a setting's note, with its range or choices
    const ParamDef& q = d->params[j]; std::string s = helpParam(d, q); if (s.empty() || q.act) return s; const int root = eng->key.root.load();
    if (!q.opts.empty()) { s += " ("; for (size_t i = 0; i < q.opts.size() && i < 6; i++) s += (i ? ", " : "") + q.opts[i]; s += q.opts.size() > 6 ? "...)" : ")"; }
    else s += " (" + fmtParam(q, q.min, root) + " TO " + fmtParam(q, q.max, root) + ")";
    if (octaveJumps(d, q.key))   // a tap (not a drag) on these opens the octave jumps
      s += d->type == "sample" ? " TAP IT (WITHOUT DRAGGING) TO JUMP STRAIGHT TO QUARTER, HALF, NORMAL, DOUBLE OR 4X SPEED." : " TAP IT (WITHOUT DRAGGING) TO JUMP STRAIGHT TO -24, -12, 0, +12 OR +24.";
    return s; };
  auto modNote = [&](UiMod* u, int j) {   // a green ring: how to modulate it, and what does now
    const ModuleDef* d = u->m->def; std::string body = helpOther("MODRING"); body = body.substr(body.find('|') + 1);
    for (auto& cb : cables) if (cb.to == u->m->id && cb.toParam == j) if (UiMod* a = byId(cb.from)) body += " NOW: MOVED BY " + a->m->def->name + " (DRAG THE CABLE'S END AWAY TO UNPLUG IT).";
    return "MODULATE " + d->params[j].label + "|" + body; };
  if (menuOpen) { for (auto& it : menuItems) if (sx >= it.x - 1 && sx < it.x + it.w && sy >= it.y - 1 && sy < it.y + 7) return it.type == "#groups" ? helpOther("GROUPS") : helpModule(it.type);   // the ADD menu: what each module is
    if (sy >= TOP) return {}; }
  if (sy < TOP) { const int row = barRow(sy); for (auto& b : barHits) if (!b.label.empty() && b.row == row && sx >= b.x0 - 2 && sx <= b.x1 + 2) return helpOther(b.label);
    return row == infoRow && sx >= infoX0 && sx <= infoX1 ? helpOther("AUDIO") : std::string(); }
  sx *= pz; sy *= pz;   // (from here: the patch, in its canvas's pixels)
  const int wx = (int)sx + viewX, wy = (int)sy + viewY;
  { int part; if (UiMod* lu = lensAt(wx, wy, part)) return "Lens " + std::to_string(lu->lens->num) + "'s frame|" + helpOther("LENS FRAME").substr(helpOther("LENS FRAME").find('|') + 1); }
  const JackHit jh = jackAt(wx, wy, 3);
  if (jh.u) { const ModuleDef* d = jh.u->m->def;
    if (jh.param >= 0) return modNote(jh.u, jh.param);
    if (jh.port == SWITCH_PORT) return helpOther("SWITCH"); if (jh.port == KEY_PORT) return helpOther("KEYSOCKET");
    if (jh.u->m->turns) { const std::string n = knobName(*jh.u, jh.port); return "Knob " + std::to_string(jh.port + 1) + "|" + (n.empty() ? std::string("Drag from here to the ring beside any slider: this knob then turns it.") : "Turns " + n + ". Drag from here to another ring and it turns that as well."); }
    return helpPort(d, jh.out, jh.port); }
  int lx, ly; if (UiMod* u = hit(wx, wy, lx, ly)) { const ModuleDef* d = u->m->def; const Geom g = geom(*u);
    if (ly < HEAD) return !d->fixed && lx >= g.w - 8 ? helpOther("CLOSE") : helpModule(d->type);
    if (d->type == "tracker" && ly >= g.vy + trHead(u->m) && ly < g.vy + g.vh && lx >= 3 + 16) return helpOther("TRACKER STEPS");   // its steps: what the keys and SHIFT do
    if (d->type == "out" && ly >= g.h - FOOT) return lx >= g.w - 13 ? helpOther("FOLD") : u->fold && lx < 20 ? helpParam(d, d->params[0]) : std::string();
    if (!d->fixed && ly >= g.h - FOOT) { const bool onOff = d->cat == Cat::Trig || d->cat == Cat::Mod;
      if (lx >= g.w - 13) return helpOther("FOLD"); if (onOff && lx >= 3 && lx < 18) return helpOther("ON"); if (!onOff && lx >= 3 && lx < 12) return helpOther("M");
      if (d->notesPass()) return lx >= 20 && lx < 29 ? std::string("Bypass|Notes go straight through, just as they came in, as if this module weren't there. OFF stops them altogether.") : std::string();
      if (lx >= 14 && lx < 23) return d->cat == Cat::Voice ? helpOther("S") : d->type == "xfade" ? std::string("Bypass|Only A goes through, at full level, wherever the fade was: as if the crossfader weren't there. B is silent until you switch it back.") : bypassable(d) ? helpOther("B") : std::string(); return {}; }
    if (d->type == "spectrum" && d->vis && ly >= g.vy && ly < g.vy + g.vh) {   // SPECTRUM: the frequency under the pointer, how loud it is there, and what the shading means
      const int w = g.w - 6; const float k = clampf((float)(lx - 3) / std::max(1, w) * 64, 0, 63.99f); const float hz = specHz(k); const int kb = (int)k;
      const float db = u->spec.size() == 64 ? u->spec[kb] : -120; char b[48]; std::snprintf(b, 48, "%s  %s", hzText(hz).c_str(), db < -71 ? "NOTHING" : (std::to_string((int)std::lround(db)) + "DB").c_str());
      const int z = specZone(hz); const char* bz = specBuild(hz);
      std::string t = z == 2 ? "OUTSIDE HEARING (BELOW 20 HZ OR ABOVE 20 KHZ): NO ONE CAN HEAR THIS, IT ONLY TAKES UP ROOM. ANYTHING HERE IS WORTH FILTERING OUT."
        : z == 1 ? (hz < 100 ? "THE LOW EDGE OF HEARING (20 TO 30 HZ): FELT MORE THAN HEARD, AND MOST SPEAKERS CAN'T PLAY IT. WORTH A LOOK." : "THE HIGH EDGE OF HEARING (16 TO 20 KHZ): MOST ADULTS HEAR LITTLE UP HERE. WORTH A LOOK.")
        : bz ? std::string("WHERE SOUND OFTEN PILES UP (") + bz + "). NOT WRONG IN ITSELF; IF IT'S CROWDED HERE, TRY TAKING A LITTLE AWAY." : "THE MAIN RANGE OF HEARING.";
      if (specPeak(*u, kb)) t = "A NARROW PEAK, WELL ABOVE ITS NEIGHBOURS: A RESONANCE THAT CAN RING OR WHISTLE. TRY A NARROW CUT HERE. " + t;
      return std::string(b) + "|" + t; }
    if (d->type == "sixteen" && ly >= g.vy && ly < g.vy + g.vh) {   // SIXTEEN: a step (or a page mark), and what's in it
      const int cw = (g.w - 6) / 4, col = (lx - 3) / std::max(1, cw), row = (ly - g.vy) / 12;
      if (col >= 0 && col < 4 && row >= 4) return "Page " + std::to_string(col + 1) + "|TAP TO SHOW PAGE " + std::to_string(col + 1) + " (STEPS " + std::to_string(col * 16 + 1) + " TO " + std::to_string(col * 16 + 16) + "). THE MARK UNDER A PAGE SHOWS IT'S THE ONE PLAYING.";
      if (col >= 0 && col < 4 && row >= 0) { const int st = sixPageShown(*u) * 16 + row * 4 + col;
        return sixSay(*u, st, *eng, scaleOf(*u, *eng), keyOf(*u, *eng)) + "|TAP TO SWITCH IT ON OR OFF. DRAG UP OR DOWN FOR ITS NOTE; WITH SHIFT, FOR ITS LENGTH (THE BAR ALONG ITS BOTTOM; NO BAR: THE VOICE DECIDES)."; } }
    if (d->type == "journey" && ly >= g.vy && ly < g.vy + 17) {   // KEY JOURNEY: a step, and how smooth the change into it is, in words
      const int N = std::max(1, std::min(8, (int)std::lround(u->m->p[0].load()))), sw = std::min(16, (g.w - 6 + 1) / N), i = (lx - 3) / std::max(1, sw); const int nsc = (int)scales().size();
      if (i >= 0 && i < N) { auto keyAt = [&](int k) { return (int)std::lround(u->m->seq[Module::si(k, 0)].load()); };
        auto scAt = [&](int k) { const float v = u->m->seq[Module::si(k, 0) + 1].load(); return std::max(0, std::min(nsc - 1, v >= 10 ? (int)std::lround(v) - 10 : (int)u->m->disp[10].load())); };
        auto mask = [&](int r, int sc) { int mm = 0; for (int st : scales()[sc].steps) mm |= 1 << ((r + st) % 12); return mm; };
        const int k = keyAt(i); std::string t = "STEP " + std::to_string(i + 1);
        if (k < 0) return t + "|EMPTY: SKIPPED. TAP IT TO CHOOSE A KEY; TAP UNDER IT FOR A SCALE OF ITS OWN.";
        t += ": " + std::string(KEY_NAMES[k % 12]) + " " + scales()[scAt(i)].name; int pj = -1; for (int j = 1; j <= N; j++) { const int q = ((i - j) % N + N) % N; if (keyAt(q) >= 0) { pj = q; break; } }
        std::string how = "THE ONLY STEP.";
        if (pj >= 0 && pj != i) { int dd = 0; for (int xm = mask(keyAt(pj), scAt(pj)) ^ mask(k, scAt(i)); xm; xm &= xm - 1) dd++; dd /= 2;
          const std::string from = "FROM " + std::string(KEY_NAMES[keyAt(pj) % 12]) + " (STEP " + std::to_string(pj + 1) + "): ";
          how = from + (dd == 0 ? "THE SAME NOTES, A NEW HOME." : dd == 1 ? "SMOOTH: ONE NOTE CHANGES." : dd == 2 ? "A BIGGER CHANGE: TWO NOTES." : "JARRING: " + std::to_string(dd) + " NOTES CHANGE."); }
        return t + "|" + how + " TAP IT TO CHANGE ITS KEY; TAP UNDER IT FOR A SCALE OF ITS OWN."; } }
    if (u->m->turns) if (const int i = knobAt(*u, lx, ly); i >= 0) { const std::string n = knobName(*u, i); return "Knob " + std::to_string(i + 1) + "|" + (n.empty() ? std::string("Not patched. Drag from its ring to the ring beside any slider, on any module.") : "Turns " + n + ". Turn it on your controller, or drag here. A push (or two taps) puts it back where it was when you plugged it in."); }
    if (const int sc = sectionAt(u, ly); sc >= 0) { const Section S = sections(*u)[(size_t)sc]; std::string l; for (int j : S.rows) l += (l.empty() ? "" : ", ") + statusLabel(*u, d->params[j]); return S.name + "|" + (S.folded ? "Folded. Inside: " : "Tap to fold away: ") + l + "." + (S.folded ? " Tap to open it. (A brighter number: something in it isn't as it started out.)" : ""); }
    const int pj = paramAt(u, ly);
    if (pj >= 0 && d->type == "mi" && !(jacksIn && lx < 9)) { const std::string& k = d->params[pj].key; const int w3 = k == "harm" ? 0 : k == "timb" ? 1 : k == "morph" ? 2 : -1;   // MI VOICES: what this model does with it
      if (w3 >= 0) { const int mdl = std::max(0, std::min(MI_ENGINES - 1, (int)u->m->p[0].load())); return std::string(miEngines()[mdl].k[w3]) + "|" + miHelp(mdl, w3) + " (PLAITS' " + d->params[pj].label + " CONTROL, ON " + miEngines()[mdl].name + ")"; } }
    if (pj >= 0 && typeInfo(d->type, d->params[pj].key)) {   // REVERB, ECHO, FILTER...: what this type does, and the others
      const TypeInfo* ti = typeInfo(d->type, d->params[pj].key); const ParamDef& q = d->params[pj]; const int t = std::max(0, std::min((int)q.opts.size() - 1, (int)std::lround(u->m->p[pj].load()))), H = std::min((int)q.opts.size(), ti->from);
      std::string s = helpOther(ti->prefix + q.opts[t]); const size_t bar = s.find('|'); std::string lt, hv; for (size_t i = 0; i < q.opts.size(); i++) ((int)i < H ? lt : hv) += (((int)i < H ? lt : hv).empty() ? "" : ", ") + q.opts[i];
      if (bar != std::string::npos) return [&] { std::string t = q.label; for (size_t i = 1; i < t.size(); i++) t[i] = (char)std::tolower((unsigned char)t[i]); return t + ": "; }() + s.substr(0, bar) + (t < H ? " (light)" : " (heavy)") + "|" + s.substr(bar + 1) + (hv.empty() ? " (ALL LIGHT: " + lt + ".)" : " (LIGHT: " + lt + ". HEAVY, MORE CPU: " + hv + ".") + (hv.empty() ? "" : ")") + (d->type == "reverb" ? " CHANGING TYPE ALSO SETS DECAY TO ITS USUAL LENGTH." : ""); }
    if (pj >= 0) return jacksIn && lx < 9 && modulatable(d->params[pj]) ? modNote(u, pj) : withRange(d, pj) + (tapKind(d, d->params[pj]) ? " TAP IT THREE TIMES OR MORE IN RHYTHM TO SET IT." : "");
    return helpModule(d->type); }
  const int ci = cableAt(wx, wy, 3); if (ci >= 0) {   // a cable: what kind (its colour), what it joins, and what you can do with it
    const UiCable& cb = cables[ci]; const std::string b = helpOther("CABLE"), how = b.substr(b.find('|') + 1);
    if (cb.type == PType::Audio) return "AUDIO CABLE: " + cableName(cb) + "|CARRIES SOUND IN STEREO: LEFT AND RIGHT TOGETHER ON THE ONE CABLE. DRAG AN EFFECT THAT ISN'T PATCHED YET (A REVERB, SAY) ONTO IT AND LET GO: THE EFFECT GOES IN BETWEEN. " + how;
    if (cb.type == PType::Mod) return "MODULATION CABLE: " + cableName(cb) + "|CARRIES MODULATION: IT MOVES THE SETTING AT ITS END BY ITSELF (THE SOURCE'S DEPTH SETS HOW FAR). " + how;
    return "TRIGGER CABLE: " + cableName(cb) + "|CARRIES NOTES AND TRIGGERS: EACH ONE PLAYS OR STARTS WHAT'S AT ITS END. " + how; }
  return {}; }
void Ui::setAddMenu(bool open) { menuOpen = open; }
bool Ui::menuItemAt(const std::string& type, int& x, int& y) const { for (auto& it : menuItems) if (it.type == type) { x = it.x; y = it.y; return true; } return false; }
void Ui::drawHelp(Canvas& c, float dt) {   // the note: after the pointer rests for half a second, beside it (never under a drag, a menu or a dialog)
  if (!helpOn || hoverT < 0) return; hoverT += dt;
  if (hoverT < 0.5f || drag.kind != D_NONE || dd || ed.open || br.open || tp.open || ask) return;
  std::string t = helpAt(hoverX, hoverY); if (t.empty()) return; for (auto& ch : t) ch = (char)std::toupper((unsigned char)ch);
  const size_t bar = t.find('|'); const std::string title = bar == std::string::npos ? std::string() : t.substr(0, bar), body = bar == std::string::npos ? t : t.substr(bar + 1);
  const int maxW = std::min(c.W - 8, 176), cols = (maxW - 8) / 4; std::vector<std::string> lines;
  { std::string line, word; auto flush = [&] { if (!line.empty()) lines.push_back(line); line.clear(); };
    for (size_t i = 0; i <= body.size(); i++) { const char ch = i < body.size() ? body[i] : ' '; if (ch != ' ') { word += ch; continue; } if (word.empty()) continue;
      if ((int)(line.size() + (line.empty() ? 0 : 1) + word.size()) > cols) flush(); line += (line.empty() ? "" : " ") + word; word.clear(); } flush(); }
  int w = Canvas::tw(title); for (auto& l : lines) w = std::max(w, Canvas::tw(l)); w += 8; const int h = 5 + (title.empty() ? 0 : 9) + (int)lines.size() * 8;
  int x = (int)hoverX + 8, y = (int)hoverY + 10; if (x + w > c.W - 2) x = std::max(2, (int)hoverX - w - 4); if (y + h > c.H - 2) y = std::max(TOP + 2, (int)hoverY - h - 4);
  c.rect(x + 2, y + 2, w, h, 26); c.rect(x, y, w, h, MENU_BG); c.frame(x, y, w, h, 21);
  int ty = y + 3; if (!title.empty()) { c.text(title, x + 4, ty, 4); ty += 9; } for (auto& l : lines) { c.text(l, x + 4, ty, 9); ty += 8; } }

void Ui::typed(const std::string& t) {
  if (!ask && noteEdit) { std::string ok; for (char ch : t) if ((unsigned char)ch >= 32 && (unsigned char)ch < 127) ok += ch; notePaste(ok); return; }
  if (!ask) return; for (char ch : t) { const char u = (char)std::toupper((unsigned char)ch);
    if (((u >= 'A' && u <= 'Z') || (u >= '0' && u <= '9') || std::string(" #-/+.").find(u) != std::string::npos) && ask->text.size() < 24) ask->text += u; } }
// ---- NOTEPAD ----
UiMod* Ui::padMod() {
  if (!pad) { Module* m = eng->create("notes", PAD_ID); if (!m) return nullptr; pad = std::make_unique<UiMod>(); pad->m = m; pad->noteW = 150; pad->noteH = 110; }   // (never added to an engine: no sound)
  return pad.get(); }
bool Ui::padAt(float sx, float sy) const {
  if (!padOpen || !pad || padX == PAD_UNSET) return false;   /* (it can sit partly off the left edge: still in reach) */ const Geom g = geom(*pad); return sx >= padX && sx < padX + g.w && sy >= padY && sy < padY + g.h; }

// ---- NOTES ----
std::vector<Ui::NoteLine> Ui::noteLines(const UiMod& u) const {   // word-wrapped to the box (a word too long for a line is cut)
  std::vector<NoteLine> L; const int cpl = std::max(1, (geom(u).w - 6 - 4) / 4); const std::string& t = u.text; size_t i = 0;
  while (true) { size_t e = t.find('\n', i); if (e == std::string::npos) e = t.size(); size_t a = i;
    do { size_t n = e - a; if ((int)n > cpl) { size_t cut = a + cpl; size_t sp = t.rfind(' ', cut); if (sp != std::string::npos && sp > a) cut = sp + 1; n = cut - a; }
      L.push_back({a, n}); a += n; } while (a < e);
    if (e == t.size()) break; i = e + 1; if (i == t.size()) { L.push_back({i, 0}); break; } }
  if (L.empty()) L.push_back({0, 0}); return L; }
static bool wordCh(char c) { return std::isalnum((unsigned char)c) || c == '_' || c == '\'' || c == '#'; }
std::string Ui::noteText() const { const UiMod* u = byId(noteEdit); if (!u) return std::string(); const size_t a = std::min(noteCur, noteAnc), b = std::min(u->text.size(), std::max(noteCur, noteAnc)); return a < b ? u->text.substr(a, b - a) : std::string(); }
void Ui::noteRecord(int kind) {   // kind 1: typing (joins up until a space or a pause in kind); 2 deleting; 3 anything else
  UiMod* u = byId(noteEdit); if (!u) return;
  if (kind == noteLastKind && kind != 3 && !noteUndos.empty()) return; noteLastKind = kind;
  noteUndos.push_back({u->text, noteCur}); if (noteUndos.size() > 200) noteUndos.erase(noteUndos.begin()); noteRedos.clear(); }
void Ui::noteUndo(bool redo) {
  UiMod* u = byId(noteEdit); if (!u) return; auto& from = redo ? noteRedos : noteUndos; auto& to = redo ? noteUndos : noteRedos;
  if (from.empty()) { status(redo ? "NOTHING TO REDO IN THIS NOTE" : "NOTHING TO UNDO IN THIS NOTE", 1.5f); return; }
  to.push_back({u->text, noteCur}); u->text = from.back().text; noteCur = noteAnc = std::min(from.back().cur, u->text.size()); from.pop_back(); noteLastKind = 0; noteFollow = true; noteChanged(); }
void Ui::noteBegin(int id, size_t pos) { if (noteEdit != id && noteWas != id) { noteUndos.clear(); noteRedos.clear(); noteLastKind = 0; } noteEdit = id; noteCur = noteAnc = pos; noteFollow = true; }
void Ui::notePaste(const std::string& in) {
  UiMod* u = byId(noteEdit); if (!u || in.empty()) return; std::string t; for (char ch : in) if (ch == '\n' || ((unsigned char)ch >= 32 && (unsigned char)ch < 127)) t += ch; else if (ch == '\t') t += "  ";
  if (t.empty()) return; noteRecord(t.size() == 1 && t[0] != ' ' && t[0] != '\n' && noteCur == noteAnc ? 1 : 3);
  noteCur = std::min(noteCur, u->text.size()); noteAnc = std::min(noteAnc, u->text.size());
  const size_t a = std::min(noteCur, noteAnc), b = std::max(noteCur, noteAnc); u->text.replace(a, b - a, t); noteCur = noteAnc = a + t.size(); noteFollow = true; noteChanged(); }
void Ui::noteCut() { UiMod* u = byId(noteEdit); if (!u || noteCur == noteAnc) return; noteRecord(3); const size_t a = std::min(noteCur, noteAnc), b = std::min(u->text.size(), std::max(noteCur, noteAnc)); u->text.erase(a, b - a); noteCur = noteAnc = a; noteFollow = true; noteChanged(); }
void Ui::noteSelectAll() { if (UiMod* u = byId(noteEdit)) { noteAnc = 0; noteCur = u->text.size(); } }
void Ui::noteKey(int k, int mods) {
  UiMod* u = byId(noteEdit); if (!u || k == 27) { noteEdit = 0; return; } std::string& t = u->text; noteCur = std::min(noteCur, t.size()); noteAnc = std::min(noteAnc, t.size());
  const bool shift = mods & NK_SHIFT, word = mods & NK_WORD, line = mods & NK_LINE, sel = noteCur != noteAnc; noteFollow = true;
  const size_t a = std::min(noteCur, noteAnc), b = std::max(noteCur, noteAnc);
  auto wordLeft = [&](size_t p) { while (p && !wordCh(t[p - 1])) p--; while (p && wordCh(t[p - 1])) p--; return p; };
  auto wordRight = [&](size_t p) { while (p < t.size() && !wordCh(t[p])) p++; while (p < t.size() && wordCh(t[p])) p++; return p; };
  if (k == 5 || k == 6) {   // backspace, delete: the selection; else a character, a word (Alt) or to the line's start (Cmd)
    if (sel) { noteRecord(2); t.erase(a, b - a); noteCur = noteAnc = a; noteChanged(); return; }
    size_t from = noteCur, to = noteCur;
    if (k == 5) { if (!noteCur) return; from = word ? wordLeft(noteCur) : noteCur - 1;
      if (line) { const auto L = noteLines(*u); for (auto& l : L) if (noteCur >= l.start && noteCur <= l.start + l.len) from = l.start; } }
    else { if (noteCur >= t.size()) return; to = word ? wordRight(noteCur) : noteCur + 1; }
    noteRecord(word || line ? 3 : 2); t.erase(from, to - from); noteCur = noteAnc = from; noteChanged(); return; }
  if (k == 7) { notePaste("\n"); return; }
  // moving: with Shift the selection follows; without, a selection collapses to the side moved towards
  size_t p = noteCur;
  if (!shift && sel && (k == 3 || k == 4) && !word && !line) { noteCur = noteAnc = (k == 3 ? a : b); return; }
  const auto L = noteLines(*u); int li = 0; for (size_t i = 0; i < L.size(); i++) if (p >= L[i].start && p <= L[i].start + L[i].len) { li = (int)i; if (p < L[i].start + L[i].len) break; }
  const size_t col = p - L[li].start;
  if (k == 3) p = line ? L[li].start : word ? wordLeft(p) : (p ? p - 1 : 0);
  else if (k == 4) p = line ? L[li].start + L[li].len : word ? wordRight(p) : std::min(t.size(), p + 1);
  else if (k == 8) p = L[li].start; else if (k == 9) p = L[li].start + L[li].len;
  else if (k == 1) p = line ? 0 : li > 0 ? L[li - 1].start + std::min(col, L[li - 1].len) : 0;
  else if (k == 2) p = line ? t.size() : li + 1 < (int)L.size() ? L[li + 1].start + std::min(col, L[li + 1].len) : t.size();
  noteCur = p; if (!shift) noteAnc = p; noteLastKind = 0; }
size_t Ui::notePosAt(const UiMod& u, int lx, int ly, int vy) const {
  const auto L = noteLines(u); if (L.empty()) return 0; const int row = std::max(0, std::min((int)L.size() - 1, (int)u.noteScroll + std::max(0, ly - vy) / 8));
  if (ly - vy < 0 && (int)u.noteScroll == 0) return 0;
  const NoteLine& nl = L[row]; return nl.start + (size_t)std::max(0, std::min((int)nl.len, (lx - 5 + 2) / 4)); }
void Ui::notePress(UiMod* u, int id, int lx, int ly, int vy) {
  const size_t pos = notePosAt(*u, lx, ly, vy); const bool again = noteWas == id && noteClickId == id && blink - noteClickT < 0.4f && (pos > noteClickPos ? pos - noteClickPos : noteClickPos - pos) <= 1;
  noteBegin(id, pos); noteClickId = id; noteClickPos = pos; noteClickT = blink;
  if (again) { const std::string& t = u->text; size_t a = pos, b = pos; while (a && wordCh(t[a - 1])) a--; while (b < t.size() && wordCh(t[b])) b++; noteAnc = a; noteCur = b; noteClickT = -9; return; }   // a double click: the word
  drag.kind = D_NOTESEL; drag.m = u; drag.vy0 = vy; }
bool Ui::noteWheel(float sx, float sy, float dy) {
  auto scroll = [&](UiMod* u) { const int rows = std::max(1, geom(*u).vh / 8), n = (int)noteLines(*u).size(); u->noteScroll = std::max(0.f, std::min((float)std::max(0, n - rows), u->noteScroll - dy * 2)); if (noteEdit == u->m->id) noteFollow = false; return true; };
  if (padAt(sx, sy)) return scroll(pad.get());
  sx *= pz; sy *= pz;   // (the patch: in its canvas's pixels)
  for (auto& u : mods) if (u->m->def->type == "notes") { const Geom g = geom(*u); const float x = (float)(u->x - viewX), y = (float)(u->y - viewY);
    if (sx >= x && sx < x + g.w && sy >= y + g.vy && sy < y + g.vy + g.vh) return scroll(u.get()); }
  for (auto& u : mods) if (u->m->def->type == "tracker") { const Geom g = geom(*u); const float x = (float)(u->x - viewX), y = (float)(u->y - viewY);   // TRACKER: the wheel over its steps scrolls them
    if (sx >= x && sx < x + g.w && sy >= y + g.vy + trHead(u->m) && sy < y + g.vy + trHead(u->m) + trRows(u->m) * 6 + 2) { u->hold = 6; u->scroll -= dy * 2; trClamp(*u); return true; } }
  return false; }

// a name for a session, from two lists of quiet words (SAVE AS: the dice gives another)
std::string Ui::randomName() {
  /* describing words: nature, weather, colour, materials, machines, space, the city, moods, time, the odd strange one */
  static const char* A[] = {"SLOW", "PALE", "QUIET", "AMBER", "MOSS", "SALT", "HOLLOW", "DRIFTING", "SOFT", "DISTANT", "SILVER", "MISTY", "LOW", "WARM", "FADED", "STILL", "VELVET",
    "COPPER", "GLASS", "WINTER", "EVENING", "NORTHERN", "SLEEPY", "GENTLE", "DUSK", "OCHRE", "INDIGO", "LICHEN", "FERN", "TIDAL", "PAPER", "WOOLLEN", "CEDAR", "HAZY", "LATE",
    "NEON", "CHROME", "ELECTRIC", "MAGNETIC", "ORBITAL", "LUNAR", "SOLAR", "POLAR", "BINARY", "ANALOGUE", "DIGITAL", "STATIC", "BROKEN", "BORROWED", "FORGOTTEN", "SECRET",
    "INVISIBLE", "UPSIDE DOWN", "SIDEWAYS", "ENDLESS", "TINY", "ENORMOUS", "CURIOUS", "LAZY", "RESTLESS", "HUMMING", "WHISPERING", "SPINNING", "FLOATING", "FALLING", "RISING",
    "SUNDAY", "MIDNIGHT", "MORNING", "SUMMER", "AUTUMN", "SPRING", "OCTOBER", "APRIL", "TUESDAY", "YESTERDAY", "TOMORROW", "ANCIENT", "FUTURE", "RETRO", "VINTAGE",
    "CRYSTAL", "MARBLE", "CONCRETE", "PLASTIC", "RUBBER", "IRON", "CARBON", "COBALT", "VIOLET", "CRIMSON", "TEAL", "LEMON", "CORAL", "JADE", "ULTRAVIOLET", "INFRARED",
    "SUGAR", "HONEY", "PEPPER", "MINT", "CITRUS", "SMOKY", "FIZZY", "FROZEN", "MELTING", "BURNING", "WET", "DUSTY", "ELASTIC", "WOBBLY", "GLITCHY", "FUZZY", "CRACKLING",
    "URBAN", "SUBURBAN", "COASTAL", "ALPINE", "TROPICAL", "DESERT", "ARCTIC", "UNDERGROUND", "OVERHEAD", "ELSEWHERE", "PARALLEL", "MIRRORED", "HALF", "SECOND", "LAST", "LOST",
    "LONELY", "HAPPY", "WISTFUL", "DREAMY", "STRANGE", "COSMIC", "TELEPHONE", "RADIO", "CASSETTE", "PIXEL", "VECTOR", "ROBOT", "CLOCKWORK", "PAPERBACK", "MOTORWAY"};
  /* things and places */
  static const char* B[] = {"HARBOUR", "LANTERN", "MEADOW", "TIDE", "ORCHARD", "RIVER", "MOTH", "CHAPEL", "HILLS", "RAIN", "GARDEN", "FIELD", "LIGHT", "SHORE", "CLOUD", "FOREST",
    "WIRE", "BELLS", "ROOM", "WINDOW", "STATION", "ISLAND", "COAST", "SIGNAL", "DUNES", "VALLEY", "HEATH", "EMBERS", "ATLAS", "LAKE", "HORIZON", "PATH", "HAZE", "STARS", "PIER",
    "SATELLITE", "NEBULA", "COMET", "ORBIT", "PLANET", "MOON", "ECLIPSE", "GALAXY", "ROCKET", "ASTRONAUT", "TELESCOPE", "MACHINE", "ENGINE", "CIRCUIT", "TRANSISTOR", "TAPE",
    "RECORD", "JUKEBOX", "ARCADE", "TERMINAL", "ESCALATOR", "LIFT", "SUBWAY", "TRAMLINE", "ROOFTOP", "CAR PARK", "LAUNDERETTE", "DINER", "MOTEL", "LIBRARY", "MUSEUM",
    "AQUARIUM", "GREENHOUSE", "LIGHTHOUSE", "OBSERVATORY", "BALLROOM", "CORRIDOR", "STAIRWELL", "BASEMENT", "ATTIC", "KITCHEN", "BATHTUB", "TEACUP", "SPOON", "UMBRELLA",
    "BICYCLE", "KITE", "BALLOON", "ZEPPELIN", "SUBMARINE", "FERRY", "CARAVAN", "TRAIN", "POSTCARD", "LETTER", "PHOTOGRAPH", "MAP", "COMPASS", "ALARM", "CLOCK", "MIRROR",
    "WHALE", "OCTOPUS", "JELLYFISH", "HERON", "OWL", "FOX", "HARE", "CROW", "BEETLE", "SNAIL", "GOLDFISH", "PENGUIN", "CAMEL", "TORTOISE", "BEE", "SPARROW", "WOLF",
    "GLACIER", "VOLCANO", "CANYON", "CAVE", "REEF", "LAGOON", "WATERFALL", "FOG", "THUNDER", "LIGHTNING", "SNOWFALL", "MONSOON", "AURORA", "PRISM", "CRYSTALS", "MAGNET",
    "DREAM", "MEMORY", "PUZZLE", "RIDDLE", "ECHO", "WHISPER", "LULLABY", "PARADE", "CARNIVAL", "PICNIC", "HOLIDAY", "WEEKEND", "AFTERNOON", "SUNRISE", "STATIC", "PULSE"};
  static unsigned seed = (unsigned)std::time(nullptr) ^ (unsigned)std::clock();
  auto pick = [&](unsigned n) { seed = seed * 1664525u + 1013904223u; return (seed >> 8) % n; };
  const unsigned nA = sizeof(A) / sizeof(*A), nB = sizeof(B) / sizeof(*B);
  for (int tries = 0; tries < 20; tries++) {
    const std::string a = A[pick(nA)], b = B[pick(nB)], b2 = B[pick(nB)];
    std::string s;
    switch (pick(9)) {                                   // mostly two words, sometimes another shape
      case 0: s = b + " OF " + b2; break;                  // LIGHTHOUSE OF FOG
      case 1: s = "THE " + a + " " + b; break;
      case 2: s = b + " " + std::to_string(1 + pick(99)); break;   // ORBIT 42
      default: s = a + " " + b; break;
    }
    if (s.size() <= 24 && a != b && b != b2) return s;    // the name box holds 24 letters
  }
  return std::string(A[0]) + " " + B[0];
}
void Ui::keyBackspace() { if (ask && !ask->text.empty()) ask->text.pop_back(); }
void Ui::keyEscape() { ask.reset(); }
void Ui::keyEnter() { if (!ask) return; auto a = std::move(ask); askChecked = a->check; std::string t = a->text; while (!t.empty() && t.back() == ' ') t.pop_back(); if (!t.empty() && a->done) a->done(t); }

// ---------------- input ----------------
bool Ui::hasQwerty() const { for (auto& u : mods) if (u->m->def->type == "qwerty" && !u->m->mute.load()) return true; return false; }
void Ui::qwertyPlay(int i) {
  if (i < 0 || i >= 36) return;
  for (auto& u : mods) if (u->m->def->type == "qwerty" && !u->m->mute.load()) {
    Event ev; ev.note = (float)(12 * ((int)std::lround(u->m->p[1].load()) + 1) + i); ev.vel = u->m->p[0].load(); if (ev.note > 127) continue;
    u->m->keyDown((int)ev.note, true); qwHeld[i].push_back({u->m->id, (int)ev.note}); eng->trigger(u->m->id, -1, ev); u->lit[i] = 0.2f; }
}
void Ui::qwertyUp(int i) { if (i < 0) { for (int k = 0; k < 36; k++) qwertyUp(k); return; } if (i >= 36) return; for (auto& h : qwHeld[i]) if (UiMod* u = byId(h.first)) u->m->keyDown(h.second, false); qwHeld[i].clear(); }
void Ui::keysPress(UiMod& u, int x, int y) {
  int kcw, kch; keysCell(u, kcw, kch); const int col = x / kcw, row = 3 - y / kch; if (col < 0 || col > 7 || row < 0 || row > 3) return;
  const int i = row * 8 + col, sc = scaleOf(u, *eng), n = (int)scales()[sc].steps.size(), rowStep = 8;
  Event ev; ev.note = midiOf(degOf((int)u.m->p[1].load(), row * rowStep + col, sc), keyOf(u, *eng), sc); ev.vel = u.m->p[0].load();
  eng->trigger(u.m->id, -1, ev); u.lit[i] = 0.25f;
}

// ---------------- SIXTEEN ----------------
static int sixP(const UiMod& u, const char* k) { return u.m->def->paramIndex(k); }
static float sixV(const UiMod& u, const char* k) { const int i = sixP(u, k); return i >= 0 ? u.m->p[i].load() : 0.f; }
int Ui::sixPageShown(const UiMod& u) const {
  const int chosen = std::max(0, std::min(3, (int)std::lround(sixV(u, "page")) - 1)); const int pos = (int)u.m->disp[0].load();
  return sixV(u, "follow") > 0.5f && u.sixHold <= 0 && pos >= 0 && !u.m->mute.load() ? std::min(3, pos / 16) : chosen; }
static const double SIX_LONG = 0.4;   // a push held this long (without turning) sets the step's accent
void Ui::sixSet(UiMod& u, int st, int what, float v) {
  if (st < 0 || st >= 64) return; Module* m = u.m; const int nsc = (int)scales()[scaleOf(u, *eng)].steps.size();
  if (m->seq[Module::si(st, 0)].load() < 0) m->seq[Module::si(st, 0)].store(0);   // (a step never touched: its note is the bottom one)
  if (what == 0) m->seq[Module::si(st, 0)].store((float)std::max(0, std::min(std::max(1, (int)std::lround(sixV(u, "range"))) * nsc, (int)std::lround(v))));   // up to RANGE octaves
  else if (what == 1) m->seq[Module::si(st, 0) + 1].store((float)std::max(0, std::min(16, (int)std::lround(v))));
  else if (what == 3) { m->seq[Module::si(st, 1) + 1].store(v > 0.5f ? 2.f : 0.8f); if (v > 0.5f) m->seq[Module::si(st, 1)].store(1.f); }   // ACCENT (a step accented is on)
  else m->seq[Module::si(st, 1)].store(v > 0.5f ? 1.f : -1.f); }
static float sixPart(const Module* m, int st, int col) { const float v = m->seq[Module::si(st, col)].load(); return v < 0 ? 100.f : std::min(100.f, std::round(v)); }   // a step's own velocity (2) or chance (3), in percent
static bool sixAcc(const Module* m, int st) { return m->seq[Module::si(st, 1) + 1].load() >= 1.5f; }
static std::string sixSay(const UiMod& u, int st, const Engine& eng, int sc, int root) {   // "STEP 5: D4, 2 STEPS LONG, ON"
  const Module* m = u.m; const int deg = std::max(0, (int)std::lround(m->seq[Module::si(st, 0)].load())); const int L = (int)std::lround(m->seq[Module::si(st, 0) + 1].load());
  const int note = (int)midiOf(degOf((int)sixV(u, "oct"), deg, sc), root, sc); (void)eng;
  return "STEP " + std::to_string(st + 1) + ": " + noteName(note) + ", " + (L >= 1 ? std::to_string(L) + (L == 1 ? " STEP LONG" : " STEPS LONG") : std::string("THE VOICE'S LENGTH")) + (m->seq[Module::si(st, 1)].load() >= 0.5f ? ", ON" : ", OFF") + (sixAcc(m, st) ? std::string(", ACCENT") : sixPart(m, st, 2) < 100 ? ", VELOCITY " + std::to_string((int)sixPart(m, st, 2)) + "%" : std::string()) + (sixPart(m, st, 3) < 100 ? ", CHANCE " + std::to_string((int)sixPart(m, st, 3)) + "%" : std::string())
    + (st >= (int)std::lround(sixV(u, "steps")) ? " (PAST STEPS: RAISE STEPS TO " + std::to_string(st + 1) + " OR MORE TO HEAR IT)" : ""); }
void Ui::drawSixteen(Canvas& c, UiMod& u, int x, int y, int w, float dt) {
  for (auto& l : u.lit) l = std::max(0.f, l - dt);   // each flash fades (it was never counted down, so a step that had played stayed lit)
  Module* m = u.m; const int sc = scaleOf(u, *eng), root = keyOf(u, *eng), oct = (int)sixV(u, "oct"), n = std::max(1, std::min(64, (int)std::lround(sixV(u, "steps"))));
  const int page = sixPageShown(u), pos = (int)m->disp[0].load(), cw = w / 4, ch = 12;
  const int played = (int)m->disp[1].load(); if (played != u.sixPlayed) { u.sixPlayed = played; const int k = (int)m->disp[2].load(); if (k >= 0 && k < 64) u.lit[k] = 0.15f; }
  for (int i = 0; i < 16; i++) { const int st = page * 16 + i, cx = x + (i % 4) * cw, cy = y + (i / 4) * ch;
    const bool on = m->seq[Module::si(st, 1)].load() >= 0.5f, lit = u.lit[st] > 0;
    const int deg = std::max(0, (int)std::lround(m->seq[Module::si(st, 0)].load())), L = (int)std::lround(m->seq[Module::si(st, 0) + 1].load());
    if (st >= n) {   // past STEPS: not played, but there to set up (an outline: orange when on)
      c.frame(cx, cy, cw - 1, ch - 1, on ? 24 : 21); const std::string t = noteName((int)midiOf(degOf(oct, deg, sc), root, sc)); c.text(t, cx + (cw - 1) / 2 - Canvas::tw(t) / 2, cy + 2, on ? 9 : 18);
      if (L >= 1) c.rect(cx + 2, cy + ch - 3, std::max(1, (cw - 5) * std::min(16, L) / 16), 1, 18);
      if (sixAcc(m, st)) c.rect(cx + 2, cy + 1, cw - 5, 1, 18); continue; }
    c.rect(cx, cy, cw - 1, ch - 1, lit ? 17 : on ? 24 : 21);   // playing: a flash in the cool colour (not another orange), on: pale orange, off: grey
    if (st == pos) c.frame(cx, cy, cw - 1, ch - 1, 17);   // where it is now (the same cool colour)
    const std::string t = noteName((int)midiOf(degOf(oct, deg, sc), root, sc)); c.text(t, cx + (cw - 1) / 2 - Canvas::tw(t) / 2, cy + 2, lit || on ? 15 : 9);   // an off step: its note on the quieter fill
    { const float vp = sixPart(m, st, 2), cp = sixPart(m, st, 3); const int k = lit || on ? 15 : 9, H = ch - 5;   // less than all its velocity: a bar up the right side, as high as it's loud; less than every time: dots up the left
      if (vp < 100 && !sixAcc(m, st)) { const int h = std::max(1, (int)std::lround(vp / 100 * H)); c.rect(cx + cw - 3, cy + 2 + H - h, 1, h, k); }
      if (cp < 100) { const int h = (int)std::lround(cp / 100 * H); for (int j = 0; j < std::max(1, h); j += 2) c.px(cx + 1, cy + 1 + H - j, k); } }
    if (L >= 1) c.rect(cx + 2, cy + ch - 3, std::max(1, (cw - 5) * std::min(16, L) / 16), 1, lit || on ? 15 : 9);   // its length: a bar along the bottom
    if (sixAcc(m, st)) c.rect(cx + 2, cy, cw - 5, 1, lit || on ? 15 : 9); if (st == m->cursor.load()) c.frame(cx - 1, cy - 1, cw + 1, ch + 1, 9); }   // ACCENT: a bar along the top (clear of the note)
  for (int k = 0; k < 4; k++) { const int px = x + k * cw + 2, py = y + 4 * ch + 1; const bool here = k == page, playing = pos >= 0 && pos / 16 == k;
    c.rect(px, py, cw - 5, 2, here ? 15 : 21); if (playing) c.rect(px + (cw - 5) / 2 - 1, py + 3, 3, 1, 17); }   // the pages: the one on show, and (below) the one playing
}
void Ui::sixPress(UiMod& u, int x, int y) {
  const int cw = (geom(u).w - 6) / 4, ch = 12; const int col = x / std::max(1, cw), row = y / ch; if (col < 0 || col > 3) return;
  if (row >= 4) { set(&u, "page", (float)(col + 1)); u.sixHold = 6; status("SIXTEEN  PAGE " + std::to_string(col + 1), 1); changed(); return; }   // a page mark: that page (FOLLOW waits a moment)
  const int st = sixPageShown(u) * 16 + row * 4 + col; if (st >= 64) return;
  u.m->cursor.store(st); drag.kind = D_SIX; drag.m = &u; drag.k = st; drag.moved = false; drag.held = shiftHeld; u.sixHold = 6;
  drag.n0 = shiftHeld ? u.m->seq[Module::si(st, 0) + 1].load() : std::max(0.f, u.m->seq[Module::si(st, 0)].load()); }
// LEARN 64 STEPS: turn the first knob (page 1, knob 1), then push it. Knob k of page p is then the first turn CC + 16p + k on the
// learned channel, or the first CC + k on channel + p (some controllers number their pages one way, some the other); pushes the same
bool Ui::sixteenMidi(int dev, unsigned char st, unsigned char d1, unsigned char d2) {
  const int ty = st & 0xF0, ch = st & 15;
  if (sixLearn) { UiMod* u = byId(sixLearn); if (!u) { sixLearn = 0; return false; } const bool kn = u->m->turns;
    if (sixStage == 0) { if (ty != 0xB0) return true; sixSeen.push_back({dev, st, d1, d2}); if (sixWait < 0 || sixSeen.size() < 4) sixWait = 0.6f; return true; }   // (it waits for a few clicks before deciding)
    const int tcc = (int)sixV(*u, "tcc");
    if ((ty == 0x90 && d2 > 0) || (ty == 0xB0 && d1 != tcc && d2 > 0)) { set(u, "pkind", ty == 0x90 ? 0.f : 1.f); set(u, "pnum", (float)d1);
      if (kn) { knobSet.pk = ty == 0x90 ? 0 : 1; knobSet.pn = d1; knobSetDirty = true; sixLearn = 0; status("KNOBS LEARNED, HERE AND IN EVERY SESSION: PATCH EACH ONE TO WHATEVER YOU LIKE. A PUSH PUTS IT BACK", 6); changed(); return true; }
      sixLearn = 0; status("SIXTEEN LEARNED: EACH KNOB TURNS ITS STEP'S NOTE, A PUSH SWITCHES IT ON OR OFF, PUSH AND TURN SETS ITS LENGTH, A LONG PUSH ITS ACCENT", 6); changed(); }
    return true; }
  if (ty != 0xB0 && ty != 0x90 && ty != 0x80) return false;
  bool used = false;
  for (auto& up : mods) { UiMod& u = *up; if (u.m->def->type != "sixteen") continue; const int mch = (int)sixV(u, "mch"), tcc = (int)sixV(u, "tcc"); if (mch < 0 || tcc < 0) continue;
    if (!u.dev.empty() && dev >= 0 && dev < (int)midiDevNames.size() && midiDevNames[dev] != u.dev && std::find(midiDevNames.begin(), midiDevNames.end(), u.dev) != midiDevNames.end()) continue;
    auto idxOf = [&](int base) { if (base < 0) return -1; if (ch == mch && d1 >= base && d1 < base + 64) return d1 - base; if (ch > mch && ch <= mch + 3 && d1 >= base && d1 < base + 16) return (ch - mch) * 16 + d1 - base; return -1; };
    const int pk = (int)sixV(u, "pkind"), pn = (int)sixV(u, "pnum");
    const bool pushMsg = (pk == 0 && (ty == 0x90 || ty == 0x80)) || (pk == 1 && ty == 0xB0 && idxOf(pn) >= 0 && (pn < tcc || pn >= tcc + 64 || ch != mch));
    if (pushMsg) { const int i = idxOf(pn); if (i < 0) continue; used = true; const bool down = ty == 0x90 ? d2 > 0 : ty == 0xB0 ? d2 > 63 : false;
      const double tNow = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
      if (down) { if (u.sixDown[i] == 1) sixSet(u, i, 2, u.m->seq[Module::si(i, 1)].load() < 0.5f ? 1.f : 0.f); u.sixDown[i] = 1; u.sixDownAt[i] = tNow; }   // (pressed again with no letting go between: that was a tap)
      else { if (u.sixDown[i] == 1) { if (tNow - u.sixDownAt[i] >= SIX_LONG) sixSet(u, i, 3, sixAcc(u.m, i) ? 0.f : 1.f); else sixSet(u, i, 2, u.m->seq[Module::si(i, 1)].load() < 0.5f ? 1.f : 0.f);   /* held a while without turning: its accent */ status(sixSay(u, i, *eng, scaleOf(u, *eng), keyOf(u, *eng)), 1.5f); midiQuiet = 0.6f; } u.sixDown[i] = 0; }   // let go without turning: on, or off
      if (sixV(u, "page") != (float)(i / 16 + 1)) set(&u, "page", (float)(i / 16 + 1)); u.sixHold = 6; continue; }
    if (ty != 0xB0) continue; const int i = idxOf(tcc); if (i < 0) continue; used = true;
    const int mode = (int)sixV(u, "tmode"); const bool rel = mode >= 1 && mode <= 3; const int nsc = (int)scales()[scaleOf(u, *eng)].steps.size();
    const bool len = u.sixDown[i] != 0; if (len) u.sixDown[i] = 2;   // pushed and turning: its length
    if (rel) { int dl = mode == 1 ? d2 - 64 : mode == 2 ? (d2 < 64 ? d2 : d2 - 128) : (d2 < 64 ? d2 : -(d2 - 64)); dl = std::max(-2, std::min(2, dl));
      if (len) sixSet(u, i, 1, u.m->seq[Module::si(i, 0) + 1].load() + dl); else sixSet(u, i, 0, std::max(0.f, u.m->seq[Module::si(i, 0)].load()) + dl); }
    else {   // a knob sending positions: how far it moved (about 3 a step), not where it is, so nothing jumps to the knob's own place
      u.sixAddr[i] = (ch << 8 | d1) + 1; u.sixBack = 0.35f; if (u.sixTold[i]) { if (std::abs(d2 - (u.sixTold[i] - 1)) > 12) u.sixLast[i] = u.sixOld[i]; u.sixTold[i] = 0; }   // (told where to be, but it's somewhere else: it doesn't listen, so carry on from where it was)
      if (!u.sixKnown[i]) { u.sixKnown[i] = true; u.sixLast[i] = d2; u.sixAcc[i] = 0; }
      else {   // ...but never so far that the knob runs out before the notes do (at 127 already, say, when RANGE goes up): then it's what's left of one over what's left of the other
        const float at = std::max(0.f, u.m->seq[Module::si(i, 0) + (len ? 1 : 0)].load()) + u.sixAcc[i], top = len ? 16.f : (float)(std::max(1, (int)std::lround(sixV(u, "range"))) * nsc), mv = (float)(d2 - u.sixLast[i]);
        const float rate = std::max(1 / 3.f, mv > 0 ? std::max(0.f, top - at) / std::max(1, 127 - u.sixLast[i]) : std::max(0.f, at) / std::max(1, u.sixLast[i]));
        u.sixAcc[i] += mv * rate; u.sixLast[i] = d2; int dl = 0; while (u.sixAcc[i] >= 0.999f) { dl++; u.sixAcc[i] -= 1; } while (u.sixAcc[i] <= -0.999f) { dl--; u.sixAcc[i] += 1; }
        if (dl) { if (len) sixSet(u, i, 1, u.m->seq[Module::si(i, 0) + 1].load() + dl); else sixSet(u, i, 0, std::max(0.f, u.m->seq[Module::si(i, 0)].load()) + dl); } } }
    if (sixV(u, "page") != (float)(i / 16 + 1)) set(&u, "page", (float)(i / 16 + 1)); u.sixHold = 6;   // the page it's on comes up
    status(sixSay(u, i, *eng, scaleOf(u, *eng), keyOf(u, *eng)), 1.5f); midiQuiet = 0.6f; }
  return used; }
// ---- KNOBS ----
std::vector<int> Ui::knobCables(const UiMod& u, int i) const { std::vector<int> v; for (size_t k = 0; k < cables.size(); k++) if (cables[k].turns && cables[k].from == u.m->id && cables[k].fromPort == i) v.push_back((int)k); return v; }
int Ui::knobAt(const UiMod& u, int lx, int ly) const { const int x = lx - 3, y = ly - geom(u).vy; if (x < 0 || y < 0 || x >= 4 * KNOB_W || y >= 4 * KNOB_H) return -1; return y / KNOB_H * 4 + x / KNOB_W; }
std::string Ui::knobName(const UiMod& u, int i) const { std::string s; for (int q : knobCables(u, i)) for (auto& t : mods) if (t->m->id == cables[(size_t)q].to) s += (s.empty() ? "" : ", ") + t->m->def->name + " " + statusLabel(*t, t->m->def->params[(size_t)cables[(size_t)q].toParam]); return s; }
void Ui::knobSync(UiMod& u) {   // each setting it's patched to has a home: where it was as the cable went in
  std::set<std::pair<int, int>> now; for (auto& cb : cables) if (cb.turns && cb.from == u.m->id) if (UiMod* t = byId(cb.to)) { const std::pair<int, int> k{cb.to, cb.toParam}; now.insert(k); if (!u.homes.count(k)) u.homes[k].v = t->m->p[cb.toParam].load(); }
  for (auto it = u.homes.begin(); it != u.homes.end();) if (now.count(it->first)) ++it; else it = u.homes.erase(it); }
void Ui::knobPut(UiMod& t, int k, float n) { MidiMap m; m.mod = t.m->id; m.key = t.m->def->params[(size_t)k].key; m.engaged = true; mapApply(m, clampf(n, 0, 1), 0, -1); }   // (as a mapped knob would: the same steps, names and messages)
void Ui::knobHome(UiMod& u, int i) { knobSync(u); std::string what; for (int q : knobCables(u, i)) { const int k = cables[(size_t)q].toParam; UiMod* t = byId(cables[(size_t)q].to); if (!t) continue; auto& h = u.homes[{t->m->id, k}]; h.acc = 0; knobPut(*t, k, t->m->def->params[(size_t)k].toNorm(h.v)); t->m->p[k].store(h.v); what = knobName(u, i); }
  if (!what.empty()) { u.lit[i] = 0.8f; midiQuiet = 0.5f; status("KNOB " + std::to_string(i + 1) + " BACK WHERE IT WAS: " + what, 2); } }
void Ui::knobTurn(UiMod& u, int i, int clicks, float from, float to) {
  knobSync(u); const auto cs = knobCables(u, i); if (cs.empty()) return; u.lit[i] = 0.8f;
  for (int q : cs) { UiMod* t = byId(cables[(size_t)q].to); if (!t) continue; const int k = cables[(size_t)q].toParam; const ParamDef& d = t->m->def->params[(size_t)k]; auto& h = u.homes[{t->m->id, k}];
    if (clicks) {   // so many clicks: as MIDI LEARN has it. A setting with few steps takes two or more clicks a step, so it doesn't fly past
      const float steps = d.step > 0 ? std::fabs(d.max - d.min) / d.step : 999; const int per = picks(*t, k) ? 1 : steps <= 12 ? 3 : steps <= 32 ? 2 : 1; h.acc += clicks; const int n = (int)(h.acc / per); if (!n) continue; h.acc -= (float)(n * per); MidiMap m; m.mod = t->m->id; m.key = d.key; mapApply(m, -1, n, -1); continue; }
    const float at = clampf(clampf(d.toNorm(t->m->p[k].load()), 0, 1) + h.acc, 0, 1), mv = to - from, want = clampf(mv > 0 ? at + (1 - at) * std::min(1.f, mv / std::max(1e-4f, 1 - from)) : at + at * std::max(-1.f, mv / std::max(1e-4f, from)), 0, 1);   // what's left of the knob covers what's left of the setting
    knobPut(*t, k, want); h.acc = want - clampf(d.toNorm(t->m->p[k].load()), 0, 1); }
  if (cs.size() > 1) status("KNOB " + std::to_string(i + 1) + ": " + knobName(u, i), 1.2f); }
bool Ui::knobTaken(int addr) const { for (auto& up : mods) if (up->m->turns && !up->m->mute.load()) { const int base = ((int)std::lround(sixV(*up, "group")) - 1) * 16; for (int i = 0; i < 16; i++) { const int n = base + i, a = kAddr[n] ? kAddr[n] : knobSet.cc >= 0 && n < 16 ? (knobSet.ch << 8 | (knobSet.cc + n)) + 1 : 0; if (a && a == addr && !knobCables(*up, i).empty()) return true; } } return false; }
bool Ui::knobsMidi(int dev, unsigned char st, unsigned char d1, unsigned char d2) {
  const KnobSet& K = knobSet; const int ty = st & 0xF0, ch = st & 15; if (K.cc < 0 || K.ch < 0 || (ty != 0xB0 && ty != 0x90 && ty != 0x80)) return false;
  if (!K.dev.empty() && dev >= 0 && dev < (int)midiDevNames.size() && midiDevNames[dev] != K.dev && std::find(midiDevNames.begin(), midiDevNames.end(), K.dev) != midiDevNames.end()) return false;
  auto idxOf = [&](int base) { if (base < 0) return -1; if (ch == K.ch && d1 >= base && d1 < base + 64) return d1 - base; if (ch > K.ch && ch <= K.ch + 3 && d1 >= base && d1 < base + 16) return (ch - K.ch) * 16 + d1 - base; return -1; };
  const bool push = (K.pk == 0 && ty != 0xB0) || (K.pk == 1 && ty == 0xB0 && idxOf(K.pn) >= 0 && (K.pn < K.cc || K.pn >= K.cc + 64 || ch != K.ch)); const int n = push ? idxOf(K.pn) : ty == 0xB0 ? idxOf(K.cc) : -1; if (n < 0) return false;
  int from = -1; if (!push) { if (K.mode == 0 || K.mode == 4) { kAddr[n] = (ch << 8 | d1) + 1; kBack = 0.35f; if (kTold[n]) { if (std::abs(d2 - (kTold[n] - 1)) > 12) kLast[n] = kOld[n]; kTold[n] = 0; } from = kKnown[n] ? kLast[n] : (int)d2; kKnown[n] = true; kLast[n] = d2; } }   // (told where to be, but it's somewhere else: it didn't listen)
  bool used = false; for (auto& up : mods) { UiMod& u = *up; if (!u.m->turns || u.m->mute.load() || (int)std::lround(sixV(u, "group")) - 1 != n / 16) continue; const int i = n % 16; if (knobCables(u, i).empty()) continue; used = true;
    if (push) { if (ty == 0x90 ? d2 > 0 : ty == 0xB0 && d2 > 63) knobHome(u, i); continue; }   // a push: back to where it was
    if (from >= 0) { if (from != d2) knobTurn(u, i, 0, from / 127.f, d2 / 127.f); } else { const int dl = K.mode == 1 ? d2 - 64 : K.mode == 2 ? (d2 < 64 ? d2 : d2 - 128) : (d2 < 64 ? d2 : -(d2 - 64)); if (dl) knobTurn(u, i, dl, 0, 0); } midiQuiet = 0.5f; }
  return used; }
void Ui::drawKnobs(Canvas& c, UiMod& u, int x, int y, int w, float dt) {
  (void)w; for (int i = 0; i < 16; i++) { const int cx = x + (i % 4) * KNOB_W, cy = y + (i / 4) * KNOB_H; u.lit[i] = std::max(0.f, u.lit[i] - dt); const auto cs = knobCables(u, i); UiMod* t = cs.empty() ? nullptr : byId(cables[(size_t)cs[0]].to); const bool on = t != nullptr; c.rect(cx, cy, KNOB_W - 1, KNOB_H - 1, 21);
    const float v = on ? clampf(t->m->def->params[(size_t)cables[(size_t)cs[0]].toParam].toNorm(t->m->p[cables[(size_t)cs[0]].toParam].load()), 0, 1) : 0; const int ox = cx + 8, oy = cy + 7;
    for (int a = 0; a <= 40; a++) { const double th = (225 - 270.0 * a / 40) * 3.14159265 / 180; c.px(ox + (int)std::lround(std::cos(th) * 5), oy - (int)std::lround(std::sin(th) * 5), on && a <= v * 40 ? 4 : 18); }
    if (on) { const double th = (225 - 270.0 * v) * 3.14159265 / 180; for (int k = 1; k < 4; k++) c.px(ox + (int)std::lround(std::cos(th) * k), oy - (int)std::lround(std::sin(th) * k), 4); }
    drawJack(c, outJackX(u, i) - viewX, u.y + outJackY(u, i) - viewY, PType::Mod, on, false);
    std::string n = !on ? std::to_string(i + 1) : cs.size() > 1 ? "X" + std::to_string(cs.size()) : statusLabel(*t, t->m->def->params[(size_t)cables[(size_t)cs[0]].toParam]); if (n.size() > 7) n = n.substr(0, 7); while (n.size() > 1 && n.back() == ' ') n.pop_back(); c.text(n, cx + 2, cy + KNOB_H - 7, 9);
    if (u.lit[i] > 0) c.frame(cx - 1, cy - 1, KNOB_W + 1, KNOB_H + 1, 4); } }
void Ui::startSixLearn(UiMod* u) { sixLearn = u->m->id; sixStage = 0; sixWait = -1; sixLearnT = 15; sixSeen.clear();
  status(u->m->turns ? "LEARN KNOBS: TURN THE FIRST KNOB A LITTLE (ESCAPE: CANCEL)" : "LEARN 64 STEPS: TURN THE FIRST KNOB OF PAGE 1 A LITTLE (ESCAPE: CANCEL)", 15); }

void Ui::setBpm(float v) { const float b = roundBpm(clampf(v, 20, 240)); eng->tempo.bpm.store(b); status("SHARED TEMPO " + bpmText(b) + " BPM", 1.5f); changed(); }   // in tenths
bool Ui::tempoDown(float sx, float sy) {   // true if the tap was inside the panel
  const int x = tp.x, y = tp.y; if (sx < x || sx >= x + TPW || sy < y || sy >= y + TPH) return false;
  const float bpm = eng->tempo.bpm.load();
  if (sy >= y + 10 && sy < y + 19) {
    const float st = shiftHeld ? 1.f : 0.1f; if (sx < x + 15) setBpm(bpm - st); else if (sx >= x + TPW - 15) setBpm(bpm + st);   // - and +: a tenth of a BPM (with Shift: a whole one)
    else { drag.kind = D_TEMPO; pointerMove(sx, sy); }
  } else if (sy >= y + 20 && sy < y + 29) {
    if (sx >= x + 4 && sx < x + 25) { taps.erase(std::remove_if(taps.begin(), taps.end(), [&](float t) { return blink - t > 3; }), taps.end()); taps.push_back(blink);
      if (taps.size() > 1) setBpm(60.f / ((taps.back() - taps.front()) / (taps.size() - 1))); else status("KEEP TAPPING", 1.5f); }
    else if (sx >= x + 29 && sx < x + 46) setBpm(bpm - 10); else if (sx >= x + 50 && sx < x + 67) setBpm(bpm + 10);
  }
  return true;
}

void Ui::contextAt(float sx, float sy) {
  if (!ask && !br.open && !ed.open && sy < TOP && barRow(sy) == blendRow && blendBarX1 > blendBarX0 && sx >= blendBarX0 - 3 && sx <= blendBarX1 + 3) {   // the blend's bar
    dd.reset(); menuOpen = false; Dropdown q; q.items = {"MIDI LEARN: BLEND"}; bool has = false; for (auto& m : midiMaps) if (m.gType == "#app" && m.key == "#blend") has = true;
    if (has) q.items.push_back("FORGET MIDI: BLEND"); q.x = (int)sx + 2; q.y = (int)sy + 4;
    q.pick = [this](int i) { if (i == 0) startLearnBlend(); else if (i == 1) { midiMaps.erase(std::remove_if(midiMaps.begin(), midiMaps.end(), [](const MidiMap& m) { return m.gType == "#app" && m.key == "#blend"; }), midiMaps.end());
      if (onGlobalMaps) onGlobalMaps(); status("MIDI: THE BLEND LET GO", 2); } }; openDropdown(q); return; }
  if (ask || br.open || ed.open || sy < TOP) return;
  if (padAt(sx, sy)) return;   // (the NOTEPAD: nothing to offer)
  const int wx = (int)(sx * pz) + viewX, wy = (int)(sy * pz) + viewY; int lx, ly; UiMod* u = hit(wx, wy, lx, ly); dd.reset(); menuOpen = false; lastPX = sx; lastPY = sy;
  { int part; if (UiMod* lu = lensAt(wx, wy, part)) { u = lu; lx = ly = 2; } }   // a LENS's frame: as its title
  if (!u) {   // empty space: paste what was copied here, or select everything
    Dropdown q; q.items = {"PASTE HERE", "SELECT ALL"}; if (!picked.empty()) q.items.push_back("SELECT NONE"); q.x = (int)sx + 2; q.y = (int)sy + 2;
    q.pick = [this](int i) { if (i == 0 && onPaste) onPaste(); else if (i == 1) pickAll(); else if (i == 2) { picked.clear(); status("NOTHING SELECTED", 1); } }; openDropdown(q); return; }
  lastTouched = u->m->id; const int id = u->m->id;
  // what it offers: MIDI LEARN for the row under the pointer (or, on the title or the foot, for M, B and S), FORGET MIDI if it has one, and DUPLICATE
  std::vector<std::pair<std::string, std::function<void()>>> it; const ModuleDef* d = u->m->def; const Geom g = geom(*u);
  std::vector<std::pair<std::string, std::string>> rows; const int pj = paramAt(u, ly);
  if (d->type == "scenes") { const int k = sceneAt(*u, lx, ly); if (k >= 0) { sceneMenu(*u, k, it); rows.push_back({"go" + std::to_string(k + 1), "SCENE " + std::to_string(k + 1)}); } }
  if (u->lens) it.push_back({"BRING FRAME HERE", [this, id] { if (UiMod* m = byId(id)) { lensHere(*m); changed(); } }});
  if (d->type == "mixer" && pj < 0 && ly >= g.vy + 16 && ly < g.vy + 35) { const int n = mixWide(*u) ? 8 : 4, k = (lx - 1) / std::max(1, (g.w - 2) / n);   // a mute box
    if (k >= 0 && k < n) { const bool so = ly >= g.vy + 25; rows.push_back({(so ? "o" : "m") + std::to_string(k + 1), std::to_string(k + 1) + (so ? " SOLO" : " MUTE")}); } }
  else if (pj >= 0) rows.push_back({d->params[pj].key, d->params[pj].label});

  else if (!d->fixed && (ly < HEAD || ly >= g.h - FOOT)) { const bool onOff = d->cat == Cat::Trig || d->cat == Cat::Mod; rows.push_back({"#mute", onOff ? "ON/OFF" : "MUTE"});
    if (bypassable(d) || d->notesPass()) rows.push_back({"#bypass", "BYPASS"}); if (d->cat == Cat::Voice) rows.push_back({"#solo", "SOLO"}); }
  for (auto& r : rows) { const std::string key = r.first, lab = r.second;
    it.push_back({"MIDI LEARN: " + lab, [this, id, key] { if (UiMod* m = byId(id)) startLearn(m, key); }});
    if (mapFor(*u, key)) it.push_back({"FORGET MIDI: " + lab, [this, id, key, lab] { if (UiMod* m = byId(id)) { forgetMap(*m, key); status("MIDI: " + lab + " LET GO", 2); } }}); }
  if (d->type == "knobs") if (const int i = knobAt(*u, lx, ly); i >= 0 && !knobCables(*u, i).empty()) { const std::string n = "KNOB " + std::to_string(i + 1);
    it.push_back({n + ": PUT IT BACK (A PUSH)", [this, id, i] { if (UiMod* m = byId(id)) { knobHome(*m, i); changed(); } }}); it.push_back({n + ": A PUSH COMES BACK TO HERE", [this, id, i] { if (UiMod* m = byId(id)) { for (int q : knobCables(*m, i)) if (UiMod* t = byId(cables[(size_t)q].to)) m->homes[{t->m->id, cables[(size_t)q].toParam}].v = t->m->p[cables[(size_t)q].toParam].load(); status("KNOB " + std::to_string(i + 1) + ": A PUSH COMES BACK TO HERE NOW", 2.5f); changed(); } }});
    it.push_back({n + ": UNPLUG", [this, id, i] { if (UiMod* m = byId(id)) { std::vector<UiCable> out; for (int q : knobCables(*m, i)) out.push_back(cables[(size_t)q]); for (auto& cb : out) unplug(cb); status("KNOB " + std::to_string(i + 1) + " UNPLUGGED (ITS SETTINGS STAY WHERE THEY ARE)", 2.5f); changed(); } }}); }
  if (d->type == "sixteen" && sixV(*u, "mch") >= 0) it.push_back({"FORGET ITS 64 STEPS' KNOBS", [this, id] { UiMod* m = byId(id); if (!m) return; for (const char* k : {"mch", "tcc", "pnum"}) set(m, k, -1); std::fill(m->sixAddr, m->sixAddr + 64, 0); std::fill(m->sixTold, m->sixTold + 64, 0); status("SIXTEEN: THOSE KNOBS ARE FREE FOR OTHER THINGS", 3); changed(); }});
  if (pj >= 0 && !d->params[pj].act && !recButton(d, d->params[pj]) && !isStepEdit(d->params[pj].key)) {   // back to where it starts out
    auto say = [this](UiMod& m, int k, float v) { const ParamDef& q = m.m->def->params[k]; return !q.opts.empty() ? q.opts[(size_t)std::max(0, std::min((int)q.opts.size() - 1, (int)std::lround(v)))] : valueText(m, k, v, eng->key.root.load()); };
    it.push_back({"BACK TO DEFAULT: " + say(*u, pj, defaultOf(*u, pj)), [this, id, pj, say] { UiMod* m = byId(id); if (!m) return; takeOwnTempo(m, pj, *eng); const float v0 = m->m->p[pj].load(), v = defaultOf(*m, pj); verbTypeSet(m, pj, v0, v); m->m->p[pj].store(v); m->valK = pj; m->valT = 1.2f;
      status(m->m->def->name + "  " + statusLabel(*m, m->m->def->params[pj]) + "  BACK TO " + say(*m, pj, v), 2); changed(); }}); }
  if (isPicked(id) && picked.size() > 1) {   // one of a selection: what can be done to them all
    const std::string n = std::to_string(picked.size());
    it.push_back({"DUPLICATE THE " + n + " SELECTED", [this] { if (onDuplicateMany) onDuplicateMany(picked); }});
    it.push_back({"COPY THE " + n + " SELECTED", [this] { if (onCopy) onCopy(picked); }});
    it.push_back({"SAVE THE " + n + " SELECTED AS A GROUP...", [this] { if (onSaveGroup) onSaveGroup(picked); }});
    { bool allHid = true; for (int pid : picked) if (UiMod* m = byId(pid)) if (!m->stageHide) allHid = false;
      it.push_back({(allHid ? "SHOW THE " : "HIDE THE ") + n + " SELECTED ON STAGE", [this, allHid] { for (int pid : picked) if (UiMod* m = byId(pid)) m->stageHide = !allHid; status(allHid ? "SHOWN IN THE STAGE WINDOW" : "HIDDEN IN THE STAGE WINDOW (STILL HERE)", 3); }}); }
    it.push_back({"DELETE THE " + n + " SELECTED...", [this] { deletePicked(); }}); }
  else if (!d->fixed) {
    if (canSend(*u)) it.push_back({"MOVE TO A MIXER", [this, id] { if (UiMod* m = byId(id)) sendToMixer(m); }});
    if (const auto S = sections(*u); !S.empty()) { bool anyOpen = false; for (auto& q : S) if (!q.folded) anyOpen = true; it.push_back({anyOpen ? "FOLD ITS SECTIONS" : "OPEN ITS SECTIONS", [this, id, anyOpen] { if (UiMod* m = byId(id)) { foldSections(m, anyOpen); changed(); } }}); }
    it.push_back({"DUPLICATE", [this, id] { if (UiMod* m = byId(id)) if (onDuplicate) onDuplicate(m); }});
    it.push_back({"COPY", [this, id] { if (onCopy) onCopy({id}); }});
    it.push_back({"SAVE AS A GROUP...", [this, id] { if (onSaveGroup) onSaveGroup({id}); }});
    it.push_back({u->stageHide ? "SHOW ON STAGE" : "HIDE ON STAGE", [this, id] { if (UiMod* m = byId(id)) { m->stageHide = !m->stageHide; status(m->stageHide ? m->m->def->name + " HIDDEN IN THE STAGE WINDOW (STILL HERE)" : m->m->def->name + " SHOWN IN THE STAGE WINDOW", 3); } }}); }
  if (it.empty()) return;
  Dropdown q; for (auto& e : it) q.items.push_back(e.first); q.x = (int)sx + 2; q.y = (int)sy + 2;
  q.pick = [it](int i) { if (i >= 0 && i < (int)it.size()) it[i].second(); }; openDropdown(q);
}
void Ui::addFromMenu(const std::string& type, int x, int y) { if (type == "#groups") { menuOpen = false; if (onGroups) onGroups(x, y + 8); return; }
  UiMod* u = add(type, viewX + (phone ? 12 : 120) + (int)(std::rand() % 40), viewY + pTop() + 20 + (int)(std::rand() % 30)); if (u) { const auto f = lastFolds.find(type); if (f != lastFolds.end()) u->secFold = f->second; } if (u && u->m->turns) { std::set<int> used; for (auto& o : mods) if (o.get() != u && o->m->turns) used.insert((int)std::lround(sixV(*o, "group"))); int g = 1; while (g < 4 && used.count(g)) g++; set(u, "group", (float)g); }   /* KNOBS: the next 16 */ if (u) status("ADDED " + u->m->def->name); changed(); }
void Ui::phoneAdd(int cat) {   // ADD on a phone: first which kind, then which module
  Dropdown q; q.x = 2; q.y = TOP + 1; std::vector<std::string> types;
  if (cat < 0) { q.items = {"ADD"}; q.title = 0; for (auto& m : MENU) q.items.push_back(m.first + "..."); if (onGroups) q.items.push_back("GROUPS..."); q.pick = [this](int i) { if (i >= 1 && i <= (int)MENU.size()) phoneAdd(i - 1); else if (i > (int)MENU.size()) addFromMenu("#groups", 2, TOP); }; openDropdown(q); return; }
  std::vector<const ModuleDef*> v; for (auto& t : MENU[(size_t)cat].second) if (const ModuleDef* d = findDef(t)) v.push_back(d); std::sort(v.begin(), v.end(), [](const ModuleDef* a, const ModuleDef* b) { return a->name < b->name; });
  q.items = {MENU[(size_t)cat].first}; q.title = 0; for (auto* d : v) { q.items.push_back(d->name); types.push_back(d->type); } q.pick = [this, types](int i) { if (i >= 1 && i <= (int)types.size()) addFromMenu(types[(size_t)i - 1], 2, TOP); }; openDropdown(q); }
int Ui::touchKind(float sx, float sy) {
  if (ask || br.open || ed.open || dd || menuOpen || tp.open || sy < TOP || padAt(sx, sy)) return 0; const int wx = (int)(sx * pz) + viewX, wy = (int)(sy * pz) + viewY; if (jackAt(wx, wy).u) return 0;
  int lx, ly; UiMod* u = hit(wx, wy, lx, ly); if (!u || u->fold) return 0; const Geom g = geom(*u); const ModuleDef* d = u->m->def;
  if (visOf(d) && ly >= g.vy && ly < g.vy + g.vh && (d->type == "keys" || d->type == "qwerty")) return 1;
  const int pj = paramAt(u, ly); if (pj >= 0 && d->params[(size_t)pj].opts.empty() && !d->params[(size_t)pj].act && ((lx >= minusX(*u, pj) - 2 && lx < minusX(*u, pj) + 5) || lx >= g.w - 8)) return 2;
  return 0; }
void Ui::pointerDown(float sx, float sy) {
  if (phoneNoteH > 0 && !ask && !br.open && !ed.open && !dd && !menuOpen && !tp.open && sy >= TOP + 3 && sy < TOP + phoneNoteH + 4) { if (onPhoneNote) onPhoneNote(); return; }
  stickyUsed = stickyShift == 1 && sy > TOP;   // (the top bar's SHIFT, for one touch: this one, unless it's on the top bar itself)
  hoverT = -1;   // a tap hides the note until the pointer moves on
  lastPX = sx; lastPY = sy;
  noteWas = noteEdit; noteEdit = 0;   // (NOTES: a press anywhere but in a note's text stops the typing; a press in one starts it again below)
  const float psx = sx * pz, psy = sy * pz;   // (the same place on the patch's canvas)
  const int wx = (int)psx + viewX, wy = (int)psy + viewY;
  { int lx0, ly0; if (sy >= TOP && !ask) if (UiMod* hu = hit(wx, wy, lx0, ly0)) lastTouched = hu->m->id; }
  drag = Drag(); drag.sx = sx; drag.sy = sy; drag.wx = wx; drag.wy = wy;
  if (ask) {   // OK / CANCEL in the name box
    const int cb = ask->check >= 0 ? 10 : 0, w = std::min(lastW - 10, 150), x = (lastW - w) / 2, y = TOP + 30;
    if (cb && sy >= y + 22 && sy <= y + 32 && sx >= x + 3 && sx <= x + 18 + Canvas::tw(ask->checkLabel)) { ask->check = ask->check > 0 ? 0 : 1; return; }   // the tick box
    if (sy >= y + 22 + cb && sy <= y + 32 + cb) { if (sx >= x + 3 && sx <= x + 16) keyEnter(); else if (sx >= x + 21 && sx <= x + 50) keyEscape(); else if (ask->dice && sx >= x + w - 54) ask->text = randomName(); }
    return;
  }
  if (selOn) { const int bw = Canvas::tw("UNPLUG") + 6; selOn = false; selT = 0.3f;   // the picked cable's UNPLUG button; any other tap just lets go of it
    if (psx >= ubx - 1 && psx < ubx + bw + 1 && psy >= uby - 1 && psy < uby + 10) { selOn = true; unplugSelected(); return; } }
  if (tp.open) { if (!tempoDown(sx, sy)) tp.open = false; return; }   // a tap away closes it
  if (br.open) { if (!browserDown(sx, sy)) closeBrowser(); return; }
  if (ed.open) {   // the editor stays open until CLOSE (or Escape); the bar's UNDO and REDO still work under it
    if (sy < TOP) for (auto& b : barHits) if ((b.label == "UNDO" || b.label == "REDO") && b.row == barRow(sy) && sx >= b.x0 - 2 && sx <= b.x1 + 2) { b.fn(); return; }
    editorDown(sx, sy); return; }
  if (dd) {   // a tap picks from the open list, or closes it
    auto d0 = std::move(dd); const int r = (int)std::floor((sy - d0->y - 1) / rowH()), col = (int)std::floor((sx - d0->x + 2) / std::max(1, d0->colW)), i = col * d0->rows + r;
    const bool hit = sx >= d0->x - 2 && sx < d0->x - 2 + d0->w && r >= 0 && r < d0->rows && i >= 0 && i < (int)d0->items.size() && i != d0->title && (d0->isHead(i) == false || i == d0->title2);
    if (!hit && sx >= d0->x - 2 && sx < d0->x - 2 + d0->w && r >= 0 && r < d0->rows && i >= 0 && i < (int)d0->items.size() && !d0->heads.empty() && d0->isHead(i) && i != d0->title2) { dd = std::move(d0); return; }   // a heading: nothing (the list stays)
    if (hit && d0->stay) { d0->cur = i; auto pk = d0->pick; dd = std::move(d0); if (pk) pk(i); return; }   // stays open: try another, tap away when done
    if (hit && d0->pick) d0->pick(i);
    return;
  }
  if (menuOpen) { for (auto& it : menuItems) if (sx >= it.x - 1 && sx < it.x + it.w && sy >= it.y - 1 && sy < it.y + 7) {
      addFromMenu(it.type, it.x, it.y); break; }
    menuOpen = false; return; }
  if (sy < TOP && barRow(sy) == blendRow && blendBarX1 > blendBarX0 && sx >= blendBarX0 - 3 && sx <= blendBarX1 + 3) {   // the blend's bar: drag it (the blend goes there, and waits)
    drag.kind = D_BLEND; if (onBlendSet) onBlendSet(clampf((sx - blendBarX0) / (float)(blendBarX1 - blendBarX0), 0, 1)); return; }
  if (phone && sy < TOP + 3) {   // (a finger covers more than a word: the nearest)
    const int row = barRow(sy); const BarHit* best = nullptr; float bd = 9; for (auto& b : barHits) if (b.row == row) { const float q = sx < b.x0 ? b.x0 - sx : sx > b.x1 ? sx - b.x1 : 0; if (q < bd) { bd = q; best = &b; } }
    if (best) { auto fn = best->fn; fn(); } return; }
  if (sy < TOP) { const int row = barRow(sy); for (auto& b : barHits) if (b.row == row && sx >= b.x0 - 2 && sx <= b.x1 + 2) { b.fn(); return; } return; }
  if (padAt(sx, sy)) { UiMod* p = padMod(); const Geom g = geom(*p); const int lx = (int)sx - padX, ly = (int)sy - padY;
    if (ly < HEAD) { if (lx >= g.w - 10) { padOpen = false; padDirty = true; return; } drag.kind = D_PADMOVE; drag.sx = sx; drag.sy = sy; drag.vx0 = padX; drag.vy0 = padY; return; }
    if (ly >= g.h - FOOT) { if (lx < 13) { p->fold = !p->fold; padDirty = true; } else if (lx >= g.w - 9 && !p->fold) { drag.kind = D_NOTESIZE; drag.m = p; drag.sx = sx; drag.sy = sy; drag.vx0 = p->noteW; drag.vy0 = p->noteH; } return; }
    if (p->fold) { p->fold = false; padDirty = true; }
    notePress(p, PAD_ID, lx, ly, g.vy); return; }
  // from here on: the patch, in its own canvas's pixels (and so are the drags it starts)
  sx = psx; sy = psy; drag.sx = sx; drag.sy = sy; drag.patch = true;
  // jacks: drag a cable out of an output. A plugged input or socket: tap to pick its cable (then UNPLUG), or drag the cable to another jack.
  // Nothing comes out by accident: a cable dropped anywhere else springs back to where it was
  { int part; if (UiMod* lu = viewOnly ? nullptr : lensAt(wx, wy, part)) { drag.kind = D_LENS; drag.m = lu; drag.k = part; drag.vx0 = wx; drag.vy0 = wy; const LensUi& L = *lu->lens; drag.ox = L.x; drag.oy = L.y; drag.lw = L.w; drag.lh = L.h; lastTouched = lu->m->id; return; } }   // a LENS's frame: its number moves it, its other corners size it
  const JackHit j = jackAt(wx, wy);
  if (j.u) {
    drag.kind = D_CABLE;
    if (j.out) { drag.from = j; return; }
    for (int k = (int)cables.size() - 1; k >= 0; k--) { const UiCable& cb = cables[k];
      const bool mine = j.param >= 0 ? (cb.type == PType::Mod && cb.to == j.u->m->id && cb.toParam == j.param) : (cb.type != PType::Mod && cb.to == j.u->m->id && cb.toPort == j.port);
      if (mine) { drag.kind = D_PULL; drag.grab = cb; return; } }
    drag.from = j; drag.rev = true; return;
  }
  int lx, ly; UiMod* u = hit(wx, wy, lx, ly);
  trFocus = u && u->m->def->type == "tracker" ? u->m->id : 0;   // the arrow keys work on a Tracker once you touch it
  if (shiftHeld && !u) { drag.kind = D_BOX; drag.vx0 = wx; drag.vy0 = wy; return; }   // Shift-drag on empty space: a box round the modules to select
  if (shiftHeld && u && ly < HEAD) { pickToggle(u->m->id); return; }                  // Shift-click a title: into the selection, or out of it
  // a cable under the pointer: tap to see it, pull it away to unplug it. Title bars and a module's own controls still win
  if (!u) {   // cables run behind modules, so only where you can see them
    bool onControl = false;
    if (u) { const Geom g0 = geom(*u); const ModuleDef* d0 = u->m->def;
      onControl = ((!d0->fixed || d0->type == "out") && ly >= g0.h - FOOT) || paramAt(u, ly) >= 0 || sectionAt(u, ly) >= 0 || (visOf(d0) && ly >= g0.vy && ly < g0.vy + g0.vh && (d0->type == "keys" || d0->type == "sixteen" || d0->type == "knobs" || d0->type == "xfade" || d0->type == "tracker" || d0->type == "sample" || (d0->type == "tombola" && ly < g0.vy + 7 && lx >= g0.w - 30))); }
    const int ci = onControl ? -1 : cableAt(wx, wy, u ? 2.5f : 4.f);
    if (ci >= 0) { drag.kind = D_GRAB; drag.grab = cables[ci]; drag.vx0 = wx; drag.vy0 = wy; return; }   // (where it was taken hold of: nearer which end)
  }
  if (!u) { drag.kind = D_PAN; drag.vx0 = viewX; drag.vy0 = viewY; return; }
  // bring it to the front
  for (size_t i = 0; i < mods.size(); i++) if (mods[i].get() == u) { auto p = std::move(mods[i]); mods.erase(mods.begin() + i); mods.push_back(std::move(p)); break; }
  const Geom g = geom(*u); const ModuleDef* d = u->m->def;
  if (ly < HEAD) {
    if (!d->fixed && (outInHead(*u) && !jacksIn ? lx >= g.w - 12 && lx < g.w - 4 : lx >= g.w - 8)) {   // delete, after asking (the x moves left of an OUT on the edge)
      Dropdown q; q.items = {"DELETE " + d->name + "?", "YES, DELETE", "NO, KEEP IT"}; q.title = 0; q.danger = 1; q.x = mX(u->x - viewX + g.w - 40); q.y = mX(u->y - viewY + HEAD);
      q.pick = [this, u](int i) { if (i == 1) { status("REMOVED " + u->m->def->name); removeGently(u); changed(); } }; openDropdown(q); return; }
    drag.kind = D_MOVE; drag.m = u; drag.ox = wx - u->x; drag.oy = wy - u->y;
    if (isPicked(u->m->id) && picked.size() > 1) { for (int id : picked) if (UiMod* p = byId(id)) drag.group.push_back({id, p->x, p->y}); }   // one of the selection: they all go
    else if (!picked.empty() && !isPicked(u->m->id)) picked.clear();   // another module: the selection lets go
    return; }
  if (d->type == "notes") {
    if (ly >= g.h - FOOT) { if (lx < 13) { u->fold = !u->fold; noteEdit = 0; changed(); return; }
      if (lx >= g.w - 9 && !u->fold && !viewOnly) { drag.kind = D_NOTESIZE; drag.m = u; drag.vx0 = u->noteW; drag.vy0 = u->noteH; return; } }
    else if (ly >= g.vy && ly < g.vy + g.vh && !viewOnly) {
      if (u->fold) { u->fold = false; changed(); }
      notePress(u, u->m->id, lx, ly, g.vy); lastTouched = u->m->id; return; }
  }
  if (d->type == "out" && ly >= g.h - FOOT) { if (lx >= g.w - 13 && lx < g.w - 2) { u->fold = !u->fold; changed(); return; } if (u->fold && lx >= 3 && lx < 20 && !viewOnly) { if (onAction) onAction(u, "rec"); return; } }
  if (!d->fixed && ly >= g.h - FOOT) {
    const bool onOff = d->cat == Cat::Trig || d->cat == Cat::Mod;
    if (onOff && lx >= 3 && lx < 18) { u->m->mute.store(!u->m->mute.load()); status(d->name + (u->m->mute.load() ? " OFF" : " ON")); changed(); return; }
    if (!onOff && lx >= 3 && lx < 12) { u->m->mute.store(!u->m->mute.load()); status(std::string(u->m->mute.load() ? "MUTED " : "UNMUTED ") + d->name); changed(); return; }
    if (d->notesPass() && lx >= 20 && lx < 29) { u->m->bypass.store(!u->m->bypass.load());
      status(u->m->bypass.load() ? "BYPASS " + d->name + ": THE NOTES GO STRAIGHT THROUGH" : d->name + " BACK IN", 3); changed(); return; }
    if (bypassable(d) && lx >= 14 && lx < 23) { u->m->bypass.store(!u->m->bypass.load());
      status(u->m->bypass.load() ? "BYPASS " + d->name + ": THE DRY SOUND GOES STRAIGHT THROUGH" : d->name + " BACK IN", 3); changed(); return; }
    if (d->cat == Cat::Voice && lx >= 14 && lx < 23) { u->m->solo.store(!u->m->solo.load());
      bool any = false; for (auto& up : mods) if (up->m->def->cat == Cat::Voice && up->m->solo.load()) any = true;
      status(u->m->solo.load() ? "SOLO " + d->name + ": OTHER VOICES SILENT, EFFECTS STILL WORKING" : any ? "UNSOLO " + d->name : "SOLO OFF: EVERY VOICE PLAYS", 3); changed(); return; }
    if (lx >= g.w - 13 && lx < g.w - 2) { u->fold = !u->fold; changed(); return; }
  }
  // the module's own display (Note Grid pads, the Output's crossfader)
  if (visOf(d) && ly >= g.vy && ly < g.vy + g.vh) {
    const int vx = lx - 3, vy = ly - g.vy;
    if (d->type == "keys") { keysPress(*u, vx, vy); return; }
    if (d->type == "scenes" && !viewOnly && scenePress(*u, lx, ly)) return;
    if (d->type == "mixer" && vy >= 16 && vy < 35 && !viewOnly) {   // MIXER: an M (mute) or S (solo) box, on or off
      const int n = mixWide(*u) ? 8 : 4, cw = (g.w - 2) / n, k = (lx - 1) / std::max(1, cw); if (k < 0 || k >= n) return; const bool so = vy >= 25;
      const int mk = d->paramIndex(((so ? "o" : "m") + std::to_string(k + 1)).c_str()); if (mk < 0) return; const bool on = u->m->p[mk].load() < 0.5f;
      u->m->p[mk].store(on ? 1.f : 0.f); changed(); status(std::string(so ? (on ? "SOLO " : "SOLO OFF ") : (on ? "MUTED " : "UNMUTED ")) + std::to_string(k + 1), 1.5f); return; }
    if (d->type == "sixteen") { sixPress(*u, vx, vy); return; }
    if (d->type == "knobs") { const int i = knobAt(*u, lx, ly); if (i < 0) return; const double now = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); knobSync(*u);
      if (kTapI == i && now - kTapT < 0.4) { kTapT = -9; knobHome(*u, i); changed(); return; } kTapI = i; kTapT = now;   // (two taps: a push)
      const auto cs = knobCables(*u, i); if (cs.empty()) { status("KNOB " + std::to_string(i + 1) + ": DRAG FROM ITS RING TO THE RING BESIDE ANY SLIDER", 3); return; }
      drag.kind = D_KNOB; drag.m = u; drag.k = i; drag.moved = false; kFrom.clear(); for (int q : cs) if (UiMod* t = byId(cables[(size_t)q].to)) kFrom.push_back({{t->m->id, cables[(size_t)q].toParam}, t->m->def->params[(size_t)cables[(size_t)q].toParam].toNorm(t->m->p[cables[(size_t)q].toParam].load())}); u->lit[i] = 0.8f; status("KNOB " + std::to_string(i + 1) + ": " + knobName(*u, i), 2); return; }
    if (d->type == "journey" && vy < 17) {   // KEY JOURNEY: a step's key (top), or its own scale (below)
      const int N = std::max(1, std::min(8, (int)std::lround(u->m->p[0].load()))), sw = std::min(16, (g.w - 6 + 1) / N), i = vx / std::max(1, sw); if (i < 0 || i >= N) return;
      Module* m = u->m; Dropdown q; q.x = mX(u->x - viewX + 3 + i * sw); q.y = mX(u->y - viewY + g.vy + (vy < 9 ? 9 : 17)); const int id = m->id;
      if (vy < 9) { q.items.push_back("EMPTY (SKIPPED)"); for (int k = 0; k < 12; k++) q.items.push_back(KEY_NAMES[k]); q.cur = (int)std::lround(m->seq[Module::si(i, 0)].load()) + 1;
        q.pick = [this, id, i](int j) { if (UiMod* um = byId(id)) { um->m->seq[Module::si(i, 0)].store((float)(j - 1)); changed(); } }; }
      else { q.items.push_back("HOME SCALE"); for (auto& sc : scales()) q.items.push_back(sc.name); const float sv = m->seq[Module::si(i, 0) + 1].load(); q.cur = sv >= 10 ? (int)std::lround(sv) - 9 : 0;
        q.pick = [this, id, i](int j) { if (UiMod* um = byId(id)) { um->m->seq[Module::si(i, 0) + 1].store(j == 0 ? 0.8f : (float)(9 + j)); changed(); } }; }
      q.stay = true; openDropdown(q); return; }
    if (d->type == "euclid") {   // tap a ring to choose that lane; drag it up or down for HITS, sideways for ROTATE
      Module* m = u->m; const int w = g.w - 6, l = std::max(0, std::min(3, vx * 4 / std::max(1, w))); static const char* NM[4] = {"KICK", "SNARE", "HAT", "PERC"};
      m->p[d->paramIndex("lane")].store((float)l); status(std::string("LANE: ") + NM[l] + "  (DRAG UP OR DOWN FOR HITS, SIDEWAYS TO ROTATE)", 2);
      const std::string k = std::to_string(l + 1); drag.kind = D_EUCLID; drag.m = u; drag.k = l; drag.n0 = m->p[d->paramIndex("hi" + k)].load(); drag.dir = (int)std::lround(m->p[d->paramIndex("ro" + k)].load()); changed(); return; }
    if (d->type == "nloop") {   // grab the start or end line (whichever is nearer, within a few pixels)
      Module* m = u->m; const int n = m->evN.load(); if ((int)m->disp[1].load() == 1 || n == 0) return; const float S = m->disp[6].load(), L = std::max(0.01f, m->disp[2].load());
      float tmax = 0; for (int i = 0; i < n; i++) tmax = std::max(tmax, m->ev[i * 4].load()); const float span = std::max(S + L, tmax + 0.25f); const int w = g.w - 6;
      const int xs = (int)std::lround(S / span * (w - 2)), xe = std::min(w - 2, (int)std::lround((S + L) / span * (w - 2))), ds = std::abs(vx - xs), de = std::abs(vx - xe);
      if (std::min(ds, de) > 4) return; drag.kind = D_NLOOP; drag.m = u; drag.k = m->id; drag.dir = de <= ds ? 1 : 0; drag.n0 = span; return; }
    if (d->type == "qwerty" && vy >= 7) {   // pick a note, then press the key for it
      const int cw = (g.w - 12) / 12, k = (vx - 6) / std::max(1, cw), r = 2 - (vy - 7) / 8; if (vx < 6 || k < 0 || k > 11 || r < 0 || r > 2) return;
      const int i = r * 12 + k; static const char* NM[12] = {"C-", "C#", "D-", "D#", "E-", "F-", "F#", "G-", "G#", "A-", "A#", "B-"};
      if (qwLearn == i) { qwLearn = -1; status("NO CHANGE", 1); return; }
      qwLearn = i; status(std::string("PRESS A KEY FOR ") + NM[k] + std::to_string(r) + "  (DELETE: NO KEY, ESCAPE: LEAVE IT)", 6); return; }
    if (d->type == "xfade") { drag.kind = D_XFADE; drag.m = u; pointerMove(sx, sy); return; }
    if (d->type == "sample" && (int)u->m->p[1].load() >= 2 && vy < 6) {   // KIT / MULTI: a sound's place
      const int k = std::min(UiMod::SLOTS - 1, std::max(0, lx - 3) / 6); u->shown = k; const bool has = !u->snd[k].id.empty(), multi = (int)u->m->p[1].load() == 3;
      Dropdown z; z.x = mX(u->x - viewX + 4); z.y = mX(u->y - viewY + g.vy + 6);
      z.items = {"SOUND " + std::to_string(k + 1) + (has ? "  " + (u->snd[k].name.empty() ? std::string("(CAUGHT)") : u->snd[k].name.substr(0, 20)) : std::string("  (EMPTY)")), has ? "REPLACE..." : "LOAD..."};
      if (has && multi) z.items.push_back("ROOT  " + noteName((int)u->snd[k].root)); if (has) z.items.push_back("REMOVE");
      z.title = 0; const int id = u->m->id;
      z.pick = [this, id, k, has, multi](int i) { UiMod* t = byId(id); if (!t) return;
        if (i == 1) { if (onAction) onAction(t, "load:" + std::to_string(k)); return; }
        if (has && multi && i == 2) { Dropdown r; r.x = mX(t->x - viewX + 4); r.y = TOP + 2; for (int n = 24; n <= 96; n++) r.items.push_back(noteName(n)); r.cur = (int)t->snd[k].root - 24;
          r.pick = [this, id, k](int j) { UiMod* t2 = byId(id); if (!t2) return; t2->snd[k].root = (float)(24 + j); t2->m->roots[k].store((float)(24 + j)); status("SOUND " + std::to_string(k + 1) + " ROOT " + noteName(24 + j)); changed(); }; openDropdown(r); return; }
        if (has) { eng->setBuffer(id, nullptr, k); t->snd[k] = UiMod::Snd(); status("REMOVED SOUND " + std::to_string(k + 1)); changed(); } };
      openDropdown(z); return; }
    if (d->type == "tracker") {   // tap a step (and column) to put the cursor there; drag up and down to scroll. < > move along the columns
      u->hold = 6; trFocus = u->m->id; const int head = trHead(u->m), nc = trCols(u->m), vis = std::min(TR_VIS, nc), cw = (g.w - 6 - 16) / vis;
      if (head && vy < head) { if (vx < 8) { u->colScroll = std::max(0, u->colScroll - 1); return; } if (vx >= g.w - 6 - 8) { u->colScroll = std::min(std::max(0, nc - TR_VIS), u->colScroll + 1); return; }
        return; }
      const int r = (int)u->scroll + std::max(0, (vy - head - 1) / 6), col = vx >= 16 ? std::min(nc - 1, u->colScroll + std::min(vis - 1, (vx - 16) / std::max(1, cw))) : u->m->cursorCol.load();
      if (r < trLen(u->m)) { u->m->cursor.store(r); u->m->cursorCol.store(col); char b[40]; std::snprintf(b, 40, "CURSOR AT STEP %03d  COLUMN %d", r + 1, col + 1); status(b, 1.2f);
        if (shiftHeld && vx >= 16) { const int inCell = (vx - 16) % std::max(1, cw);   // SHIFT and drag up or down: on its velocity bar (the right of the step), that; on the note, its RANDOM NOTE
          if (inCell >= 15) { drag.kind = D_TRVEL; drag.m = u; drag.k = r * 4 + col; drag.n0 = u->m->seq[Module::si(r, col) + 1].load(); return; }
          drag.kind = D_WANDER; drag.m = u; drag.k = r * 4 + col; drag.n0 = std::max(0.f, u->m->seq[Module::si(r, col + 4)].load()); return; } }
      drag.kind = D_SCROLL; drag.m = u; drag.n0 = u->scroll; return; }
  }
  if (const int sc = sectionAt(u, ly); sc >= 0) { const Section S = sections(*u)[(size_t)sc]; foldSection(u, S.name, !S.folded); changed(); return; }   // a section's name: fold it, or open it
  const int pj = paramAt(u, ly);
  if (pj >= 0) {
    const ParamDef& q = d->params[pj];
    if (q.act) {
      if (d->type == "tracker") { u->hold = 6; trShow(*u, u->m->cursor.load()); }
      if (d->type == "tracker" && q.key == "clear") {   // ask first: this wipes every step
        Dropdown z; z.items = {"CLEAR EVERY STEP?", "YES, CLEAR ALL", "NO, KEEP THEM"}; z.title = 0; z.danger = 1; z.x = mX(u->x - viewX + 8); z.y = mX(u->y - viewY + g.py + rowPx(*u, pj) + 4);
        z.pick = [this, u](int i) { if (i == 1) { eng->action(u->m->id, "clear"); u->scroll = 0; status("TRACKER CLEARED"); } }; openDropdown(z); return; }
      if (d->type == "listen" && q.key == "usetempo") {   // the session's tempo to what it hears
        const float bp = u->m->disp[19].load(); if (bp <= 0) { status("NO CLEAR TEMPO HEARD YET (IT NEEDS A FEW SECONDS OF A BEAT)", 3); return; }
        setBpm(bp); status("TEMPO " + bpmText(bp) + " BPM: CLOCKS AND SEQUENCERS ON SHARED TEMPO FOLLOW IT", 4); changed(); return; }
      if (d->type == "listen" && q.key == "use") {   // set the app's key and scale to what it hears
        if (u->m->disp[2].load() <= 0) { status("NOTHING HEARD YET"); return; }
        const int r = (int)u->m->disp[0].load(), sc = (int)u->m->disp[1].load(); eng->key.root.store(r); eng->key.scale.store(sc);
        status(std::string("KEY ") + KEY_NAMES[r % 12] + " " + scales()[sc].name + ": THE SEQUENCERS FOLLOW IT NOW", 4); changed(); return; }
      if ((d->type == "sixteen" || d->type == "knobs") && q.key == "learn") { startSixLearn(u); return; }
      if (q.key == "clear" && u->clearAsk <= 0) { u->clearAsk = 2.5f; status(d->name + ": TAP CLEAR AGAIN TO CLEAR", 2.5f); return; }   // it wipes things: a second tap
      if (q.key == "clear") { u->clearAsk = 0; status(d->name + " CLEARED", 1.5f); }
      if (sceneAct(u, q.key)) return; if (onAction && onAction(u, q.key)) return;
      eng->action(u->m->id, q.key); return; }
    if (!q.opts.empty()) {
      if (q.key == "eon") { editPull(*u); editPut(*u, pj, u->m->p[pj].load() > 0.5f ? 0.f : 1.f); changed(); return; }
      if (q.opts.size() == 2 && (q.play || q.tog || q.opts[0] == "OFF")) { const float v = u->m->p[pj].load() > 0.5f ? 0.f : 1.f; verbTypeSet(u, pj, 1 - v, v); u->m->p[pj].store(v); status(d->name + "  " + q.label + "  " + q.opts[(int)v]);
        if (q.key == "live" && v > 0.5f) { bool in = false; for (auto& cb : cables) if (cb.to == u->m->id && cb.toPort == 1) in = true; u->hold = 0; status(in ? "PLAY WHEN YOU'RE READY: IT RECORDS FROM YOUR FIRST NOTE" : "PATCH MIDI IN (OR QWERTY) INTO NOTES IN, THEN PLAY", 5); }
        changed(); return; }
      Dropdown l; l.items = q.opts; l.cur = (int)std::lround(u->m->p[pj].load()); l.x = mX(u->x - viewX + 12); l.y = mX(u->y - viewY + g.py + rowPx(*u, pj) + 4);
      if (typeInfo(d->type, q.key) && typeInfo(d->type, q.key)->from < (int)q.opts.size()) {   // the light types, then the heavy ones under a heading
        const int H = typeInfo(d->type, q.key)->from; l.items.insert(l.items.begin() + H, "HEAVIER (MORE CPU):"); l.title = H; if (l.cur >= H) l.cur++;
        l.pick = [this, u, pj, H](int i) { if (i > H) i--; verbTypeSet(u, pj, u->m->p[pj].load(), (float)i); u->m->p[pj].store((float)i); status(u->m->def->name + "  " + u->m->def->params[pj].label + "  " + u->m->def->params[pj].opts[i] + (i >= H ? "  (HEAVY: USES MORE CPU)" : "  (LIGHT)")); changed(); };
        l.stay = true; openDropdown(l); return; }
      l.pick = [this, u, pj](int i) { verbTypeSet(u, pj, u->m->p[pj].load(), (float)i); u->m->p[pj].store((float)i); const ParamDef& qq = u->m->def->params[pj]; status(u->m->def->name + "  " + qq.label + "  " + qq.opts[i] + (qq.key == "chan" ? (u->m->def->type == "sample" ? "  (FOR THE NEXT SOUND YOU LOAD OR RECORD)" : "  (FOR THE NEXT SOUND YOU LOAD OR CATCH)") : ""), qq.key == "chan" ? 4.f : 2.f); changed(); };
      l.stay = true; openDropdown(l); return; }   // (stays open: try another, tap away when done)
    if (lx >= minusX(*u, pj) - 2 && lx < minusX(*u, pj) + 5) { drag.kind = D_STEP; drag.m = u; drag.k = pj; drag.dir = -1; drag.holdT = 0; drag.holdSum = 0; nudge(u, pj, -1); return; }
    if (lx >= g.w - 8) { drag.kind = D_STEP; drag.m = u; drag.k = pj; drag.dir = 1; drag.holdT = 0; drag.holdSum = 0; nudge(u, pj, 1); return; }
    takeOwnTempo(u, pj, *eng); drag.kind = D_PARAM; drag.m = u; drag.k = pj; drag.n0 = q.toNorm(u->m->p[pj].load()); return;
  }
  drag.kind = D_MOVE; drag.m = u; drag.ox = wx - u->x; drag.oy = wy - u->y;
}

// a CLOCK on SHARED tempo: its BPM is the session's tempo, shown on the top bar
static void clockToTempo(UiMod*, int, Engine&) {}   // (a CLOCK on SHARED tempo used to move the session's tempo with its BPM; now changing it takes it onto its own, like everything else)
// - and +: one step for settings that move in steps, otherwise about a hundredth of the way along
// ---- one step at a time: STEP, COLUMN, NOTE, VELOCITY / LENGTH and STEP ON ----
int Ui::editTop(const UiMod& u, const std::string& key) const {   // the highest each can go now
  const bool tr = u.m->def->type == "tracker"; if (key == "estp") return tr ? trLen(u.m) : std::max(1, std::min(64, (int)std::lround(sixV(u, "steps"))));
  if (key == "ecol") return trCols(u.m); if (key == "enote") return tr ? 127 : std::max(1, (int)std::lround(sixV(u, "range"))) * (int)scales()[scaleOf(u, *eng)].steps.size(); if (key == "elen") return tr ? 2 + trLen(u.m) : 16; return key == "evel" ? (tr ? 99 : 100) : key == "echn" ? 100 : 1; }
void Ui::editPull(UiMod& u) {
  Module* m = u.m; const ModuleDef* d = m->def; const bool tr = d->type == "tracker"; if (!tr && d->type != "sixteen") return;
  auto put = [&](const char* k, float v) { const int i = d->paramIndex(k); if (m->p[i].load() != v) m->p[i].store(v); };
  const int top = tr ? trLen(m) : 64; if (m->cursor.load() >= top) m->cursor.store(top - 1); const int st = std::max(0, m->cursor.load()); put("estp", (float)(st + 1));
  if (tr) { const int c = std::max(0, std::min(trCols(m) - 1, m->cursorCol.load())); const float n = m->seq[Module::si(st, c)].load(); if (n >= 0) u.edMem = n; put("ecol", (float)(c + 1)); put("enote", std::round(u.edMem)); put("evel", (float)std::max(1, std::min(99, (int)std::lround(m->seq[Module::si(st, c) + 1].load() * 99)))); put("eon", n >= 0 ? 1.f : 0.f); u.edNote = n >= 0 ? noteName((int)n) : "---";
    const float L = n >= 0 ? m->lenAt(st, c).load() : m->newLen.load(); put("elen", L <= 0 ? 0.f : L < 0.4f ? 1.f : L < 0.9f ? 2.f : std::round(L) + 2); }   // LENGTH: VOICE, 1/4, 1/2, 1, 2...
  else { const int deg = std::max(0, std::min(editTop(u, "enote"), (int)std::lround(m->seq[Module::si(st, 0)].load()))); put("enote", (float)deg); put("elen", std::max(0.f, std::round(m->seq[Module::si(st, 0) + 1].load()))); put("eon", m->seq[Module::si(st, 1)].load() >= 0.5f ? 1.f : 0.f);
    put("evel", sixPart(m, st, 2)); put("echn", sixPart(m, st, 3));
    const int sc = scaleOf(u, *eng); u.edNote = noteName((int)midiOf(degOf((int)sixV(u, "oct"), deg, sc), keyOf(u, *eng), sc)); } }
void Ui::editPut(UiMod& u, int k, float v) {
  Module* m = u.m; const std::string& key = m->def->params[k].key; const bool tr = m->def->type == "tracker"; const int iv = std::max(key == "estp" || key == "ecol" || key == "evel" ? 1 : 0, std::min(editTop(u, key), (int)std::lround(v)));
  int st = std::max(0, std::min((tr ? trLen(m) : 64) - 1, m->cursor.load())), c = tr ? std::max(0, std::min(trCols(m) - 1, m->cursorCol.load())) : 0;
  if (key == "estp") m->cursor.store(st = iv - 1); else if (key == "ecol") m->cursorCol.store(c = iv - 1);
  else if (tr) { std::atomic<float>&n = m->seq[Module::si(st, c)], &vl = m->seq[Module::si(st, c) + 1];
    if (key == "elen") { const float L = iv < 1 ? 0.f : iv == 1 ? 0.25f : iv == 2 ? 0.5f : (float)(iv - 2); m->newLen.store(L); if (n.load() >= 0) m->lenAt(st, c).store(L); }
    else if (key == "enote") { if (n.load() < 0) m->lenAt(st, c).store(m->newLen.load()); n.store((float)iv); if (vl.load() <= 0) vl.store(0.8f); } else if (key == "evel") vl.store(iv / 99.f); else n.store(iv ? std::round(u.edMem) : -1.f); }
  else if (key == "evel" || key == "echn") m->seq[Module::si(st, key == "evel" ? 2 : 3)].store(iv >= 100 ? -1.f : (float)iv);
  else sixSet(u, st, key == "enote" ? 0 : key == "elen" ? 1 : 2, (float)iv);
  editPull(u); u.hold = 6; u.sixHold = 6;
  if (tr) { trFocus = m->id; trShow(u, st); char b[96]; const int li = m->def->paramIndex("elen"); const std::string ls = m->p[li].load() < 0.5f ? "THE VOICE'S LENGTH" : valueText(u, li, m->p[li].load(), 0) + (m->p[li].load() < 3.5f ? " STEP LONG" : " STEPS LONG"); if (m->seq[Module::si(st, c)].load() >= 0) std::snprintf(b, 96, "STEP %03d  COLUMN %d: %s, VELOCITY %d, %s", st + 1, c + 1, u.edNote.c_str(), (int)std::lround(m->seq[Module::si(st, c) + 1].load() * 99), ls.c_str()); else std::snprintf(b, 96, "STEP %03d  COLUMN %d: EMPTY", st + 1, c + 1); status(b, 1.5f); }
  else { if (sixV(u, "page") != (float)(st / 16 + 1)) set(&u, "page", (float)(st / 16 + 1)); status(sixSay(u, st, *eng, scaleOf(u, *eng), keyOf(u, *eng)), 1.5f); } }
void Ui::nudge(UiMod* u, int k, int dir) {
  if (isStepEdit(u->m->def->params[k].key)) { editPull(*u); editPut(*u, k, u->m->p[k].load() + dir * (u->m->def->params[k].key == "evel" || u->m->def->params[k].key == "echn" ? 5 : 1)); return; }
  u->valK = k; u->valT = 1.2f;   /* - and +: the value shows where the name was, for a moment */
  takeOwnTempo(u, k, *eng);
  const ParamDef& q = u->m->def->params[k]; const float v0 = u->m->p[k].load();
  float v = q.step > 0 ? clampf(v0 + dir * q.step, std::min(q.min, q.max), std::max(q.min, q.max)) : q.fromNorm(q.toNorm(v0) + dir * q.nudge);
  if (q.step > 0 && q.rev) v = clampf(v0 - dir * q.step, q.min, q.max);
  if (q.step > 0) v = std::round(v / q.step) * q.step;   // onto the steps (a value from an older session may sit between them)
  if (picks(*u, k)) v = pickMove(*u, k, v0, dir);
  verbTypeSet(u, k, v0, v); u->m->p[k].store(v); clockToTempo(u, k, *eng); status(u->m->def->name + "  " + statusLabel(*u, q) + "  " + pickText(*u, k, v), 1.5f);
}
std::string Ui::pickText(const UiMod& u, int k, float v) const { const int i = pickOf(u, k, v); return i < 0 ? valueText(u, k, v, eng->key.root.load()) : pickName(u, k, i) + "  (" + std::to_string(i + 1) + " OF " + std::to_string(picks(u, k)) + ")"; }
void Ui::selectCable(const UiCable& c, float sx, float sy) {
  sel = c; selOn = true; selT = 1; ubx = (int)sx + 4; uby = (int)sy - 12; status(cableName(c), 3);
}
bool Ui::unplugSelected() {
  if (!selOn) return false; selOn = false; selT = 0;
  for (auto& cb : cables) if (sameCable(cb, sel)) { const UiCable c0 = cb; unplug(c0); status("UNPLUGGED " + cableName(c0), 2.5f); changed(); return true; }
  return false;
}
// the sound input and output a module is dropped into a cable by: its IN and OUT, or with none, its first sound input
// (CROSSFADER's A, MIXER's 1) and first sound output. False if it has no sound in and out
static bool soundThrough(const ModuleDef* md, int& ii, int& oi) {
  ii = md->inIndex("IN"); oi = md->outIndex("OUT");
  if (ii >= 0 && md->ins[ii].type != PType::Audio) ii = -1; if (oi >= 0 && md->outs[oi].type != PType::Audio) oi = -1;
  for (int k = 0; k < (int)md->ins.size() && ii < 0; k++) if (md->ins[k].type == PType::Audio) ii = k;
  for (int k = 0; k < (int)md->outs.size() && oi < 0; k++) if (md->outs[k].type == PType::Audio) oi = k;
  return ii >= 0 && oi >= 0 && !md->fixed; }

// and the same for notes and pulses: NOTES IN to NOTES OUT (TRIG TOOLS, NOTE LOOPER) or TOMBOLA's ADD to TRIG, into any trig cable;
// a sequencer's CLOCK to its TRIG, only into a cable that brings a clock (it plays its own notes, not the ones coming in)
static bool notesThrough(const ModuleDef* md, const std::string& from, int& ii, int& oi) {
  ii = md->inIndex("NOTES IN"); oi = md->outIndex("NOTES OUT"); if (ii >= 0 && oi >= 0) return true;
  if (md->type == "tombola") { ii = md->inIndex("ADD"); oi = md->outIndex("TRIG"); return true; }
  ii = md->inIndex("CLOCK"); oi = md->outIndex("TRIG"); return md->cat == Cat::Trig && ii >= 0 && oi >= 0 && (from == "PULSE" || from == "BAR" || from == "CLOCK"); }
bool Ui::fitsInto(const ModuleDef* md, const UiCable& c, int& ii, int& oi) {
  if (md->fixed) return false; if (c.type == PType::Audio) return soundThrough(md, ii, oi);
  UiMod* a = byId(c.from); return c.type == PType::Trig && c.toPort != KEY_PORT && a && notesThrough(md, a->m->def->outs[c.fromPort].name, ii, oi); }

void Ui::pointerMove(float sx, float sy) {
  if (std::fabs(sx - hoverX) + std::fabs(sy - hoverY) > 1.5f) { hoverX = sx; hoverY = sy; hoverT = 0; }   // the pointer moved: the note goes, and the wait starts again
  lastPX = sx; lastPY = sy;
  if (drag.kind == D_NONE || drag.patch) { sx *= pz; sy *= pz; }   // a drag on the patch: in its canvas's pixels
  const int wx = (int)sx + viewX, wy = (int)sy + viewY; drag.wx = wx; drag.wy = wy;
  if (drag.kind == D_PAN) { viewX = drag.vx0 - (int)(sx - drag.sx); viewY = drag.vy0 - (int)(sy - drag.sy); if (std::fabs(sx - drag.sx) + std::fabs(sy - drag.sy) > 2) drag.moved = true; }
  else if (drag.kind == D_NOTESEL && drag.m) {   // dragging in a note: the selection follows (the cursor at the pointer)
    const bool isPad = drag.m == pad.get(); const float ox = isPad ? (float)padX : (float)(drag.m->x - viewX), oy = isPad ? (float)padY : (float)(drag.m->y - viewY);
    noteCur = notePosAt(*drag.m, (int)std::lround(sx - ox), (int)std::lround(sy - oy), drag.vy0); noteFollow = true; }
  else if (drag.kind == D_SCENE) { if (std::fabs(sx - drag.sx) + std::fabs(sy - drag.sy) > 2.5f) drag.moved = true; if (drag.moved) sceneDrag(wx, wy, false); }
  else if (drag.kind == D_LENS && drag.m && drag.m->lens) { LensUi& L = *drag.m->lens; const float dz = drag.k == 0 ? 1.f : std::max(0.25f, L.ez); const int dx = (int)std::lround((wx - drag.vx0) / dz), dy = (int)std::lround((wy - drag.vy0) / dz); if (dx || dy) drag.moved = true;
    auto lim = [](int v, int lo, int hi) { return std::max(lo, std::min(hi, v)); }; const int top = viewY + pTop() + 9;
    if (drag.k == 0) { L.x = drag.ox + dx; L.y = L.ey == L.y ? std::max(top, drag.oy + dy) : drag.oy + dy; }
    else { L.w = lim(drag.k == 2 ? drag.lw - dx : drag.lw + dx, 12, 480); if (drag.k == 2) L.x = drag.ox + drag.lw - L.w;
      if (drag.k == 1) { L.h = lim(drag.lh - dy, 8, 320); L.y = drag.oy + drag.lh - L.h; } else L.h = lim(drag.lh + dy, 8, 320); } lensPlace(*drag.m); }
  else if (drag.kind == D_PADMOVE) { padX = drag.vx0 + (int)std::lround(sx - drag.sx); padY = drag.vy0 + (int)std::lround(sy - drag.sy); padDirty = true; }
  else if (drag.kind == D_NOTESIZE && drag.m) { if (drag.m == pad.get()) padDirty = true; drag.m->noteW = std::max(50, std::min(480, drag.vx0 + (int)std::lround(sx - drag.sx))); drag.m->noteH = std::max(16, std::min(480, drag.vy0 + (int)std::lround(sy - drag.sy))); }
  else if (drag.kind == D_BLEND) { if (onBlendSet && blendBarX1 > blendBarX0) onBlendSet(clampf((sx - blendBarX0) / (float)(blendBarX1 - blendBarX0), 0, 1)); }
  else if (drag.kind == D_MOVE && !drag.group.empty()) {   // the selection, together (no dropping into cables)
    const int nx = wx - drag.ox, ny = std::max(viewY + pTop() + 1, wy - drag.oy); int dx = 0, dy = 0; for (auto& a : drag.group) if (a.id == drag.m->m->id) { dx = nx - a.x; dy = ny - a.y; }
    for (auto& a : drag.group) if (UiMod* p = byId(a.id)) { p->x = a.x + dx; p->y = a.y + dy; } drag.splice = -1; }
  else if (drag.kind == D_MOVE) { drag.m->x = wx - drag.ox; drag.m->y = std::max(viewY + pTop() + 1, wy - drag.oy);
    // an unpatched effect dragged over an audio cable can be dropped into it (and TRIG TOOLS and the like, into a trig cable)
    bool free = !drag.m->m->def->fixed;
    for (auto& cb : cables) if (cb.from == drag.m->m->id || cb.to == drag.m->m->id) free = false;
    drag.splice = free ? cableAt(wx, wy, 5, [&](const UiCable& cb) { int ii, oi; return fitsInto(drag.m->m->def, cb, ii, oi); }) : -1; if (drag.splice >= 0) status("DROP TO INSERT INTO " + cableName(cables[drag.splice]), 0.3f); }
  else if (drag.kind == D_GRAB || drag.kind == D_PULL) {
    if (std::hypot(sx - drag.sx, sy - drag.sy) > 5) {   // moved far enough to mean it: carry the cable's end (it stays plugged in until it lands)
      const UiCable c0 = drag.grab; UiMod* src = byId(c0.from); UiMod* dst = byId(c0.to);
      float ax, ay, bx, by; const bool ends = src && dst && cableEnds(c0, ax, ay, bx, by);
      if (drag.kind == D_GRAB && ends && std::hypot(drag.vx0 - ax, drag.vy0 - ay) < std::hypot(drag.vx0 - bx, drag.vy0 - by)) {   // taken hold of nearer its output: carry that end, to another output
        drag.kind = D_CABLE; drag.from = {dst, false, c0.type == PType::Mod ? -1 : c0.toPort, c0.type, (int)bx, (int)by, c0.type == PType::Mod ? c0.toParam : -1}; drag.rev = true; drag.hasOrig = true; drag.orig = c0;
        status("DROP IT ON ANOTHER OUTPUT TO MOVE IT", 2); }
      else if (src) { drag.kind = D_CABLE; drag.from = {src, true, c0.fromPort, c0.type, outJackX(*src, c0.fromPort), src->y + outJackY(*src, c0.fromPort)}; drag.rev = false; drag.hasOrig = true; drag.orig = c0;
        status("DROP IT ON ANOTHER " + std::string(c0.type == PType::Mod ? "SETTING" : "INPUT") + " TO MOVE IT", 2); } else drag.kind = D_NONE; } }
  else if (drag.kind == D_PARAM && !drag.moved && !drag.held && std::fabs(sx - drag.sx) < 2) {}   // not moved far enough to count as a drag yet
  else if (drag.kind == D_PARAM && drag.held) {}
  else if (drag.kind == D_PARAM && isStepEdit(drag.m->m->def->params[drag.k].key)) { const ParamDef& q = drag.m->m->def->params[drag.k]; drag.moved = true; editPut(*drag.m, drag.k, q.fromNorm(drag.n0) + (sx - drag.sx) / (q.key == "ecol" ? 8.f : q.key == "evel" || q.key == "echn" ? 1.f : 3.f)); }   // (3 pixels a step)
  else if (drag.kind == D_PARAM) { drag.moved = true; const ParamDef& q = drag.m->m->def->params[drag.k]; const float span = q.pctFmt && q.max - q.min > 1 ? q.max - q.min : 1.f;   // a percentage going past 100%: the same distance for each 1% as on every other
    float v = q.fromNorm(drag.n0 + (sx - drag.sx) / ((q.step > 0 && !q.exp ? 40.f : 70.f) * span));
    if (const int pn = picks(*drag.m, drag.k)) { const int i0 = pickOf(*drag.m, drag.k, drag.n0); if (i0 >= 0) v = pickMove(*drag.m, drag.k, drag.n0, std::max(-i0 - (pickKind(*drag.m, drag.k) == PK_SPEECH ? 1 : 0), std::min(pn - 1 - i0, (int)std::lround((sx - drag.sx) / std::max(3.f, 60.f / pn))))); else if (pickOf(*drag.m, drag.k, v) >= 0) v = pickAt(*drag.m, drag.k, pickOf(*drag.m, drag.k, v)); }   // (a few pixels a choice)
    verbTypeSet(drag.m, drag.k, drag.m->m->p[drag.k].load(), v); drag.m->m->p[drag.k].store(v); clockToTempo(drag.m, drag.k, *eng); status(drag.m->m->def->name + "  " + statusLabel(*drag.m, q) + "  " + pickText(*drag.m, drag.k, v), 1.5f); }
  else if (drag.kind == D_TEMPO) { const float tx = tp.x + 17.f, tw = TPW - 34.f; const float b = roundBpm(20 + clampf((sx - tx) / (tw - 1), 0, 1) * 220); if (b != roundBpm(eng->tempo.bpm.load())) { eng->tempo.bpm.store(b); status("SHARED TEMPO " + bpmText(b) + " BPM", 1.5f); } }
  else if (drag.kind == D_EDIT) editorMove(sx, sy);
  else if (drag.kind == D_BRBAR) browserBarTo(sy);
  else if (drag.kind == D_BROWSE) { if (std::fabs(sy - drag.sy) > 2) drag.moved = true; if (drag.moved) { br.scroll = drag.n0; browserScroll(-(sy - drag.sy) / rowH()); } }
  else if (drag.kind == D_XFADE) { const Geom g = geom(*drag.m); const float x = (float)(wx - drag.m->x - 3); const float v = clampf((x - 6) / (g.w - 6 - 12), 0, 1);
    drag.m->m->p[drag.m->m->def->paramIndex("fade")].store(v); char b[32]; std::snprintf(b, 32, "FADE  A %d / B %d", (int)std::lround((1 - v) * 100), (int)std::lround(v * 100)); status(b, 1); }
  else if (drag.kind == D_KNOB && drag.m) { const float by = ((sx - drag.sx) - (sy - drag.sy)) / 90.f; if (std::fabs(by) > 0.01f) drag.moved = true; if (drag.moved) { kTapT = -9; drag.m->lit[drag.k] = 0.8f; for (auto& f : kFrom) if (UiMod* t = byId(f.first.first)) knobPut(*t, f.first.second, clampf(f.second + by, 0, 1)); } }   // KNOBS: up or right, or down or left
  else if (drag.kind == D_SIX && drag.m) {   // SIXTEEN: up and down for a step's note (with Shift: its length), about 4 pixels a step
    if (std::fabs(sy - drag.sy) >= 3) drag.moved = true;
    if (drag.moved) { const float v = std::round(drag.n0 + (drag.sy - sy) / 4); sixSet(*drag.m, drag.k, drag.held ? 1 : 0, v); drag.m->sixHold = 6;
      status(sixSay(*drag.m, drag.k, *eng, scaleOf(*drag.m, *eng), keyOf(*drag.m, *eng)), 1.5f); } }
  else if (drag.kind == D_EUCLID) {   // EUCLID DRUMS: up for more HITS, sideways to ROTATE (about 6 pixels a step)
    Module* m = drag.m->m; const ModuleDef* d = m->def; const std::string k = std::to_string(drag.k + 1); const int st = (int)std::lround(m->p[d->paramIndex("st" + k)].load());
    const float h = std::max(0.f, std::min((float)st, std::round(drag.n0 + (drag.sy - sy) / 6))); const int ro = (((drag.dir + (int)std::lround((sx - drag.sx) / 6)) % st) + st) % st;
    if (h != m->p[d->paramIndex("hi" + k)].load() || ro != (int)m->p[d->paramIndex("ro" + k)].load()) { m->p[d->paramIndex("hi" + k)].store(h); m->p[d->paramIndex("ro" + k)].store((float)ro);
      status(std::to_string((int)h) + " HITS IN " + std::to_string(st) + "  ROTATE " + std::to_string(ro), 1.2f); } }
  else if (drag.kind == D_WANDER) {   // up for more, about 6 pixels a step
    const float v = std::max(0.f, std::min(7.f, std::round(drag.n0 + (drag.sy - sy) / 6))); drag.m->hold = 6; trWander(*drag.m, drag.k / 4, drag.k % 4, 0, v); }
  if (drag.kind == D_TRVEL && drag.m) { drag.m->hold = 6; trVel(*drag.m, drag.k / 4, drag.k % 4, drag.n0 + (drag.sy - sy) / 99.f); return; }   // a TRACKER note's velocity: a step a pixel
  else if (drag.kind == D_SCROLL) { drag.m->hold = 6; drag.m->scroll = drag.n0 + (sy - drag.sy) / 6; trClamp(*drag.m); }   // the way its scroll bar goes: down for later steps
  else if (drag.kind == D_NLOOP) {   // NOTE LOOPER: the start or end line, onto the QUANTISE grid (1/16 when off; Shift: anywhere)
    UiMod& u = *drag.m; Module* m = u.m; const int w = geom(u).w - 6, vx = (int)std::lround(wx) - u.x - 3; const float span = drag.n0;
    float t = clampf((float)vx / std::max(1, w - 2) * span, 0, 256); static const float GR[4] = {0.25f, 0.25f, 0.5f, 1};
    const float g = shiftHeld ? 0.01f : GR[std::max(0, std::min(3, (int)m->p[m->def->paramIndex("quant")].load()))]; t = std::round(t / g) * g;
    const int si = m->def->paramIndex("start"), li = m->def->paramIndex("lenb"); const float S = m->p[si].load(), E = S + m->p[li].load();
    if (drag.dir == 0) { const float S2 = clampf(t, 0, std::max(0.f, E - 0.25f)); m->p[si].store(std::min(128.f, S2)); m->p[li].store(clampf(E - S2, 0.25f, 128)); status("NOTE LOOPER  START  " + valueText(u, si, m->p[si].load(), 0), 1.5f); }
    else { m->p[li].store(clampf(t - S, 0.25f, 128)); status("NOTE LOOPER  LENGTH  " + valueText(u, li, m->p[li].load(), 0), 1.5f); } }
}

// drop a module into a cable (once you've said yes): the cable's sound goes into it and out on to where the cable went
void Ui::insertInto(const UiCable& c0, int mid) { UiMod *a = byId(c0.from), *b = byId(c0.to), *m = byId(mid); bool still = false; for (auto& cb : cables) if (sameCable(cb, c0)) still = true;
      if (!a || !b || !m || !still) { status("THAT CABLE HAS GONE", 3); return; }
      // its IN (or, with none, its first sound input: CROSSFADER's A, MIXER's 1) and its OUT (or its first sound output)
      const ModuleDef* md = m->m->def; int ii, oi;
      if (!fitsInto(md, c0, ii, oi)) { status(md->name + " DOESN'T FIT INTO THAT CABLE", 3); return; }
      if (c0.type == PType::Trig) { unplug(c0); connect(a, c0.fromPort, m, ii); connect(m, oi, b, c0.toPort); status("INSERTED " + md->name, 4); changed(); return; }
      unplug(c0); fullAtOnce = true; connect(a, c0.fromPort, m, ii); fullAtOnce = false; connect(m, oi, b, c0.toPort);   // (only its way out fades in, as the old cable fades out: no dip between)
      const int mi = md->paramIndex("mix"); if (mi >= 0) m->m->p[mi].store(0);   // fully dry, as the web version does, so nothing jumps out
      if (md->type == "mixer" && md->ins[ii].name == "1") m->m->p[md->paramIndex("l1")].store(1);   // MIXER: channel 1 at full, so the sound goes through as loud as it was
      if (md->type == "xfade") { m->m->p[md->paramIndex("fade")].store(0); m->m->p[md->paramIndex("move")].store(0); }   // CROSSFADER: all A and still, so nothing changes until B is plugged in
      status("INSERTED " + md->name + (mi >= 0 ? " (FULLY DRY: RAISE ITS MIX)" : md->type == "xfade" ? " (ALL A: PLUG SOMETHING INTO B)" : ""), 4); changed(); }

// MOVE TO A MIXER: an effect several sounds go through becomes one they're sent to. Each sound gets a channel, at the level the effect's MIX
// let it past; all of it goes to the effect by SEND A; the effect plays only its own sound, back in at RETURN, as loud as it was. So nothing changes, until you change it
bool Ui::canSend(const UiMod& u) const { static const std::set<std::string> OK = {"reverb", "echo", "resonator", "pitchshift"}; if (!OK.count(u.m->def->type)) return false;
  int n = 0; for (auto& c : cables) if (c.to == u.m->id && c.type == PType::Audio && c.toPort == 0) { const UiMod* a = const_cast<Ui*>(this)->byId(c.from); if (a && a->m->def->outs[c.fromPort].name.rfind("SEND", 0) == 0) return false; n++; }   // (sent to already)
  return n > 0; }
void Ui::sendToMixer(UiMod* fx) {
  const ModuleDef* d = fx->m->def; const int id = fx->m->id, mi = d->paramIndex("mix"), oi = d->outIndex("OUT"); if (mi < 0 || oi < 0) return;
  std::vector<UiCable> ins, outs, mods0; for (auto& c : cables) { if (c.to == id && c.type == PType::Audio && c.toPort == 0) ins.push_back(c); if (c.from == id && c.type == PType::Audio && c.fromPort == oi) outs.push_back(c); if (c.to == id && c.type == PType::Mod && c.toParam == mi) mods0.push_back(c); }
  if (ins.empty()) return; const int fxW = geom(*fx).w; UiMod* mx = add("mixer", fx->x + fxW + 14, fx->y); if (!mx) return; fx = byId(id); const ModuleDef* md = mx->m->def; auto P = [&](const std::string& k) -> std::atomic<float>& { return mx->m->p[md->paramIndex(k)]; };
  const float mix = clampf(fx->m->p[mi].load(), 0, 1); const int pi = d->paramIndex("pan"); const float pan = pi >= 0 ? fx->m->p[pi].load() : 0;
  if (ins.size() > 4) P("chans").store(1);
  { std::map<int, int> seen; for (size_t k = 0; k < ins.size(); k++) seen[(int)std::min<size_t>(k, 7)]++;
    for (auto& s : seen) { const std::string n = std::to_string(s.first + 1); P("l" + n).store(1 - mix); P("s" + n).store(1); P("p" + n).store(pan); } }
  P("ret").store(mix); mx->m->mute.store(fx->m->mute.load()); fx->m->mute.store(false);
  // the free place nearest to the right of it, in sight if there's one
  { const Geom g = geom(*mx); const int x0 = fx->x + fxW + 14, y0 = fx->y, x1 = viewX + (int)(lastW * pz) - g.w - 4, y1 = viewY + (int)(lastH * pz) - g.h - 4; float best = 1e9f; int bx = x0, by = y0;
    for (int dy = -300; dy <= 300; dy += 10) for (int dx = -400; dx <= 500; dx += 10) { const int x = x0 + dx, y = y0 + dy; bool free = true; for (auto& o : mods) { if (o.get() == mx) continue; const Geom q = geom(*o); if (x < o->x + q.w + 6 && o->x < x + g.w + 6 && y < o->y + q.h + 6 && o->y < y + g.h + 6) { free = false; break; } } if (!free) continue;
      const float c = std::hypot((float)dx, (float)dy) + (dx < 0 ? 40.f : 0.f) + 0.7f * (std::max(0, x - x1) + std::max(0, viewX + 2 - x) + std::max(0, y - y1) + std::max(0, viewY + pTop() + 2 - y)); if (c < best) { best = c; bx = x; by = y; } }
    mx->x = bx; mx->y = by; }
  fullAtOnce = true; for (size_t k = 0; k < ins.size(); k++) { UiMod* a = byId(ins[k].from); unplug(ins[k]); connect(a, ins[k].fromPort, mx, (int)std::min<size_t>(k, 7)); }
  connect(mx, md->outIndex("SEND A"), fx, 0); fullAtOnce = false;
  for (auto& c : outs) { UiMod* b = byId(c.to); unplug(c); connect(mx, 0, b, c.toPort); }
  fullAtOnce = true; connect(fx, oi, mx, md->inIndex("RETURN")); fullAtOnce = false;
  for (auto& c : mods0) { UiMod* a = byId(c.from); unplug(c); modulate(a, mx, md->paramIndex("ret"), c.fromPort); }   // what moved MIX moves RETURN
  for (auto& m : midiMaps) if (!m.global && m.mod == id && m.key == "mix") { m.mod = mx->m->id; m.key = "ret"; m.engaged = false; }   // (a MIDI knob on it too)
  for (auto& u : mods) if (u->scn) for (auto& s : u->scn->s) if (s.on) { auto it = s.mods.find(id); if (it != s.mods.end() && mi < (int)it->second.p.size()) it->second.p[(size_t)mi] = 1; }   // SCENES: it stays fully wet
  fx->m->p[mi].store(1); lastTouched = mx->m->id; const size_t n = ins.size();
  status(d->name + " IS NOW ON SEND A: " + (n == 1 ? std::string("ITS SOUND HAS A CHANNEL") : std::to_string(n) + (n > 8 ? " SOUNDS (FROM 8 ON, THEY SHARE THE LAST CHANNEL)" : " SOUNDS, A CHANNEL EACH")), 5); changed(); }

void Ui::pointerUp(float sx, float sy) {
  if (stickyUsed) { stickyShift = 0; stickyUsed = false; shiftHeld = false; }
  const float msx = sx, msy = sy; if (drag.patch) { sx *= pz; sy *= pz; }   // (msx, msy: where on the menus' canvas, for a list it opens)
  const int wx = (int)sx + viewX, wy = (int)sy + viewY; const Drag d = drag; drag = Drag();
  if (d.kind == D_TEMPO) { changed(); return; }
  if (d.kind == D_KNOB) { if (d.moved) changed(); return; }
  if (d.kind == D_SIX && d.m) { if (!d.moved) { if (d.held) sixSet(*d.m, d.k, 3, sixAcc(d.m->m, d.k) ? 0.f : 1.f); else sixSet(*d.m, d.k, 2, d.m->m->seq[Module::si(d.k, 1)].load() < 0.5f ? 1.f : 0.f);   /* (with SHIFT: its accent) */ status(sixSay(*d.m, d.k, *eng, scaleOf(*d.m, *eng), keyOf(*d.m, *eng)), 1.5f); } changed(); return; }   // a tap: on, or off
  if (d.kind == D_PAN && !d.moved && !picked.empty()) { picked.clear(); status("NOTHING SELECTED", 1); return; }   // a tap on empty space lets the selection go
  if (d.kind == D_BOX) {   // every module the box touches joins the selection
    const int x0 = std::min(d.vx0, wx), x1 = std::max(d.vx0, wx), y0 = std::min(d.vy0, wy), y1 = std::max(d.vy0, wy); int n = 0;
    for (auto& up : mods) { const Geom g = geom(*up); if (up->x < x1 && up->x + g.w > x0 && up->y < y1 && up->y + g.h > y0 && !isPicked(up->m->id)) { picked.push_back(up->m->id); n++; } }
    status(picked.empty() ? std::string("NOTHING SELECTED (THE BOX TOUCHED NO MODULES)") : std::to_string(picked.size()) + " SELECTED: DRAG A TITLE TO MOVE THEM, RIGHT-CLICK FOR MORE", 3); (void)n; return; }
  if (d.kind == D_PARAM && !d.moved && !d.held && d.m && d.m->m->def->type == "stage" && !stageClipNames.empty() && (d.m->m->def->params[d.k].key == "clip" || d.m->m->def->params[d.k].key == "clipb")) {
    // VIDEO and VIDEO B: a tap offers the clips by name
    const bool b = d.m->m->def->params[d.k].key == "clipb"; Dropdown q; if (b) q.items.push_back("OFF"); for (auto& n : stageClipNames) q.items.push_back(n);
    q.x = (int)msx + 2; q.y = (int)msy + 2; const int id = d.m->m->id, k = d.k;
    q.pick = [this, id, k, b](int i) { UiMod* t = byId(id); if (!t || i < 0) return; const float v = (float)(b ? i : i + 1); t->m->p[k].store(v); changed(); };
    q.stay = true; openDropdown(q); return; }
  if (d.kind == D_PARAM && !d.moved && !d.held && d.m && picks(*d.m, d.k)) {   // one that picks from a list: a tap shows it
    Dropdown q; const int n = picks(*d.m, d.k); const bool six = n == 32; for (int i = 0; i < n; i++) q.items.push_back((six ? (i < 9 ? " " : "") + std::to_string(i + 1) + " " : std::string()) + pickName(*d.m, d.k, i)); q.cur = pickOf(*d.m, d.k, d.m->m->p[d.k].load());
    q.x = (int)msx + 2; q.y = (int)msy + 2; const int id = d.m->m->id, k = d.k; q.pick = [this, id, k](int i) { UiMod* t = byId(id); if (!t || i < 0 || i >= picks(*t, k)) return; t->m->p[k].store(pickAt(*t, k, i)); status(t->m->def->name + "  " + pickText(*t, k, t->m->p[k].load()), 1.5f); changed(); };
    q.stay = true; openDropdown(q); return; }
  if (d.kind == D_PARAM && !d.moved && !d.held && d.m) { tapRow(d.m, d.k); }   // a tap that didn't drag: three or more in rhythm set a speed row
  if (d.kind == D_SCENE) { drag = d; sceneDrag(wx, wy, true); drag = Drag(); return; }
  if (d.kind == D_LENS) { if (d.moved) changed(); else if (d.m && d.m->lens) status("THIS FRAME IS LENS " + std::to_string(d.m->lens->num) + "'S: DRAG ITS NUMBER TO MOVE IT, A CORNER TO SIZE IT", 4); return; }
  if (d.kind == D_NLOOP) { changed(); return; }
  if (d.kind == D_BROWSE) { if (!d.moved) browserPick(d.k); return; }
  if (d.kind == D_GRAB || d.kind == D_PULL) { selectCable(d.grab, sx, sy); return; }
  if (d.kind == D_MOVE && d.splice >= 0 && d.splice < (int)cables.size()) {   // drop an effect into a cable
    // only if you say so: dropping a module on a cable asks first. Then the cable crossfades over to the new route
    const UiCable c0 = cables[d.splice]; const int mid = d.m->m->id; changed();
    Dropdown q; q.items = {"INSERT INTO THIS CABLE?", "YES, INSERT IT", "NO, JUST PUT IT HERE"}; q.title = 0; q.x = (int)msx + 4; q.y = (int)msy + 4;
    q.pick = [this, c0, mid](int i) { if (i == 1) insertInto(c0, mid); };
    openDropdown(q); return; }
  if (d.kind == D_PARAM && !d.moved && !d.held && octaveJumps(d.m->m->def, d.m->m->def->params[d.k].key)) {
    // a tap on PITCH: jump by octaves (on Sample, pitch is speed, so the speeds are named too)
    const ModuleDef* df = d.m->m->def; const int k = d.k, id = d.m->m->id; const bool smp = df->type == "sample", grains = df->type == "looper";
    static const int V[5] = {-24, -12, 0, 12, 24};
    static const char* SMP[5] = {"QUARTER SPEED  -24", "HALF SPEED  -12", "NORMAL SPEED  0", "DOUBLE SPEED  +12", "4X SPEED  +24"};
    static const char* GRN[5] = {"-24  GRAINS 2 OCT DOWN", "-12  GRAINS 1 OCT DOWN", "0  AS RECORDED", "+12  GRAINS 1 OCT UP", "+24  GRAINS 2 OCT UP"};
    static const char* NRM[5] = {"-24  2 OCTAVES DOWN", "-12  1 OCTAVE DOWN", "0", "+12  1 OCTAVE UP", "+24  2 OCTAVES UP"};
    Dropdown z; z.x = mX(d.m->x - viewX + 30); z.y = mX(d.m->y - viewY + geom(*d.m).py + rowPx(*d.m, k) + 4);
    for (int i = 0; i < 5; i++) { z.items.push_back(smp ? SMP[i] : grains ? GRN[i] : NRM[i]); if ((int)std::lround(d.m->m->p[k].load()) == V[i]) z.cur = i; }
    z.pick = [this, id, k, smp](int i) { UiMod* t = byId(id); if (!t) return; t->m->p[k].store((float)V[i]);
      status(t->m->def->name + " " + t->m->def->params[k].label + " " + (smp ? std::string(SMP[i]) : std::to_string(V[i])), 2); changed(); };
    openDropdown(z); return; }
  if (d.kind == D_PARAM && !d.moved && !d.held) { const ParamDef& q = d.m->m->def->params[d.k]; status(d.m->m->def->name + "  " + statusLabel(*d.m, q) + "  " + valueText(*d.m, d.k, d.m->m->p[d.k].load(), eng->key.root.load()) + "  (DRAG, OR TAP - +)", 2.5f); return; }
  if (d.kind == D_MOVE && !d.moved && d.m && d.m->m->def->type == "tombola") {   // TOMBOLA: a tap on SHAKE (its input's name, or the drum's corner) shakes it
    const int si = d.m->m->def->inIndex("SHAKE"), ly = d.oy, lx = d.ox; if (si >= 0 && ly >= jackY(si) - 3 && ly <= jackY(si) + 3 && lx < 40) { eng->action(d.m->m->id, "shake"); d.m->shakeT = 0.25f; status("SHAKE!", 1.5f); return; } }
  if (d.kind == D_MOVE || d.kind == D_PARAM || d.kind == D_XFADE || d.kind == D_STEP) { changed(); return; }
  if (d.kind != D_CABLE) return;
  bool made = false;
  [&]() {
  if (!d.rev && d.from.type == PType::Mod) {   // a mod cable goes onto a setting
    int lx, ly; UiMod* u = hit(wx, wy, lx, ly); int pj = u ? paramAt(u, ly) : -1;
    { const JackHit sk = jackAt(wx, wy, 4); if (sk.u && sk.param >= 0) { u = sk.u; pj = sk.param; } }   // dropped on a socket
    if (u && pj >= 0 && !modulatable(u->m->def->params[pj])) { status(u->m->def->params[pj].label + (u->m->def->params[pj].noMod ? " IS A SETTING: IT CAN'T BE MODULATED" : " IS A CHOICE, NOT A LEVEL: IT CAN'T BE MODULATED")); return; }
    if (u && pj >= 0 && u != d.from.u) { if (modulate(d.from.u, u, pj, d.from.out ? d.from.port : -1)) { status(d.from.u->m->def->name + " NOW MOVES " + u->m->def->name + " " + u->m->def->params[pj].label); made = true; } }
    else status("DROP A MOD CABLE ON A SETTING");
    return;
  }
  JackHit j = jackAt(wx, wy); if (!j.u) j = jackAt(wx, wy, 6);   // a little forgiving: near enough to a jack counts
  if (!j.u) return;
  if (j.type != d.from.type) { status(std::string("THAT ") + (j.out ? "OUTPUT" : "INPUT") + " TAKES A DIFFERENT KIND OF CABLE"); return; }
  if (d.rev && d.from.param >= 0) { if (j.out && j.u != d.from.u && modulate(j.u, d.from.u, d.from.param, j.port)) { status(j.u->m->def->name + " NOW MOVES " + d.from.u->m->def->name + " " + d.from.u->m->def->params[d.from.param].label); made = true; } return; }
  if (!d.rev && j.param >= 0) return;
  bool ok = false;
  if (!d.rev && !j.out) { ok = connect(d.from.u, d.from.port, j.u, j.port); if (ok && j.port == KEY_PORT && j.u->m->def->type == "tracker") { const int fk = j.u->m->def->paramIndex("fkey"); if (j.u->m->p[fk].load() < 0.5f) { verbTypeSet(j.u, fk, 0, 1); j.u->m->p[fk].store(1); } } }   // (a key plugged into a TRACKER: it follows it)
  else if (d.rev && j.out) ok = connect(j.u, j.port, d.from.u, d.from.port);
  made = ok;
  }();
  if (made) { if (d.hasOrig) { unplug(d.orig); status("MOVED THE CABLE", 2); } changed(); }
  else if (d.hasOrig) status("NOT MOVED. TO TAKE A CABLE OUT: TAP IT, THEN UNPLUG", 3);
}

}  // namespace tb

namespace tb {
// ---------------- MIDI LEARN ----------------
// A message from a device, on the screen's thread. While learning, messages are only gathered (learnDecide reads them); otherwise
// each mapping that listens for it moves its control. NRPN arrives in parts (99 and 98 name the parameter, 6 and 38 carry the value)
static bool relMode(int mode) { return mode >= 1 && mode <= 3; }
static int relDelta(int mode, int v) { return mode == 1 ? v - 64 : mode == 2 ? (v < 64 ? v : v - 128) : (v < 64 ? v : -(v - 64)); }
static std::string devShort(const std::string& n, size_t len = 14) { std::string s = n; for (auto& ch : s) ch = (char)std::toupper((unsigned char)ch); if (s.size() > len) s = s.substr(0, len); return s; }

void Ui::midiIn(int dev, unsigned char st, unsigned char d1, unsigned char d2) {
  { // the MONITOR: what arrived, in words
    const std::string dn = dev >= 0 && dev < (int)midiDevNames.size() ? devShort(midiDevNames[dev], 24) : std::string("?"); const int ty = st & 0xF0, ch = (st & 15) + 1; char b[64] = "";
    if (st == 0xFA) std::snprintf(b, 64, "START"); else if (st == 0xFB) std::snprintf(b, 64, "CONTINUE"); else if (st == 0xFC) std::snprintf(b, 64, "STOP");
    else if (ty == 0x90 && d2 > 0) std::snprintf(b, 64, "NOTE %s (%d) VEL %d, CH %d", noteName(d1).c_str(), d1, d2, ch);
    else if (ty == 0x80 || ty == 0x90) std::snprintf(b, 64, "NOTE OFF %s, CH %d", noteName(d1).c_str(), ch);
    else if (ty == 0xB0) std::snprintf(b, 64, "CC %d = %d, CH %d", d1, d2, ch);
    else if (ty == 0xE0) std::snprintf(b, 64, "PITCH BEND %d, CH %d", d2 * 128 + d1, ch);
    else if (ty == 0xC0) std::snprintf(b, 64, "PROGRAM %d, CH %d", d1 + 1, ch);
    else if (ty == 0xD0) std::snprintf(b, 64, "PRESSURE %d, CH %d", d1, ch);
    else if (ty == 0xA0) std::snprintf(b, 64, "KEY PRESSURE %s %d, CH %d", noteName(d1).c_str(), d2, ch);
    if (b[0]) { midiLog.push_back(std::string(b) + "  " + dn); if (midiLog.size() > 14) midiLog.erase(midiLog.begin()); } }
  if (st >= 0xF0) return;   // start, stop and the like: not for mapping
  const int ty = st & 0xF0, ch = st & 15;
  if (ty != 0xB0 && ty != 0x90 && ty != 0x80 && ty != 0xE0) return;
  if (learnMod) { if (learnSeen.empty() && ty == 0x80) return; learnSeen.push_back({dev, st, d1, d2}); if (learnWait < 0) learnWait = 0.6f; return; }   // gather for a moment, then decide
  const std::string dn = dev >= 0 && dev < (int)midiDevNames.size() ? midiDevNames[dev] : std::string();
  auto devOk = [&](const MidiMap& m) {   // the same device; or the mapped one isn't here (another computer, say): any
    if (m.dev.empty() || m.dev == dn) return true; return std::find(midiDevNames.begin(), midiDevNames.end(), m.dev) == midiDevNames.end(); };
  bool given = false; for (auto& m : midiMaps) if (m.ch == ch && devOk(m) && m.num == d1 && ((m.kind == 0 && ty == 0xB0) || (m.kind == 1 && (ty == 0x90 || ty == 0x80))) && (m.gType == "#app" || mapMod(m))) given = true;
  if (!given && sixLearn == 0 && knobsMidi(dev, st, d1, d2)) return;   // KNOBS that are patched
  if (!given && sixteenMidi(dev, st, d1, d2)) return;   // a SIXTEEN's knobs (but for any that MIDI LEARN gave to something else)
  // NRPN: keep track of which parameter each device and channel is talking about
  int nrpnNum = -1; int nrpnPart = 0; int nrpnDelta = 0;
  if (ty == 0xB0 && dev >= 0 && dev < 8) { Nrpn& n = nrpn[dev][ch];
    if (d1 == 99) { n.pm = d2; return; } if (d1 == 98) { n.pl = d2; return; }
    if (n.pm >= 0 && n.pl >= 0 && (d1 == 6 || d1 == 38 || d1 == 96 || d1 == 97)) { nrpnNum = n.pm * 128 + n.pl; nrpnPart = d1 == 6 ? 1 : d1 == 38 ? 2 : 0; if (d1 == 96) nrpnDelta = 1; if (d1 == 97) nrpnDelta = -1; if (d1 == 6) n.dm = d2; } }
  for (auto& m : midiMaps) { if (m.ch != ch || !devOk(m)) continue;
    switch (m.kind) {
      case 0: if (ty != 0xB0) break;
        if (m.mode == 4) { if (d1 == m.num) { m.msb = d2; mapApply(m, d2 / 127.f, 0, -1); } else if (d1 == m.num + 32 && m.msb >= 0) mapApply(m, (m.msb * 128 + d2) / 16383.f, 0, -1); break; }
        if (d1 != m.num) break;
        if (relMode(m.mode)) mapApply(m, -1, relDelta(m.mode, d2), -1); else mapApply(m, d2 / 127.f, 0, -1);
        break;
      case 1: if ((ty == 0x90 || ty == 0x80) && d1 == m.num) mapApply(m, -1, 0, ty == 0x90 && d2 > 0 ? 1 : 0); break;
      case 2: if (nrpnNum != m.num) break;
        if (nrpnDelta) { mapApply(m, -1, nrpnDelta, -1); break; }
        if (nrpnPart == 1) { m.msb = d2; mapApply(m, m.lsbSeen ? d2 * 128 / 16383.f : d2 / 127.f, 0, -1); }
        else if (nrpnPart == 2 && m.msb >= 0) { m.lsbSeen = true; mapApply(m, (m.msb * 128 + d2) / 16383.f, 0, -1); }
        break;
      case 3: if (ty == 0xE0) mapApply(m, (d2 * 128 + d1) / 16383.f, 0, -1); break; }
  }
}

UiMod* Ui::mapMod(MidiMap& m) {
  if (!m.global) return byId(m.mod);
  if (m.mod) if (UiMod* u = byId(m.mod)) if (u->m->def->type == m.gType) return u;
  int n = 0; for (auto& up : mods) if (up->m->def->type == m.gType) { if (n == m.gNth) { m.mod = up->m->id; return up.get(); } n++; }   // EVERY SESSION: the nth of its type here
  return nullptr; }

float Ui::mapValue(MidiMap& m) {
  UiMod* u = mapMod(m); if (!u) return 0;
  if (m.key == "#bypass") return u->m->bypass.load() ? 1.f : 0.f; if (m.key == "#mute") return u->m->mute.load() ? 1.f : 0.f; if (m.key == "#solo") return u->m->solo.load() ? 1.f : 0.f;
  const int k = u->m->def->paramIndex(m.key); if (k < 0) return 0; const ParamDef& q = u->m->def->params[k]; const float v = u->m->p[k].load();
  if (isStepEdit(q.key) && q.opts.empty()) { const int lo = q.key == "enote" || q.key == "elen" || q.key == "echn" ? 0 : 1, top = editTop(*u, q.key); return top > lo ? clampf((v - lo) / (top - lo), 0, 1) : 0.f; }
  if (q.act) return 0; if (!q.opts.empty()) return q.opts.size() > 1 ? clampf(v / (float)(q.opts.size() - 1), 0, 1) : 0.f;
  return clampf(q.toNorm(v), 0, 1); }

// move the control: v an absolute 0..1 (or -1), delta relative steps, press a button going down (1) or up (0) (or -1)
void Ui::mapApply(MidiMap& m, float v, int delta, int press) {
  if (m.gType == "#app") { if (m.key != "#blend" || blendAt < 0) return;
    if (m.kind == 1) { if (press == 1 && onBlendPause) onBlendPause(); return; }
    float nv; if (delta) nv = clampf(blendAt + delta / 128.f, 0, 1);
    else if (v >= 0) { if (!m.engaged) { if (std::fabs(v - blendAt) < 0.02f || (m.hw >= 0 && (m.hw - blendAt) * (v - blendAt) <= 0)) m.engaged = true;
        m.hw = v; if (!m.engaged) { status(std::string("BLEND: TURN ") + (v < blendAt ? "UP" : "DOWN") + " TO PICK IT UP", 1.2f); return; } }
      m.hw = v; nv = v; }
    else return;
    if (onBlendSet) onBlendSet(nv); blendAt = nv; return; }
  UiMod* u = mapMod(m); if (!u) return; const ModuleDef* d = u->m->def;
  if (press < 0 && v >= 0 && !relMode(m.mode)) { const bool on = v >= 0.5f; press = on != m.down ? (on ? 1 : 0) : -1; m.down = on; }   // a value as a button: crossing the middle presses and lets go
  else if (press >= 0) m.down = press == 1;
  const int res = m.mode == 4 || m.kind >= 2 ? 16383 : 127;
  auto done = [&] { m.fb = (int)std::lround(mapValue(m) * res); midiQuiet = 0.5f; };   // (what it was set to needn't go back to the device)
  if (m.key[0] == '#') {   // M, B and S: a button press turns it over; a value or a turn sets it
    std::atomic<bool>& f = m.key == "#bypass" ? u->m->bypass : m.key == "#mute" ? u->m->mute : u->m->solo; bool want = f.load();
    if (m.kind == 1 || (press == 1 && v < 0)) { if (press != 1) return; want = !want; }
    else if (delta) want = delta > 0; else if (press == 1) want = !want; else return;
    f.store(want); status(d->name + (m.key == "#bypass" ? (want ? "  BYPASS" : "  BACK IN") : m.key == "#mute" ? (want ? "  MUTED" : "  ON") : (want ? "  SOLO" : "  SOLO OFF")), 1.2f); done(); return; }
  const int k = d->paramIndex(m.key); if (k < 0) return; const ParamDef& q = d->params[k]; const float v0 = u->m->p[k].load();
  auto set = [&](float nv) { if (nv == v0) return; takeOwnTempo(u, k, *eng); verbTypeSet(u, k, v0, nv); u->m->p[k].store(nv); clockToTempo(u, k, *eng); u->valK = k; u->valT = 1.2f;
    status(d->name + "  " + statusLabel(*u, q) + "  " + valueText(*u, k, nv, eng->key.root.load()), 1.2f); };
  if (isStepEdit(q.key)) {   // one step at a time. A knob sending positions moves these by how far it's turned, not to where it is, so nothing jumps when another step is chosen
    editPull(*u); const float a = u->m->p[k].load();
    if (!q.opts.empty()) { float w = a; if (m.kind == 1 || (press == 1 && v < 0)) { if (press != 1) return; w = 1 - a; } else if (delta) w = delta > 0 ? 1.f : 0.f; else if (press == 1) w = 1 - a; else return; editPut(*u, k, w); done(); return; }
    if (m.kind == 1) { if (press != 1 || (q.key != "estp" && q.key != "ecol")) return; editPut(*u, k, a >= editTop(*u, q.key) ? 1.f : a + 1); done(); return; }   // a button: the next step (or column)
    if (delta) { editPut(*u, k, a + delta * (q.key == "evel" || q.key == "echn" ? 2 : 1)); done(); return; }
    if (v < 0) return; if (m.told >= 0) { if (std::fabs(v - m.told) < 0.1f) m.hw = m.told; m.told = -1; }   // (told where to be: if it's near there, it listened)
    if (m.hw < 0) { m.hw = v; return; } const float mv = v - m.hw; m.hw = v; if (std::fabs(a - m.last) > 0.01f) m.acc = 0;
    const int lo = q.key == "enote" || q.key == "elen" || q.key == "echn" ? 0 : 1, top = editTop(*u, q.key); const float span = (float)std::max(1, top - lo), at = (a - lo) / span + m.acc, was = v - mv;   // what's left of the knob covers what's left of the range
    const float to = clampf(mv > 0 ? at + (1 - at) * std::min(1.f, mv / std::max(1e-4f, 1 - was)) : at + at * std::max(-1.f, mv / std::max(1e-4f, was)), 0, 1); const float nv = (float)(lo + std::lround(to * span)); m.acc = to - (nv - lo) / span; m.last = nv;
    if (nv != a) editPut(*u, k, nv); done(); return; }
  if (q.act) {   // a button (RECORD, CLEAR...): on the press, as a tap would
    if (press != 1 && !(delta > 0)) return;
    if (q.key == "clear" && u->clearAsk <= 0) { u->clearAsk = 2.5f; status(d->name + ": PRESS AGAIN TO CLEAR", 2.5f); return; }
    if (q.key == "clear") u->clearAsk = 0;
    if (d->type == "tracker" && q.key == "clear") return;   // (that one only from the screen: it wipes every step)
    if ((d->type == "sixteen" || d->type == "knobs") && q.key == "learn") { startSixLearn(u); done(); return; }
    if (sceneAct(u, q.key)) { done(); return; } if (onAction && onAction(u, q.key)) { done(); return; } eng->action(u->m->id, q.key); status(d->name + "  " + q.label, 1.2f); done(); return; }
  if (!q.opts.empty()) { const int n = (int)q.opts.size(); int i = (int)std::lround(v0);
    if (m.kind == 1 || (press == 1 && v < 0)) { if (press != 1) return; i = n == 2 ? 1 - i : (i + 1) % n; }   // a button: on/off, or the next one round
    else if (delta) { m.acc += delta; while (m.acc >= 2) { i++; m.acc -= 2; } while (m.acc <= -2) { i--; m.acc += 2; } i = std::max(0, std::min(n - 1, i)); }   // a turn: two clicks a step
    else if (v >= 0) { const int want = std::min(n - 1, (int)(v * n)); if (!m.engaged) { if (want == i) m.engaged = true; else { status(d->name + "  " + q.label + ": TURN TO " + q.opts[i] + " TO PICK IT UP", 1.2f); return; } } i = want; }
    else return;
    set((float)i); done(); return; }
  // a level
  if (m.kind == 1) {   // a button on a level: a speed row takes taps; others go to their lowest and back
    if (press != 1) return; if (tapRow(u, k)) { done(); return; } if (tapKind(d, q)) { status(d->name + "  " + q.label + ": KEEP TAPPING", 1); return; }
    if (q.toNorm(v0) > 0.001f) { m.keep = v0; set(q.fromNorm(0)); } else set(m.keep > 0 ? m.keep : q.def); done(); return; }
  float nv;
  if (delta && picks(*u, k)) nv = pickMove(*u, k, v0, delta > 0 ? 1 : -1);   // (a click is a choice)
  else if (delta) { const float n0 = q.toNorm(v0); nv = q.step > 0 ? clampf(v0 + delta * q.step * (q.rev ? -1 : 1), std::min(q.min, q.max), std::max(q.min, q.max)) : q.fromNorm(clampf(n0 + delta / 128.f, 0, 1)); }
  else if (v >= 0) {
    const float cur = q.toNorm(v0);
    if (!m.engaged) {   // PICKUP: the knob takes over once it reaches where the control is (so nothing jumps)
      if (std::fabs(v - cur) < 0.02f || (m.hw >= 0 && (m.hw - cur) * (v - cur) <= 0)) m.engaged = true;
      m.hw = v; if (!m.engaged) { status(d->name + "  " + q.label + ": TURN " + (v < cur ? "UP" : "DOWN") + " TO PICK IT UP", 1.2f); return; } }
    m.hw = v; nv = q.fromNorm(v); }
  else return;
  if (q.step > 0) nv = std::round(nv / q.step) * q.step;
  set(nv); done();
}

// the control's value back to the device, so its encoders and display match the screen
void Ui::mapSend(MidiMap& m, float v) {
  if (!onMidiSend || m.dev.empty()) return; unsigned char b[12]; int n = 0; const int ch = m.ch & 15;
  if (m.kind == 0 && m.mode == 0) { b[0] = (unsigned char)(0xB0 | ch); b[1] = (unsigned char)m.num; b[2] = (unsigned char)std::lround(v * 127); n = 3; }
  else if (m.kind == 0 && m.mode == 4) { const int x = (int)std::lround(v * 16383); b[0] = (unsigned char)(0xB0 | ch); b[1] = (unsigned char)m.num; b[2] = (unsigned char)(x >> 7); b[3] = (unsigned char)(0xB0 | ch); b[4] = (unsigned char)(m.num + 32); b[5] = (unsigned char)(x & 127); n = 6; }
  else if (m.kind == 2) { const int x = m.lsbSeen ? (int)std::lround(v * 16383) : (int)std::lround(v * 127) * 128; const unsigned char c = (unsigned char)(0xB0 | ch);
    unsigned char t[12] = {c, 99, (unsigned char)(m.num >> 7), c, 98, (unsigned char)(m.num & 127), c, 6, (unsigned char)(x >> 7), c, 38, (unsigned char)(x & 127)}; std::copy(t, t + 12, b); n = m.lsbSeen ? 12 : 9; }
  else if (m.kind == 3) { const int x = (int)std::lround(v * 16383); b[0] = (unsigned char)(0xE0 | ch); b[1] = (unsigned char)(x & 127); b[2] = (unsigned char)(x >> 7); n = 3; }
  else return;   // relative turns and buttons: nothing to show back
  if (onMidiSend(m.dev, b, n)) m.engaged = true;   // the device now shows where the control is: no need to pick it up
}

void Ui::midiFrame(float dt) {
  for (auto& up : mods) { if (up->m->seq) editPull(*up); if (up->m->turns) knobSync(*up); }
  for (auto& up : mods) if (up->sixHold > 0) up->sixHold -= dt;
  if (sixLearn) { UiMod* u = byId(sixLearn); sixLearnT -= dt;
    if (u && u->m->turns && sixStage == 1 && sixLearnT <= 0) { sixLearn = 0; status("KNOBS LEARNED, TURNS ONLY: NO PUSH CAME. TWO TAPS ON A KNOB HERE PUT IT BACK", 7); changed(); }
    else if (u && sixStage == 1 && sixLearnT <= 0) { sixLearn = 0; status("SIXTEEN LEARNED, TURNS ONLY: NO PUSH CAME. TAP A STEP HERE TO SWITCH IT ON OR OFF", 7); changed(); }
    else if (!u || sixLearnT <= 0) { sixLearn = 0; status(std::string(u && u->m->turns ? "LEARN KNOBS" : "LEARN 64 STEPS") + ": NOTHING CAME, SO NOTHING CHANGED", 3); }
    else if (sixWait >= 0 && (sixWait -= dt) < 0) {   // the first knob, turned: its channel, number, and how it sends turns
      std::vector<Seen> s; s.swap(sixSeen); sixWait = -1; const int ch = s[0].st & 15, cc = s[0].d1; std::vector<int> v; for (auto& x : s) if ((x.st & 15) == ch && x.d1 == cc) v.push_back(x.d2);
      int same = 0; for (size_t i = 1; i < v.size(); i++) if (v[i] == v[i - 1]) same++; auto all = [&](auto f) { for (int x : v) if (!f(x)) return false; return true; }; int mode = 0;
      const bool endStop = !v.empty() && std::all_of(v.begin(), v.end(), [&](int x) { return x == v[0]; }) && (v[0] == 0 || v[0] == 127);   // a position knob turned against its end: the same 0 or 127 again, not turns
      if (v.size() >= 3 && !endStop && same * 2 >= (int)v.size() - 1) { if (all([](int x) { return x >= 49 && x <= 79 && x != 64; })) mode = 1; else if (all([](int x) { return (x >= 1 && x <= 15) || (x >= 113 && x <= 127); })) mode = 2; else if (all([](int x) { return (x >= 1 && x <= 15) || (x >= 65 && x <= 79); })) mode = 3; }
      set(u, "mch", (float)ch); set(u, "tcc", (float)cc); set(u, "tmode", (float)mode); u->dev = s[0].dev >= 0 && s[0].dev < (int)midiDevNames.size() ? midiDevNames[s[0].dev] : std::string();
      if (u->m->turns) { KnobSet& K = knobSet; K.dev = u->dev; K.ch = ch; K.cc = cc; K.mode = mode; K.pk = 0; K.pn = -1; knobSetDirty = true; std::fill(kAddr, kAddr + 64, 0); std::fill(kTold, kTold + 64, 0); std::fill(kKnown, kKnown + 64, false); }   // (the turns are enough: some controllers' pushes send nothing)
      sixStage = 1; sixLearnT = 15; status(std::string(u->m->turns ? "LEARN KNOBS" : "LEARN 64 STEPS") + ": NOW PUSH THAT SAME KNOB DOWN (CC " + std::to_string(cc) + ", CHANNEL " + std::to_string(ch + 1) + (mode ? ", TURNS" : ", POSITIONS") + ")", 15); } }
  if (learnMod) { learnT -= dt; if (learnWait >= 0 && (learnWait -= dt) < 0) learnDecide(); else if (learnT <= 0) { cancelLearn(); const std::string shut = midiShut(); if (shut.empty()) status("MIDI LEARN: NOTHING CAME, SO NOTHING CHANGED", 3); else status("NOTHING CAME. " + shut + " CAN'T BE OPENED: ANOTHER PROGRAM MAY BE USING IT", 8); } }
  if (midiQuiet > 0 && (midiQuiet -= dt) <= 0) changed();   // a run of knob turns: saved (and one step to undo) once it settles
  fbT -= dt; if (fbT > 0) return; fbT = 0.03f;
  if (blendAt >= 0 && !blendWas) for (auto& m : midiMaps) if (m.gType == "#app") { m.engaged = relMode(m.mode); m.hw = -1; m.fb = -1; }
  blendWas = blendAt >= 0;
  if (!midiFeedback) return;
  for (auto& m : midiMaps) if (m.gType == "#app" && blendAt >= 0) { const int res = m.mode == 4 || m.kind >= 2 ? 16383 : 127; const int qv = (int)std::lround(blendAt * res); if (qv != m.fb) { m.fb = qv; mapSend(m, blendAt); } }
  if (knobSet.cc >= 0 && knobSet.mode == 0 && !knobSet.dev.empty() && onMidiSend && (kBack -= 0.03f) <= 0) { kBack = 0; int sent = 0;   // KNOBS, if they send positions: told where their settings are, once they're still, so there's always room to turn either way
    for (auto& up : mods) { UiMod& u = *up; if (!u.m->turns || u.m->mute.load()) continue; const int base = ((int)std::lround(sixV(u, "group")) - 1) * 16;
      for (int i = 0; i < 16 && sent < 8; i++) { const auto cs = knobCables(u, i); if (cs.empty()) continue; const int n = base + i; if (n < 16 && !kAddr[n]) kAddr[n] = (knobSet.ch << 8 | (knobSet.cc + n)) + 1; if (!kAddr[n]) continue; UiMod* t = byId(cables[(size_t)cs[0]].to); if (!t) continue;
        const int k = cables[(size_t)cs[0]].toParam, want = std::max(0, std::min(127, (int)std::lround(clampf(t->m->def->params[(size_t)k].toNorm(t->m->p[k].load()), 0, 1) * 127))); if (kTold[n] ? kTold[n] - 1 == want : kKnown[n] && kLast[n] == want) continue;
        const uint8_t b[3] = {(uint8_t)(0xB0 | ((kAddr[n] - 1) >> 8)), (uint8_t)((kAddr[n] - 1) & 127), (uint8_t)want}; sent++; if (!onMidiSend(knobSet.dev, b, 3)) break; if (!kTold[n]) kOld[n] = kKnown[n] ? kLast[n] : want; kTold[n] = want + 1; kLast[n] = want; kKnown[n] = true; } } }
  for (auto& up : mods) { UiMod& u = *up; if (u.m->def->type != "sixteen" || u.dev.empty() || !onMidiSend || std::lround(sixV(u, "tmode")) != 0 || sixV(u, "mch") < 0 || sixV(u, "tcc") < 0) continue; if ((u.sixBack -= 0.03f) > 0) continue; u.sixBack = 0;   // SIXTEEN's knobs, if they send positions: told where their notes are in RANGE, once they're still, so there's always room to turn either way
    const float top = (float)(std::max(1, (int)std::lround(sixV(u, "range"))) * (int)scales()[scaleOf(u, *eng)].steps.size()); int sent = 0;
    for (int i = 0; i < 64 && sent < 8; i++) { if (i < 16 && !u.sixAddr[i]) u.sixAddr[i] = ((int)sixV(u, "mch") << 8 | ((int)sixV(u, "tcc") + i)) + 1; if (!u.sixAddr[i] || u.sixDown[i]) continue;
      { bool given = false; for (auto& m : midiMaps) if (m.kind == 0 && ((m.ch & 15) << 8 | m.num) + 1 == u.sixAddr[i] && mapMod(m)) given = true; if (given || knobTaken(u.sixAddr[i])) continue; }   // (MIDI LEARN gave that knob to something else)
      const int want = std::max(0, std::min(127, (int)std::lround(std::max(0.f, u.m->seq[Module::si(i, 0)].load()) / top * 127))); if (u.sixTold[i] ? u.sixTold[i] - 1 == want : u.sixKnown[i] && u.sixLast[i] == want) continue;
      const uint8_t b[3] = {(uint8_t)(0xB0 | ((u.sixAddr[i] - 1) >> 8)), (uint8_t)((u.sixAddr[i] - 1) & 127), (uint8_t)want}; sent++; if (!onMidiSend(u.dev, b, 3)) break;
      if (!u.sixTold[i]) u.sixOld[i] = u.sixKnown[i] ? u.sixLast[i] : want; u.sixTold[i] = want + 1; u.sixLast[i] = want; u.sixKnown[i] = true; u.sixAcc[i] = 0; } }
  for (auto& m : midiMaps) { if (!mapMod(m)) continue; const int res = m.mode == 4 || m.kind >= 2 ? 16383 : 127; const float v = mapValue(m); const int qv = (int)std::lround(v * res);
    if (qv != m.fb) { m.fb = qv; mapSend(m, v); if (isStepEdit(m.key) && m.engaged) { m.told = v; m.engaged = false; } } }
}

std::string Ui::midiShut() const { for (auto& d : midiDevs) if (d.input && d.on && !d.open && d.name.find("Timbient Modules") == std::string::npos) { std::string t = d.name.substr(0, 24); for (auto& ch : t) ch = (char)std::toupper((unsigned char)ch); return t; } return {}; }
void Ui::startLearnBlend() { learnMod = -1; learnKey = "#blend"; learnT = 12; learnWait = -1; learnSeen.clear(); status("MIDI LEARN  THE BLEND: MOVE A KNOB OR SLIDER (ESCAPE: CANCEL)", 12); }
void Ui::startLearn(UiMod* u, const std::string& key) {
  learnMod = u->m->id; learnKey = key; learnT = 12; learnWait = -1; learnSeen.clear();
  std::string lab = key == "#bypass" ? "BYPASS" : key == "#mute" ? "MUTE" : key == "#solo" ? "SOLO" : u->m->def->params[u->m->def->paramIndex(key)].label;
  status("MIDI LEARN " + u->m->def->name + "  " + lab + ": MOVE A KNOB OR PRESS A BUTTON (ESCAPE: CANCEL)", 12); }

// what came in while learning: which control, and how it sends
void Ui::learnDecide() {
  const bool app = learnMod == -1; learnWait = -1; UiMod* u = app ? nullptr : byId(learnMod); std::vector<Seen> seen; seen.swap(learnSeen); const std::string key = learnKey; learnMod = 0;
  if ((!u && !app) || seen.empty()) return;
  const int dev = seen[0].dev, ch = seen[0].st & 15; MidiMap m; m.dev = dev >= 0 && dev < (int)midiDevNames.size() ? midiDevNames[dev] : std::string(); m.ch = ch;
  std::vector<Seen> s; for (auto& x : seen) if (x.dev == dev && (x.st & 15) == ch) s.push_back(x);
  int pm = -1, pl = -1; bool nrpnSeen = false, lsb38 = false, note = false, pb = false;
  for (auto& x : s) { const int ty = x.st & 0xF0; if (ty == 0xB0 && x.d1 == 99) { pm = x.d2; nrpnSeen = true; } if (ty == 0xB0 && x.d1 == 98) { pl = x.d2; nrpnSeen = true; } if (ty == 0xB0 && x.d1 == 38) lsb38 = true;
    if (ty == 0x90 && x.d2 > 0) note = true; if (ty == 0xE0) pb = true; }
  if (nrpnSeen && pm >= 0 && pl >= 0) { m.kind = 2; m.num = pm * 128 + pl; m.lsbSeen = lsb38; }
  else if (note) { m.kind = 1; for (auto& x : s) if ((x.st & 0xF0) == 0x90 && x.d2 > 0) { m.num = x.d1; break; } }
  else if (pb) m.kind = 3;
  else { int cc = -1; for (auto& x : s) if ((x.st & 0xF0) == 0xB0) { cc = x.d1; break; } if (cc < 0) return; m.kind = 0; m.num = cc;
    bool pair = false; if (cc < 32) for (auto& x : s) if ((x.st & 0xF0) == 0xB0 && x.d1 == cc + 32) pair = true;
    if (pair) m.mode = 4;
    else { std::vector<int> v; for (auto& x : s) if ((x.st & 0xF0) == 0xB0 && x.d1 == cc) v.push_back(x.d2);
      int same = 0; for (size_t i = 1; i < v.size(); i++) if (v[i] == v[i - 1]) same++;
      auto all = [&](auto f) { for (int x : v) if (!f(x)) return false; return true; };
      if (v.size() >= 3 && same * 2 >= (int)v.size() - 1) {   // the same few values again and again: an encoder sending turns, not a position
        if (all([](int x) { return x >= 49 && x <= 79 && x != 64; })) m.mode = 1;
        else if (all([](int x) { return (x >= 1 && x <= 15) || (x >= 113 && x <= 127); })) m.mode = 2;
        else if (all([](int x) { return (x >= 1 && x <= 15) || (x >= 65 && x <= 79); })) m.mode = 3; } } }
  m.mod = app ? 0 : u->m->id; m.key = key; m.engaged = relMode(m.mode) || m.kind == 1;
  if (app) { m.global = true; m.gType = "#app"; m.engaged = relMode(m.mode); midiMaps.erase(std::remove_if(midiMaps.begin(), midiMaps.end(), [](const MidiMap& o) { return o.gType == "#app" && o.key == "#blend"; }), midiMaps.end()); }
  // one source can move several controls; a control has one source
  for (size_t i = 0; i < midiMaps.size() && !app; i++) if (mapMod(midiMaps[i]) == u && midiMaps[i].key == key) { const bool g = midiMaps[i].global; if (g) { m.global = true; m.gType = midiMaps[i].gType; m.gNth = midiMaps[i].gNth; } midiMaps.erase(midiMaps.begin() + i); break; }
  std::string also; for (auto& o : midiMaps) if (o.dev == m.dev && o.ch == m.ch && o.kind == m.kind && o.num == m.num) { also = mapTarget(o); break; }
  midiMaps.push_back(m); MidiMap& mm = midiMaps.back(); mm.fb = -1;   // (its value goes to the device on the next frame)
  static const char* MODE[5] = {"", "  (TURNS, ROUND 64)", "  (TURNS)", "  (TURNS, SIGN AND SIZE)", "  (FINE: 14-BIT)"};
  status("MIDI: " + mapSource(mm) + " NOW MOVES " + mapTarget(mm) + (mm.kind == 0 ? MODE[mm.mode] : "") + (also.empty() ? "" : "  (IT ALSO MOVES " + also + ")"), 5);
  changed(); if (mm.global && onGlobalMaps) onGlobalMaps();
}

const Ui::MidiMap* Ui::mapFor(const UiMod& u, const std::string& key) const {
  for (auto& m : midiMaps) if (m.key == key && (m.mod == u.m->id || (!m.global && false))) return &m;
  for (auto& m : midiMaps) if (m.global && m.key == key && m.gType == u.m->def->type) { int n = 0; for (auto& up : mods) if (up->m->def->type == m.gType) { if (up.get() == &u) { if (n == m.gNth) return &m; break; } n++; } }
  return nullptr; }

void Ui::forgetMap(const UiMod& u, const std::string& key) {
  const MidiMap* f = mapFor(u, key); if (!f) return; const bool g = f->global; midiMaps.erase(midiMaps.begin() + (f - midiMaps.data())); changed(); if (g && onGlobalMaps) onGlobalMaps(); }

std::string Ui::mapSource(const MidiMap& m) const {
  char b[48]; if (m.kind == 0) std::snprintf(b, 48, "CC %d", m.num); else if (m.kind == 1) std::snprintf(b, 48, "NOTE %d", m.num); else if (m.kind == 2) std::snprintf(b, 48, "NRPN %d", m.num); else std::snprintf(b, 48, "PITCH BEND");
  return std::string(b) + " CH " + std::to_string(m.ch + 1) + (m.dev.empty() ? "" : " " + devShort(m.dev)); }

std::string Ui::mapTarget(const MidiMap& m) const {
  if (m.gType == "#app") return "THE BLEND";
  UiMod* u = const_cast<Ui*>(this)->mapMod(const_cast<MidiMap&>(m)); if (!u) return m.global ? m.gType + " (NOT IN THIS SESSION)" : "(GONE)";
  std::string lab = m.key == "#bypass" ? "BYPASS" : m.key == "#mute" ? "MUTE" : m.key == "#solo" ? "SOLO" : m.key;
  if (m.key[0] != '#') { const int k = u->m->def->paramIndex(m.key); if (k >= 0) lab = u->m->def->params[k].label; }
  return u->m->def->name + " " + lab; }

Json Ui::midiMapsJson(bool global) const {
  Json a = Json::array();
  for (auto& m : midiMaps) { if (m.global != global) continue; if (!global && !const_cast<Ui*>(this)->byId(m.mod)) continue;
    Json e = Json::object(); e.set("dev", Json::string(m.dev)); e.set("ch", Json::number(m.ch)); e.set("kind", Json::number(m.kind)); e.set("num", Json::number(m.num)); e.set("mode", Json::number(m.mode)); e.set("key", Json::string(m.key));
    if (m.lsbSeen) e.set("fine", Json::number(1));
    if (global) { e.set("type", Json::string(m.gType)); e.set("nth", Json::number(m.gNth)); } else e.set("mod", Json::number(m.mod));
    a.push(e); }
  return a; }

void Ui::midiMapsLoad(const Json& a, bool global, const std::map<int, UiMod*>* idmap) {
  if (a.t != Json::ARR) return;
  for (auto& e : a.a) { MidiMap m; m.dev = e.str("dev"); m.ch = (int)e.num("ch", 0) & 15; m.kind = (int)e.num("kind", 0); m.num = (int)e.num("num", 0); m.mode = (int)e.num("mode", 0); m.key = e.str("key"); m.lsbSeen = e.num("fine", 0) > 0;
    if (m.key.empty()) continue; m.global = global;
    if (global) { m.gType = e.str("type"); m.gNth = (int)e.num("nth", 0); if (m.gType.empty()) continue; if (m.gType == "ducker" && m.key == "depth") m.key = "dip";   // (DEPTH in dB since 0.50)
      bool dup = false; for (auto& o : midiMaps) if (o.global && o.gType == m.gType && o.gNth == m.gNth && o.key == m.key) dup = true; if (dup) continue; }
    else { const int old = (int)e.num("mod", 0); if (idmap) { auto it = idmap->find(old); if (it == idmap->end()) continue; m.mod = it->second->m->id; } else m.mod = old; if (!byId(m.mod)) continue;
      midiMaps.erase(std::remove_if(midiMaps.begin(), midiMaps.end(), [&](const MidiMap& o) { return !o.global && o.mod == m.mod && o.key == m.key; }), midiMaps.end()); }
    m.engaged = relMode(m.mode) || m.kind == 1; midiMaps.push_back(m); }
}

// SETTINGS, MIDI MAP: every mapping (tap one: its kind, EVERY SESSION, forget it), values back to the devices, clear all
void Ui::openMidiMap(int x, int y) {
  Dropdown d; d.x = x; d.y = y; std::vector<std::function<void()>> act;
  d.items.push_back(midiMaps.empty() ? "NO MAPPINGS YET: RIGHT-CLICK A CONTROL, MIDI LEARN" : "MIDI MAP"); d.title = 0; act.push_back([] {});
  for (size_t i = 0; i < midiMaps.size(); i++) { const MidiMap& m = midiMaps[i];
    static const char* MODE[5] = {"", "  TURNS 64", "  TURNS", "  TURNS SIGN", "  14-BIT"};
    d.items.push_back(mapSource(m) + (m.kind == 0 ? MODE[m.mode] : "") + "  >  " + mapTarget(m) + (m.global ? "  (EVERY SESSION)" : ""));
    act.push_back([this, i, x, y] { if (i >= midiMaps.size()) return; MidiMap& m = midiMaps[i];
      Dropdown q; q.x = x + 8; q.y = y + 8; std::vector<std::function<void()>> a2;
      if (m.kind == 0) for (int md = 0; md < 5; md++) { static const char* MN[5] = {"KIND: A POSITION (ABSOLUTE)", "KIND: TURNS, ROUND 64 (RELATIVE)", "KIND: TURNS, 1 UP / 127 DOWN (RELATIVE)", "KIND: TURNS, 1 UP / 65 DOWN (RELATIVE)", "KIND: A FINE POSITION (14-BIT)"};
        q.items.push_back(std::string(MN[md]) + (m.mode == md ? "  *" : "")); a2.push_back([this, i, md] { if (i < midiMaps.size()) { midiMaps[i].mode = md; midiMaps[i].engaged = relMode(md); midiMaps[i].fb = -1; changed(); if (midiMaps[i].global && onGlobalMaps) onGlobalMaps(); } }); }
      q.items.push_back(m.global ? "EVERY SESSION: ON (TAP: THIS SESSION ONLY)" : "EVERY SESSION: OFF (TAP: KEEP IT IN EVERY SESSION)");
      a2.push_back([this, i] { if (i >= midiMaps.size()) return; MidiMap& m = midiMaps[i]; UiMod* u = mapMod(m); if (!u) return;
        if (!m.global) { m.global = true; m.gType = u->m->def->type; m.gNth = 0; for (auto& up : mods) { if (up.get() == u) break; if (up->m->def->type == m.gType) m.gNth++; } status("MIDI: " + mapTarget(m) + " IN EVERY SESSION", 3); }
        else { m.global = false; m.mod = u->m->id; status("MIDI: " + mapTarget(m) + " IN THIS SESSION ONLY", 3); }
        changed(); if (onGlobalMaps) onGlobalMaps(); });
      q.items.push_back("FORGET IT"); a2.push_back([this, i] { if (i >= midiMaps.size()) return; const bool g = midiMaps[i].global; status("MIDI: " + mapTarget(midiMaps[i]) + " LET GO", 2); midiMaps.erase(midiMaps.begin() + i); changed(); if (g && onGlobalMaps) onGlobalMaps(); });
      q.pick = [a2](int j) { if (j >= 0 && j < (int)a2.size()) a2[j](); }; openDropdown(q); }); }
  d.items.push_back(std::string("VALUES BACK TO THE DEVICES: ") + (midiFeedback ? "ON" : "OFF")); act.push_back([this, x, y] { midiFeedback = !midiFeedback; for (auto& m : midiMaps) m.fb = -1; if (onGlobalMaps) onGlobalMaps(); status(midiFeedback ? "MIDI: VALUES GO BACK TO THE DEVICES (ENCODERS AND DISPLAYS MATCH THE SCREEN)" : "MIDI: NOTHING SENT BACK", 3); openMidiMap(x, y); });
  if (!midiMaps.empty()) { d.items.push_back("FORGET EVERY MAPPING IN THIS SESSION"); act.push_back([this] { const size_t n0 = midiMaps.size(); midiMaps.erase(std::remove_if(midiMaps.begin(), midiMaps.end(), [](const MidiMap& m) { return !m.global; }), midiMaps.end()); status("MIDI: " + std::to_string(n0 - midiMaps.size()) + " LET GO (EVERY-SESSION ONES KEPT)", 3); changed(); }); }
  d.pick = [act](int i) { if (i >= 0 && i < (int)act.size()) act[i](); }; openDropdown(d);
}

// SETTINGS > MIDI
void Ui::openMidiMenu(int x, int y) {
  Dropdown d; d.x = x; d.y = y; d.items = {"MIDI", "DEVICES", "MONITOR", "MIDI MAP"}; d.title = 0;
  d.pick = [this, x, y](int i) { if (i == 1) openMidiDevices(x, y); else if (i == 2) openMidiMonitor(x, y); else if (i == 3) openMidiMap(x, y); }; openDropdown(d); }

// every input and output: a light (lit while it's sending, steady while clock is arriving), and tap an input to switch it on or off
void Ui::openMidiDevices(int x, int y) {
  Dropdown d; d.x = x; d.y = y; d.stay = true;
  auto fill = [this](Dropdown& q) {
    std::vector<std::string> it; std::vector<int> sw; std::vector<std::string> names; int title = 0;
    it.push_back("INPUTS (TAP: ON OR OFF)"); sw.push_back(-1); names.push_back("");
    bool anyIn = false;
    for (auto& m : midiDevs) if (m.input) { anyIn = true;
      std::string t = m.name.substr(0, 24); for (auto& ch : t) ch = (char)std::toupper((unsigned char)ch);
      t += !m.on ? "  OFF" : !m.open ? "  (CAN'T OPEN)" : m.seen < 0.3f ? "  SENDING" : m.clock ? "  CLOCK" : "  ON";
      it.push_back(t); sw.push_back(!m.on || !m.open ? 26 : m.seen < 0.3f ? 4 : m.clock ? 12 : 21); names.push_back(m.name); }
    if (!midiShut().empty()) { it.push_back("  CAN'T OPEN: CLOSE ANY OTHER PROGRAM USING IT"); sw.push_back(-1); names.push_back(""); }
    if (!anyIn) { it.push_back("NONE FOUND: PLUG ONE IN (IT'S NOTICED IN A MOMENT)"); sw.push_back(-1); names.push_back(""); }
    it.push_back("OUTPUTS (FOR MIDI OUT, AND VALUES GOING BACK)"); sw.push_back(-1); names.push_back(""); const int title2 = (int)it.size() - 1;
    bool anyOut = false;
    for (auto& m : midiDevs) if (!m.input) { anyOut = true; std::string t = m.name.substr(0, 24); for (auto& ch : t) ch = (char)std::toupper((unsigned char)ch); t += m.inUse ? "  IN USE" : ""; it.push_back(t); sw.push_back(m.inUse ? 4 : 21); names.push_back(""); }
    if (!anyOut) { it.push_back("NONE FOUND"); sw.push_back(-1); names.push_back(""); }
    q.items = it; q.sw = sw; q.title = title; q.title2 = title2;
    q.pick = [this, names](int i) { if (i > 0 && i < (int)names.size() && !names[i].empty() && onMidiDevToggle) onMidiDevToggle(names[i]); };
  };
  d.live = fill; fill(d); openDropdown(d); }

// what has just arrived, newest at the top
void Ui::openMidiMonitor(int x, int y) {
  Dropdown d; d.x = x; d.y = y; d.stay = true;
  auto fill = [this](Dropdown& q) { std::vector<std::string> it = {"MIDI MONITOR: THE LATEST MESSAGES (CLOCK TICKS ARE IN DEVICES)"};
    if (midiLog.empty()) it.push_back("NOTHING YET: PLAY A NOTE OR TURN A KNOB ON A DEVICE");
    for (int i = (int)midiLog.size() - 1; i >= 0; i--) it.push_back(midiLog[i]);
    q.items = it; q.title = 0; q.pick = [](int) {}; };
  d.live = fill; fill(d); openDropdown(d); }

}  // namespace tb
