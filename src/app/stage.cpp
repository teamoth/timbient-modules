// STAGE: plays MPEG-1 clips with pl_mpeg (MIT licence, third_party/pl_mpeg), and draws them as the patch's background
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <condition_variable>
#include <csignal>
#define PL_MPEG_IMPLEMENTATION
#include "../../third_party/pl_mpeg/pl_mpeg.h"
#include "stage.h"
#include <SDL3/SDL.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#ifdef _WIN32
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

namespace tb {

static FILE* openRead(const std::string& p) {   // (on Windows, a name with accents needs the wide version)
#ifdef _WIN32
  const int n = MultiByteToWideChar(CP_UTF8, 0, p.c_str(), -1, nullptr, 0); std::wstring w(n > 0 ? n : 0, L'\0');
  if (n > 0) MultiByteToWideChar(CP_UTF8, 0, p.c_str(), -1, &w[0], n); return _wfopen(w.c_str(), L"rb");
#else
  return std::fopen(p.c_str(), "rb");
#endif
}

VideoPlayer::VideoPlayer(const std::string& p, float startAt) : path(p) { jumpTo.store(startAt); th = std::thread([this] { run(); }); }
VideoPlayer::~VideoPlayer() { stop = true; if (th.joinable()) th.join(); }

bool VideoPlayer::latest(VideoFrame& f) {
  std::lock_guard<std::mutex> l(mx); if (!cur.seq) return false;
  if (f.seq != cur.seq) f = cur; return true;
}

static void copyFrame(plm_frame_t* fr, VideoFrame& o) {
  const int w = (int)fr->width, h = (int)fr->height, st = (int)fr->y.width, cw = (w + 1) / 2, ch = (h + 1) / 2, cst = (int)fr->cb.width;
  o.y.resize((size_t)w * h); o.cb.resize((size_t)cw * ch); o.cr.resize((size_t)cw * ch);
  for (int y = 0; y < h; y++) std::memcpy(&o.y[(size_t)y * w], fr->y.data + (size_t)y * st, (size_t)w);
  for (int y = 0; y < ch; y++) { std::memcpy(&o.cb[(size_t)y * cw], fr->cb.data + (size_t)y * cst, (size_t)cw); std::memcpy(&o.cr[(size_t)y * cw], fr->cr.data + (size_t)y * cst, (size_t)cw); }
  o.w = w; o.h = h; o.cw = cw; o.ch = ch; o.t = fr->time;
}

// Forwards: frame after frame, round to the start at the end. Backwards: MPEG-1 can only be decoded forwards, so a stretch at a
// time (from the whole picture before it, a few frames back) is decoded and kept, then shown from its end; then the stretch before.
void VideoPlayer::run() {
  FILE* f = openRead(path); plm_t* plm = f ? plm_create_with_file(f, 1) : nullptr;
  if (!plm || !plm_has_headers(plm) || plm_get_num_video_streams(plm) < 1) { if (plm) plm_destroy(plm); else if (f) std::fclose(f); bad = true; return; }
  plm_set_audio_enabled(plm, 0); plm_set_loop(plm, 0);
  double fps = plm_get_framerate(plm); if (!(fps > 1 && fps < 241)) fps = 25;
  const double per = 1.0 / fps, dur = plm_get_duration(plm); double owed = per;   // (owed: how much of the clip's time is due: the first frame at once)
  using clk = std::chrono::steady_clock; auto last = clk::now(); int misses = 0, dirNow = 1, asked = 1; bool turned = false;   // (turned: BOUNCE has turned it round)
  double pos = 0; std::vector<VideoFrame> back; VideoFrame show; bool have = false;
  auto refill = [&] {   // the stretch just before pos
    back.clear(); if (!(dur > per)) return;
    double target = pos - per * 0.5; if (target <= 0) target = dur;   // past the start: round to the end
    plm_frame_t* g = plm_seek_frame(plm, std::max(0.0, target - per * 0.5), 0); int guard = 0;
    while (g && g->time < target - per * 0.25 && guard++ < 400) { back.emplace_back(); copyFrame(g, back.back()); g = plm_decode_video(plm); } };
  while (!stop) {
    const auto now = clk::now(); owed += std::chrono::duration<double>(now - last).count() * std::max(0.f, speed.load()); last = now;
    if (owed > 0.5) owed = per;   // far behind (a slow moment, or a big jump in SPEED): just the next frame, not a rush to catch up
    const float j = jumpTo.exchange(-1);
    if (j >= 0 && dur > per) { back.clear(); plm_frame_t* g = plm_seek_frame(plm, std::min(0.999, (double)j) * dur, 0); if (g) { copyFrame(g, show); pos = g->time; have = true; owed = 0; } }
    const int a = dir.load() < 0 ? -1 : 1; if (a != asked || !bounce.load()) turned = false; asked = a;
    const int d = (turned ? -a : a) < 0 && dur > per ? -1 : 1;   // (a clip whose length is unknown only goes forwards)
    if (d != dirNow) { dirNow = d; back.clear(); if (d > 0 && dur > per) { plm_frame_t* g = plm_seek_frame(plm, pos, 1); if (g) { copyFrame(g, show); have = true; } } }
    bool fresh = have; have = false;
    while (owed >= per && !stop) { owed -= per;
      if (dirNow > 0) { plm_frame_t* g = plm_decode_video(plm); if (g) { copyFrame(g, show); pos = g->time; fresh = true; misses = 0; } else if (bounce.load() && dur > per) { turned = !turned; pos = dur; break; } else { plm_rewind(plm); pos = 0; if (++misses > 4) break; } }
      else { if (bounce.load() && back.empty() && pos <= per * 0.75) { turned = !turned; pos = 0; break; }   // at the start: BOUNCE turns it round
        if (back.empty()) refill(); if (back.empty()) { if (++misses > 4) break; continue; } show = std::move(back.back()); back.pop_back(); pos = show.t; fresh = true; misses = 0; } }
    if (fresh) { std::lock_guard<std::mutex> l(mx); const unsigned sq = cur.seq + 1; cur = show; cur.seq = sq; }
    else if (misses > 4) { bad = true; break; }
    const double wait = speed.load() > 0.001f ? std::min(0.02, (per - owed) / std::max(0.05f, speed.load())) : 0.02;
    std::this_thread::sleep_for(std::chrono::duration<double>(std::max(0.002, wait)));
  }
  plm_destroy(plm);
}

std::vector<std::string> listVideos(const std::string& dir) {
  std::vector<std::string> v; int n = 0; char** g = SDL_GlobDirectory(dir.c_str(), nullptr, SDL_GLOB_CASEINSENSITIVE, &n);
  if (g) { for (int i = 0; i < n; i++) { std::string s = g[i]; std::string lo = s; for (auto& ch : lo) ch = (char)std::tolower((unsigned char)ch);
      auto ends = [&](const char* e) { const size_t k = std::strlen(e); return lo.size() > k && lo.compare(lo.size() - k, k, e) == 0; };
      if ((ends(".mpg") || ends(".mpeg") || ends(".m1v")) && s.find('/') == std::string::npos && s.find('\\') == std::string::npos && s[0] != '.') v.push_back(s); }
    SDL_free(g); }
  std::sort(v.begin(), v.end(), [](const std::string& a, const std::string& b) { std::string x = a, y = b; for (auto& c : x) c = (char)std::tolower((unsigned char)c); for (auto& c : y) c = (char)std::tolower((unsigned char)c); return x < y; });
  return v;
}

void PixelSource::step(float dt, int bursts) {
  const int W = 160, H = 90; fr.w = W; fr.h = H; fr.cw = W / 2; fr.ch = H / 2; fr.y.resize((size_t)W * H); fr.cb.resize((size_t)fr.cw * fr.ch); fr.cr.resize((size_t)fr.cw * fr.ch);
  t += dt; auto rnd = [&] { rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5; return (rng & 0xffffff) / 16777216.f; };
  for (int b = 0; b < bursts; b++) { const int k = 8 + (int)(rnd() * 10); const float hx = rnd(), hue = rnd(); for (int s = 0; s < k; s++) sparks.push_back({std::fmod(hx + (rnd() - 0.5f) * 0.5f + 1, 1.f), -rnd() * 0.2f, 0.15f + rnd() * 0.35f, hue + (rnd() - 0.5f) * 0.1f}); }
  // the field: slow waves crossing, dark
  std::vector<float> L((size_t)W * H);
  for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) { const float fx = x / (float)W, fy = y / (float)H;
    float v = 0.5f + 0.25f * std::sin(fx * 7.1f + t * 0.23f + std::sin(fy * 3.3f + t * 0.11f) * 2) + 0.25f * std::sin(fy * 9.3f - t * 0.17f + std::cos(fx * 2.7f - t * 0.07f) * 2);
    L[(size_t)y * W + x] = v * 0.45f; }
  // the sparks: a bright head and a fading tail
  for (auto& s : sparks) { s.y += s.v * dt; const int sx = (int)(s.x * W);
    for (int k = 0; k < 12; k++) { const int yy = (int)(s.y * H) - k; if (yy < 0 || yy >= H || sx < 0 || sx >= W) continue; float& p = L[(size_t)yy * W + sx]; p = std::max(p, 1.f - k / 12.f); } }
  sparks.erase(std::remove_if(sparks.begin(), sparks.end(), [](const Spark& s) { return s.y > 1.2f; }), sparks.end());
  for (size_t i = 0; i < L.size(); i++) fr.y[i] = (uint8_t)(16 + std::max(0.f, std::min(1.f, L[i])) * 219);
  // its colours: a hue that wanders slowly across it
  for (int y = 0; y < fr.ch; y++) for (int x = 0; x < fr.cw; x++) { const float a = 6.2831853f * (t * 0.02f + x / (float)fr.cw * 0.4f + y / (float)fr.ch * 0.2f);
    fr.cb[(size_t)y * fr.cw + x] = (uint8_t)(128 + 60 * std::cos(a)); fr.cr[(size_t)y * fr.cw + x] = (uint8_t)(128 + 60 * std::sin(a)); }
  fr.seq++;
}

