#pragma once
// LENS: turns movement in a small picture into notes. The picture is split into rows (one for each note of RANGE, the lowest at the
// foot) of 8 cells. A cell that changes much more than it has been lately plays its row's note, once, until the row has gone quiet
// again; steady movement (a crowd, a flowing cable) becomes what's usual and doesn't. When the frame itself moves or changes size, only
// what was in it both times is compared, each point with itself: so what moves still counts, and the frame moving doesn't
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <vector>
namespace tb {
struct LensWatch {
  enum { COLS = 8, ROWS = 16, MOST = 3 };   // MOST: the most notes at once
  static constexpr float EVERY = 0.045f;    // how often to look (seconds): longer than a video frame, so there's always a new one
  std::vector<uint32_t> last; int lx = 0, ly = 0, lw = 0, lh = 0, rows = 0; float avg[COLS * ROWS] = {}, lit[COLS * ROWS] = {}, hot[ROWS] = {}, gap = 0, quiet = 0, seen = 0;
  float movement = 0, height = 0.5f; struct Note { int row; float vel; };
  void restart() { last.clear(); quiet = 0.25f; }   // it was moved, or what's under it was: nothing to compare with yet
  // px: w x h colours, its top left at ox, oy; dt since the last look; sens 0 to 1 (0: no notes); spacing: the least time between notes. Returns how many are in out
  int look(const std::vector<uint32_t>& px, int w, int h, int ox, int oy, int nrows, float dt, float sens, float spacing, Note out[MOST]) {
    nrows = std::max(1, std::min((int)ROWS, nrows)); if (nrows != rows) { rows = nrows; seen = 0; for (float& a : avg) a = 0; for (float& a : lit) a = 0; last.clear(); }
    gap = std::max(0.f, gap - dt); quiet = std::max(0.f, quiet - dt); for (float& f : hot) f = std::max(0.f, f - dt); for (float& f : lit) f = std::max(0.f, f - dt * 3);
    if (w < 1 || h < 1 || px.size() != (size_t)w * h) return 0;
    const int dx = ox - lx, dy = oy - ly, pw = lw, ph = lh; lx = ox; ly = oy; lw = w; lh = h; if (last.empty()) { last = px; movement = 0; return 0; }
    seen += dt; const float k = std::max(1 - std::exp(-dt / 0.8f), std::min(1.f, dt / seen)), thr = 0.6f * std::pow(0.03f, sens);
    float sum[COLS * ROWS] = {}; int n[COLS * ROWS] = {};
    for (int y = std::max(0, -dy); y < h && y + dy < ph; y++) { const int r = rows - 1 - std::min(rows - 1, y * rows / h); for (int x = std::max(0, -dx); x < w && x + dx < pw; x++) { const size_t i = (size_t)y * w + x; const int c = r * COLS + x * COLS / w; n[c]++;
      const uint32_t a = px[i], b = last[(size_t)(y + dy) * pw + x + dx]; if (a != b) sum[c] += (std::abs((int)(a & 255) - (int)(b & 255)) + std::abs((int)(a >> 8 & 255) - (int)(b >> 8 & 255)) + std::abs((int)(a >> 16 & 255) - (int)(b >> 16 & 255))) / 765.f; } }
    last = px; float tot = 0, up = 0, best[ROWS] = {};
    for (int r = 0; r < rows; r++) for (int c = 0; c < COLS; c++) { const int i = r * COLS + c; if (!n[i]) continue; const float s = sum[i] / std::sqrt((float)n[i]); float& a = avg[i];
      best[r] = std::max(best[r], (s - a * 1.8f) / thr); a += (s - a) * k; tot += s; up += s * (rows > 1 ? r / (float)(rows - 1) : 0.5f); }
    movement = std::min(1.f, std::sqrt(tot / (rows * COLS) * 1.2f)); if (tot > 0.02f) height = up / tot;
    int got = 0; if (sens > 0.001f && quiet <= 0 && seen > 0.3f && gap <= 0) for (int m = 0; m < MOST; m++) {
      int b = -1; for (int r = 0; r < rows; r++) if (best[r] >= 1 && hot[r] <= 0 && (b < 0 || best[r] > best[b])) b = r;
      if (b < 0) break; out[got++] = {b, std::min(1.f, 0.4f + 0.25f * std::log2(best[b]))}; hot[b] = 0.14f; for (int c = 0; c < COLS; c++) lit[b * COLS + c] = 0;
      markCells(b, sum, n, thr); }
    for (int r = 0; r < rows; r++) if (best[r] >= 0.5f) hot[r] = std::max(hot[r], 0.14f);   // still moving: it has to stop before it plays again
    if (got) gap = spacing; return got; }
 private:
  void markCells(int r, const float* sum, const int* n, float thr) { int b = 0; float bs = -1; for (int c = 0; c < COLS; c++) { const int i = r * COLS + c; const float s = n[i] ? sum[i] / std::sqrt((float)n[i]) : 0; if (s > bs) { bs = s; b = i; } } (void)thr; lit[b] = 1; }
};
}  // namespace tb
