// STAGE: the stage window's video. A clip plays on a thread of its own (only its brightness is kept, small), and each frame
// the screen shrinks it to big pixels and draws it in the theme's own colours, dithered: the same look as the patch.
#pragma once
#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace tb {

// one clip, playing round and round. Its frames' brightness: latest() copies the newest (seq goes up with each new one)
struct VideoPlayer {
  explicit VideoPlayer(const std::string& path);
  ~VideoPlayer();
  std::atomic<float> speed{1};
  bool latest(std::vector<uint8_t>& luma, int& w, int& h, unsigned& seq);   // false: no picture yet (or the file couldn't be read)
  bool failed() const { return bad.load(); }
  const std::string path;
 private:
  void run();
  std::atomic<bool> stop{false}, bad{false};
  std::mutex mx; std::vector<uint8_t> buf; int bw = 0, bh = 0; unsigned bseq = 0;
  std::thread th;
};

// the clips in a folder (.mpg, .mpeg, .m1v), in name order
std::vector<std::string> listVideos(const std::string& dir);

// the background, palette indices, SW x SH: the clip (luma, vw x vh; none: the plain background) covering it, in cells of
// px x px, its brightness pulled towards the background's by fade (1: all of it, 0: none), dithered across the theme's shades
void stageBackground(const uint8_t* luma, int vw, int vh, int px, float fade, const uint32_t pal[128], uint8_t* out, int SW, int SH);
// two backgrounds dissolved: at, 0 all of a, 1 all of b (a 4 x 4 pattern, pixel by pixel)
void stageDissolve(const uint8_t* a, const uint8_t* b, float at, uint8_t* out, int SW, int SH);

}  // namespace tb