void frameFromRGBA(const uint8_t* px, int w, int h, int pitch, VideoFrame& f) {
  const int st = std::max(1, (w + 319) / 320); const int W = w / st, H = h / st; if (W < 2 || H < 2) return;
  f.w = W; f.h = H; f.cw = (W + 1) / 2; f.ch = (H + 1) / 2; f.y.resize((size_t)W * H); f.cb.assign((size_t)f.cw * f.ch, 128); f.cr.assign((size_t)f.cw * f.ch, 128);
  for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) { const uint8_t* p = px + (size_t)(y * st) * pitch + (size_t)(x * st) * 4; const float r = p[0], g = p[1], b = p[2];
    f.y[(size_t)y * W + x] = (uint8_t)(16 + (0.299f * r + 0.587f * g + 0.114f * b) * 219 / 255);
    if (!(x & 1) && !(y & 1)) { const size_t ci = (size_t)(y / 2) * f.cw + x / 2; f.cb[ci] = (uint8_t)std::max(0.f, std::min(255.f, 128 + (-0.169f * r - 0.331f * g + 0.5f * b) * 224 / 255)); f.cr[ci] = (uint8_t)std::max(0.f, std::min(255.f, 128 + (0.5f * r - 0.419f * g - 0.081f * b) * 224 / 255)); } }
  f.seq++;
}

