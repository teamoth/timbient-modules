// STAGE: plays MPEG-1 clips with pl_mpeg (MIT licence, third_party/pl_mpeg), and draws them as the patch's background
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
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

void stageBackground(const VideoFrame* f, int px, float fade, const StageLook& lk, uint32_t* pal, int slot, uint8_t* out, int SW, int SH) {
  if (!f || f->w <= 0 || f->h <= 0 || f->y.empty() || fade <= 0.001f) { std::memset(out, 25, (size_t)SW * SH); return; }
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
  px = std::max(1, px); const int cw = (SW + px - 1) / px, ch = (SH + px - 1) / px, vw = f->w, vh = f->h;
  const float s = std::max((float)cw / vw, (float)ch / vh);   // the clip covers the window (its edges cut off as needed)
  const int ks = std::max(1, std::min(4, (int)std::ceil(1 / s)));   // how many samples across each cell
  const bool colour = lk.mode == 2 && f->cw > 0 && (int)f->cb.size() == f->cw * f->ch;
  std::vector<uint8_t> cell((size_t)cw * ch);
  for (int j = 0; j < ch; j++) for (int i = 0; i < cw; i++) {
    float ay = 0, au = 0, av = 0;
    for (int b = 0; b < ks; b++) for (int a = 0; a < ks; a++) {
      const float vx = ((i + (a + 0.5f) / ks) - cw * 0.5f) / s + vw * 0.5f, vy = ((j + (b + 0.5f) / ks) - ch * 0.5f) / s + vh * 0.5f;
      const int xi = std::max(0, std::min(vw - 1, (int)vx)), yi = std::max(0, std::min(vh - 1, (int)vy)); ay += f->y[(size_t)yi * vw + xi];
      if (colour) { const size_t ci = (size_t)std::min(f->ch - 1, yi / 2) * f->cw + std::min(f->cw - 1, xi / 2); au += f->cb[ci]; av += f->cr[ci]; } }
    const float t = (B4[j & 3][i & 3] + 0.5f) / 16;   // this cell's place in the dither pattern
    const float y = std::max(0.f, std::min(1.f, (ay / (ks * ks) - 16) / 219.f));   // (MPEG's black and white: 16 and 235)
    if (colour) {
      const float u = (au / (ks * ks) - 128) / 224.f, v = (av / (ks * ks) - 128) / 224.f;
      RGB c{y + 1.402f * v, y - 0.344f * u - 0.714f * v, y + 1.772f * u};
      c = turn(c, lk.hue, lk.sat); c = {tone(c.r, lk), tone(c.g, lk), tone(c.b, lk)};
      c = {bg.r + (c.r - bg.r) * fade, bg.g + (c.g - bg.g) * fade, bg.b + (c.b - bg.b) * fade};
      auto lv = [&](float x) { return std::max(0, std::min(3, (int)std::floor(std::max(0.f, std::min(1.f, x)) * 3 + t))); };
      cell[(size_t)j * cw + i] = idx[lv(c.r) * 16 + lv(c.g) * 4 + lv(c.b)];
    } else {
      const float v = std::max(0.f, std::min(1.f, tone(y, lk)));
      const float target = bgL + (L[0] + (L[n - 1] - L[0]) * v - bgL) * fade;
      int r = 0; while (r < n - 2 && target > L[r + 1]) r++;   // where it falls between two shades
      const float span = L[r + 1] - L[r], fr = span > 1e-6f ? std::max(0.f, std::min(1.f, (target - L[r]) / span)) : 0.f;
      cell[(size_t)j * cw + i] = idx[ramp[fr > t ? r + 1 : r]]; } }
  for (int y = 0; y < SH; y++) { const uint8_t* row = &cell[(size_t)(y / px) * cw]; uint8_t* o = out + (size_t)y * SW; for (int x = 0; x < SW; x++) o[x] = row[x / px]; }
}

bool stagePick(int x, int y, float at) { return B4[y & 3][x & 3] + 0.5f < std::max(0.f, std::min(1.f, at)) * 16; }

void stageDissolve(const uint8_t* a, const uint8_t* b, float at, uint8_t* out, int SW, int SH) {
  const float t = std::max(0.f, std::min(1.f, at)) * 16;
  for (int y = 0; y < SH; y++) for (int x = 0; x < SW; x++) { const size_t i = (size_t)y * SW + x; out[i] = B4[y & 3][x & 3] + 0.5f < t ? b[i] : a[i]; }
}

}  // namespace tb
