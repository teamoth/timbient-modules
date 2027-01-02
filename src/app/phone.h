// The Android app: what's different there. Everything else is the desktop app, compiled for the phone
#pragma once
#include <SDL3/SDL.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <vector>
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
// what TimbientActivity.java can do: a number in, a number out
static int phoneAsk(const char* what, int x = 0) {
  JNIEnv* env = (JNIEnv*)SDL_GetAndroidJNIEnv(); jobject act = (jobject)SDL_GetAndroidActivity(); if (!env || !act) return 0; int r = 0;
  jclass cl = env->GetObjectClass(act); if (jmethodID m = env->GetMethodID(cl, what, "(I)I")) r = env->CallIntMethod(act, m, (jint)x); if (env->ExceptionCheck()) { env->ExceptionClear(); r = 0; }
  env->DeleteLocalRef(cl); env->DeleteLocalRef(act); return r; }
static std::string phoneStr(const char* what, const std::string& x) {   // (the same, with text)
  JNIEnv* env = (JNIEnv*)SDL_GetAndroidJNIEnv(); jobject act = (jobject)SDL_GetAndroidActivity(); if (!env || !act) return ""; std::string got;
  jclass cl = env->GetObjectClass(act); if (jmethodID m = env->GetMethodID(cl, what, "(Ljava/lang/String;Ljava/lang/String;)Ljava/lang/String;")) { jstring a = env->NewStringUTF(x.c_str()); jstring r = (jstring)env->CallObjectMethod(act, m, a, a);
    if (env->ExceptionCheck()) env->ExceptionClear(); else if (r) { const char* c = env->GetStringUTFChars(r, nullptr); got = c ? c : ""; env->ReleaseStringUTFChars(r, c); env->DeleteLocalRef(r); } env->DeleteLocalRef(a); } else env->ExceptionClear();
  env->DeleteLocalRef(cl); env->DeleteLocalRef(act); return got; }
static std::mutex gPhoneMx; static std::vector<int> gPhoneEvs;   // told by Android (nativePhone), on a thread of its own
extern "C" JNIEXPORT void JNICALL Java_com_timbient_modules_TimbientActivity_nativePhone(JNIEnv*, jclass, jint what) { std::lock_guard<std::mutex> l(gPhoneMx); gPhoneEvs.push_back(what); }
static std::vector<int> phoneEvents() { std::lock_guard<std::mutex> l(gPhoneMx); std::vector<int> v; v.swap(gPhoneEvs); return v; }
#else
static constexpr bool PHONE = false;
static inline std::string phoneImport(const std::string&, const std::string&) { return ""; }
static inline int phoneAsk(const char*, int = 0) { return 0; }
static inline std::string phoneStr(const char*, const std::string&) { return ""; }
static inline std::vector<int> phoneEvents() { return {}; }
#endif
static inline bool isUri(const std::string& p) { return p.compare(0, 10, "content://") == 0; }
// a file of the app's own, copied out to where the system's window said
static inline bool phoneExport(const std::string& from, const std::string& uri) {
  SDL_IOStream *a = SDL_IOFromFile(from.c_str(), "rb"), *b = a ? SDL_IOFromFile(uri.c_str(), "wb") : nullptr; bool ok = a && b; std::string buf(1 << 16, '\0');
  while (ok) { const size_t n = SDL_ReadIO(a, &buf[0], buf.size()); if (!n) { ok = SDL_GetIOStatus(a) == SDL_IO_STATUS_EOF; break; } ok = SDL_WriteIO(b, buf.data(), n) == n; }
  if (b && !SDL_CloseIO(b)) ok = false; if (a) SDL_CloseIO(a); return ok; }

// Taking turns with other apps. Nothing is asked for until there's something to hear. Another app starting to play: this one fades out and waits where it is, to
// be carried on with a tap. An alert or a spoken direction: only a dip (stopping and starting the music for those is heard as pops and gaps). A call: silence, then back
static std::atomic<float> gPhoneGain{1}, gPhonePeak{0};   // for the sound: where its volume should be (it glides there; at 0 it all waits); and the loudest it's been since last asked
struct Turns {
  std::function<int(const char*, int)> ask; enum { FREE, HELD, DIP, CALL, LOST, PAUSED } st = FREE; bool refused = false; double next = 0;
  void play(double now) { refused = ask("askFocus", 0) == 0; st = refused ? CALL : HELD; next = now + 3; ask("setPaused", 0); }
  void event(int e, double now) {
    if (e == 1 && (st == DIP || st == CALL)) { st = HELD; refused = false; } else if (e == 2 && st != PAUSED && st != FREE) { st = LOST; ask("setPaused", 1); }
    else if (e == 3 && st == HELD) { st = DIP; next = now + 1; } else if (e == 4 && (st == HELD || st == DIP)) { st = CALL; refused = false; }
    else if (e == 10) { if (st == LOST || st == PAUSED) play(now); else { st = PAUSED; ask("dropFocus", 0); ask("setPaused", 1); } } }
  void tick(double now, float peak) { if (st == FREE && peak > 0.002f) play(now); else if (st == CALL && refused && now > next) play(now); else if (st == DIP && now > next) { next = now + 1; if (ask("inCall", 0)) st = CALL; } }
  float gain() const { return st <= HELD ? 1.f : st == DIP ? 0.3f : 0.f; }
  const char* note() const { return st == LOST ? "PAUSED: ANOTHER APP IS PLAYING. TAP HERE TO CARRY ON" : st == PAUSED ? "PAUSED. TAP HERE TO CARRY ON" : st == CALL ? "QUIET WHILE A CALL OR ANOTHER APP NEEDS THE SOUND" : ""; }
};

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