static const int B4[4][4] = {{0, 8, 2, 10}, {12, 4, 14, 6}, {3, 11, 1, 9}, {15, 7, 13, 5}};
struct RGB { float r, g, b; };
static RGB unpack(uint32_t c) { return {(c & 255) / 255.f, ((c >> 8) & 255) / 255.f, ((c >> 16) & 255) / 255.f}; }
static uint32_t pack(RGB c) { auto q = [](float v) { return (uint32_t)std::lround(std::max(0.f, std::min(1.f, v)) * 255); }; return 0xff000000u | q(c.r) | (q(c.g) << 8) | (q(c.b) << 16); }
static float lumOf(RGB c) { return 0.3f * c.r + 0.59f * c.g + 0.11f * c.b; }
static float lumOf(uint32_t c) { return lumOf(unpack(c)); }
// HUE and SATURATION: round the colour wheel, and towards grey or away from it (keeping how light it is)
static RGB turn(RGB c, float hue, float sat) {
  if (std::fabs(hue) > 1e-4f) { const float a = hue * 6.2831853f, cs = std::cos(a), sn = std::sin(a);
    // round the grey axis (Rodrigues, about (1,1,1)/sqrt 3)
    const float k = (1 - cs) / 3, q = sn / std::sqrt(3.f);
    const RGB o = c; c.r = o.r * (cs + k) + o.g * (k - q) + o.b * (k + q); c.g = o.r * (k + q) + o.g * (cs + k) + o.b * (k - q); c.b = o.r * (k - q) + o.g * (k + q) + o.b * (cs + k); }
  if (std::fabs(sat - 1) > 1e-4f) { const float L = lumOf(c); c.r = L + (c.r - L) * sat; c.g = L + (c.g - L) * sat; c.b = L + (c.b - L) * sat; }
  return c;
}
static float tone(float v, const StageLook& lk) { return (v - 0.5f) * lk.contrast + 0.5f + lk.bright * 0.5f; }   // BRIGHTNESS and CONTRAST

static float pingpong(float x) { x = std::fmod(x, 2.f); if (x < 0) x += 2; return x > 1 ? 2 - x : x; }   // past an edge: the picture again, mirrored (no seams)
static unsigned hash3(unsigned a, unsigned b, unsigned c) { unsigned h = a * 0x9E3779B1u ^ (b + 0x7F4A7C15u) * 0x85EBCA77u ^ c * 0xC2B2AE3Du; h ^= h >> 15; h *= 0x2C1B3C6Du; h ^= h >> 12; h *= 0x297A2D39u; h ^= h >> 15; return h; }

