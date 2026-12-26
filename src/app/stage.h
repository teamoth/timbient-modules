// STAGE: the stage window's video. A clip plays on a thread of its own (only its brightness is kept, small), and each frame
// the screen shrinks it to big pixels and draws it in the theme's own colours, dithered: the same look as the patch.
#pragma once
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace tb {

// a frame: its brightness (w x h) and colour (cb, cr: cw x ch, half the size)
struct VideoFrame { std::vector<uint8_t> y, cb, cr; int w = 0, h = 0, cw = 0, ch = 0; unsigned seq = 0; double t = 0; };

// MOSH: datamoshing. Each new frame of the source moves what's already showing along the source's own movement (found square by square),
// instead of being drawn fresh. amount 0: the source as it is. Up to 0.5 it drags and smears, fading back to the source; past 0.5 it
// blooms: each square keeps drifting the way it last moved and the colour changes pile up and wrap round, as a video whose key frames
// were dropped and whose in-between frames repeat. Works on a smaller copy (at most 320 across). snap: start again from the source
struct Mosher {
  const VideoFrame* step(const VideoFrame* in, float amount, bool snap);
  void reset() { have = false; }
 private:
  VideoFrame out; std::vector<float> Y, U, V, Y2, U2, V2, pY, pU, pV, cY, cU, cV, vx, vy;
  int W = 0, H = 0, sc = 1; unsigned lastSeq = 0, outSeq = 0; const VideoFrame* lastIn = nullptr; bool have = false;
};

// one clip, playing round and round. latest() copies the newest frame (seq goes up with each new one)
struct VideoPlayer {
  explicit VideoPlayer(const std::string& path, float startAt = -1);   // startAt: where to begin (0-1 of the way through), or the start
  std::atomic<int> dir{1};        // 1 forwards, -1 backwards
  std::atomic<bool> bounce{false};  // at either end, turn round (rather than going round to the other end)
  void jump(float at) { jumpTo.store(at); }   // to 0-1 of the way through
  ~VideoPlayer();
  std::atomic<float> speed{1};
  bool latest(VideoFrame& f);   // false: no picture yet (or the file couldn't be read)
  bool failed() const { return bad.load(); }
  const std::string path;
 private:
  void run();
  std::atomic<bool> stop{false}, bad{false}; std::atomic<float> jumpTo{-1};
  std::mutex mx; VideoFrame cur;
  std::thread th;
};

// SOURCE PIXELS: a picture made up as it goes (no clip): a slow drifting field, and sparks falling, a burst for each NEXT
struct PixelSource { VideoFrame fr; void step(float dt, int bursts); private: struct Spark { float x, y, v, hue; }; std::vector<Spark> sparks; float t = 0; unsigned rng = 12345; };

// a camera's picture (any size, RGBA) made into a frame, at most 320 across
void frameFromRGBA(const uint8_t* rgba, int w, int h, int pitch, VideoFrame& f);

// the clips in a folder (.mpg, .mpeg, .m1v), in name order
std::vector<std::string> listVideos(const std::string& dir);

// how the video's coloured: COLOUR (0 the theme's shades, 1 shades of one HUE, 2 its own colours), HUE (turns, 0-1, round the
// colour wheel), SATURATION (0 grey, 1 as it was, 2 twice), BRIGHTNESS (-1 to 1) and CONTRAST (0 flat, 1 as it was, 2 twice)
struct StageLook { int mode = 0; float hue = 0, sat = 1, bright = 0, contrast = 1; };

// what's done to the picture: turned by SPIN (turns); ZOOM (1 as it is, up to 4) about the middle, moved by (dx, dy) (screen
// heights); TRAILS (0-1: how long each frame lingers); DITHER (0 grid, 1 noise, 2 lines, 3 flat); MIX (0-1) towards a second
// clip b; seed: this frame's dice; dt: how long since the last frame
// FLOW (0-1: slow bending, as through water; time: how far it's got); GLOW (0-1: bright parts bleed); FEEDBACK (0-1: the last
// picture laid back over, bigger and turned); EDGES (0-1: fading into the background towards the edges)
struct StageFx { int dither = 0; float spin = 0, zoom = 1, dx = 0, dy = 0, trails = 0, mix = 0, dt = 1 / 30.f, flow = 0, time = 0, glow = 0, feedback = 0, edges = 0;
  unsigned seed = 1; const VideoFrame* b = nullptr; };
struct StageTrail { std::vector<float> v, fb; int cw = 0, ch = 0, mode = -1, fbw = 0; };   // TRAILS' memory of the last frames (one for each picture made)

// the background, palette indices, SW x SH: the clip (none: the plain background) covering it, in cells of px x px, done to
// as fx says, coloured as look says, dithered. Its colours go in pal[slot .. slot + 63]; slot < 0: each is the nearest of the
// theme's own (pal[0 .. 48]) instead (for the small picture on the module). fade: 1 all of it, 0 none (the plain background)
void stageBackground(const VideoFrame* f, int px, float fade, const StageLook& look, const StageFx& fx, StageTrail* trail, uint32_t* pal, int slot, uint8_t* out, int SW, int SH);
bool stagePick(int x, int y, float at);   // the dissolve's pattern: true where (x, y) has gone over to the new, at at (0-1)
void stageDissolve(const uint8_t* a, const uint8_t* b, float at, uint8_t* out, int SW, int SH);

}  // namespace tb

namespace tb {
// RECORD STAGE: the stage window's frames, piped to FFmpeg (the converter the clips need too), made into an .mp4 at 30 a second
struct StageRecorder {
  static std::string findFfmpeg(const std::string& chosen = "");   // where FFmpeg is (empty: not found). chosen: one you pointed to, tried first
  bool start(const std::string& ffmpeg, const std::string& path, int w, int h);
  void frame(const uint8_t* rgb24, int pitch, int sw, int sh, float dt);   // the newest picture (any size: fitted), dt since the last
  bool stop();   // true: a video came of it (its .log, of what FFmpeg said, is removed); false: none (the .log says why)
  bool on() const { return running; }
  ~StageRecorder() { stop(); }
  std::string path; int w = 0, h = 0;
 private:
  void writer();
  bool running = false; double owed = 0; int sent = 0;
  std::thread th; std::mutex mx; std::condition_variable cv; std::vector<std::vector<uint8_t>> q; bool quit = false;
  void* proc = nullptr;   // (the pipe: a FILE* from popen, or on Windows the process and pipe handles)
};
}  // namespace tb
