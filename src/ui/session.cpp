// Timbient native: sessions (see session.h)
#include "session.h"
#include <algorithm>
#include "../engine/params.h"
#include <ctime>
#include <fstream>
#include <map>
#include <set>
#include <sstream>

namespace tb {

// NOTE LOOPER: its notes as [when, note, velocity, layer]
static Json evSave(Module* m) { Json a = Json::array(); const int n = m->evN.load(); for (int i = 0; i < n; i++) { Json e = Json::array(); for (int c = 0; c < 4; c++) e.push(Json::number(m->ev[i * 4 + c].load())); a.push(e); } return a; }
static void evLoad(Module* m, const Json* p) { const Json* a = p ? p->get("notes") : nullptr; int n = 0; m->seqVer.fetch_add(1);   // odd while it's being written (a TOMBOLA waits)
  if (a && a->t == Json::ARR) for (auto& e : a->a) { if (n >= Module::EV_MAX) break; if (e.t != Json::ARR || e.a.size() < 4) continue; for (int c = 0; c < 4; c++) m->ev[n * 4 + c].store(e.a[c].t == Json::NUM ? (float)e.a[c].n : 0); n++; }
  m->evN.store(n); m->seqVer.fetch_add(1); }

// the Tracker's steps, a column at a time: [note, velocity] or null, up to the last one used (column 1 is "seq", as the web version keeps it)
static Json seqCol(Module* m, int col) {
  int last = -1; for (int i = 0; i < Module::SEQ_MAX; i++) if (m->seq[Module::si(i, col)].load() >= 0) last = i;
  Json sq = Json::array(); for (int i = 0; i <= last; i++) { const float nt = m->seq[Module::si(i, col)].load(); if (nt < 0) { sq.push(Json()); continue; }
    Json st = Json::array(); st.push(Json::number(nt)); st.push(Json::number(m->seq[Module::si(i, col) + 1].load())); sq.push(st); }
  return sq;
}
static void readCol(Module* m, int col, const Json* sq) {   // every step of the column: from the list, or empty past its end
  for (int i = 0; i < Module::SEQ_MAX; i++) { float nt = -1, vel = 0.8f;
    if (sq && sq->t == Json::ARR && i < (int)sq->a.size()) { const Json& st = sq->a[i]; if (st.t == Json::ARR && !st.a.empty() && st.a[0].t == Json::NUM) { nt = (float)st.a[0].n; if (st.a.size() > 1 && st.a[1].t == Json::NUM) vel = (float)st.a[1].n; } }
    if (m->seq[Module::si(i, col)].load() != nt) m->seq[Module::si(i, col)].store(nt); if (nt >= 0) m->seq[Module::si(i, col) + 1].store(vel); }
}
static void readSeq(Module* m, const Json* p) {
  if (m->seqLen) { const Json* ls = p ? p->get("seql") : nullptr; for (int c = 0; c < Module::LEN_COLS; c++) { const Json* l = ls && ls->t == Json::ARR && c < (int)ls->a.size() ? &ls->a[c] : nullptr;   // lengths (none in a session from before: the voice decides)
    for (int i = 0; i < Module::SEQ_MAX; i++) m->lenAt(i, c).store(l && l->t == Json::ARR && i < (int)l->a.size() && l->a[i].t == Json::NUM ? std::max(0.f, std::min(128.f, (float)l->a[i].n)) : 0.f); } }
  readCol(m, 0, p ? p->get("seq") : nullptr); const Json* more = p ? p->get("seqc") : nullptr;
  for (int c = 1; c < Module::SEQ_COLS; c++) readCol(m, c, more && more->t == Json::ARR && c - 1 < (int)more->a.size() ? &more->a[c - 1] : nullptr);
  if (m->def->type == "tracker") for (int c = 0; c < 4; c++) {   // TRACKER: RANDOM NOTE used to be set for a whole column; from a session from then, it goes onto each of that column's notes
    const int k = m->def->paramIndex("w" + std::to_string(c + 1)); const float w = k >= 0 ? m->p[k].load() : 0; if (w < 0.5f) continue;
    for (int i = 0; i < Module::SEQ_MAX; i++) if (m->seq[Module::si(i, c)].load() >= 0 && m->seq[Module::si(i, c + 4)].load() < 0) m->seq[Module::si(i, c + 4)].store(std::round(w));
    m->p[k].store(0); }
  if (m->def->type == "tracker") { const int cv = m->def->paramIndex("cellvel"), vk = m->def->paramIndex("vel");   // ...its VELOCITY goes onto every note, so it plays as it did
    if (cv >= 0 && m->p[cv].load() < 0.5f) { const float v = vk >= 0 ? m->p[vk].load() : 1; for (int i = 0; i < Module::SEQ_MAX; i++) for (int c = 0; c < 4; c++) if (m->seq[Module::si(i, c)].load() >= 0) m->seq[Module::si(i, c) + 1].store(v);
      m->p[cv].store(1); if (vk >= 0) m->p[vk].store(1); } }
}

static int outIdx(const ModuleDef* d, const std::string& n) { const int i = d->outIndex(n); if (i >= 0) return i;
  if (d->type == "tracker" && n.size() == 1 && n[0] >= '1' && n[0] <= '4') return d->outIndex("CHN " + n);   // 0.27's names for them
  if (d->type == "mixer" && n == "SEND") return d->outIndex("SEND A");   // before 0.61: MIXER had one send
  if (n == "NOTES" || n == "OUT") return d->outIndex("NOTES OUT");   // before 0.34: NOTES (MIDI IN, NOTE LOOPER), OUT (TRIG TOOLS)
  return -1; }
static int inIdx(const ModuleDef* d, const std::string& n) { if (n == "SWITCH") return SWITCH_PORT; if (n == "KEY SOCKET") return KEY_PORT; const int i = d->inIndex(n); if (i >= 0) return i; if (n == "NOTES" || n == "IN") return d->inIndex("NOTES IN");   /* before 0.34 */
  return n == "ENTER" || n == "STEP ENTER" ? d->inIndex("NOTES IN") : -1; }   // (renamed inputs)


std::string readFile(const std::string& path) { std::ifstream f(path, std::ios::binary); if (!f) return ""; std::stringstream ss; ss << f.rdbuf(); return ss.str(); }
bool writeFile(const std::string& path, const std::string& text) {
  const std::string tmp = path + ".tmp"; { std::ofstream f(tmp, std::ios::binary); if (!f) return false; f << text; if (!f) return false; }
  std::remove(path.c_str()); return std::rename(tmp.c_str(), path.c_str()) == 0;   // write then swap, so a crash never leaves half a file
}
std::string stamp(double t) {
  const std::time_t tt = (std::time_t)t; std::tm lt{};
#ifdef _WIN32
  localtime_s(&lt, &tt);
#else
  localtime_r(&tt, &lt);
#endif
  static const char* M[12] = {"JAN", "FEB", "MAR", "APR", "MAY", "JUN", "JUL", "AUG", "SEP", "OCT", "NOV", "DEC"};
  char b[32]; std::snprintf(b, 32, "%d %s %02d:%02d", lt.tm_mday, M[lt.tm_mon], lt.tm_hour, lt.tm_min); return b;
}

static const char* tyName(PType t) { return t == PType::Audio ? "audio" : t == PType::Trig ? "trig" : "mod"; }

Json sceneSave(const UiMod& u); void sceneLoad(Ui& ui, UiMod& u, const Json* p, const std::map<int, UiMod*>* idm);   // (scenes.cpp)
static void readLens(UiMod& u, const Json* p) { if (!p || u.m->def->type != "lens" || !p->get("ln")) return; if (!u.lens) u.lens = std::make_shared<LensUi>(); LensUi& L = *u.lens;
  L.num = std::max(1, (int)p->num("ln", 1)); L.x = u.x + (int)p->num("lx", 80); L.y = u.y + (int)p->num("ly", 12); L.w = std::max(12, std::min(480, (int)p->num("lw", 56))); L.h = std::max(8, std::min(320, (int)p->num("lh", 36))); }
Json serializePatch(Ui& ui) {
  Json d = Json::object(); d.set("v", Json::number(2)); d.set("w", Json::number(2));   // w 2: modules are 8 wider (room for - and +)
  Json key = Json::object(); key.set("root", Json::number(ui.eng->key.root.load())); key.set("scale", Json::number(ui.eng->key.scale.load())); d.set("key", key);
  d.set("bpm", Json::number(ui.eng->tempo.bpm.load()));
  { Json mm = ui.midiMapsJson(false); if (!mm.a.empty()) d.set("midi", mm); }   // MIDI LEARN: this session's mappings
  Json mods = Json::array();
  for (auto& up : ui.mods) { UiMod& u = *up; const ModuleDef* def = u.m->def; Json m = Json::object();
    m.set("id", Json::number(u.m->id)); m.set("type", Json::string(def->type)); m.set("x", Json::number(u.x)); m.set("y", Json::number(u.y));
    Json p = Json::object(); for (size_t k = 0; k < def->params.size(); k++) if (!def->params[k].act) p.set(def->params[k].key, Json::number(u.m->p[k].load()));
    if (u.m->ev && u.m->evN.load() > 0) p.set("notes", evSave(u.m));
    if (u.m->seq) { p.set("seq", seqCol(u.m, 0)); bool more = false; Json mc = Json::array();   // the Tracker's steps; columns 2 to 8 in "seqc"
      for (int c = 1; c < Module::SEQ_COLS; c++) { Json sq = seqCol(u.m, c); if (!sq.a.empty()) more = true; mc.push(sq); } if (more) p.set("seqc", mc);
      if (u.m->seqLen) { Json ls = Json::array(); bool any = false; for (int c = 0; c < Module::LEN_COLS; c++) { Json l = Json::array(); int last = -1; for (int i = 0; i < Module::SEQ_MAX; i++) if (u.m->lenAt(i, c).load() > 0 && u.m->seq[Module::si(i, c)].load() >= 0) last = i; for (int i = 0; i <= last; i++) l.push(Json::number(u.m->lenAt(i, c).load())); if (last >= 0) any = true; ls.push(l); } if (any) p.set("seql", ls); } }   // its notes' lengths
    if (!u.snd[0].id.empty()) p.set("audio", Json::string(u.snd[0].id));   // the first sound, as the web version keeps it
    { int last = -1; for (int k = 0; k < UiMod::SLOTS; k++) if (!u.snd[k].id.empty()) last = k;
      if (last > 0 || (last == 0 && (u.snd[0].root != 60 || !u.snd[0].name.empty()))) { Json a = Json::array();   // every sound: [id, root, name] or null
        for (int k = 0; k <= last; k++) { if (u.snd[k].id.empty()) { a.push(Json()); continue; } Json e = Json::array(); e.push(Json::string(u.snd[k].id)); e.push(Json::number(u.snd[k].root)); e.push(Json::string(u.snd[k].name)); a.push(e); }
        p.set("sounds", a); } }
    if (!u.dev.empty()) p.set("dev", Json::string(u.dev));
    if (u.m->def->type == "notes") { p.set("text", Json::string(u.text)); p.set("nw", Json::number(u.noteW)); p.set("nh", Json::number(u.noteH)); }   // NOTES
    if (u.lens && u.lens->num > 0) { p.set("ln", Json::number(u.lens->num)); p.set("lx", Json::number(u.lens->x - u.x)); p.set("ly", Json::number(u.lens->y - u.y)); p.set("lw", Json::number(u.lens->w)); p.set("lh", Json::number(u.lens->h)); }   // LENS: its number and frame (from its own corner, so a copy's comes with it)
    if (!u.homes.empty()) { Json hs = Json::array(); for (auto& h : u.homes) if (const UiMod* t = ui.byId(h.first.first)) { Json e = Json::array(); e.push(Json::number(h.first.first)); e.push(Json::string(t->m->def->params[(size_t)h.first.second].key)); e.push(Json::number(h.second.v)); hs.push(e); } p.set("homes", hs); }   // KNOBS: where a push puts each setting back to
    if (u.scn) { Json sc = sceneSave(u); if (!sc.a.empty()) p.set("scenes", sc); if (!u.scn->out.empty()) { Json o = Json::array(); for (int id : u.scn->out) o.push(Json::number(id)); p.set("sout", o); } }   // SCENES
    m.set("p", p); if (const float sg = u.m->sceneGain.load(); sg < 0.999f) m.set("sg", Json::number(sg));
    m.set("mute", Json::boolean(u.m->mute.load())); m.set("solo", Json::boolean(u.m->solo.load())); m.set("fold", Json::boolean(u.fold)); if (!u.secFold.empty()) { Json fs = Json::array(); for (auto& n : u.secFold) fs.push(Json::string(n)); m.set("folds", fs); } if (u.stageHide) m.set("stagehide", Json::boolean(true)); if (u.m->bypass.load()) m.set("bypass", Json::boolean(true)); mods.push(m); }
  d.set("mods", mods); d.set("secs", Json::number(1));
  Json cs = Json::array();
  for (auto& c : ui.cables) { UiMod *a = ui.byId(c.from), *b = ui.byId(c.to); if (!a || !b) continue; Json j = Json::object();
    j.set("f", Json::number(c.from)); j.set("fp", Json::string(a->m->def->outs[c.fromPort].name)); j.set("t", Json::number(c.to));
    if (c.type == PType::Mod) { j.set("tq", Json::string(b->m->def->params[c.toParam].key)); } else j.set("tp", Json::string(c.toPort == SWITCH_PORT ? std::string("SWITCH") : c.toPort == KEY_PORT ? std::string("KEY SOCKET") : b->m->def->ins[c.toPort].name));
    j.set("ty", Json::string(tyName(c.type))); cs.push(j); }
  d.set("cables", cs);
  return d;
}

static void readHomes(Ui& ui, UiMod& u, const Json* p, const std::map<int, UiMod*>* idm) {   // KNOBS: [module, setting, value] each
  u.homes.clear(); const Json* hs = p ? p->get("homes") : nullptr; if (!hs || hs->t != Json::ARR) return;
  for (auto& e : hs->a) { if (e.t != Json::ARR || e.a.size() < 3 || e.a[0].t != Json::NUM || e.a[1].t != Json::STR || e.a[2].t != Json::NUM) continue; UiMod* t = nullptr; if (idm) { auto f = idm->find((int)e.a[0].n); if (f != idm->end()) t = f->second; } else t = ui.byId((int)e.a[0].n);
    if (!t) continue; const int k = t->m->def->paramIndex(e.a[1].s); if (k >= 0) u.homes[{t->m->id, k}].v = (float)e.a[2].n; } }
void applyPatch(Ui& ui, const Json& data, std::vector<std::pair<UiMod*, int>>& changed) {
  if (const Json* k = data.get("key")) { ui.eng->key.root.store((int)k->num("root")); ui.eng->key.scale.store(std::max(0, std::min((int)scales().size() - 1, (int)k->num("scale")))); }
  if (data.num("bpm", 0) > 0) ui.eng->tempo.bpm.store((float)data.num("bpm"));
  const Json* mods = data.get("mods"); if (!mods || mods->t != Json::ARR) return;
  // modules that aren't in the remembered patch go
  std::vector<UiMod*> gone;
  for (auto& up : ui.mods) { bool keep = false; for (auto& m : mods->a) if ((int)m.num("id") == up->m->id && m.str("type") == up->m->def->type) keep = true; if (!keep && !up->m->def->fixed) gone.push_back(up.get()); }
  for (UiMod* u : gone) ui.remove(u);
  std::vector<UiMod*> order;
  for (auto& m : mods->a) {
    const std::string ty = m.str("type"); const ModuleDef* def = findDef(ty); if (!def) continue; const int id = (int)m.num("id");
    UiMod* u = ui.byId(id); if (u && u->m->def != def) u = nullptr;
    if (!u && def->fixed) for (auto& up : ui.mods) if (up->m->def == def) u = up.get();
    bool fresh = false; if (!u) { u = ui.add(ty, (int)m.num("x"), (int)m.num("y"), id); fresh = true; } if (!u) continue;
    order.push_back(u); u->x = (int)m.num("x"); u->y = (int)m.num("y");
    const Json* p = m.get("p");
    for (size_t k = 0; k < def->params.size(); k++) { if (def->params[k].act) continue; const Json* v = p ? p->get(def->params[k].key) : nullptr; if (v && v->t == Json::NUM && u->m->p[k].load() != (float)v->n) u->m->p[k].store((float)v->n); }
    if (u->m->seq) readSeq(u->m, p);   // the Tracker's steps (the playhead carries on)
    if (u->m->ev) evLoad(u->m, p);
    UiMod::Snd want[UiMod::SLOTS]; if (p) { const std::string aid = p->str("audio"); if (!aid.empty()) want[0].id = aid;
      if (const Json* a = p->get("sounds")) if (a->t == Json::ARR) for (size_t k = 0; k < a->a.size() && k < (size_t)UiMod::SLOTS; k++) { const Json& e = a->a[k];
        if (e.t == Json::ARR && !e.a.empty() && e.a[0].t == Json::STR) { want[k].id = e.a[0].s; if (e.a.size() > 1 && e.a[1].t == Json::NUM) want[k].root = (float)e.a[1].n; if (e.a.size() > 2 && e.a[2].t == Json::STR) want[k].name = e.a[2].s; } } }
    for (int k = 0; k < UiMod::SLOTS; k++) {
      if (u->snd[k].id != want[k].id || (fresh && !want[k].id.empty())) { u->snd[k] = want[k]; changed.push_back({u, k}); }
      else if (u->snd[k].root != want[k].root || u->snd[k].name != want[k].name) { u->snd[k].root = want[k].root; u->snd[k].name = want[k].name; } 
      u->m->roots[k].store(u->snd[k].root); }
    if (p) u->dev = p->str("dev");
    if (p && u->m->def->type == "notes") { u->text = p->str("text"); u->noteW = (int)p->num("nw", 98); u->noteH = (int)p->num("nh", 40); }
    readLens(*u, p); u->m->sceneGain.store((float)m.num("sg", 1));
    u->m->mute.store(m.truthy("mute")); u->m->solo.store(m.truthy("solo") && def->cat == Cat::Voice); u->fold = m.truthy("fold"); u->secFold.clear(); if (const Json* fs = m.get("folds")) if (fs->t == Json::ARR) for (auto& n : fs->a) if (n.t == Json::STR) u->secFold.insert(n.s); u->stageHide = m.truthy("stagehide"); u->m->bypass.store(m.truthy("bypass"));
  }
  // the same stacking order as then
  std::stable_sort(ui.mods.begin(), ui.mods.end(), [&](const std::unique_ptr<UiMod>& a, const std::unique_ptr<UiMod>& b) {
    auto at = [&](const UiMod* x) { for (size_t i = 0; i < order.size(); i++) if (order[i] == x) return (int)i; return (int)order.size(); }; return at(a.get()) < at(b.get()); });
  for (auto& m : mods->a) if (m.str("type") == "scenes") if (UiMod* u = ui.byId((int)m.num("id"))) sceneLoad(ui, *u, m.get("p"), nullptr);   // SCENES: once everything is in
  // cables: take out the ones that weren't there, put back the ones that were
  struct Want { int f, fp, t, tp, tq; PType ty; }; std::vector<Want> want;
  if (const Json* cs = data.get("cables")) if (cs->t == Json::ARR) for (auto& c : cs->a) {
    UiMod *a = ui.byId((int)c.num("f")), *b = ui.byId((int)c.num("t")); if (!a || !b) continue; const std::string ty = c.str("ty");
    const int fp = outIdx(a->m->def, c.str("fp")); if (fp < 0) continue;
    if (ty == "mod") { const int pk = b->m->def->paramIndex(c.str("tq")); if (pk >= 0) want.push_back({a->m->id, fp, b->m->id, -1, pk, PType::Mod}); }
    else { const int tp = inIdx(b->m->def, c.str("tp")); if (tp >= 0) want.push_back({a->m->id, fp, b->m->id, tp, -1, a->m->def->outs[fp].type}); } }
  auto same = [](const UiCable& c, const Want& w) { return c.from == w.f && c.fromPort == w.fp && c.to == w.t && (w.ty == PType::Mod ? c.type == PType::Mod && c.toParam == w.tq : c.type != PType::Mod && c.toPort == w.tp); };
  for (auto& m : mods->a) if (m.str("type") == "knobs") if (UiMod* u = ui.byId((int)m.num("id"))) readHomes(ui, *u, m.get("p"), nullptr);
  const std::vector<UiCable> now = ui.cables;
  for (auto& c : now) { bool keep = false; for (auto& w : want) if (same(c, w)) keep = true; if (!keep) ui.unplug(c); }
  for (auto& w : want) { bool have = false; for (auto& c : ui.cables) if (same(c, w)) have = true; if (have) continue;
    UiMod *a = ui.byId(w.f), *b = ui.byId(w.t); if (w.ty == PType::Mod) ui.modulate(a, b, w.tq, w.fp); else ui.connect(a, w.fp, b, w.tp); }
  std::stable_sort(ui.cables.begin(), ui.cables.end(), [&](const UiCable& x, const UiCable& y) {   // in the remembered order too
    auto at = [&](const UiCable& c) { for (size_t i = 0; i < want.size(); i++) if (same(c, want[i])) return (int)i; return (int)want.size(); }; return at(x) < at(y); });
}

Json groupOf(Ui& ui, const std::vector<int>& ids, int& x0, int& y0) {
  Json all = serializePatch(ui); Json mods = Json::array(), cs = Json::array(); x0 = 1 << 30; y0 = 1 << 30; std::set<int> in;
  for (int id : ids) if (const UiMod* u = ui.byId(id)) { if (id == Ui::PAD_ID) continue; in.insert(id); if (!u->m->def->fixed) { x0 = std::min(x0, u->x); y0 = std::min(y0, u->y); } }
  if (x0 == (1 << 30)) return Json();   // nothing but OUTPUT
  if (const Json* ms = all.get("mods")) for (auto& m : ms->a) if (in.count((int)m.num("id"))) { Json c = m; c.set("x", Json::number(m.num("x") - x0)); c.set("y", Json::number(m.num("y") - y0)); mods.push(c); }
  if (const Json* cc = all.get("cables")) for (auto& c : cc->a) if (in.count((int)c.num("f")) && in.count((int)c.num("t"))) cs.push(c);
  Json d = Json::object(); d.set("mods", mods); d.set("cables", cs); return d;
}
std::vector<int> addGroup(Ui& ui, const Json& g, int wx, int wy, std::vector<std::pair<UiMod*, int>>& sc, bool& unknown) {
  std::vector<int> made; unknown = false; const Json* gm = g.get("mods"); if (!gm || gm->t != Json::ARR) return made;
  Json data = serializePatch(ui); Json* mods = data.getm("mods"); Json* cs = data.getm("cables"); if (!mods || !cs) return made;
  int next = ui.nextId; for (auto& m : mods->a) next = std::max(next, (int)m.num("id") + 1);
  std::map<int, int> idm;
  for (auto& m : gm->a) { const ModuleDef* def = findDef(m.str("type")); if (!def) { unknown = true; continue; }
    if (def->fixed) { for (auto& up : ui.mods) if (up->m->def == def) idm[(int)m.num("id")] = up->m->id; continue; }
    Json c = m; if (m.str("type") == "vca") if (Json* p = c.getm("p")) if (!p->get("vsens")) p->set("vsens", Json::number(0));   /* (a group from before VEL SENS) */ const int nid = next++; idm[(int)m.num("id")] = nid; made.push_back(nid);
    c.set("id", Json::number(nid)); c.set("x", Json::number(wx + m.num("x"))); c.set("y", Json::number(wy + m.num("y"))); mods->push(c); }
  if (made.empty()) return made;
  for (auto& m : mods->a) if (m.str("type") == "knobs" && std::find(made.begin(), made.end(), (int)m.num("id")) != made.end()) if (Json* p = m.getm("p")) if (Json* hs = p->getm("homes")) {   // KNOBS: where a push puts the copies back to
    Json k = Json::array(); for (auto& e : hs->a) if (e.t == Json::ARR && e.a.size() == 3) { auto f = idm.find((int)e.a[0].n); if (f != idm.end()) { Json n = e; n.a[0] = Json::number(f->second); k.push(n); } } *hs = k; }
  for (auto& m : mods->a) if (m.str("type") == "scenes" && std::find(made.begin(), made.end(), (int)m.num("id")) != made.end()) if (Json* p = m.getm("p")) {   // SCENES: about the copies now (and only what came with it)
    if (Json* sc = p->getm("scenes")) for (auto& s : sc->a) if (Json* ms = s.getm("m")) { Json k = Json::object(); for (auto& kv : ms->o) { auto f = idm.find(std::atoi(kv.first.c_str())); if (f != idm.end()) k.set(std::to_string(f->second), kv.second); } *ms = k; }
    if (Json* o = p->getm("sout")) { Json k = Json::array(); for (auto& e : o->a) { auto f = idm.find((int)e.n); if (f != idm.end()) k.push(Json::number(f->second)); } *o = k; } }
  if (const Json* gc = g.get("cables")) if (gc->t == Json::ARR) for (auto& c : gc->a) { auto f = idm.find((int)c.num("f")), t = idm.find((int)c.num("t")); if (f == idm.end() || t == idm.end()) continue;
    Json k = c; k.set("f", Json::number(f->second)); k.set("t", Json::number(t->second)); cs->push(k); }
  applyPatch(ui, data, sc);
  ui.picked = made; ui.lastTouched = made.back(); return made;
}

const Json* patchIn(const Json& f) {
  if (f.str("timbient") == "patch") return f.get("data");
  if (f.str("timbient") == "sessions") { const Json* s = f.get("sessions"); if (s && s->t == Json::ARR && !s->a.empty()) return s->a[0].get("data"); return nullptr; }
  return f.get("mods") ? &f : nullptr;
}

std::string loadPatch(Ui& ui, const Json& data0) {
  Json data = data0;   // a copy we can adjust for older sessions
  ui.clearPatch();
  if (const Json* k = data.get("key")) { if (k->get("root")) ui.eng->key.root.store((int)k->num("root")); if (k->get("scale")) ui.eng->key.scale.store(std::max(0, std::min((int)scales().size() - 1, (int)k->num("scale")))); }
  if (data.num("bpm", 0) > 0) ui.eng->tempo.bpm.store((float)data.num("bpm"));
  Json* mods = data.getm("mods"); Json* cables = data.getm("cables"); if (!mods || mods->t != Json::ARR) return "THAT FILE HAS NO MODULES";
  // older web sessions: modules that were merged or replaced
  std::set<int> oldDuck;   // DUCKERs from before 0.50 (DEPTH in dB now: their mod cables and MIDI mappings follow it)
  std::map<int, int> oldVerb;   // REVERB and INFINITE HALL became one REVERB with a TYPE: 1 was a hall, 2 the old reverb (their mod cables are renamed below)
  for (auto& m : mods->a) {
    const std::string ty = m.str("type"); Json* p = m.getm("p"); if (!p) { m.set("p", Json::object()); p = m.getm("p"); }
    if (ty == "ping") { const double r = p->num("ratio", 3.5), dc = p->num("decay", 0.35), ix = p->num("index", 0.5); m.set("type", Json::string("fm2"));
      p->set("ratio", Json::number(std::round(r * 2) / 2)); p->set("index", Json::number(std::min(10.0, (0.2 + ix * 4) / r * 3))); p->set("idec", Json::number(dc * 0.4)); p->set("isus", Json::number(0)); p->set("hold", Json::number(0.02)); p->set("rel", Json::number(dc * 1.5)); }
    if (ty == "drone" && !p->get("tuning")) { m.set("type", Json::string("pad")); }   // the old web version's DRONE, not the one from 0.64 (which has a TUNING, and was coming back as a PAD)
    if (ty == "breaks" && !p->get("keep")) p->set("keep", Json::number(0));   // BREAKS from before KEEP PITCH: as they were (sped up or slowed to fit)
    if (ty == "hall" || (ty == "reverb" && !p->get("type"))) {
      const bool hall = ty == "hall"; Json np = Json::object(); oldVerb[(int)m.num("id")] = hall ? 1 : 2;
      const double damp = p->num("damp", hall ? 0.35 : 0.4), a = hall ? 1 - 0.85 * damp : 1 - (0.05 + damp * 0.6);   // the old darkening, as the frequency it worked out at
      np.set("tone", Json::number(a >= 0.999 ? 20000.0 : std::max(500.0, std::min(20000.0, -std::log(1 - a) * 48000 / 6.2831853))));
      np.set("lowcut", Json::number(20));
      if (hall) { np.set("type", Json::number(2)); np.set("size", Json::number(std::max(0.0, std::min(1.0, (p->num("size", 1.2) - 0.4) / 1.8))));
        for (const char* k : {"decay", "motion", "pre", "freeze", "mix", "pan"}) if (const Json* v = p->get(k)) np.set(k, *v); }
      else { const double sz = p->num("size", 5); np.set("type", Json::number(sz < 1.8 ? 0 : 2)); np.set("decay", Json::number(sz)); np.set("motion", Json::number(0));
        for (const char* k : {"pre", "mix", "pan"}) if (const Json* v = p->get(k)) np.set(k, *v); }
      m.set("type", Json::string("reverb")); m.set("p", np); }
    if (ty == "tloop") {   // TAPE LOOP became the SAMPLER (recording, OVERDUB keeping KEEP): its tape was never kept, so it starts empty
      m.set("type", Json::string("sample")); Json np = Json::object(); for (const char* k : {"rec", "keep", "chan", "cut", "res", "level", "pan"}) if (const Json* v = p->get(k)) np.set(k, *v);
      np.set("recmode", Json::number(1)); np.set("mon", Json::number(1)); m.set("p", np); }
    if (ty == "echo" && p->get("sync") && !p->get("div")) {   // ECHO's TEMPO setting became a CLOCK input: keep the same echo length, free
      static const double B[9] = {0, 0.25, 1 / 3.0, 0.5, 0.75, 1, 1.5, 2, 4}; const int sy = std::max(0, std::min(8, (int)p->num("sync")));
      if (sy > 0) { const double bpm = data.num("bpm", 72) > 0 ? data.num("bpm", 72) : 72; p->set("time", Json::number(std::max(0.05, std::min(4.0, B[sy] * 60 / bpm)))); p->set("div", Json::number(sy - 1)); } }
    if ((ty == "clock" || ty == "tracker") && !p->get("sync")) p->set("sync", Json::number(0));   // older sessions keep their own tempos
    if (ty == "ducker" && !p->get("dip")) {   // before 0.50 DEPTH was the share taken off (0.6 took 60%): the same dip, in dB
      const double d = p->num("depth", 0.6); p->set("dip", Json::number(d >= 0.999 ? 60.0 : std::min(60.0, -20 * std::log10(std::max(1e-3, 1 - d))))); oldDuck.insert((int)m.num("id")); }
    if (ty == "tracker" && !p->get("cellvel")) p->set("cellvel", Json::number(0));   // TRACKER: from before each note had its own velocity (VELOCITY played them all)
    if (ty == "vca" && !p->get("vsens")) p->set("vsens", Json::number(0));   // ENVELOPE VCA: from before VEL SENS, it opened as far whatever the velocity
    if (ty == "looper" && !p->get("src")) p->set("src", Json::number(1));   // GRAIN LOOPER: from before LIVE, it played what it held
  }
  // sessions from before the modules grew 8 wider for their - and + buttons: spread them out so they don't overlap
  const bool narrow = data.num("w", 0) < 2; auto mx = [narrow](const Json& m) { const double x = m.num("x"); return (int)std::lround(narrow ? x * 80.0 / 72.0 : x); };
  std::map<int, UiMod*> idmap; std::set<std::string> skipped; int maxId = 0;
  for (auto& m : mods->a) {
    const std::string ty = m.str("type"); const ModuleDef* def = findDef(ty);
    if (!def) { skipped.insert(ty); continue; }
    UiMod* u = nullptr;
    if (def->fixed) { for (auto& up : ui.mods) if (up->m->def == def) u = up.get(); if (u) { u->x = mx(m); u->y = (int)m.num("y"); } }
    if (!u) u = ui.add(ty, mx(m), (int)m.num("y"));
    if (!u) { skipped.insert(ty); continue; }
    if (const Json* p = m.get("p")) for (size_t k = 0; k < def->params.size(); k++) { const Json* v = p->get(def->params[k].key); if (v && v->t == Json::NUM) { const ParamDef& q = def->params[k]; u->m->p[k].store(q.key == "oct" ? clampf((float)v->n, q.min, q.max) : (float)v->n); } }   // OCTAVE: older sessions could go lower than 1
    if (u->m->seq) readSeq(u->m, m.get("p"));
    if (u->m->ev) evLoad(u->m, m.get("p"));
    if (ty == "tracker") ui.set(u, "live", 0);   // (a session never opens recording)
    if (const Json* p = m.get("p")) { const std::string aid = p->str("audio"); if (!aid.empty()) u->snd[0].id = aid;
      if (const Json* a = p->get("sounds")) if (a->t == Json::ARR) for (size_t k = 0; k < a->a.size() && k < (size_t)UiMod::SLOTS; k++) { const Json& e = a->a[k];
        if (e.t == Json::ARR && e.a.size() >= 1 && e.a[0].t == Json::STR) { u->snd[k].id = e.a[0].s; if (e.a.size() > 1 && e.a[1].t == Json::NUM) u->snd[k].root = (float)e.a[1].n; if (e.a.size() > 2 && e.a[2].t == Json::STR) u->snd[k].name = e.a[2].s;
          u->m->roots[k].store(u->snd[k].root); } } u->dev = p->str("dev"); if (u->m->def->type == "notes") { u->text = p->str("text"); u->noteW = (int)p->num("nw", 98); u->noteH = (int)p->num("nh", 40); } }
    bool stopped = false;
    if (const Json* p = m.get("p")) {   // older sessions: a RUN setting became the footer's ON/OFF; Orbits gained RANGE
      if ((ty == "clock" || ty == "tracker") && p->get("run") && p->get("run")->t == Json::NUM && p->get("run")->n < 0.5) stopped = true;
      if (ty == "orbits" && !p->get("range") && p->get("rings")) u->m->p[def->paramIndex("range")].store((float)p->num("rings", 5));
      if (def->paramIndex("chan") >= 0 && !p->get("chan")) u->m->p[def->paramIndex("chan")].store(0);   // from before CHANNELS: MONO, as they were
      if (ty == "nloop" && !p->get("sync") && p->get("speed") && std::fabs(p->num("speed", 1) - 1) > 0.5) {   // NOTE LOOPER: SPEED half or double became its own BPM
        const double f = p->num("speed", 1) < 0.5 ? 0.5 : 2.0, bpm = data.num("bpm", 90) > 0 ? data.num("bpm", 90) : 90;
        u->m->p[def->paramIndex("sync")].store(0); u->m->p[def->paramIndex("bpm")].store((float)std::max(20.0, std::min(240.0, std::round(bpm * f)))); } }
    readLens(*u, m.get("p")); u->m->sceneGain.store((float)m.num("sg", 1));
    u->m->mute.store(m.truthy("mute") || stopped); u->m->solo.store(m.truthy("solo") && def->cat == Cat::Voice); u->fold = m.truthy("fold"); u->secFold.clear(); if (const Json* fs = m.get("folds")) if (fs->t == Json::ARR) for (auto& n : fs->a) if (n.t == Json::STR) u->secFold.insert(n.s); u->stageHide = m.truthy("stagehide"); u->m->bypass.store(m.truthy("bypass"));   // only voices solo now
    idmap[(int)m.num("id")] = u; maxId = std::max(maxId, (int)m.num("id"));
  }
  if (!findDef("out") || std::none_of(ui.mods.begin(), ui.mods.end(), [](const std::unique_ptr<UiMod>& u) { return u->m->def->type == "out"; })) ui.add("out", 340, 60);
  int lost = 0;
  if (cables && cables->t == Json::ARR) for (auto& c : cables->a) {
    auto fi = idmap.find((int)c.num("f")), ti = idmap.find((int)c.num("t")); if (fi == idmap.end() || ti == idmap.end()) { lost++; continue; }
    UiMod *a = fi->second, *b = ti->second; const std::string ty = c.str("ty"), fp = c.str("fp"); std::string tp = c.str("tp");
    if (b->m->def->type == "out") { if (tp == "B") continue; if (tp == "A") tp = "IN"; }   // OUTPUT's B went (and its X-FADE): what was in B is left out
    if (tp == "SWELL") tp = "TRIG";
    if (tp == "KEY" && b->m->def->type == "ducker") tp = "TRIG";   // DUCKER's KEY is TRIG since 0.50
    std::string tq = c.str("tq"); if (tq == "depth" && oldDuck.count((int)c.num("t"))) tq = "dip";
    if (auto ov = oldVerb.find((int)c.num("t")); ov != oldVerb.end()) { if (tq == "damp") tq = "tone"; else if (ov->second == 2 && tq == "size") tq = "decay"; }
    if (ty == "mod") { const int pk = b->m->def->paramIndex(tq); if (pk < 0 || !ui.modulate(a, b, pk, outIdx(a->m->def, fp))) lost++; }
    else if (!ui.connect(a, outIdx(a->m->def, fp), b, inIdx(b->m->def, tp))) lost++;
  }
  for (auto& m : mods->a) if (m.str("type") == "knobs") { auto f = idmap.find((int)m.num("id")); if (f != idmap.end()) readHomes(ui, *f->second, m.get("p"), &idmap); }
  for (auto& m : mods->a) if (m.str("type") == "scenes") { auto f = idmap.find((int)m.num("id")); if (f != idmap.end()) sceneLoad(ui, *f->second, m.get("p"), &idmap); }   // SCENES: once everything is in, with the numbers it has now
  if (Json* mm = data.getm("midi")) { if (mm->t == Json::ARR) for (auto& e : mm->a) if (e.str("key") == "depth" && oldDuck.count((int)e.num("mod"))) e.set("key", Json::string("dip"));
    ui.midiMapsLoad(*mm, false, &idmap); }   // MIDI LEARN: this session's mappings, onto the modules as they are now
  if (!data.get("secs")) ui.makeRoom();   // from before modules had sections (they made them a little taller)
  std::string note;
  std::vector<std::string> gone; for (const char* g : {"fm2", "grains", "bell", "glass", "crush", "timeline", "mutes"}) if (skipped.erase(g)) gone.push_back(std::string(g) == "timeline" ? "TIMELINE" : std::string(g) == "mutes" ? "MUTE SEQUENCER" : std::string(g) == "fm2" ? "FM 2-OP" : std::string(g) == "grains" ? "GRAIN CLOUD" : std::string(g) == "bell" ? "MODAL BELL" : std::string(g) == "crush" ? "BITCRUSH" : "GLASS");
  if (!skipped.empty()) { note = "NOT IN THE NATIVE VERSION YET: "; bool first = true; for (auto& s : skipped) { const ModuleDef* d = findDef(s); std::string nm = d ? d->name : s; for (auto& ch : nm) ch = (char)std::toupper((unsigned char)ch); note += (first ? "" : ", ") + nm; first = false; } }
  if (!gone.empty()) { std::string l; for (auto& g : gone) l += (l.empty() ? "" : ", ") + g; note += std::string(note.empty() ? "" : ". ") + l + (gone.size() > 1 ? " HAVE" : " HAS") + " BEEN REMOVED, SO LEFT OUT"; }
  return note;
}

void SessionStore::load() {
  list.clear(); Json f; if (!Json::parse(readFile(path("sessions.json")), f)) return;
  const Json* s = f.get("sessions"); if (!s || s->t != Json::ARR) return;
  for (auto& e : s->a) { const Json* d = e.get("data"); if (!d) continue; list.push_back({e.str("name", "SESSION"), e.num("t", 0) / 1000.0, *d}); }
}
bool SessionStore::save() const {
  Json f = Json::object(); f.set("timbient", Json::string("sessions")); Json a = Json::array();
  for (auto& s : list) { Json e = Json::object(); e.set("name", Json::string(s.name)); e.set("t", Json::number(s.t * 1000.0)); e.set("data", s.data); a.push(e); }
  f.set("sessions", a); return writeFile(path("sessions.json"), f.dump());
}
bool SessionStore::writeAutosave(const Json& d) const { return writeFile(path("autosave.json"), d.dump()); }
bool SessionStore::readAutosave(Json& out) const { return Json::parse(readFile(path("autosave.json")), out) && out.get("mods"); }

Json emptyLike(const Json& data) {
  Json out; out.t = Json::OBJ;
  for (auto& kv : data.o) {
    if (kv.first == "mods" && kv.second.t == Json::ARR) { Json m; m.t = Json::ARR; for (auto& md : kv.second.a) if (md.str("type") == "out") m.a.push_back(md); out.o.push_back({kv.first, m}); }
    else if (kv.first == "v" || kv.first == "bpm" || kv.first == "key" || kv.first == "root" || kv.first == "scale") out.o.push_back(kv); }
  return out; }

}  // namespace tb