void stageBackground(const VideoFrame* f, int px, float fade, const StageLook& lk, const StageFx& fx, StageTrail* trail, uint32_t* pal, int slot, uint8_t* out, int SW, int SH) {
  auto usable = [](const VideoFrame* v) { return v && v->w > 0 && v->h > 0 && !v->y.empty(); };
  const VideoFrame* fb = usable(fx.b) && fx.mix > 0.001f ? fx.b : nullptr; float mix = fx.mix;
  if (!usable(f)) { f = fb; fb = nullptr; mix = 0; }   // (only the second clip: all of it)
  if (!usable(f) || fade <= 0.001f) { std::memset(out, 25, (size_t)SW * SH); if (trail) trail->cw = 0; return; }
  if (mix >= 0.999f && fb) { f = fb; fb = nullptr; mix = 0; }
  uint32_t cols[64]; int nc = 0;   // the colours it draws in (into pal[slot ..])
  int ramp[16]; float L[16]; int n = 0;   // THEME and TINT: shades, darkest first (cols[k])
  if (lk.mode == 2) {   // OWN: 4 levels of each of red, green and blue
    for (int r = 0; r < 4; r++) for (int g = 0; g < 4; g++) for (int b = 0; b < 4; b++) cols[nc++] = pack({r / 3.f, g / 3.f, b / 3.f});
  } else {
    if (lk.mode == 1) {   // TINT: from near black to near white, in the one colour
      const RGB base = turn({1, 0.25f, 0.25f}, lk.hue, 1);   // (a red turned to HUE)
      for (int k = 0; k < 9; k++) { const float t = k / 8.f; RGB c;
        if (t < 0.5f) { const float a = 0.06f + t * 2 * 0.94f; c = {base.r * a, base.g * a, base.b * a}; } else { const float a = (t - 0.5f) * 2 * 0.85f; c = {base.r + (1 - base.r) * a, base.g + (1 - base.g) * a, base.b + (1 - base.b) * a}; }
        c = turn(c, 0, lk.sat); cols[nc] = pack(c); ramp[n] = nc; L[n] = lumOf(cols[nc]); nc++; n++; }
    } else {   // THEME: its shades (each colour once), turned by HUE and SATURATION
      static const int CAND[] = {26, 25, 30, 27, 49, 3, 29, 31, 17, 7, 9, 28, 4};
      for (int c : CAND) { bool dup = false; for (int k = 0; k < nc; k++) if ((cols[k] & 0xffffff) == (pack(turn(unpack(pal[c]), lk.hue, lk.sat)) & 0xffffff)) dup = true;
        if (!dup) { cols[nc] = pack(turn(unpack(pal[c]), lk.hue, lk.sat)); ramp[n] = nc; L[n] = lumOf(cols[nc]); nc++; n++; } }
    }
    for (int i = 1; i < n; i++) for (int j = i; j > 0 && L[j] < L[j - 1]; j--) { std::swap(L[j], L[j - 1]); std::swap(ramp[j], ramp[j - 1]); }
    if (n < 2) { std::memset(out, 25, (size_t)SW * SH); return; }
  }
  // where each colour goes: its own slot, or (on the module) the nearest of the theme's
  uint8_t idx[64];
  for (int k = 0; k < nc; k++) {
    if (slot >= 0) { pal[slot + k] = cols[k]; idx[k] = (uint8_t)(slot + k); continue; }
    const RGB c = unpack(cols[k]); float best = 1e9f; int bi = 25;
    for (int i = 0; i <= 48; i++) { const RGB p = unpack(pal[i]); const float d = (p.r - c.r) * (p.r - c.r) * 3 + (p.g - c.g) * (p.g - c.g) * 4 + (p.b - c.b) * (p.b - c.b) * 2; if (d < best) { best = d; bi = i; } }
    idx[k] = (uint8_t)bi; }
  const float bgL = lumOf(pal[25]); const RGB bg = unpack(pal[25]);
  px = std::max(1, px); const int cw = (SW + px - 1) / px, ch = (SH + px - 1) / px;
  const bool colour = lk.mode == 2;
  const int planes = colour ? 3 : 1;
  // TRAILS: the last frames' values (reset when the size or colouring changes)
  const bool trails = trail && fx.trails > 0.001f;
  if (trail && (trail->cw != cw || trail->ch != ch || trail->mode != planes)) { trail->cw = 0; }
  const float keep = trails ? std::pow(std::min(0.985f, fx.trails * 0.985f), std::max(0.f, fx.dt) * 30) : 0.f;   // how much of the last frames stays
  if (trails && trail->cw == 0) { trail->v.assign((size_t)cw * ch * planes, -1.f); trail->cw = cw; trail->ch = ch; trail->mode = planes; }
  // where on screen each sample is (in screen heights, the middle 0), through SPIN, ZOOM and the drift, to a place in the clip
  const float A = (float)cw / ch, zoom = std::max(1.f, fx.zoom), turnA = fx.spin * 6.2831853f;
  const float csA = std::cos(turnA), snA = std::sin(turnA);
  auto where = [&](float X, float Y, float& u, float& v, const VideoFrame* fr) {
    float x = X * A, y = Y;
    if (std::fabs(turnA) > 1e-5f) { const float x2 = x * csA - y * snA, y2 = x * snA + y * csA; x = x2; y = y2; }
    x = x / zoom + fx.dx; y = y / zoom + fx.dy;
    const float FA = (float)fr->w / fr->h, k = std::max(1.f, A / FA);   // the clip covers the screen
    u = pingpong(0.5f + x / (FA * k)); v = pingpong(0.5f + y / k); };
  auto sample = [&](const VideoFrame* fr, float u, float v, float& Y, float& U, float& V) {
    const int xi = std::max(0, std::min(fr->w - 1, (int)(u * fr->w))), yi = std::max(0, std::min(fr->h - 1, (int)(v * fr->h))); Y = fr->y[(size_t)yi * fr->w + xi];
    if (colour && fr->cw > 0 && (int)fr->cb.size() == fr->cw * fr->ch) { const size_t ci = (size_t)std::min(fr->ch - 1, yi / 2) * fr->cw + std::min(fr->cw - 1, xi / 2); U = fr->cb[ci]; V = fr->cr[ci]; } else { U = V = 128; } };
  const float foot = (float)f->h / (std::max(1.f, A / ((float)f->w / f->h)) * ch * zoom);   // how many of the clip's pixels a cell spans
  const int ks = std::max(1, std::min(3, (int)std::ceil(foot)));
  // 1: each cell's colour (or brightness), from the clip(s), through FLOW's slow bending
  const size_t NC = (size_t)cw * ch; std::vector<float> val(NC * planes);
  const float fl = std::max(0.f, std::min(1.f, fx.flow)), T = fx.time;
  for (int j = 0; j < ch; j++) for (int i = 0; i < cw; i++) {
    float ay = 0, au = 0, av = 0;
    for (int b = 0; b < ks; b++) for (int a = 0; a < ks; a++) {
      float X = (i + (a + 0.5f) / ks) / cw - 0.5f, Y = (j + (b + 0.5f) / ks) / ch - 0.5f; float u, v, sy, su, sv;
      if (fl > 0.001f) {   // FLOW: as if through moving water, or heat haze
        const float x0 = X, y0 = Y;
        X += fl * 0.045f * (std::sin(y0 * 7.3f + T * 0.41f + std::sin(x0 * 4.1f + T * 0.23f) * 1.7f) + 0.5f * std::sin(y0 * 17.f - T * 0.67f));
        Y += fl * 0.040f * (std::sin(x0 * 6.1f - T * 0.37f + std::cos(y0 * 3.7f - T * 0.19f) * 1.9f) + 0.5f * std::sin(x0 * 15.f + T * 0.59f)); }
      where(X, Y, u, v, f); sample(f, u, v, sy, su, sv);
      if (fb) { float u2, v2, y2, u2c, v2c; where(X, Y, u2, v2, fb); sample(fb, u2, v2, y2, u2c, v2c); sy += (y2 - sy) * mix; su += (u2c - su) * mix; sv += (v2c - sv) * mix; }
      ay += sy; au += su; av += sv; }
    const float kk = 1.f / (ks * ks), y = std::max(0.f, std::min(1.f, (ay * kk - 16) / 219.f));   // (MPEG's black and white: 16 and 235)
    float* w = &val[((size_t)j * cw + i) * planes];
    if (colour) { const float u = (au * kk - 128) / 224.f, v = (av * kk - 128) / 224.f;
      RGB c{y + 1.402f * v, y - 0.344f * u - 0.714f * v, y + 1.772f * u}; c = turn(c, lk.hue, lk.sat); w[0] = tone(c.r, lk); w[1] = tone(c.g, lk); w[2] = tone(c.b, lk); }
    else w[0] = tone(y, lk);
    for (int q = 0; q < planes; q++) w[q] = std::max(0.f, std::min(1.f, w[q])); }
  // 2: GLOW: the bright parts bleed softly into what's round them (a wide blur of just the bright, added back)
  if (fx.glow > 0.001f) {
    const int r = std::max(1, std::min(cw, ch) / 12); std::vector<float> br(NC), tmp(NC);
    for (size_t k = 0; k < NC; k++) { float m = 0; for (int q = 0; q < planes; q++) m = std::max(m, val[k * planes + q]); br[k] = std::max(0.f, m - 0.45f) / 0.55f; }
    for (int pass = 0; pass < 2; pass++) {   // (twice across and down: soft)
      for (int j = 0; j < ch; j++) { float acc = 0; int cnt = 0; for (int i = -r; i < cw + r; i++) { if (i + r < cw) { acc += br[(size_t)j * cw + i + r]; cnt++; } if (i - r - 1 >= 0) { acc -= br[(size_t)j * cw + i - r - 1]; cnt--; } if (i >= 0 && i < cw) tmp[(size_t)j * cw + i] = acc / std::max(1, cnt); } }
      for (int i = 0; i < cw; i++) { float acc = 0; int cnt = 0; for (int j = -r; j < ch + r; j++) { if (j + r < ch) { acc += tmp[(size_t)(j + r) * cw + i]; cnt++; } if (j - r - 1 >= 0) { acc -= tmp[(size_t)(j - r - 1) * cw + i]; cnt--; } if (j >= 0 && j < ch) br[(size_t)j * cw + i] = acc / std::max(1, cnt); } } }
    for (size_t k = 0; k < NC; k++) { const float g = br[k] * fx.glow * 1.4f; for (int q = 0; q < planes; q++) { float& w = val[k * planes + q]; w = std::min(1.f, w + g * (1 - w)); } } }
  // 3: FEEDBACK: the last picture laid back over, a little bigger and turned, so things drift outwards like smoke; then TRAILS
  if (trail && fx.feedback > 0.001f) {
    if (trail->fb.size() != NC * planes || trail->fbw != cw) { trail->fb = val; trail->fbw = cw; }
    else { const float k = std::min(0.94f, fx.feedback * 0.94f), sc = 1.f / 1.035f, an = 0.012f, cs = std::cos(an), sn = std::sin(an); std::vector<float> nb(NC * planes);
      for (int j = 0; j < ch; j++) for (int i = 0; i < cw; i++) {
        const float dx = i + 0.5f - cw * 0.5f, dy = (j + 0.5f - ch * 0.5f); const int si = (int)std::floor((dx * cs - dy * sn) * sc + cw * 0.5f), sj = (int)std::floor((dx * sn + dy * cs) * sc + ch * 0.5f);
        for (int q = 0; q < planes; q++) { const float now = val[((size_t)j * cw + i) * planes + q]; const float old = si >= 0 && si < cw && sj >= 0 && sj < ch ? trail->fb[((size_t)sj * cw + si) * planes + q] : now;
          nb[((size_t)j * cw + i) * planes + q] = std::max(now * (1 - k * 0.5f), now + (old - now) * k); } }
      trail->fb.swap(nb); val = trail->fb; } }
  else if (trail) trail->fb.clear();
  if (trails) for (size_t k = 0; k < NC * planes; k++) { float& m = trail->v[k]; m = m < 0 ? val[k] : m * keep + val[k] * (1 - keep); val[k] = m; }
  // 4: into the few colours, dithered, fading into the background towards the EDGES
  std::vector<uint8_t> cell(NC);
  const float eg = std::max(0.f, std::min(1.f, fx.edges));
  for (int j = 0; j < ch; j++) for (int i = 0; i < cw; i++) {
    float t;   // this cell's place in the dither pattern
    switch (fx.dither) { case 1: t = (hash3(i, j, fx.seed) & 0xffff) / 65536.f; break; case 2: t = ((j % 3) + 0.5f) / 3; break; case 3: t = 0.5f; break; default: t = (B4[j & 3][i & 3] + 0.5f) / 16; }
    float fd = fade;
    if (eg > 0.001f) { const float ex = (i + 0.5f) / cw * 2 - 1, ey = (j + 0.5f) / ch * 2 - 1, d = std::sqrt(ex * ex * 0.85f + ey * ey);   // (an oval)
      const float inner = 1.f - eg * 0.85f, e = std::max(0.f, std::min(1.f, (d - inner) / std::max(0.05f, 1.05f - inner))); fd *= 1 - e * e * (3 - 2 * e); }
    const float* w = &val[((size_t)j * cw + i) * planes];
    if (colour) {
      RGB c{w[0], w[1], w[2]}; c = {bg.r + (c.r - bg.r) * fd, bg.g + (c.g - bg.g) * fd, bg.b + (c.b - bg.b) * fd};
      auto lv = [&](float x) { return std::max(0, std::min(3, (int)std::floor(std::max(0.f, std::min(1.f, x)) * 3 + t))); };
      cell[(size_t)j * cw + i] = idx[lv(c.r) * 16 + lv(c.g) * 4 + lv(c.b)];
    } else {
      const float target = bgL + (L[0] + (L[n - 1] - L[0]) * w[0] - bgL) * fd;
      int r = 0; while (r < n - 2 && target > L[r + 1]) r++;   // where it falls between two shades
      const float span = L[r + 1] - L[r], fr = span > 1e-6f ? std::max(0.f, std::min(1.f, (target - L[r]) / span)) : 0.f;
      cell[(size_t)j * cw + i] = idx[ramp[fr > t ? r + 1 : r]]; } }
  for (int y = 0; y < SH; y++) { const uint8_t* rowp = &cell[(size_t)(y / px) * cw]; uint8_t* o = out + (size_t)y * SW; for (int x = 0; x < SW; x++) o[x] = rowp[x / px]; }
}

