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

VideoPlayer::VideoPlayer(const std::string& p) : path(p) { th = std::thread([this] { run(); }); }
VideoPlayer::~VideoPlayer() { stop = true; if (th.joinable()) th.join(); }

bool VideoPlayer::latest(std::vector<uint8_t>& luma, int& w, int& h, unsigned& seq) {
  std::lock_guard<std::mutex> l(mx); if (!bseq) return false;
  if (seq != bseq) { luma = buf; w = bw; h = bh; seq = bseq; } return true;
}

void VideoPlayer::run() {
  FILE* f = openRead(path); plm_t* plm = f ? plm_create_with_file(f, 1) : nullptr;
  if (!plm || !plm_has_headers(plm) || plm_get_num_video_streams(plm) < 1) { if (plm) plm_destroy(plm); else if (f) std::fclose(f); bad = true; return; }
  plm_set_audio_enabled(plm, 0); plm_set_loop(plm, 1);
  double fps = plm_get_framerate(plm); if (!(fps > 1 && fps < 241)) fps = 25;
  const double per = 1.0 / fps; double owed = per;   // (owed: how much of the clip's time is due: the first frame at once)
  using clk = std::chrono::steady_clock; auto last = clk::now(); int misses = 0;
  while (!stop) {
    const auto now = clk::now(); owed += std::chrono::duration<double>(now - last).count() * std::max(0.f, speed.load()); last = now;
    if (owed > 0.5) owed = per;   // far behind (a slow moment, or a big jump in SPEED): just the next frame, not a rush to catch up
    plm_frame_t* fr = nullptr;
    while (owed >= per && !stop) { owed -= per; plm_frame_t* g = plm_decode_video(plm); if (g) fr = g; else { plm_rewind(plm); if (++misses > 4) break; } }
    if (fr) { misses = 0; const int w = (int)fr->width, h = (int)fr->height, st = (int)fr->y.width;
      std::lock_guard<std::mutex> l(mx); buf.resize((size_t)w * h); for (int y = 0; y < h; y++) std::memcpy(&buf[(size_t)y * w], fr->y.data + (size_t)y * st, (size_t)w);
      bw = w; bh = h; bseq++; }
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
static float lumOf(uint32_t c) { return (0.3f * (c & 255) + 0.59f * ((c >> 8) & 255) + 0.11f * ((c >> 16) & 255)) / 255.f; }

void stageBackground(const uint8_t* luma, int vw, int vh, int px, float fade, const uint32_t pal[128], uint8_t* out, int SW, int SH) {
  if (!luma || vw <= 0 || vh <= 0 || fade <= 0.001f) { std::memset(out, 25, (size_t)SW * SH); return; }
  // the theme's shades, darkest first (each colour once): the background, panels, lines, cables, text
  static const int CAND[] = {26, 25, 30, 27, 49, 3, 29, 31, 17, 7, 9, 28, 4};
  int ramp[16]; float L[16]; int n = 0;
  for (int c : CAND) { bool dup = false; for (int k = 0; k < n; k++) if ((pal[ramp[k]] & 0xffffff) == (pal[c] & 0xffffff)) dup = true; if (!dup) { ramp[n] = c; L[n] = lumOf(pal[c]); n++; } }
  for (int i = 1; i < n; i++) for (int j = i; j > 0 && L[j] < L[j - 1]; j--) { std::swap(L[j], L[j - 1]); std::swap(ramp[j], ramp[j - 1]); }
  if (n < 2) { std::memset(out, 25, (size_t)SW * SH); return; }
  const float bgL = lumOf(pal[25]);
  px = std::max(1, px); const int cw = (SW + px - 1) / px, ch = (SH + px - 1) / px;
  const float s = std::max((float)cw / vw, (float)ch / vh);   // the clip covers the window (its edges cut off as needed)
  const int k = std::max(1, std::min(4, (int)std::ceil(1 / s)));   // how many samples across each cell
  std::vector<uint8_t> cell((size_t)cw * ch);
  for (int j = 0; j < ch; j++) for (int i = 0; i < cw; i++) {
    float acc = 0;
    for (int b = 0; b < k; b++) for (int a = 0; a < k; a++) {
      const float vx = ((i + (a + 0.5f) / k) - cw * 0.5f) / s + vw * 0.5f, vy = ((j + (b + 0.5f) / k) - ch * 0.5f) / s + vh * 0.5f;
      const int xi = std::max(0, std::min(vw - 1, (int)vx)), yi = std::max(0, std::min(vh - 1, (int)vy)); acc += luma[(size_t)yi * vw + xi]; }
    const float v = std::max(0.f, std::min(1.f, (acc / (k * k) - 16) / 219.f));   // (MPEG's black and white: 16 and 235)
    const float target = bgL + (L[0] + (L[n - 1] - L[0]) * v - bgL) * fade;
    int r = 0; while (r < n - 2 && target > L[r + 1]) r++;   // where it falls between two shades
    const float span = L[r + 1] - L[r], f = span > 1e-6f ? std::max(0.f, std::min(1.f, (target - L[r]) / span)) : 0.f;
    cell[(size_t)j * cw + i] = (uint8_t)ramp[f * 16 > B4[j & 3][i & 3] + 0.5f ? r + 1 : r]; }
  for (int y = 0; y < SH; y++) { const uint8_t* row = &cell[(size_t)(y / px) * cw]; uint8_t* o = out + (size_t)y * SW; for (int x = 0; x < SW; x++) o[x] = row[x / px]; }
}

void stageDissolve(const uint8_t* a, const uint8_t* b, float at, uint8_t* out, int SW, int SH) {
  const float t = std::max(0.f, std::min(1.f, at)) * 16;
  for (int y = 0; y < SH; y++) for (int x = 0; x < SW; x++) { const size_t i = (size_t)y * SW + x; out[i] = B4[y & 3][x & 3] + 0.5f < t ? b[i] : a[i]; }
}

}  // namespace tb
