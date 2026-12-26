#pragma once
// STAGE's HIT: spots the moment something in the picture jumps (a flare, a cut, a hand across the camera). The picture comes as a
// 40 x 24 grid of brightness (0 to 1). It's watched in 15 regions, each against its own recent movement, so a small detail flaring
// in an otherwise still frame counts, and steady movement (water, a crowd) doesn't
#include <algorithm>
#include <cmath>
#include <vector>
namespace tb {
struct HitWatch {
  enum { GW = 40, GH = 24, RX = 5, RY = 3 };
  std::vector<float> last; float avg[RX * RY] = {}; float quiet = 0, seen = 0;
  void restart() { last.clear(); seen = 0; for (float& a : avg) a = 0; }   // a new picture: nothing to compare with yet
  // the next frame, dt seconds after the one before; sens 0 to 1 (0: never). Returns how hard the hit is (0.3 to 1), or 0
  float look(const std::vector<float>& g, float dt, float sens) {
    dt = std::max(0.001f, std::min(0.5f, dt)); quiet = std::max(0.f, quiet - dt);
    if (last.size() != g.size() || g.size() != (size_t)GW * GH) { last = g; return 0; }
    const float thr = 0.3f * std::pow(0.02f, sens), dtk = 1 - std::exp(-dt / 0.6f); float best = 0; seen += dt; const float k = std::max(dtk, std::min(1.f, dt / seen));   // (a new picture: a plain average at first, so what's usual is learned at once)
    for (int ry = 0; ry < RY; ry++) for (int rx = 0; rx < RX; rx++) { float s = 0; const int w = GW / RX, h = GH / RY;
      for (int y = ry * h; y < (ry + 1) * h; y++) for (int x = rx * w; x < (rx + 1) * w; x++) s += std::fabs(g[(size_t)y * GW + x] - last[(size_t)y * GW + x]);
      s /= (float)(w * h); float& a = avg[ry * RX + rx]; best = std::max(best, (s - a * 1.7f) / thr); a += (s - a) * k; }
    last = g;
    if (sens <= 0.001f || quiet > 0 || seen < 0.5f || best < 1) return 0;   // (the first moments: learning what's usual)
    quiet = 0.12f; return std::min(1.f, 0.3f + 0.35f * std::log2(best) ); }
};
}  // namespace tb