bool stagePick(int x, int y, float at) { return B4[y & 3][x & 3] + 0.5f < std::max(0.f, std::min(1.f, at)) * 16; }

void stageDissolve(const uint8_t* a, const uint8_t* b, float at, uint8_t* out, int SW, int SH) {
  const float t = std::max(0.f, std::min(1.f, at)) * 16;
  for (int y = 0; y < SH; y++) for (int x = 0; x < SW; x++) { const size_t i = (size_t)y * SW + x; out[i] = B4[y & 3][x & 3] + 0.5f < t ? b[i] : a[i]; }
}

// ---------------- RECORD STAGE ----------------
std::string StageRecorder::findFfmpeg(const std::string& chosen) {
  // (anything there but a folder: winget's ffmpeg.exe is a link, which isn't counted as a plain file)
  auto exists = [](const std::string& p) { SDL_PathInfo pi; return SDL_GetPathInfo(p.c_str(), &pi) && pi.type != SDL_PATHTYPE_DIRECTORY; };
  if (!chosen.empty() && exists(chosen)) return chosen;
#ifdef _WIN32
  const char* exe = "ffmpeg.exe"; const char sep = ';', slash = '\\';
#else
  const char* exe = "ffmpeg"; const char sep = ':', slash = '/';
#endif
  std::vector<std::string> dirs; if (const char* p = SDL_getenv("PATH")) { std::string s = p; size_t a = 0; while (a <= s.size()) { size_t b = s.find(sep, a); if (b == std::string::npos) b = s.size(); if (b > a) dirs.push_back(s.substr(a, b - a)); a = b + 1; } }
#ifdef _WIN32
  if (const char* la = SDL_getenv("LOCALAPPDATA")) {
    dirs.push_back(std::string(la) + "\\Microsoft\\WinGet\\Links");   // (where winget puts it)
    // winget's own copy: Packages\Gyan.FFmpeg_...\ffmpeg-7.1-full_build\bin (found even if the app started before the PATH changed)
    struct Walk { std::vector<std::string>* out; std::string base; int depth; };
    auto walk = [](void* ud, const char* dir, const char* name) -> SDL_EnumerationResult { Walk* w = (Walk*)ud; std::string n = name, low = n; for (auto& c : low) c = (char)std::tolower((unsigned char)c);
      if (w->depth == 0 && low.find("ffmpeg") == std::string::npos) return SDL_ENUM_CONTINUE;
      const std::string p = std::string(dir) + n; if (w->depth == 1) { w->out->push_back(p + "\\bin"); return SDL_ENUM_CONTINUE; }
      Walk w2{w->out, p, 1}; SDL_EnumerateDirectory(p.c_str(), +[](void* u2, const char* d2, const char* n2) -> SDL_EnumerationResult { Walk* x = (Walk*)u2; x->out->push_back(std::string(d2) + n2 + "\\bin"); return SDL_ENUM_CONTINUE; }, &w2); return SDL_ENUM_CONTINUE; };
    Walk w{&dirs, "", 0}; SDL_EnumerateDirectory((std::string(la) + "\\Microsoft\\WinGet\\Packages").c_str(), walk, &w); }
  for (const char* d : {"C:\\ffmpeg\\bin", "C:\\Program Files\\ffmpeg\\bin", "C:\\ProgramData\\chocolatey\\bin"}) dirs.push_back(d);
  if (const char* up = SDL_getenv("USERPROFILE")) dirs.push_back(std::string(up) + "\\scoop\\shims");
#else
  for (const char* d : {"/opt/homebrew/bin", "/usr/local/bin", "/usr/bin", "/opt/local/bin"}) dirs.push_back(d);   // (an app opened from the Finder doesn't see Homebrew's PATH)
#endif
  for (auto& d : dirs) { std::string p = d; if (!p.empty() && p.back() != slash && p.back() != '/') p += slash; p += exe; if (exists(p)) return p; }
  return "";
}

