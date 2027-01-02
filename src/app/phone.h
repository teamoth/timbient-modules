// The Android app: what's different there. Everything else is the desktop app, compiled for the phone
#pragma once
#include <SDL3/SDL.h>
#include <algorithm>
#include <cmath>
#include <functional>
#include <map>
#include <string>
#ifdef __ANDROID__
#include <jni.h>
static constexpr bool PHONE = true;
// a file picked in the system's window comes as an address (content://...), not a path: this copies it into a folder of the app's own, under its real name, and says where ("": it couldn't)
static std::string phoneImport(const std::string& uri, const std::string& dir) {
  JNIEnv* env = (JNIEnv*)SDL_GetAndroidJNIEnv(); jobject act = (jobject)SDL_GetAndroidActivity(); if (!env || !act) return "";
  std::string got; jclass cl = env->GetObjectClass(act); jmethodID m = env->GetMethodID(cl, "importFile", "(Ljava/lang/String;Ljava/lang/String;)Ljava/lang/String;");
  if (m) { jstring a = env->NewStringUTF(uri.c_str()), b = env->NewStringUTF(dir.c_str()); jstring r = (jstring)env->CallObjectMethod(act, m, a, b);
    if (env->ExceptionCheck()) env->ExceptionClear(); else if (r) { const char* s = env->GetStringUTFChars(r, nullptr); got = s ? s : ""; env->ReleaseStringUTFChars(r, s); env->DeleteLocalRef(r); }
    env->DeleteLocalRef(a); env->DeleteLocalRef(b); } else env->ExceptionClear();
  env->DeleteLocalRef(cl); env->DeleteLocalRef(act); return got; }
#else
static constexpr bool PHONE = false;
static inline std::string phoneImport(const std::string&, const std::string&) { return ""; }
#endif
static inline bool isUri(const std::string& p) { return p.compare(0, 10, "content://") == 0; }
// a file of the app's own, copied out to where the system's window said
static inline bool phoneExport(const std::string& from, const std::string& uri) {
  SDL_IOStream *a = SDL_IOFromFile(from.c_str(), "rb"), *b = a ? SDL_IOFromFile(uri.c_str(), "wb") : nullptr; bool ok = a && b; std::string buf(1 << 16, '\0');
  while (ok) { const size_t n = SDL_ReadIO(a, &buf[0], buf.size()); if (!n) { ok = SDL_GetIOStatus(a) == SDL_IO_STATUS_EOF; break; } ok = SDL_WriteIO(b, buf.data(), n) == n; }
  if (b && !SDL_CloseIO(b)) ok = false; if (a) SDL_CloseIO(a); return ok; }

// Fingers. One: a tap, a drag, or (held still) a right-click. Two: move round the patch, and pinch to zoom.
// The first finger waits a moment before it counts as a press, in case a second is on its way: until it moves, lifts, or has been still for
// half a second. Keys and pads don't wait (kind 1), and - and + only a little (kind 2: held, they repeat)
struct Touch {
  std::function<int(float, float)> kind; std::function<bool()> panning; std::function<void(float, float)> down, move, up, menu, pan; std::function<void(int, float, float)> zoom;
  struct F { float x, y; }; std::map<SDL_FingerID, F> f; SDL_FingerID first = 0; float x0 = 0, y0 = 0, slop = 12, cx = 0, cy = 0, dist = 0, acc = 0; Uint64 t0 = 0; int k = 0;
  enum { NONE, WAIT, DOWN, TWO, DONE } st = NONE;
  void centre() { float sx = 0, sy = 0; int n = 0; F p[2] = {}; for (auto& e : f) { if (n < 2) p[n] = e.second; sx += e.second.x; sy += e.second.y; n++; } cx = sx / std::max(1, n); cy = sy / std::max(1, n); dist = n > 1 ? std::hypot(p[0].x - p[1].x, p[0].y - p[1].y) : 0; }
  void press() { move(x0, y0); down(x0, y0); st = DOWN; }
  void onDown(SDL_FingerID id, float x, float y, Uint64 now) { f[id] = {x, y};
    if (f.size() == 1) { first = id; x0 = x; y0 = y; t0 = now; st = WAIT; k = kind(x, y); if (k == 1) press(); return; }
    if (f.size() == 2 && (st == WAIT || (st == DOWN && panning()))) { if (st == DOWN) up(f[first].x, f[first].y); st = TWO; acc = 0; centre(); } }   // (a second finger while the first is turning something: nothing)
  void onMove(SDL_FingerID id, float x, float y) { auto it = f.find(id); if (it == f.end()) return; it->second = {x, y};
    if (st == TWO) { const float ox = cx, oy = cy, od = dist; centre(); pan(cx - ox, cy - oy); if (od > 1 && dist > 1) acc += std::log2(dist / od) * 9; const int z = (int)acc; if (z) { acc -= (float)z; zoom(z, cx, cy); } return; }
    if (id != first) return; if (st == WAIT && std::hypot(x - x0, y - y0) > slop) press(); if (st == DOWN) move(x, y); }
  void onUp(SDL_FingerID id, bool cancelled) { auto it = f.find(id); if (it == f.end()) return; const F p = it->second; f.erase(it);
    if (id == first) { if (st == WAIT && !cancelled) { press(); up(x0, y0); } else if (st == DOWN) up(p.x, p.y); if (st != TWO) st = DONE; }
    if (st == TWO) st = DONE; if (f.empty()) st = NONE; }
  void tick(Uint64 now) { if (st != WAIT) return; const double s = (now - t0) / 1e9; if (k == 2 && s > 0.25) press(); else if (s > 0.5) { st = DONE; menu(x0, y0); } }
};
