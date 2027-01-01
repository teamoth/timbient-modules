// Timbient native: SCENES. Up to eight ways the patch can be, each a spot on a small map, and a marker that says how it is now: a
// mix of the scenes round it, the nearer the more. Tap a scene and the marker drifts there, over seconds or an hour, taking every
// setting with it. Nothing moves while the marker is still (so the patch can be changed as usual), and a setting you touch is yours
// until the next drift (or, moving the marker by hand, until another scene is nearest).
#include "../engine/params.h"
#include "json.h"
#include "ui.h"
#include <cmath>

namespace tb {
namespace {
struct Setting { float px = 0.5f, py = 0.5f, sx = 0.5f, sy = 0.5f, ax = -9, ay = -9, off = 0, last = 0; int win = -1; bool rel = false; };   // where this one has got to on the map, where it set off from, where it last took its value; how far it was from the scenes' mix; what it was last set to
float rough(int id, int k) { uint32_t h = (uint32_t)id * 2654435761u ^ (uint32_t)(k + 77) * 40503u; h ^= h >> 13; h *= 0x5bd1e995u; h ^= h >> 15; return (h & 0xffff) / 65535.f; }   // each setting's own place in the order they set off in
bool takesPart(const ModuleDef* d) { return d->type != "scenes" && d->type != "out" && d->type != "notes"; }
bool settingIn(const ParamDef& q) { return !q.act && q.key != "rec" && q.key != "live" && !isStepEdit(q.key) && q.key != "open" && q.key != "mon" && q.key != "lane" && q.key != "sign"; }   // not buttons, recording, or what's only on show
bool sounds(const ModuleDef* d) { for (auto& o : d->outs) if (o.type == PType::Audio) return true; return false; }
constexpr float NEAR = 0.0015f;
}
struct SceneRun { std::map<int, std::vector<Setting>> st; bool going = false, fresh = true, start = false;   // fresh: the settings may not be where they were left; start: it is just setting off
  float u = 0, sx = 0.5f, sy = 0.5f, tx = 0.5f, ty = 0.5f, secs = 0, rest = 0, still = 9, mx = -1, my = -1, shX = 0.5f, shY = 0.5f; int to = -1, at = -1, nextSeen = -1, nearest = -1, settle = 0, arrived = 0; std::vector<std::pair<float, float>> trail; float trailT = 0; uint32_t rnd = 0x2545f491; std::map<int, float> gain;
  float uni() { rnd ^= rnd << 13; rnd ^= rnd >> 17; rnd ^= rnd << 5; return (rnd >> 8) / 16777216.f; } };

SceneUi& Ui::scenesOf(UiMod& u) { if (!u.scn) u.scn = std::make_shared<SceneUi>(); if (!u.scn->run) { u.scn->run = std::make_shared<SceneRun>(); u.scn->run->rnd ^= (uint32_t)u.m->id * 7919u; } return *u.scn; }
int Ui::sceneCount(const UiMod& u) { int n = 0; if (u.scn) for (auto& s : u.scn->s) n += s.on; return n; }

// the map, inside the module's display
void Ui::sceneMap(const UiMod& u, int& x, int& y, int& w, int& h) const { const Geom g = geom(u); x = 3; y = g.vy + 1; w = g.w - 7; h = g.vh - 10; }
static int spotX(float v, int w) { return 5 + (int)std::lround(clampf(v, 0, 1) * (w - 11)); }
static int spotY(float v, int h) { return 5 + (int)std::lround((1 - clampf(v, 0, 1)) * (h - 11)); }
int Ui::sceneAt(const UiMod& u, int lx, int ly) const { if (!u.scn) return -1; int x, y, w, h; sceneMap(u, x, y, w, h); if (lx < x || ly < y || lx >= x + w || ly >= y + h) return -1;
  for (int k = 7; k >= 0; k--) if (u.scn->s[k].on && std::abs(lx - x - spotX(u.scn->s[k].x, w)) <= 5 && std::abs(ly - y - spotY(u.scn->s[k].y, h)) <= 5) return k; return -1; }

// the patch as it is now, into scene k
static void takeScene(Ui& ui, SceneUi& S, int k) { SceneUi::Scene& s = S.s[k]; s.mods.clear(); for (auto& up : ui.mods) { const ModuleDef* d = up->m->def; if (!takesPart(d) || S.out.count(up->m->id)) continue; SceneUi::Mod m; m.def = d; m.on = !up->m->mute.load(); m.p.resize(d->params.size()); for (size_t j = 0; j < m.p.size(); j++) m.p[j] = up->m->p[j].load(); s.mods[up->m->id] = std::move(m); } s.on = true; }
static void markerTo(UiMod& u, SceneRun& R, float x, float y) { const ModuleDef* d = u.m->def; u.m->p[d->paramIndex("movx")].store(x); u.m->p[d->paramIndex("movy")].store(y); R.mx = x; R.my = y; R.settle = 4; }

void Ui::sceneGo(UiMod& u, float x, float y, float secs) { SceneUi& S = scenesOf(u); SceneRun& R = *S.run; const ModuleDef* d = u.m->def; R.sx = u.m->p[d->paramIndex("movx")].load(); R.sy = u.m->p[d->paramIndex("movy")].load(); R.tx = clampf(x, 0, 1); R.ty = clampf(y, 0, 1); R.u = 0; R.secs = secs; R.going = true; R.fresh = R.start = true; R.rest = 0; R.trail.clear();
  R.to = -1; for (int k = 0; k < 8; k++) if (S.s[k].on && std::hypot(S.s[k].x - R.tx, S.s[k].y - R.ty) < NEAR) R.to = k; }
void Ui::sceneNext(UiMod& u) { SceneUi& S = scenesOf(u); SceneRun& R = *S.run; std::vector<int> on; for (int k = 0; k < 8; k++) if (S.s[k].on) on.push_back(k); if (on.empty()) return; const int then = (int)std::lround(u.m->p[u.m->def->paramIndex("then")].load()); const int now = R.going && R.to >= 0 ? R.to : R.at;
  if (then == 2 && on.size() > 1) {   // WANDER: another scene, or somewhere between two
    int a = on[(size_t)(R.uni() * on.size()) % on.size()]; for (int t = 0; t < 8 && a == now; t++) a = on[(size_t)(R.uni() * on.size()) % on.size()]; const int b = on[(size_t)(R.uni() * on.size()) % on.size()]; const float m = R.uni() < 0.5f ? 0 : 0.25f + 0.35f * R.uni(); sceneGo(u, S.s[a].x + (S.s[b].x - S.s[a].x) * m, S.s[a].y + (S.s[b].y - S.s[a].y) * m); return; }
  int k = on[0]; for (int j : on) if (j > now) { k = j; break; } sceneGo(u, S.s[k].x, S.s[k].y); }   // in order, and round again

bool Ui::sceneAct(UiMod* u, const std::string& key) { if (!u || u->m->def->type != "scenes") return false; SceneUi& S = scenesOf(*u); SceneRun& R = *S.run; const ModuleDef* d = u->m->def;
  if (key == "save") { int k = -1; for (int j = 7; j >= 0; j--) if (!S.s[j].on) k = j; if (k < 0) { status("ALL EIGHT SCENES ARE SAVED: RIGHT-CLICK ONE TO SAVE OVER IT OR TAKE IT AWAY", 5); return true; }
    static const float SP[8][2] = {{0.12f, 0.8f}, {0.42f, 0.25f}, {0.86f, 0.78f}, {0.78f, 0.15f}, {0.1f, 0.15f}, {0.5f, 0.9f}, {0.95f, 0.45f}, {0.5f, 0.57f}};
    auto room = [&](float x, float y) { float m = 9; for (auto& s : S.s) if (s.on) m = std::min(m, std::hypot(s.x - x, (s.y - y) * 0.8f)); return m; };
    float x = u->m->p[d->paramIndex("movx")].load(), y = u->m->p[d->paramIndex("movy")].load(); const bool here = sceneCount(*u) > 0 && room(x, y) > 0.18f;   // in the open, where the marker is; else the next good place
    if (!here) { float best = -1; for (int j = 0; j < 8; j++) { const float r = std::min(0.45f, room(SP[j][0], SP[j][1])) - j * 0.001f; if (r > best) { best = r; x = SP[j][0]; y = SP[j][1]; } } }
    takeScene(*this, S, k); S.s[k].x = x; S.s[k].y = y; R.going = false; R.st.clear(); R.fresh = true; R.at = k; R.rest = 0; R.trail.clear(); markerTo(*u, R, x, y); changed();
    status("SAVED AS SCENE " + std::to_string(k + 1) + (k == 0 ? ": CHANGE THE PATCH, THEN SAVE ANOTHER" : ": TAP A SCENE TO DRIFT THERE, OR DRAG IT TO MOVE IT"), 5); return true; }
  if (key == "leave") { Dropdown q; q.stay = true; std::vector<int> ids; q.items = {"TAP TO LEAVE OUT, OR TAKE BACK IN"}; q.title = 0; auto name = [this](UiMod& m, bool out) { int n = 0, i = 0; for (auto& o : mods) if (o->m->def == m.m->def) { n++; if (o->m->id < m.m->id) i++; } return m.m->def->name + (n > 1 ? " " + std::to_string(i + 1) : "") + (out ? "   LEFT OUT" : ""); };
    for (auto& up : mods) if (takesPart(up->m->def)) ids.push_back(up->m->id); std::sort(ids.begin(), ids.end()); for (int id : ids) q.items.push_back(name(*byId(id), S.out.count(id) > 0)); if (ids.empty()) { status("NOTHING IN THE PATCH TO LEAVE OUT YET", 3); return true; }
    const int sid = u->m->id; q.live = [this, ids, sid, name](Dropdown& z) { UiMod* s = byId(sid); for (size_t i = 0; s && s->scn && i < ids.size() && i + 1 < z.items.size(); i++) if (UiMod* m = byId(ids[i])) z.items[i + 1] = name(*m, s->scn->out.count(ids[i]) > 0); };
    q.pick = [this, ids, sid](int i) { UiMod* s = byId(sid); if (!s || i < 1 || i > (int)ids.size()) return; SceneUi& Z = scenesOf(*s); const int id = ids[(size_t)i - 1]; if (Z.out.count(id)) Z.out.erase(id); else { Z.out.insert(id); if (UiMod* m = byId(id)) m->m->sceneGain.store(1); } Z.run->fresh = true; changed(); };
    q.w = 0; const Geom g = geom(*u); q.x = mX(u->x - viewX + 8); q.y = mX(u->y - viewY + g.py); openDropdown(q); return true; }
  if (key.size() == 3 && key.compare(0, 2, "go") == 0) { const int k = key[2] - '1'; if (k < 0 || k > 7 || !S.s[k].on) { status("SCENE " + std::string(1, key[2]) + " IS EMPTY", 2); return true; } sceneGo(*u, S.s[k].x, S.s[k].y); return true; }
  return false; }
void Ui::sceneMenu(UiMod& u, int k, std::vector<std::pair<std::string, std::function<void()>>>& it) { const int id = u.m->id; const std::string n = std::to_string(k + 1);
  it.push_back({"GO TO SCENE " + n + " NOW", [this, id, k] { if (UiMod* m = byId(id)) { SceneUi& S = scenesOf(*m); if (S.s[k].on) sceneGo(*m, S.s[k].x, S.s[k].y, 0.4f); } }});
  it.push_back({"SAVE THE PATCH AS SCENE " + n, [this, id, k, n] { if (UiMod* m = byId(id)) { SceneUi& S = scenesOf(*m); takeScene(*this, S, k); S.run->going = false; S.run->st.clear(); S.run->fresh = true; S.run->at = k; S.run->rest = 0; markerTo(*m, *S.run, S.s[k].x, S.s[k].y); changed(); status("SCENE " + n + " IS NOW THE PATCH AS IT IS", 3); } }});
  it.push_back({"TAKE SCENE " + n + " AWAY", [this, id, k, n] { if (UiMod* m = byId(id)) { SceneUi& S = scenesOf(*m); S.s[k] = SceneUi::Scene(); if (S.run->at == k) S.run->at = -1; if (S.run->to == k) S.run->to = -1; S.run->fresh = true; changed(); status("SCENE " + n + " IS GONE", 3); } }}); }

// one step: where the marker is, and every setting that has moved with it
void Ui::scenesTick(float dt) {
  bool any = false; for (auto& u : mods) if (u->m->def->type == "scenes") any = true; if (!any) { for (auto& u : mods) if (u->m->sceneGain.load(std::memory_order_relaxed) != 1.f) u->m->sceneGain.store(1); return; }
  for (size_t mi = 0; mi < mods.size(); mi++) { UiMod& u = *mods[mi]; if (u.m->def->type != "scenes") continue; SceneUi& S = scenesOf(u); SceneRun& R = *S.run; Module* m = u.m; const ModuleDef* d = m->def; const int xi = d->paramIndex("movx"), yi = d->paramIndex("movy");
    const int nx = (int)m->disp[0].load(std::memory_order_acquire); const bool next = R.nextSeen >= 0 && nx != R.nextSeen; R.nextSeen = nx; if (m->mute.load()) { R.mx = m->p[xi].load(); R.my = m->p[yi].load(); R.settle = 4; continue; }
    if (next) sceneNext(u);
    auto E = [&](const char* k) { return m->eff[d->paramIndex(k)].load(std::memory_order_relaxed); }; float bx = m->p[xi].load(), by = m->p[yi].load(); if (R.mx < 0) { R.mx = bx; R.my = by; R.shX = bx; R.shY = by; }
    if (S.loaded) { S.loaded = false; if (!R.going) R.st.clear(); R.fresh = true; R.mx = bx; R.my = by; R.settle = 4; }   // (an undo, or a session just opened: carry on from here)
    if (std::fabs(bx - R.mx) > 1e-5f || std::fabs(by - R.my) > 1e-5f) { R.going = false; R.to = -1; R.rest = 0; }   // moved by hand, or by MIDI
    const float stag = clampf(E("stag"), 0, 1); bool arrive = false;
    if (R.going) { R.u += dt / std::max(0.05f, R.secs >= 0 ? R.secs : E("drift")); if (R.u >= 1) { R.u = 1; arrive = true; } const float e = R.u; bx = R.sx + (R.tx - R.sx) * e; by = R.sy + (R.ty - R.sy) * e; if (arrive) { bx = R.tx; by = R.ty; } m->p[xi].store(bx); m->p[yi].store(by); }
    else if (std::lround(m->p[d->paramIndex("then")].load()) != 0 && sceneCount(u) > 1 && (R.rest += dt) >= E("rest")) sceneNext(u);
    R.mx = bx; R.my = by; bool mxOn = false, myOn = false; for (auto& c : cables) if (c.type == PType::Mod && c.to == m->id) { if (c.toParam == xi) mxOn = true; if (c.toParam == yi) myOn = true; }
    if (R.settle > 0) R.settle--; const float dx = mxOn && !R.settle ? m->eff[xi].load(std::memory_order_relaxed) - bx : 0, dy = myOn && !R.settle ? m->eff[yi].load(std::memory_order_relaxed) - by : 0;   // what a cable adds
    const float nowX = clampf(bx + dx, 0, 1), nowY = clampf(by + dy, 0, 1), step = std::hypot(nowX - R.shX, nowY - R.shY); R.shX = nowX; R.shY = nowY; S.markX = nowX; S.markY = nowY;
    R.trailT += dt; if (R.trail.empty() || (std::hypot(R.trail.back().first - nowX, R.trail.back().second - nowY) > 0.02f)) { R.trail.push_back({nowX, nowY}); if (R.trail.size() > 60) R.trail.erase(R.trail.begin()); }
    int near = -1; float nd = 9; for (int k = 0; k < 8; k++) if (S.s[k].on) { const float q = std::hypot(S.s[k].x - nowX, S.s[k].y - nowY); if (q < nd) { nd = q; near = k; } } if (nd < 0.03f && !R.going) R.at = near;
    const bool woke = step > 1e-6f && R.still > 0.4f; R.still = step > 1e-6f ? 0 : R.still + dt; if (woke && !R.going) R.fresh = true; const bool re = near != R.nearest && R.nearest >= 0; R.nearest = near; S.nearest = near; S.to = R.going ? R.to : -1; S.going = R.going; S.left = R.going ? (1 - R.u) * (R.secs >= 0 ? R.secs : E("drift")) : 0; S.restLeft = std::lround(m->p[d->paramIndex("then")].load()) != 0 ? E("rest") - R.rest : -1;
    if (near >= 0 && !R.settle) {   // every setting: where it has got to, the scenes' mix there, and (if it moved) its new value
      for (auto& tp : mods) { UiMod& t = *tp; const ModuleDef* td = t.m->def; const int id = t.m->id; if (!takesPart(td) || S.out.count(id)) continue; const SceneUi::Mod* sm[8] = {}; bool some = false; for (int k = 0; k < 8; k++) if (S.s[k].on) { auto f = S.s[k].mods.find(id); if (f != S.s[k].mods.end()) { sm[k] = &f->second; some = true; } } if (!some) continue;
        const int np = (int)td->params.size(); auto& st = R.st[id]; if ((int)st.size() != np + 1) { st.assign(np + 1, Setting()); for (auto& z : st) { z.px = z.sx = bx; z.py = z.sy = by; z.ax = nowX; z.ay = nowY; } if (!R.fresh) for (auto& z : st) z.rel = true; }
        for (int j = 0; j <= np; j++) { const bool gate = j == np; if (!gate && !settingIn(td->params[j])) continue; Setting& z = st[j]; const ParamDef* q = gate ? nullptr : &td->params[j]; const bool pick = gate ? !sounds(td) : !q->opts.empty();
          float w[8], wt = 0; auto weigh = [&](float x, float y) { wt = 0; int bk = -1; for (int k = 0; k < 8; k++) { w[k] = 0; if (!sm[k]) continue; const float e = std::hypot(S.s[k].x - x, S.s[k].y - y); w[k] = e < NEAR ? 1e9f : 1.f / (e * e); wt += w[k]; if (bk < 0 || w[k] > w[bk]) bk = k; } return bk; };
          auto of = [&](int k) { return gate ? (sm[k]->on ? 1.f : 0.f) : j < (int)sm[k]->p.size() ? sm[k]->p[j] : td->params[j].def; }; auto mix = [&](float x, float y) { weigh(x, y); float v = 0; for (int k = 0; k < 8; k++) if (sm[k]) v += w[k] / wt * (gate ? of(k) : q->toNorm(of(k))); return v; };
          const float cur = gate ? (t.m->mute.load() ? 0.f : t.m->sceneGain.load(std::memory_order_relaxed)) : t.m->p[j].load(); const float curN = gate ? cur : q->toNorm(cur);
          const float a = stag * 0.75f * rough(id, j), len = 1 - stag * 0.75f; const float ui0 = R.going ? clampf((R.u - a) / len, 0, 1) : 1;
          if (R.fresh && R.going && !R.start) { z.rel = false; if (pick) z.win = weigh(z.ax, z.ay); else z.off = (curN - mix(z.ax, z.ay)) / std::max(0.05f, 1 - ui0); z.last = cur; }   // (part way through a drift: carry on from here)
          else if (R.fresh) { z.rel = false; z.sx = z.px; z.sy = z.py; if (z.ax < -1) { z.ax = nowX; z.ay = nowY; } if (pick) z.win = weigh(z.ax, z.ay); else z.off = curN - mix(z.ax, z.ay); z.last = cur; }
          else if (std::fabs(cur - z.last) > 1e-5f + std::fabs(z.last) * 1e-5f && !z.rel) { z.rel = true; if (gate && !t.m->mute.load()) t.m->sceneGain.store(1); }   // you moved it: it's yours for now
          const float ox = z.ax, oy = z.ay; if (R.going) { z.px = z.sx + (R.tx - z.sx) * ui0; z.py = z.sy + (R.ty - z.sy) * ui0; if (arrive) { z.px = R.tx; z.py = R.ty; } } else { const float k = 1 - std::exp(-dt / (0.05f + stag * 6 * rough(id, j))); z.px += (bx - z.px) * k; z.py += (by - z.py) * k; if (std::fabs(bx - z.px) + std::fabs(by - z.py) < 1e-4f) { z.px = bx; z.py = by; } }
          z.ax = clampf(z.px + dx, 0, 1); z.ay = clampf(z.py + dy, 0, 1); const float moved = std::hypot(z.ax - ox, z.ay - oy);
          if (z.rel && re && !R.going) { z.rel = false; if (pick) z.win = -1; else z.off = curN - mix(z.ax, z.ay); z.last = cur; }
          if (z.rel || (moved < 1e-7f && !arrive)) continue;
          if (pick) { const int bk = weigh(z.ax, z.ay); if (bk == z.win && !arrive) continue; z.win = bk; const float v = of(bk); if (gate) t.m->mute.store(v < 0.5f); else t.m->p[j].store(v); z.last = v; continue; }
          if (!R.going) z.off *= std::exp(-moved * 6); float v = mix(z.ax, z.ay) + (arrive ? 0 : z.off * (R.going ? 1 - ui0 : 1.f)); if (arrive) z.off = 0; v = clampf(v, 0, 1);
          if (gate) { t.m->sceneGain.store(v < 0.002f ? 1.f : v); t.m->mute.store(v < 0.002f); z.last = v < 0.002f ? 0.f : v; }
          else { float r = q->fromNorm(v); if (q->step >= 1) r = std::round(r); t.m->p[j].store(r); z.last = r; } } }
      R.fresh = R.start = false; }
    if (arrive) { R.going = false; R.rest = 0; R.at = R.to; R.arrived++; m->disp[1].store((float)R.arrived, std::memory_order_release); } } }

void Ui::drawScenes(Canvas& c, UiMod& u, int x, int y, int w, int vh) { SceneUi& S = scenesOf(u); SceneRun& R = *S.run; int mx, my, mw, mh; sceneMap(u, mx, my, mw, mh); const Geom g = geom(u); x = x - 3 + mx; y = y - g.vy + my; const uint8_t* ik = c.ink; c.ink = nullptr; (void)vh; (void)w;
  c.rect(x, y, mw, mh, 26); const ModuleDef* d = u.m->def; const float X = clampf(R.mx < 0 ? u.m->p[d->paramIndex("movx")].load() : S.markX, 0, 1), Y = clampf(R.my < 0 ? u.m->p[d->paramIndex("movy")].load() : S.markY, 0, 1); const int px = x + spotX(X, mw), py = y + spotY(Y, mh);
  for (size_t i = 1; i < R.trail.size(); i++) { const int ax = x + spotX(R.trail[i - 1].first, mw), ay = y + spotY(R.trail[i - 1].second, mh), bx = x + spotX(R.trail[i].first, mw), by = y + spotY(R.trail[i].second, mh), n = std::max(1, std::max(std::abs(bx - ax), std::abs(by - ay))); for (int k = 0; k < n; k++) c.px(ax + (bx - ax) * k / n, ay + (by - ay) * k / n, 18); }
  float wt = 0, ws[8] = {}; for (int k = 0; k < 8; k++) if (S.s[k].on) { const float e = std::max(0.02f, std::hypot(S.s[k].x - X, S.s[k].y - Y)); ws[k] = 1 / (e * e); wt += ws[k]; }
  for (int k = 0; k < 8; k++) if (S.s[k].on && ws[k] / wt > 0.05f) { const int bx = x + spotX(S.s[k].x, mw), by = y + spotY(S.s[k].y, mh); const float L = std::hypot((float)(bx - px), (float)(by - py)); const float gap = ws[k] / wt > 0.4f ? 2 : ws[k] / wt > 0.15f ? 3.5f : 5; for (float t = 5; t < L - 5; t += gap) c.px((int)std::lround(px + (bx - px) * t / L), (int)std::lround(py + (by - py) * t / L), 15); }   // a dotted line to each scene in the mix: the closer the dots, the more of it
  for (int k = 0; k < 8; k++) if (S.s[k].on) { const int bx = x + spotX(S.s[k].x, mw), by = y + spotY(S.s[k].y, mh); c.rect(bx - 4, by - 4, 9, 9, S.going && S.to == k ? ((int)(blink * 2) & 1 ? 14 : 7) : S.nearest == k ? 14 : 7); c.text(std::to_string(k + 1), bx - 1, by - 2, 15); }
  if (sceneCount(u)) { c.frame(px - 3, py - 3, 7, 7, 15); c.frame(px - 2, py - 2, 5, 5, 4); c.rect(px - 1, py - 1, 3, 3, 15); }
  c.ink = ik; auto mins = [](float s) { return s >= 90 ? std::to_string((int)std::lround(s / 60)) + " MIN" : std::to_string((int)std::ceil(std::max(0.f, s))) + " S"; }; std::string t; const int n = sceneCount(u);
  if (!n) t = "NO SCENES YET"; else if (S.going) t = (S.to >= 0 ? "TO " + std::to_string(S.to + 1) + "  " : "DRIFTING  ") + mins(S.left); else if (S.restLeft >= 0 && n > 1 && !u.m->mute.load()) t = "NEXT IN " + mins(S.restLeft); else t = S.nearest >= 0 ? "NEAREST " + std::to_string(S.nearest + 1) : ""; c.text(t, x, y + mh + 2, 15); }

// a press on the map: a scene (tap: drift there; drag: move it), the marker (drag), or open ground (tap: drift there; drag: the marker comes along)
bool Ui::scenePress(UiMod& u, int lx, int ly) { int x, y, w, h; sceneMap(u, x, y, w, h); if (lx < x || ly < y || lx >= x + w || ly >= y + h) return false; SceneUi& S = scenesOf(u); drag.kind = D_SCENE; drag.m = &u; drag.k = sceneAt(u, lx, ly);
  const bool mk = sceneCount(u) && std::abs(lx - x - spotX(S.markX, w)) <= 3 && std::abs(ly - y - spotY(S.markY, h)) <= 3; if (mk && drag.k < 0) drag.k = 8; return true; }
void Ui::sceneDrag(int wx, int wy, bool up) { UiMod* u = drag.m; if (!u || !u->scn) return; int x, y, w, h; sceneMap(*u, x, y, w, h); SceneUi& S = scenesOf(*u); const float X = clampf((wx - u->x - x - 5) / (float)(w - 11), 0, 1), Y = 1 - clampf((wy - u->y - y - 5) / (float)(h - 11), 0, 1); const int k = drag.k;
  if (!up) { if (k >= 0 && k < 8) { S.s[k].x = X; S.s[k].y = Y; } else if (sceneCount(*u)) { const ModuleDef* d = u->m->def; u->m->p[d->paramIndex("movx")].store(X); u->m->p[d->paramIndex("movy")].store(Y); } return; }
  if (drag.moved) { changed(); return; } if (!sceneCount(*u)) { status("SAVE A SCENE FIRST: GET THE PATCH HOW YOU LIKE IT, THEN TAP SAVE SCENE", 4); return; }
  if (u->m->mute.load()) { status("SCENES IS OFF: TURN IT ON TO DRIFT", 3); return; }
  if (k >= 0 && k < 8) { sceneGo(*u, S.s[k].x, S.s[k].y); status("DRIFTING TO SCENE " + std::to_string(k + 1), 2); } else if (k < 0) { sceneGo(*u, X, Y); status("DRIFTING THERE", 2); } }

Json sceneSave(const UiMod& u) { Json a = Json::array(); if (!u.scn) return a; for (int k = 0; k < 8; k++) { const auto& s = u.scn->s[k]; if (!s.on) continue; Json j = Json::object(); j.set("n", Json::number(k)); j.set("x", Json::number(s.x)); j.set("y", Json::number(s.y)); Json ms = Json::object();
    for (auto& kv : s.mods) { const ModuleDef* d = kv.second.def ? kv.second.def : nullptr; if (!d) continue; Json p = Json::object(); if (!kv.second.on) p.set("#off", Json::number(1)); for (size_t i = 0; i < kv.second.p.size() && i < d->params.size(); i++) if (settingIn(d->params[i]) && kv.second.p[i] != d->params[i].def) p.set(d->params[i].key, Json::number(kv.second.p[i])); ms.set(std::to_string(kv.first), p); }   // (only what isn't as it comes)
    j.set("m", ms); a.push(j); } return a; }
void sceneLoad(Ui& ui, UiMod& u, const Json* p, const std::map<int, UiMod*>* idm) { if (u.m->def->type != "scenes" || !p) return; SceneUi& S = ui.scenesOf(u); for (auto& s : S.s) s = SceneUi::Scene(); S.out.clear(); S.loaded = true; auto real = [&](int id) -> UiMod* { if (idm) { auto f = idm->find(id); return f == idm->end() ? nullptr : f->second; } return ui.byId(id); };
  if (const Json* o = p->get("sout")) for (auto& e : o->a) if (UiMod* m = real((int)e.n)) S.out.insert(m->m->id);
  if (const Json* a = p->get("scenes")) for (auto& j : a->a) { const int k = (int)j.num("n", -1); if (k < 0 || k > 7) continue; auto& s = S.s[k]; s.on = true; s.x = clampf((float)j.num("x"), 0, 1); s.y = clampf((float)j.num("y"), 0, 1); if (const Json* ms = j.get("m")) for (auto& kv : ms->o) { UiMod* m = real(std::atoi(kv.first.c_str())); if (!m) continue; const ModuleDef* d = m->m->def; SceneUi::Mod q; q.def = d; q.on = !kv.second.truthy("#off"); q.p.resize(d->params.size());
        for (size_t i = 0; i < q.p.size(); i++) { const ParamDef& r = d->params[i]; q.p[i] = clampf((float)kv.second.num(r.key, r.def), std::min(r.min, r.max), std::max(r.min, r.max)); } s.mods[m->m->id] = std::move(q); } } }
}  // namespace tb