#ifdef _WIN32
struct WinProc { HANDLE process = nullptr, write = nullptr; };
#endif

bool StageRecorder::start(const std::string& ff, const std::string& out, int W, int H) {
  stop(); w = W & ~1; h = H & ~1; path = out; if (w < 16 || h < 16) return false;
  char args[512]; std::snprintf(args, sizeof args, " -y -loglevel error -f rawvideo -pixel_format rgb24 -video_size %dx%d -framerate 30 -i - -c:v libx264 -preset veryfast -crf 18 -pix_fmt yuv420p -movflags +faststart ", w, h);
  const std::string cmd = "\"" + ff + "\"" + args + "\"" + out + "\"";
#ifdef _WIN32
  SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE}; HANDLE rd = nullptr, wr = nullptr; if (!CreatePipe(&rd, &wr, &sa, 1 << 22)) return false; SetHandleInformation(wr, HANDLE_FLAG_INHERIT, 0);
  HANDLE log = INVALID_HANDLE_VALUE; { const std::string lp = out + ".log"; const int ln = MultiByteToWideChar(CP_UTF8, 0, lp.c_str(), -1, nullptr, 0); std::wstring lw(ln > 0 ? ln : 1, L'\0'); if (ln > 0) MultiByteToWideChar(CP_UTF8, 0, lp.c_str(), -1, &lw[0], ln);
    log = CreateFileW(lw.c_str(), GENERIC_WRITE, FILE_SHARE_READ, &sa, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr); }   // (what FFmpeg says, beside the video, in case it goes wrong)
  STARTUPINFOW si{}; si.cb = sizeof si; si.dwFlags = STARTF_USESTDHANDLES; si.hStdInput = rd; si.hStdOutput = log != INVALID_HANDLE_VALUE ? log : nullptr; si.hStdError = si.hStdOutput; PROCESS_INFORMATION pi{};
  const int n = MultiByteToWideChar(CP_UTF8, 0, cmd.c_str(), -1, nullptr, 0); std::wstring wc(n > 0 ? n : 1, L'\0'); if (n > 0) MultiByteToWideChar(CP_UTF8, 0, cmd.c_str(), -1, &wc[0], n);
  const BOOL ok = CreateProcessW(nullptr, &wc[0], nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi); CloseHandle(rd); if (log != INVALID_HANDLE_VALUE) CloseHandle(log);   // (no console window)
  if (!ok) { CloseHandle(wr); return false; } CloseHandle(pi.hThread); proc = new WinProc{pi.hProcess, wr};
#else
  static bool quiet = false; if (!quiet) { std::signal(SIGPIPE, SIG_IGN); quiet = true; }   // (if FFmpeg stops, writing to it mustn't stop the app)
  FILE* f = popen((cmd + " 2>\"" + out + ".log\"").c_str(), "w"); if (!f) return false; proc = f;
#endif
  running = true; quit = false; owed = 0; sent = 0; q.clear(); th = std::thread([this] { writer(); }); return true;
}

void StageRecorder::writer() {
  for (;;) { std::vector<uint8_t> f; { std::unique_lock<std::mutex> l(mx); cv.wait(l, [&] { return quit || !q.empty(); }); if (q.empty()) break; f.swap(q.front()); q.erase(q.begin()); }
#ifdef _WIN32
    DWORD done = 0; WriteFile(((WinProc*)proc)->write, f.data(), (DWORD)f.size(), &done, nullptr);
#else
    std::fwrite(f.data(), 1, f.size(), (FILE*)proc);
#endif
  }
}

void StageRecorder::frame(const uint8_t* px, int pitch, int sw, int sh, float dt) {
  if (!running || sw <= 0 || sh <= 0) return;
  owed += dt * 30; if (owed < 1) return; int copies = std::min(4, (int)owed); owed -= copies; if (owed > 4) owed = 0;   // 30 a second: a slow moment repeats the picture, a fast one skips
  std::vector<uint8_t> f((size_t)w * h * 3, 0);
  const float s = std::min((float)w / sw, (float)h / sh); const int dw = (int)(sw * s), dh = (int)(sh * s), ox = (w - dw) / 2, oy = (h - dh) / 2;   // fitted, black round it
  for (int y = 0; y < dh; y++) { const uint8_t* row = px + (size_t)std::min(sh - 1, (int)(y / s)) * pitch; uint8_t* o = &f[((size_t)(y + oy) * w + ox) * 3];
    for (int x = 0; x < dw; x++) { const uint8_t* p = row + (size_t)std::min(sw - 1, (int)(x / s)) * 3; o[0] = p[0]; o[1] = p[1]; o[2] = p[2]; o += 3; } }
  std::lock_guard<std::mutex> l(mx); for (int k = 0; k < copies; k++) { if (q.size() > 45) q.erase(q.begin()); q.push_back(f); sent++; } cv.notify_one();   // (falling behind: the oldest go)
}

bool StageRecorder::stop() {
  if (!running) return false; { std::lock_guard<std::mutex> l(mx); quit = true; } cv.notify_one(); if (th.joinable()) th.join(); running = false;
#ifdef _WIN32
  WinProc* wp = (WinProc*)proc; CloseHandle(wp->write); WaitForSingleObject(wp->process, 15000); CloseHandle(wp->process); delete wp;
#else
  pclose((FILE*)proc);
#endif
  proc = nullptr;
  SDL_PathInfo pi; const bool made = SDL_GetPathInfo(path.c_str(), &pi) && pi.size > 2048 && sent > 0;
  if (made) SDL_RemovePath((path + ".log").c_str()); return made;
}

}  // namespace tb

namespace tb {
const VideoFrame* Mosher::step(const VideoFrame* in, float amount, bool snap) {
  if (!in || in->w <= 0 || in->h <= 0 || in->y.empty() || amount <= 0.001f) { have = false; return in; }
  if (have && !snap && in == lastIn && in->seq == lastSeq) return &out;   // no new frame: as it was
  lastIn = in; lastSeq = in->seq;
  const int s = std::max(1, (in->w + 319) / 320), w = std::max(8, in->w / s), h = std::max(8, in->h / s); const size_t n = (size_t)w * h;
  if (w != W || h != H || s != sc) { W = w; H = h; sc = s; have = false; for (auto* v : {&Y, &U, &V, &Y2, &U2, &V2, &pY, &pU, &pV, &cY, &cU, &cV}) v->assign(n, 0.f); vx.assign((size_t)(W / 8 + 1) * (H / 8 + 1), 0.f); vy = vx; }
  // the new frame, smaller: brightness, and colour (centred on 0)
  const bool chroma = in->cw > 0 && (int)in->cb.size() == in->cw * in->ch;
  for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) { const int sx = std::min(in->w - 1, x * s), sy = std::min(in->h - 1, y * s); const size_t i = (size_t)y * W + x;
    cY[i] = in->y[(size_t)sy * in->w + sx];
    if (chroma) { const size_t ci = (size_t)std::min(in->ch - 1, sy / 2) * in->cw + std::min(in->cw - 1, sx / 2); cU[i] = in->cb[ci] - 128.f; cV[i] = in->cr[ci] - 128.f; } else cU[i] = cV[i] = 0; }
  if (!have || snap) { Y = cY; U = cU; V = cV; std::fill(vx.begin(), vx.end(), 0.f); std::fill(vy.begin(), vy.end(), 0.f); have = true; }
  else {
    const float MO = std::min(1.f, amount), bl = MO > 0.5f ? (MO - 0.5f) * 2 : 0.f, mo = MO < 0.5f ? MO * 2 * 0.96f : 0.96f + 0.04f * bl;   // mo: how much stays moved; bl: the bloom
    double md = 0; for (size_t i = 0; i < n; i += 3) md += std::fabs(cY[i] - pY[i]); md /= (double)((n + 2) / 3);
    const float rk = md > 30 ? 0.f : 0.35f + 0.65f * bl, g = 1.f + 1.6f * bl;   // a cut: nothing of its change carried in (the dropped key frame)
    const int MB = 8, SR = 8, bw = W / MB + 1;
    auto clampi = [](int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; };
    for (int by = 0; by < H; by += MB) for (int bx = 0; bx < W; bx += MB) {
      int bdx = 0, bdy = 0; float best = 1e30f;   // where this square was in the last frame
      for (int dy = -SR; dy <= SR; dy += 2) for (int dx = -SR; dx <= SR; dx += 2) { float sad = 2.f * (std::abs(dx) + std::abs(dy));
        for (int y = by; y < by + MB && y < H; y += 2) for (int x = bx; x < bx + MB && x < W; x += 2) sad += std::fabs(cY[(size_t)y * W + x] - pY[(size_t)clampi(y + dy, 0, H - 1) * W + clampi(x + dx, 0, W - 1)]);
        if (sad < best) { best = sad; bdx = dx; bdy = dy; } }
      const int bi = (by / MB) * bw + bx / MB; vx[bi] = vx[bi] * 0.85f * bl + bdx; vy[bi] = vy[bi] * 0.85f * bl + bdy;   // blooming: it keeps drifting the way it went
      const int ddx = (int)std::lround(vx[bi]), ddy = (int)std::lround(vy[bi]);
      float dU = 0, dV = 0; int nn = 0;   // the colour's change, for the whole square (coarse, as video's colour is)
      for (int y = by; y < by + MB && y < H; y++) for (int x = bx; x < bx + MB && x < W; x++) { const size_t a = (size_t)y * W + x, b = (size_t)clampi(y + bdy, 0, H - 1) * W + clampi(x + bdx, 0, W - 1); dU += cU[a] - pU[b]; dV += cV[a] - pV[b]; nn++; }
      dU /= std::max(1, nn); dV /= std::max(1, nn);
      for (int y = by; y < by + MB && y < H; y++) for (int x = bx; x < bx + MB && x < W; x++) {
        const size_t a = (size_t)y * W + x, from = (size_t)clampi(y + ddy, 0, H - 1) * W + clampi(x + ddx, 0, W - 1), was = (size_t)clampi(y + bdy, 0, H - 1) * W + clampi(x + bdx, 0, W - 1);
        float yy = Y[from] + (cY[a] - pY[was]) * rk, uu = U[from] + (bl > 0 ? dU : cU[a] - pU[was]) * rk * g, vv = V[from] + (bl > 0 ? dV : cV[a] - pV[was]) * rk * g;
        yy = yy * mo + cY[a] * (1 - mo); uu = uu * mo + cU[a] * (1 - mo); vv = vv * mo + cV[a] * (1 - mo);
        Y2[a] = std::max(0.f, std::min(255.f, yy)); U2[a] = std::fmod(uu + 128.f + 2560.f, 256.f) - 128.f; V2[a] = std::fmod(vv + 128.f + 2560.f, 256.f) - 128.f; } }   // colour past its range wraps round
    Y.swap(Y2); U.swap(U2); V.swap(V2); }
  pY = cY; pU = cU; pV = cV;
  // out, as a frame like the source's (colour at half size)
  out.w = W; out.h = H; out.cw = (W + 1) / 2; out.ch = (H + 1) / 2; out.y.resize(n); out.cb.resize((size_t)out.cw * out.ch); out.cr.resize((size_t)out.cw * out.ch);
  for (size_t i = 0; i < n; i++) out.y[i] = (uint8_t)std::lround(Y[i]);
  for (int y = 0; y < out.ch; y++) for (int x = 0; x < out.cw; x++) { const size_t a = (size_t)std::min(H - 1, y * 2) * W + std::min(W - 1, x * 2);
    out.cb[(size_t)y * out.cw + x] = (uint8_t)std::max(0.f, std::min(255.f, U[a] + 128.f)); out.cr[(size_t)y * out.cw + x] = (uint8_t)std::max(0.f, std::min(255.f, V[a] + 128.f)); }
  out.seq = ++outSeq; out.t = in->t; return &out; }
}  // namespace tb
