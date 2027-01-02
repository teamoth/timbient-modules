// Timbient Modules (native): the window (SDL3), the sound device (miniaudio), sessions and settings.
// Sound is produced on miniaudio's own real-time thread; the window, drawing and input run here,
// on the main thread, and can never make the audio wait.
#define MINIAUDIO_IMPLEMENTATION
#include "miniaudio.h"
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>
#include "../engine/engine.h"
#include "../ui/canvas.h"
#include "../ui/session.h"
#include "../ui/ui.h"
#include "../ui/theme.h"
#include "audio_files.h"
#include "../engine/analyse.h"
#include "midi.h"
#include "phone.h"
#include "stage.h"
#include "../engine/hitwatch.h"
#include <map>
#include <cstdio>
#include <fstream>
#include <ctime>
#include <set>
#include <mutex>
#include <condition_variable>
#include <thread>
#include <chrono>

using namespace tb;

static const char* VERSION = "0.69.0";
#ifdef TIMBIENT_TRIAL
static const char* VERSION_SHOWN = TIMBIENT_TRIAL;   // (a trial of the next one: "0.70.0 trial 194")
#else
static const char* VERSION_SHOWN = VERSION;
#endif
static std::atomic<Engine*> gEngine{nullptr};   // the engine the sound card renders: the session on the screen (while blending, it plays the last one too)

// ---------------- sound ----------------
// tiny numbers at the end of echo and reverb tails ("denormals") are very slow on Intel processors: treat them as zero
#if defined(__x86_64__) || defined(_M_X64) || defined(__i386__) || defined(_M_IX86)
#include <xmmintrin.h>
static inline void flushDenormals() { _mm_setcsr(_mm_getcsr() | 0x8040); }
#elif defined(__aarch64__) && !defined(_MSC_VER)
static inline void flushDenormals() { uint64_t f; __asm__ __volatile__("mrs %0, fpcr" : "=r"(f)); f |= (1ull << 24); __asm__ __volatile__("msr fpcr, %0" : : "r"(f)); }
#else
static inline void flushDenormals() {}
#endif
// DROPOUTS: a callback that took longer than the sound it made (the computer couldn't keep up), or one that came far later than
// it should have (it was held up). Counted here, told on screen. gDropArm: none counted until the sound has settled (just started)
static std::atomic<unsigned> gDropouts{0}; static std::atomic<bool> gDropArm{false}; static std::atomic<float> gDropRate{48000};
// the worst since the screen last looked: how long a callback took and how long it had (ms), or how late it came (ms)
static std::atomic<float> gDropTook{0}, gDropHad{0}, gDropLate{0};
#ifdef _WIN32
// Windows: keep the sound thread (and the app) off power saving. On laptops with fast and slow cores (Intel's P and E
// cores), Windows can slow down, or move to a slow core, work it thinks is background ("EcoQoS"); the sound must never be.
// (Looked up as it runs, so it does nothing on Windows versions without it.) The sound thread is also marked Pro Audio,
// for Windows' scheduler for audio work (MMCSS), through miniaudio's wasapi.usage.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
namespace winperf {
struct PowerThrottle { ULONG Version, ControlMask, StateMask; };   // (PROCESS_ / THREAD_POWER_THROTTLING_STATE)
inline void noThrottle(bool thread) {
  HMODULE k = GetModuleHandleW(L"kernel32.dll"); if (!k) return; PowerThrottle st{1, 1 /* EXECUTION_SPEED */, 0 /* off: full speed */};
  if (thread) { using F = BOOL(WINAPI*)(HANDLE, int, LPVOID, DWORD); if (auto f = (F)(void*)GetProcAddress(k, "SetThreadInformation")) f(GetCurrentThread(), 3 /* ThreadPowerThrottling */, &st, sizeof st); }
  else { using F = BOOL(WINAPI*)(HANDLE, int, LPVOID, DWORD); if (auto f = (F)(void*)GetProcAddress(k, "SetProcessInformation")) f(GetCurrentProcess(), 4 /* ProcessPowerThrottling */, &st, sizeof st); }
}
}
#endif
#ifdef __ANDROID__
// Android asks for sound in bursts (an eighth of a second at once, then a wait), so the time between two callbacks says nothing. It counts the real
// breaks itself: how many more since the last callback? (Asked here, where the stream is sure to be there.) With the SHORT buffer, each break makes it a little longer
#include <aaudio/AAudio.h>
static std::atomic<bool> gShortBuf{false};
// if the sound ever sticks: the sound's thread is asked, by a signal, exactly where it is (a place in libmain.so, looked up in the copy with names kept from the build)
#include <csignal>
#include <dlfcn.h>
#include <pthread.h>
#include <ucontext.h>
static std::atomic<pthread_t> gSoundThread{0}; static std::atomic<uintptr_t> gStuckAt{0}, gStuckFrom{0};
static void whereAmI(int, siginfo_t*, void* uc) {
#if defined(__aarch64__)
  const ucontext_t* u = (const ucontext_t*)uc; gStuckFrom.store(u->uc_mcontext.regs[30]); gStuckAt.store(u->uc_mcontext.pc);
#else
  (void)uc;
#endif
}
static std::string stuckWhere() {
  static bool set = false; if (!set) { set = true; struct sigaction a = {}; a.sa_sigaction = whereAmI; a.sa_flags = SA_SIGINFO | SA_RESTART; sigemptyset(&a.sa_mask); sigaction(SIGUSR2, &a, nullptr); }
  const pthread_t t = gSoundThread.load(); if (!t) return ""; gStuckAt.store(0); pthread_kill(t, SIGUSR2); SDL_Delay(30); const uintptr_t pc = gStuckAt.load(), lr = gStuckFrom.load(); if (!pc) return " (NO ANSWER)";
  Dl_info d = {}, me = {}; dladdr((void*)&whereAmI, &me); const uintptr_t base = (uintptr_t)me.dli_fbase; char b[80]; const bool in = dladdr((void*)pc, &d) && d.dli_fbase == me.dli_fbase;
  if (in) std::snprintf(b, sizeof b, " AT %lX", (unsigned long)(pc - base)); else std::snprintf(b, sizeof b, " IN %.20s FROM %lX", d.dli_sname ? d.dli_sname : "?", (unsigned long)(lr - base)); return b; }
static int phoneBreaks(ma_device* dev) {
  static AAudioStream* was = nullptr; static int seen = 0; AAudioStream* s = (AAudioStream*)dev->aaudio.pStreamPlayback; if (!s) return 0;
  const int n = AAudioStream_getXRunCount(s); if (s != was || n < seen) { was = s; seen = n; return 0; }
  const int k = n - seen; seen = n; if (k > 0 && gShortBuf.load(std::memory_order_relaxed)) AAudioStream_setBufferSizeInFrames(s, std::min(AAudioStream_getBufferCapacityInFrames(s), AAudioStream_getBufferSizeInFrames(s) + AAudioStream_getFramesPerBurst(s)));
  return k; }
#endif
static std::atomic<unsigned> gAskedFor{0}; static std::atomic<bool> gWorking{false};   // how many times sound has been asked for; and whether some is being worked out now (the phone's watchdog, below)
static void audioCallback(ma_device* device, void* output, const void*, ma_uint32 frames) {
#ifdef __ANDROID__
  gSoundThread.store(pthread_self(), std::memory_order_relaxed);
#endif
  gAskedFor.fetch_add(1, std::memory_order_relaxed); struct Busy { Busy() { gWorking.store(true); } ~Busy() { gWorking.store(false); } } working;
  flushDenormals();
#ifdef _WIN32
  { static thread_local bool done = false; if (!done) { done = true; winperf::noThrottle(true); SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL); } }   // (once, on the sound thread)
#endif
  using clk = std::chrono::steady_clock; static clk::time_point lastStart; static bool had = false; const clk::time_point t0 = clk::now();
  float* out = (float*)output; static float L[4096], R[4096];
#ifdef __ANDROID__
  static float pg = 1; const float pto = gPhoneGain.load(std::memory_order_relaxed), pstep = 2.f / gDropRate.load(std::memory_order_relaxed);   // (half a second from end to end)
  if (pg <= 0 && pto <= 0) {   // paused: everything waits where it is (changes made on screen still go in)
    Engine* e = gEngine.load(std::memory_order_acquire); e->takeCommands(); if (Engine* b = e->blending()) b->takeCommands(); e->cpuLoad.store(0, std::memory_order_relaxed); std::fill(out, out + (size_t)frames * 2, 0.f); phoneBreaks(device); return; }
#endif
  ma_uint32 done = 0;
  while (done < frames) {
    const ma_uint32 n = std::min<ma_uint32>(4096, frames - done);
    gEngine.load(std::memory_order_acquire)->render(L, R, (int)n);
    for (ma_uint32 i = 0; i < n; i++) { out[(done + i) * 2] = L[i]; out[(done + i) * 2 + 1] = R[i]; }
    done += n;
  }
#ifdef __ANDROID__
  { float pk = 0; for (ma_uint32 i = 0; i < frames; i++) { pg = pg < pto ? std::min(pto, pg + pstep) : std::max(pto, pg - pstep); pk = std::max(pk, std::max(std::fabs(out[i * 2]), std::fabs(out[i * 2 + 1]))); out[i * 2] *= pg; out[i * 2 + 1] *= pg; }
    if (pk > gPhonePeak.load(std::memory_order_relaxed)) gPhonePeak.store(pk, std::memory_order_relaxed); }
#endif
  const double period = frames / (double)gDropRate.load(std::memory_order_relaxed), took = std::chrono::duration<double>(clk::now() - t0).count();
#ifdef __ANDROID__
  (void)had; (void)lastStart; (void)period; (void)took;
  if (const int k = phoneBreaks(device); k > 0 && gDropArm.load(std::memory_order_relaxed)) gDropouts.fetch_add((unsigned)k, std::memory_order_relaxed);
#else
  (void)device;
  const double gap = had ? std::chrono::duration<double>(t0 - lastStart).count() : 0; lastStart = t0; had = true;
  if (gDropArm.load(std::memory_order_relaxed)) {
    if (took > period * 0.95) { if (took * 1000 > gDropTook.load(std::memory_order_relaxed)) { gDropTook.store((float)(took * 1000), std::memory_order_relaxed); gDropHad.store((float)(period * 1000), std::memory_order_relaxed); } gDropouts.fetch_add(1, std::memory_order_relaxed); }
    else if (gap > period * 3 + 0.004) { const float late = (float)((gap - period) * 1000); if (late > gDropLate.load(std::memory_order_relaxed)) gDropLate.store(late, std::memory_order_relaxed); gDropouts.fetch_add(1, std::memory_order_relaxed); } }
#endif
}
static const int BUFFERS[5] = {128, 256, 512, 1024, 2048};
// QUALITY: samples per second (0: the sound output's own rate). Lower rates cost less and lose the very highest treble
// 96K and 88.2K (about twice the work of 48K) only in the 64-bit versions; the 32-bit one is for older, slower computers
static const unsigned RATES[7] = {0, 48000, 44100, 32000, 24000, 96000, 88200};
static const int NRATES = sizeof(void*) == 8 ? 7 : 5;
// the sound devices: one context to list them (by name: what SETTINGS keeps), the output it plays to, the input AUDIO IN hears
static ma_context gCtx; static bool gCtxOk = false;
static void initContext() { if (!gCtxOk) gCtxOk = ma_context_init(nullptr, 0, nullptr, &gCtx) == MA_SUCCESS; }
static std::vector<std::pair<std::string, ma_device_id>> listDevices(bool capture) {
  std::vector<std::pair<std::string, ma_device_id>> v; initContext(); if (!gCtxOk) return v;
  ma_device_info *pl = nullptr, *cp = nullptr; ma_uint32 np = 0, nc = 0; if (ma_context_get_devices(&gCtx, &pl, &np, &cp, &nc) != MA_SUCCESS) return v;
  const ma_device_info* in = capture ? cp : pl; const ma_uint32 n = capture ? nc : np; for (ma_uint32 i = 0; i < n; i++) v.push_back({in[i].name, in[i].id}); return v; }
static bool findDevice(bool capture, const std::string& name, ma_device_id& id) { if (name.empty()) return false; for (auto& d : listDevices(capture)) if (d.first == name) { id = d.second; return true; } return false; }
static void inputCallback(ma_device*, void*, const void* input, ma_uint32 frames) { Engine* e = gEngine.load(std::memory_order_acquire); if (e && input && e->input.live.load(std::memory_order_relaxed) && e->input.frames) e->input.write((const float*)input, frames); }
struct Capture {
  ma_device dev; bool open = false; std::string name;
  bool start(Engine& e, const std::string& want, int period) {
    stop(); initContext(); ma_device_config cfg = ma_device_config_init(ma_device_type_capture); ma_device_id id; const bool named = findDevice(true, want, id);
    cfg.capture.format = ma_format_f32; cfg.capture.channels = 0; cfg.capture.pDeviceID = named ? &id : nullptr; cfg.sampleRate = (ma_uint32)e.sr;
    cfg.dataCallback = inputCallback; cfg.periodSizeInFrames = (ma_uint32)period; cfg.periods = 3;
    if (ma_device_init(gCtxOk ? &gCtx : nullptr, &cfg, &dev) != MA_SUCCESS) return false;
    const int ch = std::max(1, std::min(8, (int)dev.capture.channels)); AudioInput& I = e.input; I.live.store(false); I.ch.store(ch); I.frames = 65536; I.buf.assign(I.frames * (size_t)ch, 0.f); I.w.store(0);
    I.lag.store(period * 2); name = named ? want : std::string(dev.capture.name); open = true; I.live.store(true);
    if (ma_device_start(&dev) != MA_SUCCESS) { stop(); return false; } return true; }
  void stop() { if (open) { if (Engine* e = gEngine.load()) e->input.live.store(false); ma_device_uninit(&dev); open = false; } }
};
struct Sound {
  ma_device dev; bool open = false; int bufIdx = 2; std::string want, name;   // want: the output chosen in SETTINGS (empty: the system's)
  bool start(Engine& e, unsigned rate) {
    initContext(); ma_device_config cfg = ma_device_config_init(ma_device_type_playback); ma_device_id id; const bool named = findDevice(false, want, id);
    cfg.playback.format = ma_format_f32; cfg.playback.channels = 2; cfg.sampleRate = rate; cfg.playback.pDeviceID = named ? &id : nullptr;
    cfg.dataCallback = audioCallback; cfg.periodSizeInFrames = (ma_uint32)BUFFERS[bufIdx]; cfg.periods = 3;
    cfg.performanceProfile = bufIdx <= 1 ? ma_performance_profile_low_latency : ma_performance_profile_conservative;
#ifdef __ANDROID__
    gShortBuf.store(bufIdx <= 1);
#endif
    cfg.aaudio.usage = ma_aaudio_usage_media; cfg.aaudio.contentType = ma_aaudio_content_type_music;   // Android: music (so it follows the media volume)
    cfg.wasapi.usage = ma_wasapi_usage_pro_audio;   // Windows: the sound thread is Pro Audio work (MMCSS)
    if (ma_device_init(gCtxOk ? &gCtx : nullptr, &cfg, &dev) != MA_SUCCESS) return false;
    gDropArm.store(false); gDropRate.store((float)dev.sampleRate);   // (dropouts counted again once it has settled)
    name = named ? want : std::string(dev.playback.name); open = true; if (e.sr != (float)dev.sampleRate) e.setSampleRate((float)dev.sampleRate);   // the engine runs at whatever rate the sound runs at
    e.outLatency = (float)(BUFFERS[bufIdx] * 3) / (float)dev.sampleRate;
    return ma_device_start(&dev) == MA_SUCCESS;
  }
  void stop() { if (open) { ma_device_uninit(&dev); open = false; } }
};

// ---------------- results from the system file dialogs (they may arrive on another thread) ----------------
struct DialogResult { bool open; std::string path; int target = 0, slot = 0; bool folder = false; std::string recFrom; bool recording = false; bool exporting = false, temp = false, fetched = false; };   // exporting: EXPORT WAV (recFrom the sound; temp: made just for this)   // recording: where a just-stopped recording should go (path empty: cancelled)   // target: the module a sound file is for
static std::mutex dlgMx; static std::vector<DialogResult> dlgResults;
static const SDL_DialogFileFilter JSON_FILTER[] = {{"Timbient session", "tmbnt;json;txt"}};
static void onOpenDialog(void*, const char* const* files, int) { if (files && files[0]) { std::lock_guard<std::mutex> l(dlgMx); dlgResults.push_back({true, files[0]}); if (PHONE) for (int i = 1; files[i]; i++) { DialogResult r{true, files[i]}; r.target = -10; dlgResults.push_back(r); } } }   // (on a phone, several at once: the first opens, the rest go into the list)
// "calm example" in D flat YO at 72 BPM: "calm example (db_yo_72bpm)". A bracket like it already at the end (from an earlier
// save, with or without its BPM) is replaced, not added to. Lower case, flats as b, F# as #; the scale's name without spaces;
// the BPM to a tenth when it has one (72.5bpm)
std::string withKeyTag(std::string n, int root, int scale, float bpm) {
  auto isTag = [](const std::string& in) { const size_t u = in.find('_'); if (u == std::string::npos || u == 0 || u + 1 >= in.size() || in.find(' ') != std::string::npos) return false;
    const size_t u2 = in.find('_', u + 1); if (u2 == std::string::npos) return true;   // (key_scale)
    const std::string b = in.substr(u2 + 1); return b.size() > 3 && b.compare(b.size() - 3, 3, "bpm") == 0 && b.find_first_not_of("0123456789.", 0) == b.size() - 3; };   // (key_scale_NNbpm)
  while (!n.empty() && n.back() == ' ') n.pop_back();
  if (!n.empty() && n.back() == ')') { const size_t o = n.rfind('('); if (o != std::string::npos && isTag(n.substr(o + 1, n.size() - o - 2))) { n.resize(o); while (!n.empty() && n.back() == ' ') n.pop_back(); } }
  std::string k; for (const char* p = KEY_NAMES[((root % 12) + 12) % 12]; *p; p++) k += *p == '\x02' ? 'b' : (char)std::tolower((unsigned char)*p);
  std::string sc; const auto& all = scales(); if (scale >= 0 && scale < (int)all.size()) for (char ch : std::string(all[scale].name)) if (ch != ' ') sc += (char)std::tolower((unsigned char)ch);
  char bt[16]; const float b10 = std::round(bpm * 10) / 10; if (std::fabs(b10 - std::round(b10)) < 0.01f) std::snprintf(bt, 16, "%d", (int)std::lround(b10)); else std::snprintf(bt, 16, "%.1f", b10);
  return (n.empty() ? n : n + " ") + "(" + k + "_" + sc + "_" + bt + "bpm)";
}
static void onBlendDialog(void*, const char* const* files, int) { if (files && files[0]) { std::lock_guard<std::mutex> l(dlgMx); DialogResult r{true, files[0]}; r.target = -2; dlgResults.push_back(r); } }   // BLEND TO
static void onSaveDialog(void*, const char* const* files, int) { if (files && files[0]) { std::lock_guard<std::mutex> l(dlgMx); dlgResults.push_back({false, files[0]}); } }
static void onFolderDialog(void* ud, const char* const* files, int) { if (files && files[0]) { std::lock_guard<std::mutex> l(dlgMx); DialogResult r{true, files[0]}; r.folder = true; r.target = ud ? -1 : 0; dlgResults.push_back(r); } }
static const SDL_DialogFileFilter AUDIO_FILTER[] = {{"Sound files", "wav;wave;aif;aiff;flac;mp3"}};
static const SDL_DialogFileFilter WAV_FILTER[] = {{"WAV sound file", "wav"}};
static const SDL_DialogFileFilter GROUP_FILTER[] = {{"Timbient group", "tmgroup"}};
static void onFfmpegDialog(void*, const char* const* files, int) { if (files && files[0]) { std::lock_guard<std::mutex> l(dlgMx); DialogResult r{true, files[0]}; r.target = -4; dlgResults.push_back(r); } }   // RECORD STAGE: where FFmpeg is
static void onGroupDialog(void*, const char* const* files, int) { if (files && files[0]) { std::lock_guard<std::mutex> l(dlgMx); DialogResult r{true, files[0]}; r.target = -3; dlgResults.push_back(r); } }   // ADD > GROUPS > OPEN A GROUP FILE
// EXPORT WAV: where it goes (ud: the sound's file, and whether that was made just for this; a heap pair, freed here)
// Windows: when its newer dialog can't start, SDL answers "error" and then shows the older one, which answers again. So the two that carry
// something to finish (an export, a recording) keep it here, by number, and take it only with a real answer: an error waits for the second.
// (Before 0.61.1 the first answer freed it and the second used it freed: EXPORT WAV and a recording's SAVE AS closed the app on Windows)
struct PendingSave { std::string from; bool temp = false; };
static std::map<int, PendingSave> pendingExport, pendingRec; static int pendingNext = 1;
static void* pendingAdd(std::map<int, PendingSave>& m, PendingSave p) { std::lock_guard<std::mutex> l(dlgMx); const int k = pendingNext++; m[k] = std::move(p); return (void*)(intptr_t)k; }
static void onPendingDialog(std::map<int, PendingSave>& m, bool exporting, void* ud, const char* const* files) {
  if (!files) return;   // an error: the older dialog follows
  std::lock_guard<std::mutex> l(dlgMx); auto it = m.find((int)(intptr_t)ud); if (it == m.end()) return;   // (answered already)
  DialogResult r{false, files[0] ? files[0] : ""}; r.exporting = exporting; r.recording = !exporting; r.recFrom = it->second.from; r.temp = it->second.temp; m.erase(it); dlgResults.push_back(r); }
// EXPORT WAV: where it goes (the sound's file, and whether that was made just for this)
static void onExportDialog(void* ud, const char* const* files, int) { onPendingDialog(pendingExport, true, ud, files); }
// where to save a recording that has just stopped (the recording as it was made)
static void onRecDialog(void* ud, const char* const* files, int) { onPendingDialog(pendingRec, false, ud, files); }
// a starting place for a file dialog in the system's own spelling (Windows: backslashes; a forward one stops its newer dialog)
static std::string dlgPath(std::string p) {
#ifdef _WIN32
  for (auto& c : p) if (c == '/') c = '\\';
#endif
  return p; }
// a sound file chosen for a Sample or Grain Looper: ud carries the module id and the place (-1: fill the empty places, one per file)
static void onAudioDialog(void* ud, const char* const* files, int) {
  if (!files) return; const intptr_t v = (intptr_t)ud; const int id = (int)(v >> 8), slot = (int)(v & 0xff) - 1; std::lock_guard<std::mutex> l(dlgMx);
  for (int i = 0; files[i]; i++) dlgResults.push_back({true, files[i], id, slot});
}
// a note named in a file name ("cello_C3.wav", "Pad F#2", "bass-Bb1"): its MIDI number, or -1
static int noteInName(std::string n) {
  const size_t sl = n.find_last_of("/\\"); if (sl != std::string::npos) n = n.substr(sl + 1); const size_t dot = n.rfind('.'); if (dot != std::string::npos) n = n.substr(0, dot);
  static const int base[7] = {9, 11, 0, 2, 4, 5, 7};   // A B C D E F G
  for (int i = (int)n.size() - 1; i >= 0; i--) { const char c = (char)std::toupper((unsigned char)n[i]); if (c < 'A' || c > 'G') continue;
    if (i > 0 && std::isalpha((unsigned char)n[i - 1])) continue;   // must start a word
    size_t j = i + 1; int acc = 0; if (j < n.size() && (n[j] == '#' || n[j] == 's')) { acc = 1; j++; } else if (j < n.size() && n[j] == 'b') { acc = -1; j++; }
    bool neg = false; if (j < n.size() && n[j] == '-') { neg = true; j++; } if (j >= n.size() || !std::isdigit((unsigned char)n[j])) continue;
    const int oct = (n[j] - '0') * (neg ? -1 : 1); if (j + 1 < n.size() && std::isalnum((unsigned char)n[j + 1])) continue;
    return std::max(0, std::min(127, 12 * (oct + 1) + base[c - 'A'] + acc)); }
  return -1;
}
static std::string b64(const unsigned char* d, size_t n) {
  static const char* A = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/"; std::string o; o.reserve((n + 2) / 3 * 4);
  for (size_t i = 0; i < n; i += 3) { const unsigned v = (d[i] << 16) | ((i + 1 < n ? d[i + 1] : 0) << 8) | (i + 2 < n ? d[i + 2] : 0);
    o += A[(v >> 18) & 63]; o += A[(v >> 12) & 63]; o += i + 1 < n ? A[(v >> 6) & 63] : '='; o += i + 2 < n ? A[v & 63] : '='; }
  return o;
}
static std::string fileUrl(std::string p) { for (auto& c : p) if (c == '\\') c = '/'; return p.size() && p[0] == '/' ? "file://" + p : "file:///" + p; }

// every sound a patch (or a group) uses, by id (each once)
static std::vector<std::string> soundIds(const Json& data) {
  std::vector<std::string> ids; auto want = [&](const std::string& id) { if (!id.empty() && std::find(ids.begin(), ids.end(), id) == ids.end()) ids.push_back(id); };
  if (const Json* ms = data.get("mods")) if (ms->t == Json::ARR) for (auto& m : ms->a) if (const Json* p = m.get("p")) { want(p->str("audio"));
    if (const Json* sn = p->get("sounds")) if (sn->t == Json::ARR) for (auto& e : sn->a) if (e.t == Json::ARR && !e.a.empty() && e.a[0].t == Json::STR) want(e.a[0].s); }
  return ids; }
int main(int argc, char** argv) {
#ifdef _WIN32
  winperf::noThrottle(false);   // the whole app off power saving (its screen and loading threads too)
#endif
  // Mac: fullscreen simply covers the screen (not a Space of its own), so the menu bar never drops down over the top bar
  SDL_SetHint(SDL_HINT_VIDEO_MAC_FULLSCREEN_SPACES, "0"); SDL_SetHint(SDL_HINT_VIDEO_MAC_FULLSCREEN_MENU_VISIBILITY, "0");
  if (PHONE) { SDL_SetHint(SDL_HINT_ANDROID_BLOCK_ON_PAUSE, "0");   // (carries on behind other apps, so a blend finishes)
    SDL_SetHint(SDL_HINT_ANDROID_TRAP_BACK_BUTTON, "1"); SDL_SetHint(SDL_HINT_TOUCH_MOUSE_EVENTS, "0"); }   // BACK comes to the app; fingers are read as fingers (Touch, below)
  if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS)) { std::fprintf(stderr, "SDL_Init failed: %s\n", SDL_GetError()); return 1; }

  // the app's own folder for sessions, the autosave and settings
  SDL_Window* win = nullptr;
  SessionStore store; { char* pp = SDL_GetPrefPath("Timbient", "Timbient Modules"); store.dir = pp ? pp : "./"; SDL_free(pp); }
  store.load();
  Json settings; Json::parse(readFile(store.path("settings.json")), settings); if (settings.t != Json::OBJ) settings = Json::object();
  auto saveSettings = [&] { writeFile(store.path("settings.json"), settings.dump()); };

  // ---- sound first, so the engine knows the sample rate before any module is built ----
  // two engines: the session on the screen plays in one; BLEND TO loads the next session into the other and fades across
  static Engine engA, engB; Engine* curEng = &engA; gEngine.store(&engA);
  if (PHONE) { SDL_EnableScreenSaver(); for (auto& d0 : std::initializer_list<std::pair<const char*, double>>{{"buffer", 3}, {"touch", 1}, {"menuSize", 125}, {"zoom", 2}}) if (!settings.get(d0.first)) settings.set(d0.first, Json::number(d0.second)); settings.set("buffer", Json::number(settings.num("buffer", 3) <= 1 ? 1 : 3)); }   // a phone's own starting settings (and the screen may sleep: the sound goes on)
  static Sound sound; sound.bufIdx = std::max(0, std::min(4, (int)settings.num("buffer", 2))); sound.want = settings.str("outputDevice");
  static Capture capture; float captureT = 0, captureIdle = 0;   // AUDIO IN's input: opened while there's an AUDIO IN (so nothing asks for the microphone until then)
  int rateIdx = std::max(0, std::min(NRATES - 1, (int)settings.num("rate", 0)));
  if (!sound.start(*curEng, RATES[rateIdx]) && !sound.want.empty()) sound.want.clear();   // the chosen output isn't there: the system's
  if (!sound.open && !sound.start(*curEng, RATES[rateIdx]) && !(rateIdx != 0 && sound.start(*curEng, 0))) { SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Timbient Modules", "Could not open the sound device.", nullptr); return 1; }

  Ui ui(*curEng); ui.phone = PHONE;
  static Midi midi(*curEng); midi.alsoSendFrom(engB); midi.start();
  // the app opens to an empty session; RESTORE LAST WORK brings back what was there
  { Json prev; if (store.readAutosave(prev) && prev.get("mods") && prev.get("mods")->a.size() > 1) writeFile(store.path("previous.json"), prev.dump()); }
  ui.add("out", PHONE ? 90 : 300, PHONE ? 60 : 30);

  bool dirty = false; float saveT = 0;
  // UNDO / REDO: the patch as it was after each change (settled for a moment), up to 60 steps back
  std::vector<std::string> hist; int hpos = -1; bool restoring = false, histDirty = false; float histT = 0;
  std::string savedSnap; bool markSaved = true, neverSaved = true;   // the session as last opened or saved (so the top bar can show a • for changes since)
  auto snapshot = [&] { std::string sn = serializePatch(ui).dump(); if (markSaved) { savedSnap = sn; markSaved = false; } if (hpos >= 0 && hist[hpos] == sn) return;
    hist.resize(hpos + 1); hist.push_back(sn); if (hist.size() > 60) hist.erase(hist.begin()); hpos = (int)hist.size() - 1; };
  ui.onChange = [&] { dirty = true; saveT = 1.0f; if (!restoring) { histDirty = true; histT = 0.4f; } };
  snapshot();   // the empty session is the first step
  // ---- sounds held by Sample and Grain Looper modules: kept as WAV files in the app's folder, named by id ----
  const std::string audioDir = store.dir + "audio/"; SDL_CreateDirectory(audioDir.c_str());
  auto giveSound = [&](UiMod* u, AudioBuf* b, bool keep, int slot = 0, const std::string& name = "", std::vector<float>* pk = nullptr) {   // hand a sound to a module (and keep a copy so sessions bring it back); pk: its waveform, if worked out already
    UiMod::Snd& sd = u->snd[slot]; if (pk) sd.peaks = std::move(*pk); else sd.peaks = peaksOf(*b); sd.missing = false; sd.secs = b->d.size() / b->sr; if (keep) sd.name = name;
    if (keep) { char id[40]; std::snprintf(id, 40, "n%llx%04x", (unsigned long long)std::time(nullptr), (unsigned)(SDL_rand(65536)));
      if (writeWavMono16(audioDir + id + ".wav", *b)) { sd.id = id; dirty = true; saveT = 0.5f; } else ui.status("COULD NOT KEEP THE SOUND", 4); }
    u->m->roots[slot].store(sd.root); (*curEng).setBuffer(u->m->id, b, slot);
    if (keep && u->m->def->type == "looper") u->m->p[0].store(1);   // GRAIN LOOPER: a sound caught or loaded is HELD
  };
  // sounds already read (with their waveforms) away from the screen, ready to hand over: a blend's, while it starts
  std::map<std::string, std::pair<AudioBuf*, std::vector<float>>>* readySounds = nullptr;
  auto restoreSound = [&](UiMod* u) {
    for (int k = 0; k < UiMod::SLOTS; k++) { UiMod::Snd& sd = u->snd[k]; if (sd.id.empty()) continue; std::string err;
      if (readySounds) { auto it = readySounds->find(sd.id); if (it != readySounds->end() && it->second.first) { AudioBuf* b = it->second.first; it->second.first = nullptr; giveSound(u, b, false, k, "", &it->second.second); continue; } }
      AudioBuf* b = decodeAudio(audioDir + sd.id + ".wav", 600, err, true);
      if (b) giveSound(u, b, false, k); else { sd.missing = true; ui.status(u->m->def->name + ": A SOUND IS NOT HERE. LOAD IT AGAIN", 6); } }
  };
  auto catchSound = [&](UiMod* u, bool quiet) {   // GRAIN LOOPER: CATCH takes the last LENGTH seconds of what came in
    Module* m = u->m; if (m->ring.empty()) return; const long N = (long)m->ring.size(), w = m->ringW.load(std::memory_order_acquire);
    const long n = std::min(std::min(N, w), (long)(m->p[m->def->paramIndex("len")].load() * (*curEng).sr)); if (n < 256) { if (!quiet) ui.status("NOTHING TO CATCH YET"); return; }
    AudioBuf* b = new AudioBuf(); b->sr = (*curEng).sr; b->d.resize(n); float mx = 0; const int ci = m->def->paramIndex("chan"); const bool st = ci >= 0 && m->p[ci].load() > 0.5f && m->ringR.size() == m->ring.size();
    if (st) b->r.resize(n);   // CHANNELS STEREO: left and right
    for (long i = 0; i < n; i++) { const long k = (w - n + i) % N; b->d[i] = st ? 2 * m->ring[k] - m->ringR[k] : m->ring[k]; mx = std::max(mx, std::fabs(b->d[i])); if (st) { b->r[i] = m->ringR[k]; mx = std::max(mx, std::fabs(b->r[i])); } }
    if (mx < 0.002f) { delete b; if (!quiet) ui.status("NOTHING TO CATCH YET"); return; }
    for (auto& v : b->d) v *= 0.8f / mx; for (auto& v : b->r) v *= 0.8f / mx;
    giveSound(u, b, true); ui.status("CAUGHT " + std::to_string((int)std::lround(n / (*curEng).sr)) + "S");
  };
  auto savedNow = [&] { savedSnap = serializePatch(ui).dump(); markSaved = false; neverSaved = false; dirty = true; saveT = 0.5f; };
  auto loadData = [&](const Json& data, const std::string& what) {
    const std::string note = loadPatch(ui, data); ui.centrePending = true; dirty = true; saveT = 0.5f;   // the view: to the middle of the session
    ui.status(note.empty() ? "LOADED " + what : note, note.empty() ? 3 : 8);
    for (auto& up : ui.mods) restoreSound(up.get());
    histDirty = true; histT = 0.1f; markSaved = true;   // (opened as it was saved: no changes yet)
  };
  auto restoreStep = [&](int to) {   // go back (or forward) to a remembered step, keeping the view where it is
    if (curEng->blending()) { ui.status(to < hpos ? "UNDO WAITS FOR THE BLEND TO FINISH" : "REDO WAITS FOR THE BLEND TO FINISH", 2); return; }   // (a blend is two sessions: undo leaves it alone)
    if (histDirty) { snapshot(); histDirty = false; }
    if (to < 0 || to >= (int)hist.size() || to == hpos) { ui.status(to < hpos ? "NOTHING TO UNDO" : "NOTHING TO REDO"); return; }
    const bool back = to < hpos; hpos = to; Json j; if (!Json::parse(hist[hpos], j)) return;
    const int vx = ui.viewX, vy = ui.viewY; restoring = true; std::vector<std::pair<UiMod*, int>> sc; applyPatch(ui, j, sc);   // only what changed: sequencers keep going
    for (auto& [u, k] : sc) { UiMod::Snd& sd = u->snd[k];
      if (sd.id.empty()) { (*curEng).setBuffer(u->m->id, nullptr, k); sd.peaks.clear(); continue; }
      std::string err; AudioBuf* b = decodeAudio(audioDir + sd.id + ".wav", 600, err, true); if (b) giveSound(u, b, false, k); else sd.missing = true; }
    restoring = false;
    ui.viewX = vx; ui.viewY = vy; dirty = true; saveT = 0.5f; ui.status(back ? "UNDONE" : "REDONE", 1.2f);
  };
  // DUPLICATE: the module again, a little down and to the right, with all its settings and what it holds (steps, notes,
  // events, sounds) but no cables. Done as a change to the patch, like undo, so nothing else stops or reloads
  bool ctxClick = false;
  ui.onDuplicate = [&](UiMod* src) {
    if (histDirty) { snapshot(); histDirty = false; }
    Json data = serializePatch(ui); Json* mods = data.getm("mods"); if (!mods || mods->t != Json::ARR) return;
    int maxId = 0; const Json* mine = nullptr; for (auto& m : mods->a) { maxId = std::max(maxId, (int)m.num("id")); if ((int)m.num("id") == src->m->id) mine = &m; }
    if (!mine) return; Json copy = *mine; const int nid = maxId + 1;
    copy.set("id", Json::number(nid)); copy.set("x", Json::number(src->x + 12)); copy.set("y", Json::number(src->y + 12)); mods->push(copy);
    std::vector<std::pair<UiMod*, int>> sc; applyPatch(ui, data, sc);
    for (auto& [u, k] : sc) { UiMod::Snd& sd = u->snd[k]; if (sd.id.empty()) continue;
      std::string err; AudioBuf* b = decodeAudio(audioDir + sd.id + ".wav", 600, err, true); if (b) giveSound(u, b, false, k); else sd.missing = true; }
    ui.lastTouched = nid; ui.status("DUPLICATED " + src->m->def->name, 2); dirty = true; saveT = 0.5f; histDirty = true; histT = 0.1f;
  };
  // ---- the app's own folder, in Documents: Documents / Timbient Modules, with Recordings (RECORD on the Output, EXPORT WAV) and Groups in it.
  // (Before 0.60.6 they were in Music / Timbient Modules: groups found there are moved over; recordings stay where they were made) ----
  const std::string docsDir = [&] { const char* dc = SDL_GetUserFolder(SDL_FOLDER_DOCUMENTS); return std::string(dc ? dc : store.dir.c_str()); }();
  const std::string homeDir = docsDir + "Timbient Modules/", recDir = homeDir + "Recordings/";
  SDL_CreateDirectory(homeDir.c_str()); SDL_CreateDirectory(recDir.c_str());
  { const char* mu = SDL_GetUserFolder(SDL_FOLDER_MUSIC); const std::string oldHome = mu ? std::string(mu) + "Timbient Modules/" : std::string(), musicDir = mu ? mu : "";
    if (!oldHome.empty()) {
      std::vector<std::string> olds; const std::string og = oldHome + "groups/";
      SDL_EnumerateDirectory(og.c_str(), [](void* ud, const char*, const char* name) -> SDL_EnumerationResult { const std::string n = name; if (n.size() > 8 && n.substr(n.size() - 8) == ".tmgroup") ((std::vector<std::string>*)ud)->push_back(n); return SDL_ENUM_CONTINUE; }, &olds);
      if (!olds.empty()) { const std::string ng = homeDir + "Groups/"; SDL_CreateDirectory(ng.c_str());
        for (auto& n : olds) { SDL_PathInfo pi; if (SDL_GetPathInfo((ng + n).c_str(), &pi)) continue; if (!SDL_RenamePath((og + n).c_str(), (ng + n).c_str()) && SDL_CopyFile((og + n).c_str(), (ng + n).c_str())) SDL_RemovePath((og + n).c_str()); }  SDL_RemovePath(og.c_str()); SDL_RemovePath(oldHome.c_str()); }   // (the old folders go only if that left them empty)
      // where the browser and EXPORT WAV last were: forgotten if that was only the old default (Music, or the app's folder there)
      for (const char* k : {"browseDir", "exportDir"}) { std::string d = settings.str(k); while (!d.empty() && (d.back() == '/' || d.back() == '\\')) d.pop_back();
        std::string a = musicDir, b = oldHome; while (!a.empty() && (a.back() == '/' || a.back() == '\\')) a.pop_back(); while (!b.empty() && (b.back() == '/' || b.back() == '\\')) b.pop_back();
        if (!d.empty() && (d == a || d == b)) { settings.set(k, Json::string("")); saveSettings(); } } } }
  Recorder rec;
  auto outMod = [&]() -> Module* { for (auto& up : ui.mods) if (up->m->def->type == "out") return up->m; return nullptr; };
  // ---- the sound browser: hear a file before it goes in ----
  auto browseDir = [&]() -> std::string { const std::string d = settings.str("browseDir"); if (!d.empty()) return d; return docsDir; };   // (else: Documents)
  ui.onPreview = [&](const std::string& path) {
    if (path.empty()) { (*curEng).preview(nullptr); return; }
    std::string err; AudioBuf* b = decodeAudio(path, 1200, err, true); if (!b) { (*curEng).preview(nullptr); ui.status(err, 4); return; }   // heard as it is, stereo or not
    float mx = 0; for (float v : b->d) mx = std::max(mx, std::fabs(v)); for (float v : b->r) mx = std::max(mx, std::fabs(v)); if (mx > 1e-4f && mx < 0.5f) { for (auto& v : b->d) v *= 0.5f / mx; for (auto& v : b->r) v *= 0.5f / mx; }   // quiet files a little louder, so you can hear them
    (*curEng).preview(b); };
  // the sound browser's details: worked out on a thread of their own, so the screen never waits (only the newest ask matters)
  struct InfoJob { std::mutex mx; std::condition_variable cv; std::string want; bool stop = false; bool ready = false; std::string path; SoundInfo info; int ch = 0; float rate = 0; double secs = 0; bool failed = false; };
  static InfoJob job;
  static std::thread infoThread([] {
    for (;;) { std::string p; { std::unique_lock<std::mutex> l(job.mx); job.cv.wait(l, [] { return job.stop || !job.want.empty(); }); if (job.stop) return; p = job.want; job.want.clear(); }
      int ch = 0; float rate = 0; double secs = 0; std::string err; const bool ok = soundFileInfo(p, ch, rate, secs); SoundInfo si; bool failed = !ok;
      if (ok) { AudioBuf* b = decodeAudio(p, 90, err); if (b) { si = analyseSound(*b); if (secs <= 0) secs = b->d.size() / b->sr; delete b; } else failed = true; }
      std::lock_guard<std::mutex> l(job.mx); job.ready = true; job.path = p; job.info = si; job.ch = ch; job.rate = rate; job.secs = secs; job.failed = failed; } });
  ui.onInfo = [](const std::string& p) { std::lock_guard<std::mutex> l(job.mx); job.want = p; job.cv.notify_one(); };
  auto pumpInfo = [&] { std::lock_guard<std::mutex> l(job.mx); if (!job.ready) return; job.ready = false;
    if (job.path == ui.br.infoPath) { ui.br.info = job.info; ui.br.channels = job.ch; ui.br.fileRate = job.rate; ui.br.secs = job.secs; ui.br.infoFailed = job.failed; ui.br.infoReady = true; } };
  ui.onBrowseLoad = [&](int id, int slot, const std::string& path) {
    settings.set("browseDir", Json::string(ui.br.dir)); saveSettings();
    std::lock_guard<std::mutex> l(dlgMx); dlgResults.push_back({true, path, id, slot}); };
  ui.onList = [](const std::string& dir, std::vector<Ui::Browser::Entry>& out) {
    struct Ctx { std::string dir; std::vector<Ui::Browser::Entry>* out; } ctx{dir, &out};
    return SDL_EnumerateDirectory(dir.c_str(), [](void* ud, const char* d, const char* name) -> SDL_EnumerationResult {
      Ctx* c = (Ctx*)ud; SDL_PathInfo info; std::string full = d; if (!full.empty() && full.back() != '/' && full.back() != '\\') full += "/"; full += name;
      const bool folder = SDL_GetPathInfo(full.c_str(), &info) && info.type == SDL_PATHTYPE_DIRECTORY; c->out->push_back({name, folder}); return SDL_ENUM_CONTINUE; }, &ctx); };
  ui.br.autoPreview = settings.num("autoPreview", 1) > 0.5; ui.br.wide = settings.num("browseWide", 0) > 0.5;
  ui.onEditPlay = [&](const std::vector<float>& d, const std::vector<float>& r, float sr, double a, double e, bool loop) {
    if (d.empty()) { (*curEng).preview(nullptr); return; } AudioBuf* b = new AudioBuf(); b->sr = sr; b->d = d; b->r = r; (*curEng).preview(b, a, e, loop); };
  ui.onEditCrop = [&](int id, int slot, std::vector<float>&& d, std::vector<float>&& rr, float sr, const std::string& name) {   // KEEP: this becomes the module's sound (kept, so sessions bring it back)
    UiMod* u = ui.byId(id); if (!u) { ui.status("ITS MODULE HAS GONE", 3); return; } AudioBuf* b = new AudioBuf(); b->sr = sr; b->d = std::move(d); b->r = std::move(rr); const double secs = b->d.size() / sr;
    giveSound(u, b, true, slot, name.empty() ? "EDITED" : name);
    if (u->m->def->type == "sample") { const int ks = u->m->def->paramIndex("start"), kl = u->m->def->paramIndex("len"); if (ks >= 0) u->m->p[ks].store(0); if (kl >= 0) u->m->p[kl].store(1); }   // the whole of the new sound
    char t[48]; std::snprintf(t, 48, "KEPT: %.2fS", secs); ui.status(t, 4); histDirty = true; histT = 0.1f; dirty = true; saveT = 0.3f; };
  ui.onBrowseChanged = [&] { settings.set("autoPreview", Json::number(ui.br.autoPreview ? 1 : 0)); settings.set("browseWide", Json::number(ui.br.wide ? 1 : 0)); saveSettings(); };
  ui.onBrowseFolder = [&]() { const std::string d = ui.br.dir; SDL_ShowOpenFolderDialog(onFolderDialog, nullptr, win, d.empty() ? nullptr : dlgPath(d).c_str(), false); };
  ui.onBrowseFile = [&](int id, int slot) { const UiMod* u = ui.byId(id); const bool many = slot < 0 && u && u->m->def->type == "sample";
    SDL_ShowOpenFileDialog(onAudioDialog, (void*)(((intptr_t)id << 8) | (intptr_t)(slot + 1)), win, AUDIO_FILTER, 1, nullptr, many); };
  // QWERTY MIDI: which computer key plays each of its 36 notes (C-0 to B-2), kept in the settings by name.
  // The default is SunVox's: Z S X D C V G B H N J M, then Q 2 W 3 E R 5 T 6 Y 7 U, then I 9 O 0 P [ = ]
  static const char* QW_DEFAULT[36] = {"Z", "S", "X", "D", "C", "V", "G", "B", "H", "N", "J", "M",
                                       "Q", "2", "W", "3", "E", "R", "5", "T", "6", "Y", "7", "U",
                                       "I", "9", "O", "0", "P", "[", "=", "]", "", "", "", ""};
  SDL_Keycode qwMap[36];
  auto qwNames = [&] { for (int i = 0; i < 36; i++) { std::string s = qwMap[i] ? SDL_GetKeyName(qwMap[i]) : ""; for (auto& ch : s) ch = (char)std::toupper((unsigned char)ch); ui.qwKeys[i] = s; } };
  // a second ready-made layout: three rows of the keyboard, the black notes on the row above where they fall (bottom octave first)
  static const char* QW_ROWS[36] = {"Y", "1", "U", "2", "I", "O", "3", "P", "4", "A", "5", "S",
                                    "D", "6", "F", "7", "G", "H", "8", "J", "9", "K", "0", "L",
                                    "Z", "Q", "X", "W", "C", "V", "E", "B", "R", "N", "T", "M"};
  auto qwSet = [&](const char* const* L) { for (int i = 0; i < 36; i++) qwMap[i] = L[i][0] ? SDL_GetKeyFromName(L[i]) : 0; };
  auto qwDefault = [&] { qwSet(QW_DEFAULT); };
  auto qwSave = [&] { Json a = Json::array(); for (int i = 0; i < 36; i++) a.push(Json::string(qwMap[i] ? SDL_GetKeyName(qwMap[i]) : "")); settings.set("qwertyMap", a); saveSettings(); qwNames(); };
  qwDefault();
  if (const Json* a = settings.get("qwertyMap")) if (a->t == Json::ARR && a->a.size() == 36) for (int i = 0; i < 36; i++) qwMap[i] = a->a[i].t == Json::STR && !a->a[i].s.empty() ? SDL_GetKeyFromName(a->a[i].s.c_str()) : 0;
  qwNames();
  // QWERTY MIDI: the layouts you've saved (a name, and the key for each of the 36 notes), kept with the settings
  std::vector<std::pair<std::string, std::vector<std::string>>> qwMine;
  if (const Json* a = settings.get("qwertyLayouts")) if (a->t == Json::ARR) for (auto& x : a->a) {
    const Json* nm = x.get("name"); const Json* ks = x.get("keys"); if (!nm || nm->t != Json::STR || !ks || ks->t != Json::ARR || ks->a.size() != 36) continue;
    std::vector<std::string> v; for (auto& k : ks->a) v.push_back(k.t == Json::STR ? k.s : ""); qwMine.push_back({nm->s, v}); }
  auto qwMineSave = [&] { Json a = Json::array(); for (auto& [nm, ks] : qwMine) { Json o = Json::object(); o.set("name", Json::string(nm)); Json k = Json::array(); for (auto& x : ks) k.push(Json::string(x)); o.set("keys", k); a.push(o); }
    settings.set("qwertyLayouts", a); saveSettings(); };
  // ---- EXPORT WAV: a module's sound (or the editor's, edits and all) to a WAV file, wherever you choose ----
  auto exportWav = [&](const std::string& from, std::string name, bool temp) {
    for (auto& ch : name) ch = (ch == '/' || ch == '\\' || ch == ':') ? ' ' : (char)std::tolower((unsigned char)ch);
    { const size_t dot = name.rfind('.'); if (dot != std::string::npos && name.size() - dot <= 5) name.resize(dot); } if (name.empty()) name = "sound";   // (song.aif: song.wav)
    std::string dir = settings.str("exportDir"); if (dir.empty()) dir = recDir; if (dir.back() != '/' && dir.back() != '\\') dir += "/";
    const std::string start = dir + name + ".wav";
    SDL_ShowSaveFileDialog(onExportDialog, pendingAdd(pendingExport, {from, temp}), win, WAV_FILTER, 1, dlgPath(start).c_str()); };
  // ---- STAGE: a second window for a projector (the patch as you play, no menus, over a video) and the video folder ----
  std::string videoDir; { const char* vd = SDL_GetUserFolder(SDL_FOLDER_VIDEOS); videoDir = std::string(vd ? vd : store.dir.c_str()) + "Timbient Modules/"; }
  bool stageWant = false, recWant = false; StageRecorder stageRec; std::string ffmpegAt;
  ui.onAction = [&](UiMod* u, const std::string& k) -> bool {
    const std::string& ty = u->m->def->type;
    if (ty == "qwerty" && k == "reset") {   // KEY LAYOUTS: the ready-made ones to choose from (your own changes are kept until you pick one)
      // the two ready-made layouts, then yours, then SAVE THIS LAYOUT (and REMOVE, once there's one to remove)
      Dropdown l; l.items = {"PIANO LAYOUT (Z S X D ...)", "TIMBIENT LAYOUT (Y 1 U 2 ...)"}; for (auto& m : qwMine) l.items.push_back(m.first);
      const int nMine = (int)qwMine.size(); l.items.push_back("SAVE THIS LAYOUT..."); if (nMine) l.items.push_back("REMOVE A SAVED LAYOUT...");
      l.x = ui.mX(u->x - ui.viewX + 12); l.y = ui.mX(u->y - ui.viewY + 74);
      l.pick = [&, u, nMine](int i) {
        if (i < 2) { qwSet(i == 0 ? QW_DEFAULT : QW_ROWS); qwSave(); ui.qwLearn = -1; ui.status(std::string("QWERTY MIDI: ") + (i == 0 ? "THE PIANO LAYOUT" : "THE TIMBIENT LAYOUT"), 3); return; }
        if (i < 2 + nMine) { const auto& m = qwMine[i - 2]; for (int k = 0; k < 36; k++) qwMap[k] = m.second[k].empty() ? 0 : SDL_GetKeyFromName(m.second[k].c_str()); qwSave(); ui.qwLearn = -1; ui.status("QWERTY MIDI: " + m.first, 3); return; }
        if (i == 2 + nMine) {   // SAVE THIS LAYOUT: a name for the keys as they are now (the same name again replaces it)
          ui.askText("NAME THIS LAYOUT", "MY LAYOUT", [&](const std::string& nm0) { std::string nm = nm0; for (auto& ch : nm) ch = (char)std::toupper((unsigned char)ch); if (nm.empty()) return;
            std::vector<std::string> ks; for (int k = 0; k < 36; k++) ks.push_back(qwMap[k] ? SDL_GetKeyName(qwMap[k]) : "");
            bool replaced = false; for (auto& m : qwMine) if (m.first == nm) { m.second = ks; replaced = true; } if (!replaced) qwMine.push_back({nm, ks});
            qwMineSave(); ui.status((replaced ? "QWERTY MIDI: UPDATED " : "QWERTY MIDI: SAVED ") + nm + " (IT'S IN KEY LAYOUTS)", 4); }); return; }
        // REMOVE A SAVED LAYOUT: which one, then sure?
        Dropdown r; for (auto& m : qwMine) r.items.push_back(m.first); r.x = ui.mX(u->x - ui.viewX + 12); r.y = ui.mX(u->y - ui.viewY + 74);
        r.pick = [&, u](int j) { if (j < 0 || j >= (int)qwMine.size()) return; const std::string nm = qwMine[j].first;
          Dropdown c; c.items = {"REMOVE " + nm, "KEEP IT"}; c.x = ui.mX(u->x - ui.viewX + 12); c.y = ui.mX(u->y - ui.viewY + 74);
          c.pick = [&, nm](int q) { if (q != 0) return; for (size_t z = 0; z < qwMine.size(); z++) if (qwMine[z].first == nm) { qwMine.erase(qwMine.begin() + z); break; } qwMineSave(); ui.status("QWERTY MIDI: REMOVED " + nm, 3); };
          ui.openDropdown(c); };
        ui.openDropdown(r); };
      ui.openDropdown(l); return true; }
    if ((ty == "sample" || ty == "looper" || ty == "stretch" || ty == "breaks") && k == "edit") {   // EDIT SOUND: the editor, with this module's sound (for SAMPLE, the place on show)
      const int slot = ty == "sample" ? std::max(0, std::min(UiMod::SLOTS - 1, u->shown)) : 0; const UiMod::Snd& sd = u->snd[slot];
      if (sd.id.empty()) { ui.status("THERE'S NO SOUND TO EDIT YET: LOAD ONE FIRST", 4); return true; }
      std::string err; AudioBuf* b = decodeAudio(audioDir + sd.id + ".wav", 600, err, true); if (!b) { ui.status(err, 4); return true; }
      ui.openEditor(u->m->id, slot, sd.name, std::move(b->d), b->sr, std::move(b->r)); delete b; return true; }
    if ((ty == "sample" || ty == "looper" || ty == "stretch" || ty == "breaks") && (k == "load" || k.rfind("load:", 0) == 0)) {   // LOAD FILE: KIT and MULTI take several at once, into the empty places
      const bool many = ty == "sample" && u->m->p[1].load() >= 2 && k == "load"; const int slot = k == "load" ? (many ? -1 : 0) : std::atoi(k.c_str() + 5);
      ui.openBrowser(u->m->id, slot, browseDir()); return true; }
    if (ty == "looper" && k == "catch") { catchSound(u, false); return true; }
    if (ty == "audioin" && k == "pick") {   // DEVICE: the app's input (every AUDIO IN hears the same one)
      const auto devs = listDevices(true); Dropdown q; q.x = ui.mX(u->x - ui.viewX + 8); q.y = ui.mX(u->y - ui.viewY + 20); q.items.push_back("SYSTEM DEFAULT"); q.cur = 0; const std::string cur = settings.str("inputDevice");
      for (size_t k2 = 0; k2 < devs.size(); k2++) { q.items.push_back(devs[k2].first); if (devs[k2].first == cur) q.cur = (int)k2 + 1; }
      q.pick = [&, devs](int j) { if (j > (int)devs.size()) return; const std::string nm = j == 0 ? std::string() : devs[j - 1].first; settings.set("inputDevice", Json::string(nm)); saveSettings();
        if (!capture.start(*curEng, nm, BUFFERS[sound.bufIdx])) ui.status("COULD NOT OPEN THAT INPUT", 5); else ui.status("INPUT: " + capture.name + " (FOR EVERY AUDIO IN)", 3); };
      q.stay = true; ui.openDropdown(q); return true; }
    if ((ty == "sample" || ty == "looper" || ty == "stretch" || ty == "breaks") && k == "export") {   // EXPORT WAV: the sound (for SAMPLE, the place on show) to a file
      const UiMod::Snd& sd = u->snd[ty == "sample" ? std::max(0, std::min(UiMod::SLOTS - 1, u->shown)) : 0];
      if (sd.id.empty()) { ui.status("THERE'S NO SOUND TO EXPORT YET", 3); return true; }
      std::string nm = sd.name; if (nm.empty()) { char ts[32]; const std::time_t tt = std::time(nullptr); std::strftime(ts, 32, "take %Y-%m-%d %H%M", std::localtime(&tt)); nm = ts; }
      exportWav(audioDir + sd.id + ".wav", nm, false); return true; }
    if (ty == "out" && k == "rec") {
      if (!rec.on()) { std::time_t tt = std::time(nullptr); char nm[64]; std::strftime(nm, 64, "timbient-%Y%m%d-%H%M%S.wav", std::localtime(&tt));
        if (rec.start(*curEng, recDir + nm)) ui.status("RECORDING"); else ui.status("COULD NOT START A RECORDING IN " + recDir, 6); }
      else { const std::string p = rec.path; if (Engine* src = curEng->blending()) rec.pump(*src); const bool got = rec.stop(*curEng); if (Module* o = outMod()) o->disp[1].store(0);
        if (got) { ui.status("RECORDING STOPPED: CHOOSE WHERE TO SAVE IT", 6);   // ask where it goes (it's safe in Documents / Timbient Modules / Recordings meanwhile)
          SDL_ShowSaveFileDialog(onRecDialog, pendingAdd(pendingRec, {p, false}), win, WAV_FILTER, 1, dlgPath(p).c_str()); }
        else { std::remove(p.c_str()); ui.status("NOTHING RECORDED"); } }
      return true; }
    if (ty == "midiout" && k == "pick") {   // MIDI OUT: choose the device
      const auto names = midi.outputs(); if (names.empty()) { ui.status("NO MIDI OUTPUTS FOUND. PLUG ONE IN AND TRY AGAIN", 4); return true; }
      Dropdown d; const ModuleDef* df = u->m->def; const Ui::Geom g = ui.geom(*u); d.x = ui.mX(u->x - ui.viewX + 10); d.y = ui.mX(u->y - ui.viewY + g.py + 4);
      for (auto n : names) { for (auto& ch : n) ch = (char)std::toupper((unsigned char)ch); d.items.push_back(n.substr(0, 28)); if (names[d.items.size() - 1] == u->dev) d.cur = (int)d.items.size() - 1; }
      const int id = u->m->id; (void)df;
      d.pick = [&, names, id](int i) { UiMod* t = ui.byId(id); if (!t) return; t->dev = names[i]; t->m->devSlot.store(midi.openOutput(names[i])); dirty = true; saveT = 0.5f;
        std::string up = names[i]; for (auto& ch : up) ch = (char)std::toupper((unsigned char)ch); ui.status("MIDI OUT TO " + up); };
      d.stay = true; ui.openDropdown(d); return true; }
    if (ty == "stage" && k == "open") { stageWant = !stageWant; ui.status(stageWant ? "STAGE WINDOW OPEN: DRAG IT ONTO THE PROJECTOR'S SCREEN, DOUBLE-CLICK IT FOR FULL SCREEN" : "STAGE WINDOW CLOSED", 5); return true; }
    if (ty == "stage" && k == "rec") {   // RECORD STAGE: starts with the next stage window frame (opening the window if need be)
      if (stageRec.on() || recWant) { recWant = false; return true; }
      ffmpegAt = StageRecorder::findFfmpeg(settings.str("ffmpeg"));
      if (ffmpegAt.empty()) {   // not found: point to it (remembered), then tap RECORD STAGE again
        ui.status("FFMPEG NOT FOUND: SHOW THE APP WHERE IT IS", 8);
#ifdef _WIN32
        static const SDL_DialogFileFilter FF[] = {{"FFmpeg", "exe"}}; SDL_ShowOpenFileDialog(onFfmpegDialog, nullptr, win, FF, 1, nullptr, false);
#else
        SDL_ShowOpenFileDialog(onFfmpegDialog, nullptr, win, nullptr, 0, nullptr, false);
#endif
        return true; }
      ui.status("STARTING TO RECORD THE STAGE WINDOW...", 3);
      recWant = true; stageWant = true; return true; }
    if (ty == "stage" && k == "folder") { SDL_CreateDirectory(videoDir.c_str()); SDL_OpenURL(fileUrl(videoDir).c_str()); ui.status("OPENING THE VIDEO FOLDER: CLIPS GO IN HERE AS .MPG FILES", 4); return true; }
    return false;
  };

  // ---- sessions are files: a .tmbnt holds the patch and every sound it uses (inside it's the web version's
  // session format, so a .json session renamed to .tmbnt opens too, and the web version can open a .tmbnt) ----
  std::string curFile;   // the file this session was opened from or last saved to: SAVE writes there
  // SESSIONS: the app's own picker opens in the folder sessions last came from (or went to), else beside the current one, else Documents
  auto sessionsDir = [&]() -> std::string { if (PHONE) { const std::string d = homeDir + "Sessions/"; SDL_CreateDirectory(homeDir.c_str()); SDL_CreateDirectory(d.c_str()); return d; }
    std::string d = settings.str("sessionDir");
    if (d.empty() && !curFile.empty()) { const size_t sl = curFile.find_last_of("/\\"); if (sl != std::string::npos) d = curFile.substr(0, sl + 1); }
    if (d.empty()) { const char* dc = SDL_GetUserFolder(SDL_FOLDER_DOCUMENTS); d = dc ? dc : store.dir; } return d; };
  auto pickSession = [&](bool blend) { ui.openSessions(sessionsDir(), blend); };
  ui.onSessionPick = [&](const std::string& path, bool blend) {   // as the system's window would have answered (the same way in, below)
    const size_t sl = path.find_last_of("/\\"); if (sl != std::string::npos) { settings.set("sessionDir", Json::string(path.substr(0, sl + 1))); saveSettings(); }
    std::lock_guard<std::mutex> l(dlgMx); DialogResult r{true, path}; if (blend) r.target = -2; dlgResults.push_back(r); };
  ui.onSessionOther = [&](bool blend) { const std::string d = sessionsDir(); SDL_ShowOpenFileDialog(blend ? onBlendDialog : onOpenDialog, nullptr, win, PHONE ? nullptr : JSON_FILTER, PHONE ? 0 : 1, dlgPath(d).c_str(), PHONE && !blend); };   // (Android knows nothing of .tmbnt, so it shows every file)
  auto sessionChanged = [&] { return !markSaved && (savedSnap.empty() || (hpos >= 0 && hist[hpos] != savedSnap)); };   // (changed since it was opened, saved or started)
  auto autosaveData = [&] { Json j = serializePatch(ui); j.set("file", Json::string(curFile)); j.set("changed", Json::number(sessionChanged() ? 1 : 0)); return j; };
  auto soundPack = [&](const Json& data) {   // every sound a patch (or a group) uses, packed in base64 (to go inside its file)
    const std::vector<std::string> ids = soundIds(data);
    Json pack = Json::object(); for (auto& id : ids) {   // the sounds go inside it
      std::string err; AudioBuf* b = decodeAudio(audioDir + id + ".wav", 3600, err, true); if (!b) continue; const int ch = b->stereo() ? 2 : 1;   // a stereo sound: left and right, interleaved
      std::vector<unsigned char> raw(b->d.size() * 2 * ch); for (size_t i = 0; i < b->d.size() * ch; i++) { const float x = ch == 2 ? (i & 1 ? b->r[i / 2] : b->d[i / 2]) : b->d[i]; const int16_t v = (int16_t)std::lround(clampf(x, -1, 1) * 32767); raw[i * 2] = (unsigned char)v; raw[i * 2 + 1] = (unsigned char)(v >> 8); }
      Json a = Json::object(); a.set("sr", Json::number(b->sr)); if (ch == 2) a.set("ch", Json::number(2)); a.set("b64", Json::string(b64(raw.data(), raw.size()))); pack.set(id, a); delete b; }
    return pack; };
  auto unpackSounds = [&](const Json& f) {   // a file's packed sounds into the app's folder (any already here are left as they are)
    if (const Json* pack = f.get("audio")) if (pack->t == Json::OBJ) for (auto& kv : pack->o) { const std::string fn = audioDir + kv.first + ".wav"; if (!readFile(fn).empty()) continue;
      AudioBuf* b = fromBase64Pcm16(kv.second.str("b64"), (float)kv.second.num("sr", 48000), (int)kv.second.num("ch", 1)); if (b) { writeWavMono16(fn, *b); delete b; } } };
  auto sessionFile = [&](const Json& data) {
    Json f = Json::object(); f.set("timbient", Json::string("patch")); f.set("data", data);
    Json pack = soundPack(data); if (!pack.o.empty()) f.set("audio", pack);
    return f.dump();
  };
  auto fileName = [](std::string p) { const size_t sl = p.find_last_of("/\\"); if (sl != std::string::npos) p = p.substr(sl + 1); const size_t dt = p.rfind('.'); if (dt != std::string::npos && dt > 0) p = p.substr(0, dt);
    for (auto& ch : p) ch = (char)std::toupper((unsigned char)ch); return p; };
  static std::string saveName;   // SAVE AS: a name first (the dice suggests some), then where it goes
  auto saveAs = [&] { ui.askName("NAME THIS SESSION", [&](const std::string& n) { std::string fn; for (char ch : n) fn += (ch == '/' ? '-' : (char)std::tolower((unsigned char)ch));
      const bool tag = ui.askChecked > 0; settings.set("keyInName", Json::number(tag ? 1 : 0)); saveSettings();
      if (tag) fn = withKeyTag(fn, curEng->key.root.load(), curEng->key.scale.load(), curEng->tempo.bpm.load());   // "calm example (db_yo_72bpm)"
      if (fn.empty()) fn = "session"; saveName = fn + ".tmbnt";
      std::string start = saveName; if (!curFile.empty()) { const size_t sl = curFile.find_last_of("/\\"); if (sl != std::string::npos) start = curFile.substr(0, sl + 1) + saveName; }
      if (PHONE) { const std::string to = sessionsDir() + saveName; if (to != curFile && !readFile(to).empty()) { ui.status("THERE'S A SESSION CALLED THAT ALREADY: TRY ANOTHER NAME", 5); return; } std::lock_guard<std::mutex> l(dlgMx); dlgResults.push_back({false, to}); return; }   // into the app's own list
      SDL_ShowSaveFileDialog(onSaveDialog, nullptr, win, JSON_FILTER, 1, dlgPath(start).c_str()); });
    if (ui.ask) { ui.ask->check = settings.num("keyInName", 0) > 0.5 ? 1 : 0; ui.ask->checkLabel = "ADD KEY, SCALE AND BPM";
      if (!curFile.empty()) { std::string n = fileName(curFile); const size_t dot = n.rfind('.'); if (dot != std::string::npos && dot > 0) n.resize(dot); ui.ask->text = n; } } };   // a saved session: its own name to start from (NEW NAME: a random one)
  std::vector<std::string> dropLog;   // DROPOUT LOG (SETTINGS): the last dozen, newest last
  // ---- GROUPS: several modules together, with the cables between them. COPY puts them on the clipboard (as text), PASTE adds
  // them to whatever session is open, at the pointer; SAVE AS A GROUP keeps them as a file (with their sounds) in the groups folder,
  // and ADD > GROUPS lists those. OUTPUT is never copied, but cables into it are: pasted, they go into this session's OUTPUT ----
  static const bool isMac = std::string(SDL_GetPlatform()) == "macOS"; const std::string cmdKey = isMac ? "CMD" : "CTRL";
  const std::string groupsDir = homeDir + "Groups/";
  // the modules (positions from the group's top left corner) and the cables between them; x0, y0: where that corner was
  auto groupData = [&](const std::vector<int>& ids, int& x0, int& y0) -> Json { return groupOf(ui, ids, x0, y0); };
  // add a group's modules to the patch on screen, their top left corner at (wx, wy), as one change; they become the selection
  auto pasteGroup = [&](const Json& g, int wx, int wy) -> int {
    if (histDirty) { snapshot(); histDirty = false; }
    std::vector<std::pair<UiMod*, int>> sc; bool unknown = false; const std::vector<int> made = addGroup(ui, g, wx, wy, sc, unknown);
    if (made.empty()) { ui.status(unknown ? "THOSE MODULES AREN'T IN THIS VERSION" : "NOTHING TO PASTE", 3); return 0; }
    for (auto& [u, k] : sc) { UiMod::Snd& sd = u->snd[k]; if (sd.id.empty()) continue;
      std::string err; AudioBuf* b = decodeAudio(audioDir + sd.id + ".wav", 600, err, true); if (b) giveSound(u, b, false, k); else sd.missing = true; }
    dirty = true; saveT = 0.5f; histDirty = true; histT = 0.1f;
    return (int)made.size(); };
  auto here = [&](int& wx, int& wy) { wx = (int)(ui.lastPX * ui.pz) + ui.viewX; wy = std::max(ui.viewY + ui.pTop() + 2, (int)(ui.lastPY * ui.pz) + ui.viewY); };   // the pointer, on the patch (below the top bar)
  auto nMods = [](int n) { return std::to_string(n) + (n == 1 ? " MODULE" : " MODULES"); };
  ui.onDuplicateMany = [&](const std::vector<int>& ids) {
    int x0, y0; const Json g = groupData(ids, x0, y0); if (g.t != Json::OBJ) return;
    const int n = pasteGroup(g, x0 + 12, y0 + 12); if (n) ui.status("DUPLICATED " + nMods(n) + " (THE COPIES ARE SELECTED)", 3); };
  ui.onCopy = [&](const std::vector<int>& ids) {
    int x0, y0; const Json g = groupData(ids, x0, y0); if (g.t != Json::OBJ) { ui.status("NOTHING TO COPY (OUTPUT STAYS WITH ITS SESSION)", 3); return; }
    Json f = Json::object(); f.set("timbient", Json::string("group")); f.set("data", g); SDL_SetClipboardText(f.dump().c_str());
    ui.status("COPIED " + nMods((int)g.get("mods")->a.size()) + ": " + cmdKey + "+V PASTES THEM HERE OR IN ANOTHER SESSION", 4); };
  ui.onPaste = [&] {
    char* t = SDL_GetClipboardText(); Json f; const bool ok = t && Json::parse(t, f); if (t) SDL_free(t);
    if (!ok || f.str("timbient") != "group" || !f.get("data")) { ui.status("NOTHING TO PASTE: COPY SOME MODULES FIRST (" + cmdKey + "+C)", 3); return; }
    unpackSounds(f); int wx, wy; here(wx, wy); const int n = pasteGroup(*f.get("data"), wx, wy); if (n) ui.status("PASTED " + nMods(n), 2); };
  auto addGroupFile = [&](const std::string& path) {   // ADD > GROUPS: a group file, added near the top left of the view
    Json f; if (!Json::parse(readFile(path), f) || f.str("timbient") != "group" || !f.get("data")) { ui.status("THAT IS NOT A TIMBIENT GROUP", 4); return; }
    unpackSounds(f); const int n = pasteGroup(*f.get("data"), ui.viewX + 40, ui.viewY + 30);
    std::string nm = path.substr(path.find_last_of("/\\") + 1); const size_t dot = nm.rfind('.'); if (dot != std::string::npos && dot > 0) nm.resize(dot);
    for (auto& ch : nm) ch = (char)std::toupper((unsigned char)ch); if (n) ui.status("ADDED THE GROUP " + nm + " (" + nMods(n) + ", SELECTED: DRAG A TITLE TO MOVE THEM)", 4); };
  ui.onSaveGroup = [&](const std::vector<int>& ids) {
    int x0, y0; const Json g = groupData(ids, x0, y0); if (g.t != Json::OBJ) { ui.status("NOTHING TO SAVE (OUTPUT STAYS WITH ITS SESSION)", 3); return; }
    ui.askName("NAME THIS GROUP", [&, g](const std::string& n) { std::string fn; for (char ch : n) fn += (ch == '/' || ch == '\\' || ch == ':') ? '-' : (char)std::tolower((unsigned char)ch);
      while (!fn.empty() && fn.back() == ' ') fn.pop_back(); if (fn.empty()) fn = "group";
      SDL_CreateDirectory(groupsDir.c_str()); std::string path = groupsDir + fn + ".tmgroup"; for (int k = 2; !readFile(path).empty(); k++) path = groupsDir + fn + " " + std::to_string(k) + ".tmgroup";
      Json f = Json::object(); f.set("timbient", Json::string("group")); f.set("data", g); Json pack = soundPack(g); if (!pack.o.empty()) f.set("audio", pack);
      std::string shown = path.substr(path.find_last_of("/\\") + 1); shown.resize(shown.size() - 8); for (auto& ch : shown) ch = (char)std::toupper((unsigned char)ch);
      ui.status(writeFile(path, f.dump()) ? "SAVED THE GROUP " + shown + ": IT'S IN ADD > GROUPS" : std::string("COULD NOT SAVE THE GROUP"), 5); }); };
  ui.onGroups = [&](int x, int y) {   // the saved groups, A to Z; then a file from anywhere, and the folder itself
    std::vector<std::string> names; SDL_EnumerateDirectory(groupsDir.c_str(), [](void* ud, const char*, const char* name) -> SDL_EnumerationResult {
      const std::string n = name; if (n.size() > 8 && n.substr(n.size() - 8) == ".tmgroup") ((std::vector<std::string>*)ud)->push_back(n.substr(0, n.size() - 8)); return SDL_ENUM_CONTINUE; }, &names);
    std::sort(names.begin(), names.end());
    Dropdown q; q.x = x; q.y = y; q.title = 0; q.items = {names.empty() ? "NO GROUPS SAVED YET (RIGHT-CLICK MODULES: SAVE AS A GROUP)" : "GROUPS"};
    for (auto& n : names) { std::string s2 = n; for (auto& ch : s2) ch = (char)std::toupper((unsigned char)ch); q.items.push_back(s2); }
    const int nn = (int)names.size(); q.items.push_back("OPEN A GROUP FILE..."); q.items.push_back("SHOW THE GROUPS FOLDER");
    q.pick = [&, names, nn](int i) { if (i >= 1 && i <= nn) { addGroupFile(groupsDir + names[i - 1] + ".tmgroup"); return; }
      if (i == nn + 1) { SDL_ShowOpenFileDialog(onGroupDialog, nullptr, win, GROUP_FILTER, 1, dlgPath(groupsDir).c_str(), false); return; }
      if (i == nn + 2) { SDL_CreateDirectory(groupsDir.c_str()); SDL_OpenURL(fileUrl(groupsDir).c_str()); ui.status("OPENING THE GROUPS FOLDER"); } };
    ui.openDropdown(q); };
  ui.onEditExport = [&](const std::string& name, const std::vector<float>& d, const std::vector<float>& r, float sr) {
    AudioBuf b; b.sr = sr; b.d = d; b.r = r; const std::string tmp = store.dir + "export-" + std::to_string(SDL_GetTicks()) + ".wav";
    if (!writeWavMono16(tmp, b)) { ui.status("COULD NOT EXPORT THE SOUND", 4); return; }
    exportWav(tmp, name.empty() ? "edited" : name, true); };
  // ---- BLEND TO: the next session loads into the other engine, then fades in as this one fades out (equal loudness) ----
  // The session being left keeps playing in its own engine (the new one plays it inside itself), and its screen is set aside,
  // so CANCEL can fade back to it just as it was. The new one's tempo glides from the old one's to its own over the blend
  static const int BLEND_SECS[6] = {10, 30, 60, 120, 240, 8};   // the last: MANUAL (it moves only by hand; 8 s is how its NOW and CANCEL are timed)
  int blendIdx = std::max(0, std::min(5, (int)settings.num("blendLength", 1))); const int MANUAL = 5; float blendRest = 0;
  struct BlendLoad { std::thread th; std::atomic<int> state{0}; std::string path, err; Json data;   // state: 0 none, 1 reading, 2 ready, 3 failed
    std::map<std::string, std::pair<AudioBuf*, std::vector<float>>> sounds;   // its sounds, read and drawn already (so starting it is quick)
    void dropSounds() { for (auto& kv : sounds) delete kv.second.first; sounds.clear(); } };
  static BlendLoad bl; Ui::Stash blendStash; std::string blendOldFile, blendOldSnap; bool blendOldNever = true; std::vector<std::string> blendOldHist; int blendOldHpos = -1; float blendBpm0 = 0, blendBpm1 = 0, blendClearT = -1; bool blendGlide = false;
  auto blendLabel = [&](int k) { if (k == MANUAL) return std::string("MANUAL"); const int v = BLEND_SECS[k]; return v < 60 ? std::to_string(v) + " S" : std::to_string(v / 60) + " MIN"; };
  auto otherEng = [&]() -> Engine& { return curEng == &engA ? engB : engA; };
  auto blendBusy = [&](bool say) { const bool b = curEng->blending() != nullptr || bl.state.load() == 1 || bl.state.load() == 2;
    if (b && say) ui.status("WAIT FOR THE BLEND TO FINISH (OR NOW, OR CANCEL)", 4); return b; };
  auto handRecording = [&](Engine& from, Engine& to) {   // a recording carries straight on in the engine taking over
    if (!rec.on()) return; if (to.recBuf.size() != from.recBuf.size()) to.recBuf.assign(from.recBuf.size(), 0.f); to.recR = to.recW.load(); to.recOn.store(true, std::memory_order_release); };
  auto blendLoad = [&](const std::string& path) {   // read, unpack and check the file away from the screen
    if (blendBusy(true)) return; if (bl.th.joinable()) bl.th.join();
    bl.path = path; bl.err.clear(); bl.state.store(1); ui.status("GETTING " + fileName(path) + " READY TO BLEND...", 30);
    bl.th = std::thread([&, path] { SDL_SetCurrentThreadPriority(SDL_THREAD_PRIORITY_LOW);   /* (reading it never competes with the sound) */ Json f; if (!Json::parse(readFile(path), f)) { bl.err = "THAT FILE COULD NOT BE READ"; bl.state.store(3); return; }
      if (const Json* pack = f.get("audio")) if (pack->t == Json::OBJ) for (auto& kv : pack->o) { const std::string fn = audioDir + kv.first + ".wav"; if (!readFile(fn).empty()) continue;
        AudioBuf* b = fromBase64Pcm16(kv.second.str("b64"), (float)kv.second.num("sr", 48000), (int)kv.second.num("ch", 1)); if (b) { writeWavMono16(fn, *b); delete b; } }
      const Json* data = patchIn(f); if (!data) { bl.err = "THAT IS NOT A TIMBIENT SESSION"; bl.state.store(3); return; }
      bl.dropSounds(); for (auto& id : soundIds(*data)) { std::string err; AudioBuf* b = decodeAudio(audioDir + id + ".wav", 600, err, true); if (b) bl.sounds[id] = {b, peaksOf(*b)}; }   // every sound, ready
      bl.data = *data; bl.state.store(2); }); };
  auto blendStart = [&] {   // (on the screen's thread, once the file is ready)
    Engine& from = *curEng; Engine& to = otherEng(); to.collectGarbage();
    to.setSampleRate(from.sr); to.outLatency = from.outLatency; to.noteLimit.store(from.noteLimit.load()); to.freeze.store(false); to.input.live.store(false);
    to.key.root.store(from.key.root.load()); to.key.scale.store(from.key.scale.load()); to.tempo.bpm.store(from.tempo.bpm.load());   // (a file without them carries on with these)
    blendOldFile = curFile; blendBpm0 = from.tempo.bpm.load(); ui.stashPatch(blendStash);
    handRecording(from, to); to.blendFrom(&from, BLEND_SECS[blendIdx]); curEng = &to; ui.setEngine(to); gEngine.store(&to, std::memory_order_release); midi.setTarget(to);
    if (capture.open) capture.start(to, settings.str("inputDevice"), BUFFERS[sound.bufIdx]);
    blendOldSnap = savedSnap; blendOldNever = neverSaved; blendOldHist.swap(hist); blendOldHpos = hpos; hist.clear(); hpos = -1;   // the new session's undo starts with it
    const std::string bname = bl.path.empty() ? std::string("EMPTY SESSION") : fileName(bl.path);
    readySounds = &bl.sounds; loadData(bl.data, bname); readySounds = nullptr; bl.dropSounds(); curFile = bl.path; neverSaved = bl.path.empty(); bl.data = Json();
    blendBpm1 = to.tempo.bpm.load(); to.tempo.bpm.store(blendBpm0); blendGlide = std::fabs(blendBpm1 - blendBpm0) > 0.01f;
    if (blendIdx != MANUAL) to.blendGo(); ui.blendAt = 0; ui.blendName = bname; blendClearT = -1; blendRest = 0;
    ui.status(blendIdx == MANUAL ? "BLEND BY HAND TO " + bname + ": DRAG THE BAR (OR A MIDI KNOB)" : "BLENDING TO " + bname + " OVER " + blendLabel(blendIdx), 5); };
  ui.onBlendSet = [&](float u) { if (!curEng->blending() || blendClearT >= 0) return; curEng->blendPause(); curEng->blendSet(u); };
  ui.onBlendPause = [&] { if (!curEng->blending() || blendClearT >= 0) return; if (curEng->blendRunning()) { curEng->blendPause(); ui.status("BLEND PAUSED", 1.5f); } else { curEng->blendGo(); ui.status("BLEND GOING ON", 1.5f); } };
  ui.onBlendNow = [&] { if (curEng->blending() && ui.blendAt >= 0 && ui.blendAt < 1) { curEng->blendFinish(3); curEng->blendGo(); ui.status("FINISHING THE BLEND", 2); } };
  ui.onBlendCancel = [&] {   // back the way it came: the session being left fades back in, as it was; the new one fades out (as long as it took to get here, at most 4 s)
    Engine* back = curEng->blending(); if (!back || ui.blendAt < 0 || ui.blendAt >= 1 || !blendStash.held) return;
    Engine& now = *curEng; const float p = std::max(0.02f, now.blendAt.load()); const double rest = std::min(4.0, (double)p * BLEND_SECS[blendIdx]);
    Ui::Stash gone; ui.stashPatch(gone); gone = Ui::Stash();   // (its modules stay in the engine being left, which is cleared when the fade ends)
    ui.unstashPatch(blendStash); handRecording(now, *back);
    back->blendFrom(&now, rest / p, 1 - p); back->blendGo(); curEng = back; gEngine.store(back, std::memory_order_release); now.blendRelease(); midi.setTarget(*back);
    if (capture.open) capture.start(*back, settings.str("inputDevice"), BUFFERS[sound.bufIdx]);
    curFile = blendOldFile; savedSnap = blendOldSnap; neverSaved = blendOldNever; markSaved = false; blendGlide = false; hist.swap(blendOldHist); hpos = blendOldHpos; blendOldHist.clear(); /* its own undo, as it was */ ui.blendName = fileName(blendOldFile); dirty = true; saveT = 0.5f; histDirty = true; histT = 0.1f; ui.status("BACK TO " + (blendOldFile.empty() ? std::string("THE LAST SESSION") : fileName(blendOldFile)), 3); };
  auto blendFrame = [&](float dt) {   // each frame (dt: the time since the last, in seconds): start a blend that's ready, follow one that's going, and tidy up after one that's done
    const int st = bl.state.load(); if (st == 3) { bl.state.store(0); bl.dropSounds(); ui.status(bl.err, 5); } else if (st == 2) { bl.state.store(0); blendStart(); }
    Engine* src = curEng->blending(); if (!src) { ui.blendAt = -1; return; }
    const float p = curEng->blendAt.load();
    if (blendClearT < 0) {
      ui.blendAt = std::max(0.f, p); if (blendGlide) curEng->tempo.bpm.store(blendBpm0 + (blendBpm1 - blendBpm0) * std::max(0.f, p));
      if (curEng->cpuLoad.load() > 0.92f) ui.status("THE TWO SESSIONS TOGETHER ARE A LOT FOR THIS COMPUTER", 2);
      ui.blendPaused = !curEng->blendRunning();
      blendRest = p >= 0.999f && !curEng->blendRunning() ? blendRest + dt : 0;   // by hand at the far end: it finishes once it has rested there 2 s
      if ((p >= 1 && curEng->blendRunning()) || blendRest >= 2) { if (blendGlide) curEng->tempo.bpm.store(blendBpm1); src->clear(); blendClearT = 0.4f; blendStash = Ui::Stash(); ui.blendAt = -1; ui.status("BLENDED: " + ui.blendName, 3); } }
    else if ((blendClearT -= dt) <= 0) { curEng->blendRelease(); blendClearT = -1; } };

  std::function<void(int)> openSessions = [&](int x0) {
    Dropdown d; d.x = x0; d.y = ui.topH + 1;
    d.items = {"NEW EMPTY SESSION", "RESTORE LAST WORK", "OPEN...", "BLEND TO...", "BLEND TO EMPTY", "BLEND LENGTH  " + blendLabel(blendIdx), curFile.empty() ? "SAVE..." : "SAVE  " + fileName(curFile), "SAVE AS..."};
    if (PHONE) { d.items.push_back("SHARE..."); d.items.push_back("COPY TO FILES..."); }   // (out of the app: to Drive, an email and so on, or to a folder)
    if (!PHONE && !store.list.empty()) { d.items.push_back("SAVE THE " + std::to_string(store.list.size()) + " OLD IN-APP SESSIONS AS FILES..."); d.items.push_back("REMOVE THE OLD IN-APP SESSIONS"); }
    d.pick = [&, x0](int i) {
      if (PHONE && i == 8) {   // SHARE: as it is now, under its own name
        const std::string dir = std::string(store.dir) + "share/", nm = (curFile.empty() ? withKeyTag("session", (*curEng).key.root.load(), (*curEng).key.scale.load(), (*curEng).tempo.bpm.load()) : [&] { std::string f = curFile.substr(curFile.find_last_of('/') + 1); const size_t dt = f.rfind('.'); return dt != std::string::npos && dt > 0 ? f.substr(0, dt) : f; }()) + ".tmbnt"; SDL_CreateDirectory(dir.c_str());
        int n = 0; if (char** old = SDL_GlobDirectory(dir.c_str(), nullptr, 0, &n)) { for (int k = 0; k < n; k++) SDL_RemovePath((dir + old[k]).c_str()); SDL_free(old); }   // (the last one shared)
        if (!writeFile(dir + nm, sessionFile(serializePatch(ui))) || phoneStr("shareFile", nm).empty()) ui.status("COULD NOT SHARE IT", 4); return; }
      if (PHONE && i == 9) { const std::string from = store.dir + "copy.tmbnt"; if (!writeFile(from, sessionFile(serializePatch(ui)))) { ui.status("COULD NOT MAKE THE COPY", 4); return; }
        SDL_ShowSaveFileDialog(onRecDialog, pendingAdd(pendingRec, {from, true}), win, nullptr, 0, nullptr); ui.status("GIVE IT A NAME ENDING IN .TMBNT", 5); return; }
      if (i <= 2 && blendBusy(true)) return;   // (a new session can't come in halfway through a blend)
      if (i == 3) { pickSession(true); return; }
      if (i == 4) {   // BLEND TO EMPTY: fade out to nothing but the OUTPUT (and its own undo, as any blend)
        if (blendBusy(true)) return; if (bl.th.joinable()) bl.th.join(); bl.dropSounds(); bl.data = emptyLike(serializePatch(ui)); bl.path.clear(); bl.err.clear(); bl.state.store(2); return; }
      if (i > 4) i--;   // (the rows after BLEND TO EMPTY, as they were before it came)
      if (i == 4) { Dropdown q; q.x = x0; q.y = ui.topH + 1 + 5 * 8; q.title = 0; q.items = {"BLEND LENGTH"}; for (int k = 0; k < 6; k++) q.items.push_back(blendLabel(k)); q.cur = blendIdx + 1;
        q.pick = [&](int j) { if (j < 1) return; blendIdx = j - 1; settings.set("blendLength", Json::number(blendIdx)); saveSettings(); ui.status(blendIdx == MANUAL ? std::string("BLENDS MOVE ONLY BY HAND") : "BLENDS TAKE " + blendLabel(blendIdx), 2); }; ui.openDropdown(q); return; }
      if (i >= 5) i -= 2;
      if (i == 0) { Dropdown q; q.x = x0; q.y = ui.topH + 1; q.items = {"CLEAR EVERYTHING?", "YES, START EMPTY", "NO, KEEP IT"}; q.title = 0; q.danger = 1;
        q.pick = [&](int j) { if (j == 1) { ui.clearPatch(); ui.add("out", PHONE ? 90 : 300, PHONE ? 60 : 30); curFile.clear(); neverSaved = true; markSaved = true; dirty = true; saveT = 0.3f; histDirty = true; histT = 0.1f; ui.status("NEW EMPTY SESSION"); } }; ui.openDropdown(q); return; }
      if (i == 1) { Json prev; if (Json::parse(readFile(store.path("previous.json")), prev) && prev.get("mods")) { loadData(prev, "YOUR LAST WORK"); curFile = prev.str("file"); neverSaved = curFile.empty(); if (prev.num("changed", 1) > 0.5) { markSaved = false; savedSnap.clear(); } } else ui.status("NOTHING TO RESTORE"); return; }
      if (i == 2) { pickSession(false); return; }
      if (i == 3) { if (curFile.empty()) saveAs(); else if (writeFile(curFile, sessionFile(serializePatch(ui)))) { savedNow(); ui.status("SAVED " + fileName(curFile), 4); } else ui.status("COULD NOT SAVE THE FILE", 4); return; }
      if (i == 4) { saveAs(); return; }
      if (i == 5) { SDL_ShowOpenFolderDialog(onFolderDialog, (void*)1, win, nullptr, false); ui.status("PICK A FOLDER FOR THEM", 4); return; }
      if (i == 6) { Dropdown z; z.x = x0; z.y = ui.topH + 1 + (i + 3) * 8; z.items = {"REMOVE THEM FROM THE APP?", "YES (I SAVED THEM AS FILES)", "NO, KEEP THEM"}; z.title = 0; z.danger = 1;
        z.pick = [&](int q2) { if (q2 == 1) { store.list.clear(); store.save(); ui.status("THE OLD IN-APP SESSIONS ARE GONE"); } }; ui.openDropdown(z); }
    };
    ui.openDropdown(d);
  };

  // ---- THEME: background, module and cable colours, remembered between launches ----
  static Canvas canvas;
  Theme theme = themeFrom(settings.get("theme") ? *settings.get("theme") : Json());
  const bool pondReady = false;   // the pond background arrives in a later update
  if (theme.bg == "pond" && !pondReady) theme.bg = "#000000";
  int menus = std::max(0, std::min(2, (int)settings.num("menus", 0)));   // THEME > MENUS: 0 MATCH, 1 BLACK, 2 DARK
  static const char* MENUS[3] = {"MATCH", "BLACK", "DARK"};
  applyTheme(canvas, theme, menus);
  std::vector<Theme> recent;   // RANDOMISE: the last few it made (and the theme from before them), for PREVIOUS; kept between launches
  if (const Json* h = settings.get("themeRecent")) if (h->t == Json::ARR) for (auto& x : h->a) recent.push_back(themeFrom(x));
  auto saveRecent = [&] { Json a = Json::array(); for (auto& x : recent) a.push(themeJson(x)); settings.set("themeRecent", a); };
  auto setTheme = [&](const Theme& t) { theme = t; applyTheme(canvas, theme, menus); settings.set("theme", themeJson(theme)); saveSettings(); };
  int letters = std::max(0, std::min(2, (int)settings.num("letters", 0)));   // 0 fine lowercase, 1 fine capitals, 2 the classic small capitals
  static const char* LETTERS[3] = {"LOWERCASE", "CAPITALS", "CLASSIC"};
  std::function<std::string()> letterReport = [] { return std::string(); };   // what LETTERS is doing on this screen (set once the window is made)
  ui.shadows = settings.num("shadows", 1) > 0.5; ui.borders = settings.num("borders", 0) > 0.5;
  std::function<void(int)> openTheme = [&](int x0) {
    auto nameOf = [](const std::vector<Choice>& list, const std::string& v) { for (auto& c : list) if (v == c.second) return std::string(c.first); return std::string("CUSTOM"); };
    std::string preset = "CUSTOM"; for (auto& p : presets()) if (sameTheme(p.second, theme)) preset = p.first;
    const char* labels[6] = {"PRESET", "BACKGROUND", "MODULES", "AUDIO CABLES", "TRIG CABLES", "MOD CABLES"};
    Dropdown d; d.x = x0; d.y = ui.topH + 1;
    d.items = {std::string("PRESET  ") + preset, "BACKGROUND  " + nameOf(bgChoices(), theme.bg), "MODULES  " + nameOf(modChoices(), theme.mod), "AUDIO CABLES  " + nameOf(cableChoices(), theme.audio),
      "TRIG CABLES  " + nameOf(cableChoices(), theme.trig), "MOD CABLES  " + nameOf(cableChoices(), theme.modc), std::string("LETTERS  ") + LETTERS[letters], std::string("MENUS  ") + MENUS[menus], std::string("SHADOWS  ") + (ui.shadows ? "ON" : "OFF"), std::string("BORDERS  ") + (ui.borders ? "ON" : "OFF"), "RANDOMISE", recent.empty() ? std::string("PREVIOUS  (NONE YET)") : "PREVIOUS  (" + std::to_string(recent.size()) + " KEPT)", "RESET THEME"};
    d.pick = [&, x0, labels](int i) {
      if (i == 6) { Dropdown q; q.x = x0; q.y = ui.topH + 1 + i * 8; q.items = {"LOWERCASE  (FINER LETTERS)", "CAPITALS  (FINER LETTERS)", "CLASSIC  (THE ORIGINAL SMALL CAPITALS)"}; q.cur = letters;
        q.pick = [&](int j) { letters = j; settings.set("letters", Json::number(j)); saveSettings();
          ui.status(letterReport(), 6); }; ui.openDropdown(q); return; }
      if (i == 7) { Dropdown q; q.x = x0; q.y = ui.topH + 1 + i * 8; q.items = {"MATCH  (A SHADE OF THE BACKGROUND)", "BLACK", "DARK  (A DARK SHADE OF THE BACKGROUND)"}; q.cur = menus;
        q.pick = [&](int j) { menus = j; settings.set("menus", Json::number(j)); saveSettings(); applyTheme(canvas, theme, menus); ui.status(std::string("MENUS ") + MENUS[j], 2); }; ui.openDropdown(q); return; }
      if (i == 8) { ui.shadows = !ui.shadows; settings.set("shadows", Json::number(ui.shadows ? 1 : 0)); saveSettings(); ui.status(ui.shadows ? "SHADOWS UNDER THE MODULES" : "NO SHADOWS", 2); openTheme(x0); return; }
      if (i == 9) { ui.borders = !ui.borders; settings.set("borders", Json::number(ui.borders ? 1 : 0)); saveSettings(); ui.status(ui.borders ? "A LINE ROUND EACH MODULE" : "NO BORDERS", 2); openTheme(x0); return; }
      if (i >= 10) i -= 4;   // RANDOMISE, PREVIOUS and RESET come after LETTERS, MENUS, SHADOWS and BORDERS
      if (i == 6) {   // a new theme from one colour, pale or dark (or now and then mixed); the one it replaces is kept (the last 12)
        recent.push_back(theme); if (recent.size() > 12) recent.erase(recent.begin()); saveRecent();
        setTheme(randomTheme([](int n) { return (int)SDL_rand(n); }));
        ui.status("A RANDOM THEME: TAP RANDOMISE FOR ANOTHER, PREVIOUS TO GO BACK", 3); openTheme(x0); return; }   // stays open, to roll again
      if (i == 7) { if (recent.empty()) { ui.status("NO RANDOM THEMES YET", 2); openTheme(x0); return; }
        const Theme t = recent.back(); recent.pop_back(); saveRecent(); setTheme(t); ui.status("THE THEME BEFORE (" + std::to_string(recent.size()) + " MORE KEPT)", 2); openTheme(x0); return; }
      if (i == 8) { setTheme(Theme{}); ui.status("THEME RESET"); return; }
      Dropdown q; q.x = x0; q.y = ui.topH + 1 + (i ? i * 8 : 0); const int SW = 64;
      if (i == 0) { int k = 0; for (auto& p : presets()) { canvas.setColour(SW + k, p.second.mod.c_str()); q.items.push_back(p.first); q.sw.push_back(SW + k); if (sameTheme(p.second, theme)) q.cur = k; k++; }
        q.pick = [&](int j) { setTheme(presets()[j].second); ui.status(std::string("THEME ") + presets()[j].first + "  (TAP AWAY WHEN DONE)"); }; q.stay = true; ui.openDropdown(q); return; }
      const std::vector<Choice>& list = i == 1 ? bgChoices() : i == 2 ? modChoices() : cableChoices();
      std::string Theme::*field = i == 1 ? &Theme::bg : i == 2 ? &Theme::mod : i == 3 ? &Theme::audio : i == 4 ? &Theme::trig : &Theme::modc;
      int k = 0; for (auto& c : list) { if (i == 1 && std::string(c.second) == "pond" && !pondReady) continue; canvas.setColour(SW + k, std::string(c.second) == "pond" ? "#1d4a52" : c.second); q.items.push_back(c.first); q.sw.push_back(SW + k); if (theme.*field == c.second) q.cur = k; k++; }
      const std::string label = labels[i];
      q.pick = [&, field, label, i](int j) { std::vector<Choice> l2; const std::vector<Choice>& list2 = i == 1 ? bgChoices() : i == 2 ? modChoices() : cableChoices();
        for (auto& c : list2) if (!(i == 1 && std::string(c.second) == "pond" && !pondReady)) l2.push_back(c);
        Theme t = theme; t.*field = l2[j].second; setTheme(t); ui.status(label + " " + l2[j].first + "  (TAP AWAY WHEN DONE)"); };
      q.stay = true; ui.openDropdown(q);
    };
    ui.openDropdown(d);
  };

  // ---- SCREEN: how often the picture is redrawn when nothing is being touched (it always runs at full speed while you work) ----
  static const int FPS[3] = {60, 30, 20};
  int fpsIdx = std::max(0, std::min(2, (int)settings.num("fps", 1)));
  ui.displays = std::max(0, std::min(2, (int)settings.num("displays", 0))); ui.cableMotion = settings.num("cableMotion", 1) > 0.5; ui.touchControls = settings.num("touch", 0) > 0.5; bool stageFoldAll = settings.num("stageFold", 0) > 0.5; ui.showDrops = settings.num("showDrops", 0) > 0.5;   // STAGE MODULES: OPEN or FOLDED in the stage window (for every session)
  // MIDI LEARN: values go back to the devices (on unless turned off); the EVERY SESSION mappings live in the settings
  ui.midiFeedback = settings.num("midiFeedback", 1) > 0.5; if (const Json* g = settings.get("midiGlobal")) ui.midiMapsLoad(*g, true, nullptr);
  ui.onMidiSend = [&](const std::string& dev, const unsigned char* b, int n) { return midi.sendTo(dev, b, n); };
  // inputs switched off in SETTINGS > MIDI > DEVICES (kept by name in the settings)
  { std::vector<std::string> off; if (const Json* o = settings.get("midiOff")) if (o->t == Json::ARR) for (auto& e : o->a) if (e.t == Json::STR) off.push_back(e.s); midi.setOff(off); }
  ui.onMidiDevToggle = [&](const std::string& name) { std::vector<std::string> off = midi.offList(); auto it = std::find(off.begin(), off.end(), name); const bool nowOff = it == off.end();
    if (nowOff) off.push_back(name); else off.erase(it); midi.setOff(off); Json a = Json::array(); for (auto& n : off) a.push(Json::string(n)); settings.set("midiOff", a); saveSettings();
    std::string up = name; for (auto& ch : up) ch = (char)std::toupper((unsigned char)ch); ui.status("MIDI: " + up + (nowOff ? " SWITCHED OFF" : " SWITCHED ON"), 2); };
  // NOTEPAD: the app's own note, kept with the settings (saved a moment after it changes, and on quitting)
  if (const Json* np = settings.get("notepad")) if (UiMod* p = ui.padMod()) {
    p->text = np->str("text"); p->noteW = std::max(60, (int)np->num("w", 150)); p->noteH = std::max(16, (int)np->num("h", 110));
    ui.padX = (int)np->num("x", Ui::PAD_UNSET); ui.padY = (int)np->num("y", Ui::PAD_UNSET); ui.padOpen = np->num("open", 0) > 0.5; p->fold = np->num("fold", 0) > 0.5; }
  float padSaveT = -1;
  auto savePad = [&] { if (!ui.pad) return; Json j = Json::object(); j.set("text", Json::string(ui.pad->text)); j.set("w", Json::number(ui.pad->noteW)); j.set("h", Json::number(ui.pad->noteH));
    j.set("x", Json::number(ui.padX)); j.set("y", Json::number(ui.padY)); j.set("open", Json::number(ui.padOpen ? 1 : 0)); j.set("fold", Json::number(ui.pad->fold ? 1 : 0)); settings.set("notepad", j); saveSettings(); };
  ui.onGlobalMaps = [&] { settings.set("midiGlobal", ui.midiMapsJson(true)); settings.set("midiFeedback", Json::number(ui.midiFeedback ? 1 : 0)); saveSettings(); };
  ui.helpOn = settings.num("help", 1) > 0.5;   // HELP starts on; switched off, it stays off
  ui.onHelpToggle = [&](bool on) { settings.set("help", Json::number(on ? 1 : 0)); saveSettings(); };
  // MENU SIZE: how big the top bar, menus and panels are drawn, whatever the patch's zoom (a percentage of the screen's natural size)
  static const std::vector<int> MENU_SIZES = {30, 40, 50, 60, 70, 75, 80, 90, 100, 125, 150, 175, 200};
  // (never set: the size the menus had before ZOOM became the patch's alone, at the zoom you'd chosen, so nothing jumps)
  int menuSize = 100; { const int v = (int)settings.num("menuSize", std::lround(100 * std::pow(2.f, std::max(-18, std::min(18, (int)settings.num("zoom", 0))) / 9.f)));
    int best = 1 << 30; for (int m : MENU_SIZES) if (std::abs(m - v) < best) { best = std::abs(m - v); menuSize = m; } }
  // ---- a phone: what keeps it playing behind other apps (shown once to begin with, then in SETTINGS) ----
  std::function<void()> openKeep = [&] {
    Dropdown d; d.x = 4; d.y = ui.topH + 1; d.title = 0; d.stay = true; d.items = {"TO KEEP PLAYING BEHIND OTHER APPS", "", "", "DONE"};
    auto fill = [](Dropdown& z) { static Uint64 at = 0; static int st = 0; const Uint64 t = SDL_GetTicks(); if (!at || t > at + 1000) { at = t; st = phoneAsk("keepStatus"); }
      z.items[1] = st & 1 ? "NOTIFICATIONS  ALLOWED" : "NOTIFICATIONS  OFF: TAP TO ALLOW THEM"; z.items[2] = st & 2 ? "BATTERY  UNRESTRICTED" : "BATTERY  TAP, THEN CHOOSE UNRESTRICTED"; };
    d.items[2] = std::string(44, ' '); fill(d); if (d.items[2].size() < 44) d.items[2].resize(40, ' '); d.live = fill;
    d.pick = [&](int i) { if (i == 3) { ui.closeMenus(); return; } if ((i == 1 || i == 2) && !phoneAsk("openKeep", i)) ui.status("COULDN'T OPEN THE PHONE'S SETTINGS", 4); }; ui.openDropdown(d); };
  // ---- SETTINGS menu: key, scale, shared tempo, audio buffer, theme ----
  std::function<void(int)> openSettings = [&](int x0) {
    Dropdown d; d.x = x0; d.y = ui.topH + 1;
    const std::string bpm = "BPM  " + bpmText((*curEng).tempo.bpm.load());
    char buf[64]; std::snprintf(buf, 64, "AUDIO BUFFER  %d (%.0f MS)", BUFFERS[sound.bufIdx], BUFFERS[sound.bufIdx] * 3 * 1000.0 / (*curEng).sr);
    if (PHONE) std::snprintf(buf, 64, "AUDIO BUFFER  %s", sound.bufIdx <= 1 ? "SHORT" : "LONG");   // (Android picks the sizes: all there is to choose is which kind)
    const std::vector<std::string> lab = {std::string("KEY  ") + KEY_NAMES[(*curEng).key.root.load()], std::string("SCALE  ") + scales()[(*curEng).key.scale.load()].name, bpm, buf, "OUTPUT  " + (sound.want.empty() ? std::string("SYSTEM DEFAULT") : sound.want), "INPUT  " + (settings.str("inputDevice").empty() ? std::string("SYSTEM DEFAULT") : settings.str("inputDevice")), std::string("QUALITY  ") + (rateIdx == 0 ? "AUTO " : "") + std::to_string((int)std::lround((*curEng).sr / 100) / 10) + "." + std::to_string((int)std::lround((*curEng).sr / 100) % 10) + "K", "SCREEN  " + std::to_string(FPS[fpsIdx]) + " FPS", std::string("CABLE MOTION  ") + (ui.cableMotion ? "ON" : "OFF"), "THEME", "ABOUT AND CREDITS", "MIDI", "SEND FEEDBACK", "DROPOUT LOG" + (dropLog.empty() ? std::string("  (NONE YET)") : "  (" + std::to_string(dropLog.size()) + ")"), std::string("TOUCH CONTROLS  ") + (ui.touchControls ? "ON" : "OFF"), std::string("STAGE MODULES  ") + (stageFoldAll ? "FOLDED" : "OPEN"), std::string("SHOW DROPOUTS  ") + (ui.showDrops ? "ON" : "OFF"), "MENU SIZE  " + std::to_string(menuSize) + "%", std::string("DISPLAYS  ") + (ui.displays == 0 ? "ALL" : ui.displays == 1 ? "NO VOICES" : "NONE")};
    // in groups: a dim heading, then its settings (act: which setting each row is; -1 a heading)
    static const std::vector<std::pair<const char*, std::vector<int>>> GROUPS = {{"MUSIC", {0, 1, 2}}, {"SOUND AND MIDI", {4, 5, 3, 6, 11}},
      {"SCREEN", {17, 9, 18, 7, 8, 14, 15}}, {"HELP", {16, 13, 12, 10}}};
    std::vector<int> act; for (auto& g : GROUPS) { d.heads.push_back((int)d.items.size()); d.items.push_back(g.first); act.push_back(-1); for (int k : g.second) { d.items.push_back("  " + lab[k]); act.push_back(k); } }
    if (PHONE) { d.heads.push_back((int)d.items.size()); d.items.push_back("PHONE"); act.push_back(-1); d.items.push_back("  PLAYING BEHIND OTHER APPS"); act.push_back(99); }
    d.title = -1;
    d.pick = [&, x0, act](int row) {
      const int i = row >= 0 && row < (int)act.size() ? act[row] : -1; if (i < 0) return;
      if (i == 99) { openKeep(); return; }
      Dropdown q; q.x = x0; q.y = ui.topH + 1;
      if (i == 0) { for (int k = 0; k < 12; k++) q.items.push_back(std::string("KEY ") + KEY_NAMES[k]); q.cur = (*curEng).key.root.load();
        q.pick = [&](int j) { (*curEng).key.root.store(j); ui.status(std::string("KEY ") + KEY_NAMES[j]); dirty = true; saveT = 0.5f; }; }
      else if (i == 1) { for (auto& s : scales()) q.items.push_back(s.name); q.cur = (*curEng).key.scale.load();
        q.pick = [&](int j) { (*curEng).key.scale.store(j); ui.status(std::string("SCALE ") + scales()[j].name); dirty = true; saveT = 0.5f; }; }
      else if (i == 2) { ui.openTempo(x0, ui.topH + 1 + row * 8); return; }
      else if ((i == 3 || i == 4 || i == 6) && blendBusy(true)) return;   // (the sound restarting, or a new rate, halfway through a blend)
      else if (i == 3 && PHONE) { q.items = {"LONG: STEADY, FOR LISTENING", "SHORT: QUICK, FOR PLAYING KEYS"}; q.cur = sound.bufIdx <= 1 ? 1 : 0;
        q.pick = [&](int j) { const int b = j == 1 ? 1 : 3; if (b == sound.bufIdx) return; sound.stop(); sound.bufIdx = b; settings.set("buffer", Json::number(b)); saveSettings();
          ui.status(sound.start(*curEng, (unsigned)(*curEng).sr) ? (b == 1 ? "AUDIO BUFFER: SHORT" : "AUDIO BUFFER: LONG") : "COULD NOT RESTART THE SOUND DEVICE", 4); }; }
      else if (i == 3) { for (int k = 0; k < 5; k++) { char b[48]; std::snprintf(b, 48, "%d  (%.0f MS)%s", BUFFERS[k], BUFFERS[k] * 3 * 1000.0 / (*curEng).sr, k == 2 ? "  DEFAULT" : ""); q.items.push_back(b); } q.cur = sound.bufIdx;
        q.pick = [&](int j) { if (j == sound.bufIdx) return; sound.stop(); sound.bufIdx = j; settings.set("buffer", Json::number(j)); saveSettings();
          if (!sound.start(*curEng, (unsigned)(*curEng).sr)) ui.status("COULD NOT RESTART THE SOUND DEVICE", 6); else ui.status("AUDIO BUFFER " + std::to_string(BUFFERS[j]));
          if (capture.open) capture.start(*curEng, settings.str("inputDevice"), BUFFERS[j]); }; }
      else if (i == 4 || i == 5) {   // OUTPUT / INPUT: which device (by name; SYSTEM DEFAULT follows the computer's own choice)
        const bool cap = i == 5; const auto devs = listDevices(cap); const std::string cur = cap ? settings.str("inputDevice") : sound.want;
        q.items.push_back("SYSTEM DEFAULT"); q.cur = 0; for (size_t k = 0; k < devs.size(); k++) { q.items.push_back(devs[k].first); if (devs[k].first == cur) q.cur = (int)k + 1; }
        if (devs.empty()) q.items.push_back(cap ? "(NO INPUTS FOUND)" : "(NO OUTPUTS FOUND)");
        q.pick = [&, cap, devs](int j) { if (j > (int)devs.size()) return; const std::string nm = j == 0 ? std::string() : devs[j - 1].first;
          if (cap) { settings.set("inputDevice", Json::string(nm)); saveSettings(); if (capture.open) { if (!capture.start(*curEng, nm, BUFFERS[sound.bufIdx])) ui.status("COULD NOT OPEN THAT INPUT", 5); } ui.status("INPUT: " + (nm.empty() ? std::string("SYSTEM DEFAULT") : nm), 3); return; }
          sound.stop(); sound.want = nm; settings.set("outputDevice", Json::string(nm)); saveSettings();
          if (!sound.start(*curEng, (unsigned)(*curEng).sr) && !sound.start(*curEng, RATES[rateIdx])) { sound.want.clear(); sound.start(*curEng, RATES[rateIdx]); ui.status("COULD NOT OPEN THAT OUTPUT: BACK TO THE SYSTEM'S", 5); }
          else ui.status("OUTPUT: " + sound.name, 3);
          if (capture.open) capture.start(*curEng, settings.str("inputDevice"), BUFFERS[sound.bufIdx]); }; }
      else if (i == 6) { q.items = {"AUTO  (YOUR SOUND OUTPUT'S OWN RATE)", "48K", "44.1K", "32K  LIGHTER", "24K  LIGHTEST, LESS TREBLE"};
        if (NRATES > 5) { q.items.push_back("96K  HEAVIER: ABOUT TWICE THE WORK"); q.items.push_back("88.2K  HEAVIER"); } q.cur = rateIdx;
        q.pick = [&](int j) { if (j == rateIdx) return;
          if (rec.on()) { rec.stop(*curEng); if (Module* o = outMod()) o->disp[1].store(0); }   // a recording can't change rate halfway
          const std::string snap = serializePatch(ui).dump(); const int vx = ui.viewX, vy = ui.viewY;
          sound.stop(); rateIdx = j; settings.set("rate", Json::number(j)); saveSettings();
          if (!sound.start(*curEng, RATES[j])) { rateIdx = 0; sound.start(*curEng, 0); ui.status("THAT RATE ISN'T AVAILABLE: BACK TO AUTO", 5); }
          if (capture.open) capture.start(*curEng, settings.str("inputDevice"), BUFFERS[sound.bufIdx]);   // the input at the new rate too
          Json js; if (Json::parse(snap, js)) { restoring = true; loadPatch(ui, js); for (auto& up : ui.mods) restoreSound(up.get()); restoring = false; }   // rebuilt at the new rate
          ui.viewX = vx; ui.viewY = vy; char b[64]; std::snprintf(b, 64, "QUALITY %.1fK SAMPLES A SECOND", (*curEng).sr / 1000); ui.status(b, 4); }; }
      else if (i == 7) { q.items = {"60 FPS  SMOOTHEST", "30 FPS  LIGHTER", "20 FPS  LIGHTEST"}; q.cur = fpsIdx;   // dragging and patching always run at full speed
        q.pick = [&](int j) { fpsIdx = j; settings.set("fps", Json::number(j)); saveSettings(); ui.status("SCREEN " + std::to_string(FPS[j]) + " FPS WHEN IDLE, FULL SPEED WHILE YOU WORK", 4); }; }
      else if (i == 8) { ui.cableMotion = !ui.cableMotion; settings.set("cableMotion", Json::number(ui.cableMotion ? 1 : 0)); saveSettings();
        ui.status(ui.cableMotion ? "CABLE MOTION ON: PULSES AND FLOW ALONG THE CABLES" : "CABLE MOTION OFF: A LITTLE LIGHTER ON OLDER COMPUTERS", 4); openSettings(x0); return; }
      else if (i == 18) { q.items = {"ALL", "NO VOICES", "NONE  (KEEPS THE ONES YOU TAP, SUCH AS THE TRACKER'S STEPS)"}; q.cur = ui.displays;   // DISPLAYS: the pictures at the top of modules
        q.pick = [&](int j) { ui.displays = j; settings.set("displays", Json::number(j)); saveSettings(); ui.status(j == 0 ? "DISPLAYS: ON EVERY MODULE" : j == 1 ? "DISPLAYS: HIDDEN ON THE VOICES, SO THEY'RE SHORTER" : "DISPLAYS: HIDDEN, BUT FOR THOSE YOU TAP OR DRAG", 4); }; }
      else if (i == 9) { openTheme(x0); return; }
      else if (i == 14) { ui.touchControls = !ui.touchControls; ui.stickyShift = 0; settings.set("touch", Json::number(ui.touchControls ? 1 : 0)); saveSettings();   // TOUCH CONTROLS: for a pen or finger, no keyboard
        ui.status(ui.touchControls ? "TOUCH CONTROLS ON: SHIFT IN THE TOP BAR, AND STEP BUTTONS ON THE TRACKER" : "TOUCH CONTROLS OFF", 4); openSettings(x0); return; }
      else if (i == 16) { ui.showDrops = !ui.showDrops; settings.set("showDrops", Json::number(ui.showDrops ? 1 : 0)); saveSettings();
        ui.status(ui.showDrops ? "DROPOUTS SHOWN IN THE TOP BAR (A TAP THERE CLEARS THE COUNT)" : "DROPOUTS NOT SHOWN (STILL LOGGED: SETTINGS > DROPOUT LOG)", 4); openSettings(x0); return; }
      else if (i == 17) {   // MENU SIZE: the top bar, menus and panels (ZOOM changes only the patch)
        for (int v : MENU_SIZES) q.items.push_back(std::to_string(v) + "%"); q.cur = -1; for (size_t k = 0; k < MENU_SIZES.size(); k++) if (MENU_SIZES[k] == menuSize) q.cur = (int)k;
        q.pick = [&](int j) { menuSize = MENU_SIZES[j]; settings.set("menuSize", Json::number(menuSize)); saveSettings(); ui.status("MENU SIZE " + std::to_string(menuSize) + "%", 2); }; }
      else if (i == 15) { stageFoldAll = !stageFoldAll; settings.set("stageFold", Json::number(stageFoldAll ? 1 : 0)); saveSettings();
        ui.status(stageFoldAll ? "STAGE MODULES FOLDED: THE STAGE WINDOW SHOWS EVERY MODULE FOLDED SHUT (YOUR SCREEN AS IT IS)" : "STAGE MODULES OPEN: THE STAGE WINDOW SHOWS THE MODULES AS ON YOUR SCREEN", 5); openSettings(x0); return; }
      else if (i == 11) { ui.openMidiMenu(x0, ui.topH + 1); return; }   // MIDI: DEVICES, MONITOR, MIDI MAP
      else if (i == 13) {   // DROPOUT LOG: the last few, newest first, with which kind and when (tap one: nothing; CLEAR empties it)
        q.title = 0; q.items = {dropLog.empty() ? "NO DROPOUTS SINCE THE APP STARTED" : "DROPOUTS, NEWEST FIRST"}; for (auto it = dropLog.rbegin(); it != dropLog.rend(); ++it) q.items.push_back(*it);
        if (!dropLog.empty()) q.items.push_back("CLEAR THE LOG"); const int nl = (int)dropLog.size();
        q.pick = [&, nl](int j) { if (j == nl + 1) { dropLog.clear(); ui.dropouts = 0; ui.status("DROPOUT LOG CLEARED", 1.5f);
          if (const Dropdown* l = ui.openList()) { Dropdown e2 = *l; e2.items = {"NO DROPOUTS SINCE THE APP STARTED"}; e2.cur = -1; e2.pick = [](int) {}; ui.openDropdown(e2); } } }; }
      else if (i == 12) {   // SEND FEEDBACK: the form on the website, with this copy's version and set-up filled in (nothing personal)
        auto enc = [](const std::string& v) { std::string o; char b[4]; for (unsigned char ch : v) { if (std::isalnum(ch) || ch == '.' || ch == '-' || ch == '_') o += (char)ch; else { std::snprintf(b, sizeof b, "%%%02X", ch); o += b; } } return o; };
        int midiIns = 0; for (auto& md : ui.midiDevs) if (md.input && md.open) midiIns++;
        const std::string os = std::string(SDL_GetPlatform()) + (sizeof(void*) == 4 ? " 32-bit" : " 64-bit");
        const std::string url = "https://teamoth.github.io/timbient-modules/#feedback?v=" + enc(VERSION_SHOWN) + "&os=" + enc(os) + "&audio=" + enc(sound.name) + "&buf=" + std::to_string(BUFFERS[sound.bufIdx])
          + "&rate=" + std::to_string((int)std::lround((*curEng).sr)) + "&midi=" + std::to_string(midiIns);
        SDL_OpenURL(url.c_str()); ui.status("OPENING THE FEEDBACK FORM IN YOUR BROWSER", 3); return; }
      else if (i == 10) { q.items = {std::string("TIMBIENT MODULES ") + VERSION_SHOWN, "DESIGNED BY TIM MEDLICOTT,", "  BUILT WITH CLAUDE, ANTHROPIC'S AI", "BUILT ON THESE OPEN-SOURCE PROJECTS,", "  EACH USED AS ITS LICENCE ALLOWS:",
          "MI VOICES: MUTABLE INSTRUMENTS' PLAITS,", "RINGS (PLUCK, RESONATOR): MUTABLE INSTRUMENTS' RINGS,", "  BY EMILIE GILLET (MIT LICENCE)", "  NOT MADE BY OR AFFILIATED WITH MUTABLE INSTRUMENTS",
          "E-PIANO: MEASURED FROM A PIANO IN THE VERSILIAN", "  COMMUNITY SAMPLE LIBRARY (PUBLIC DOMAIN)", "SDL 3: WINDOW AND DRAWING", "  BY SAM LANTINGA (ZLIB LICENCE)", "MINIAUDIO: SOUND IN AND OUT", "  BY DAVID REID (PUBLIC DOMAIN / MIT-0)",
          "RTMIDI: MIDI DEVICES", "  BY GARY P. SCAVONE (MIT LICENCE)", "EVERYTHING ELSE WAS WRITTEN FOR TIMBIENT MODULES",
          "THE FULL NOTICES ARE IN CREDITS.MD,", "  WHICH COMES WITH THE APP", "WEB PLAYER (PLAYS SAVED SESSIONS):", "  TEAMOTH.GITHUB.IO/TIMBIENT-MODULES"}; q.title = 0; q.pick = [](int) {}; }
      else return;
      q.stay = true; ui.openDropdown(q);   // stays open (try another; tap away when done), as the theme picker does
    };
    ui.openDropdown(d);
  };
  if (const Json* k = settings.get("knobs")) if (k->t == Json::OBJ) { auto& K = ui.knobSet; K.dev = k->str("dev"); K.ch = (int)k->num("ch", -1); K.cc = (int)k->num("cc", -1); K.mode = (int)k->num("mode", 0); K.pk = (int)k->num("pk", 0); K.pn = (int)k->num("pn", -1); }
  if (const Json* f = settings.get("folds")) if (f->t == Json::OBJ) for (auto& kv : f->o) if (kv.second.t == Json::ARR) for (auto& n : kv.second.a) if (n.t == Json::STR) ui.lastFolds[kv.first].insert(n.s);
  ui.bar.push_back({"SESSIONS", openSessions});
  ui.bar.push_back({"SETTINGS", openSettings});
  ui.bar.push_back({"UNDO", [&](int) { restoreStep(hpos - 1); }});
  ui.bar.push_back({"REDO", [&](int) { restoreStep(hpos + 1); }});

  // ---- the window ----
  // as big as 1280 x 800, but never bigger than the screen it opens on (a 1024 x 600 netbook, say): on a small screen it opens maximised
  int winW = 1280, winH = 800; bool small = false;
  { SDL_Rect ub; const SDL_DisplayID dsp = SDL_GetPrimaryDisplay();
    if (dsp && SDL_GetDisplayUsableBounds(dsp, &ub) && ub.w > 0 && ub.h > 0) {
      small = ub.w < 1340 || ub.h < 860;
      winW = std::min(winW, std::max(480, ub.w - 40)); winH = std::min(winH, std::max(320, ub.h - 60)); } }
  win = SDL_CreateWindow("Timbient Modules", winW, winH, SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY | (small ? SDL_WINDOW_MAXIMIZED : 0));
  SDL_SetWindowMinimumSize(win, 480, 320);
  SDL_Renderer* ren = SDL_CreateRenderer(win, nullptr);
  SDL_SetRenderVSync(ren, 1);
  SDL_Texture* tex = nullptr; int texW = 0, texH = 0; SDL_Texture* ptex = nullptr; int ptexW = 0, ptexH = 0; static Canvas pcv;   // (pcv, ptex: the patch's own)
  float scale = 3, pscale = 3;   // the menus' scale and the patch's
  // FINER LETTERS: a texture of the 5 x 7 letters, drawn over the scaled canvas, tinted, at two thirds of an art pixel
  int atlasW = 0, atlasH = 0; SDL_Texture* atlas = nullptr; static std::string atlasErr;
  { const std::vector<uint32_t> a = Canvas::fontAtlas(atlasW, atlasH); atlas = SDL_CreateTexture(ren, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_STATIC, atlasW, atlasH);
    if (atlas && (!SDL_UpdateTexture(atlas, nullptr, a.data(), atlasW * 4) || !SDL_SetTextureBlendMode(atlas, SDL_BLENDMODE_BLEND))) { SDL_DestroyTexture(atlas); atlas = nullptr; }
    if (atlas) SDL_SetTextureScaleMode(atlas, SDL_SCALEMODE_NEAREST); else atlasErr = SDL_GetError(); }   // without it, the letters go dot by dot
  std::vector<Canvas::Quad> quads; std::vector<SDL_Vertex> verts; std::vector<int> vidx;
  // the letters, drawn over a canvas scaled by sc (each window has its own letter texture: atl)
  std::vector<Canvas::Quad> quads2;
  auto drawLetters = [&](SDL_Renderer* r, SDL_Texture*& atl, Canvas& cv, float sc, bool mainWin, const Canvas* also = nullptr) {   // also: a second set of letters (the stage window's, mid-blend)
    cv.fineQuads(sc, quads, !atl); if (also) { also->fineQuads(sc, quads2, !atl); quads.insert(quads.end(), quads2.begin(), quads2.end()); } verts.clear(); vidx.clear();
    const float iu = 1.f / atlasW, iv = 1.f / atlasH; const int fc = FONT57_N, su = (fc % Canvas::ATLAS_COLS) * Canvas::CELL_W, sv = (fc / Canvas::ATLAS_COLS) * Canvas::CELL_H;
    for (auto& q : quads) { const SDL_FColor col{(q.rgba & 255) / 255.f, ((q.rgba >> 8) & 255) / 255.f, ((q.rgba >> 16) & 255) / 255.f, 1.f};
      float u0, v0, u1, v1; if (q.u >= 0) { u0 = q.u * iu; v0 = q.v * iv; u1 = (q.u + 5) * iu; v1 = (q.v + 9) * iv; } else { u0 = (su + 1) * iu; v0 = (sv + 1) * iv; u1 = (su + 2) * iu; v1 = (sv + 2) * iv; }
      const int b = (int)verts.size(); const float x0 = (float)q.x, y0 = (float)q.y, x1 = (float)(q.x + q.w), y1 = (float)(q.y + q.h);
      verts.push_back({{x0, y0}, col, {u0, v0}}); verts.push_back({{x1, y0}, col, {u1, v0}}); verts.push_back({{x1, y1}, col, {u1, v1}}); verts.push_back({{x0, y1}, col, {u0, v1}});
      for (int k : {0, 1, 2, 0, 2, 3}) vidx.push_back(b + k); }
    if (!verts.empty() && !SDL_RenderGeometry(r, atl, verts.data(), (int)verts.size(), vidx.data(), (int)vidx.size()) && atl) { SDL_DestroyTexture(atl); atl = nullptr; if (mainWin) atlasErr = SDL_GetError(); } };   // it failed: dot by dot from now on
  // ---- the STAGE WINDOW: what the patch looked like before the top bar and menus went on (onPatchDrawn), over the STAGE module's video ----
  SDL_Window* stWin = nullptr; SDL_Renderer* stRen = nullptr; SDL_Texture *stTex = nullptr, *stAtlas = nullptr; int stTexW = 0, stTexH = 0; bool stFull = false;
  Canvas stCv, oldCv, oldTxt, foldCv; std::vector<uint8_t> snapBuf, bgNew, bgOld, pasted; std::vector<uint32_t> snapStamp; std::vector<Canvas::TextRun> snapRuns; int snapW = 0, snapH = 0; std::vector<Ui::Rect> snapPrev, oldPrev;
  ui.onPatchDrawn = [&](Canvas& c) { if (!stWin) return; snapBuf = c.buf; snapStamp = c.stamp; snapRuns = c.runs; snapW = c.W; snapH = c.H; snapPrev = ui.stagePrevAt; };
  auto stageClose = [&] { if (stTex) SDL_DestroyTexture(stTex); if (stAtlas) SDL_DestroyTexture(stAtlas); if (stRen) SDL_DestroyRenderer(stRen); if (stWin) SDL_DestroyWindow(stWin);
    stTex = stAtlas = nullptr; stRen = nullptr; stWin = nullptr; stTexW = stTexH = 0; stFull = false; snapW = snapH = 0; };
  auto stageOpen = [&] {
    stWin = SDL_CreateWindow("Timbient Modules Stage", 960, 540, SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY);
    if (stWin) stRen = SDL_CreateRenderer(stWin, nullptr);
    if (!stWin || !stRen) { stageClose(); stageWant = false; ui.status("COULD NOT OPEN THE STAGE WINDOW", 4); return; }
    SDL_SetRenderVSync(stRen, 0);   // (the main window waits for the screen; this one doesn't wait as well)
    { const std::vector<uint32_t> a = Canvas::fontAtlas(atlasW, atlasH); stAtlas = SDL_CreateTexture(stRen, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_STATIC, atlasW, atlasH);
      if (stAtlas && (!SDL_UpdateTexture(stAtlas, nullptr, a.data(), atlasW * 4) || !SDL_SetTextureBlendMode(stAtlas, SDL_BLENDMODE_BLEND))) { SDL_DestroyTexture(stAtlas); stAtlas = nullptr; }
      if (stAtlas) SDL_SetTextureScaleMode(stAtlas, SDL_SCALEMODE_NEAREST); }
    // a second screen (a projector): it opens there, full screen
    int nd = 0; SDL_DisplayID* ds = SDL_GetDisplays(&nd); const SDL_DisplayID mine = SDL_GetDisplayForWindow(win);
    if (ds) { for (int i = 0; i < nd; i++) if (ds[i] != mine) { SDL_Rect r; if (SDL_GetDisplayBounds(ds[i], &r)) { SDL_SetWindowPosition(stWin, r.x + 40, r.y + 40); SDL_SetWindowFullscreen(stWin, true); stFull = true; } break; } SDL_free(ds); } };
  // its videos: each clip plays on a thread of its own while a STAGE module (this session's, or the last one's while blending) wants it
  struct VSlot { std::unique_ptr<VideoPlayer> vp; VideoFrame fr; bool used = false; };
  std::map<std::string, VSlot> vids; std::vector<std::string> clips; float clipsT = 0; std::map<const Module*, float> nextSeen;   // (each STAGE's count of NEXTs, as last seen)
  auto rand01 = [] { static uint32_t r = (uint32_t)SDL_GetTicksNS() | 1u; r ^= r << 13; r ^= r >> 17; r ^= r << 5; return (r >> 8) / 16777216.f; };
  struct StageSrc { const VideoFrame* fr = nullptr; const VideoFrame* frB = nullptr; int px = 3, pxB = 3; float fade = 0; StageLook look; StageFx fx; bool folded = false; std::string name, note; };
  struct StageRun { int id = -1; float wander = 0, turn = 0, flowT = 0; unsigned seed = 1, lastSeq = 0; const VideoFrame* lastFr = nullptr; std::vector<float> small; HitWatch hit; float sinceFrame = 0, nextAt = 0; };   // each STAGE's own goings-on: where DRIFT and SPIN have got to, and what BRIGHT and MOVEMENT last saw
  std::map<const Module*, StageRun> stageRuns; StageTrail trNew, trOld, trPrev, trNewB, trOldB, trPrevB, trLens, trLensB, trLensO, trLensOB;
  // the picture: VIDEO, and VIDEO B (each at its own PIXEL SIZE, each with its own effects' memory) dissolved into it by MIX
  std::vector<uint8_t> layerB;
  auto stagePicture = [&](const StageSrc& s, int pxA, int pxB, float fade, StageTrail* ta, StageTrail* tb, uint32_t* pal, int slot, uint8_t* out, int W, int H) {
    StageFx fx = s.fx; fx.b = nullptr; const float mx = s.frB ? fx.mix : 0.f;
    if (!s.fr && mx > 0) { stageBackground(s.frB, pxB, fade, s.look, fx, tb, pal, slot, out, W, H); return; }
    stageBackground(s.fr, pxA, fade, s.look, fx, ta, pal, slot, out, W, H);
    if (mx > 0.001f) { layerB.resize((size_t)W * H); stageBackground(s.frB, pxB, fade, s.look, fx, tb, pal, slot, layerB.data(), W, H); stageDissolve(out, layerB.data(), mx, out, W, H); } };
  std::map<const Module*, PixelSource> pixSrc;   // SOURCE PIXELS: each STAGE's own made-up picture
  struct CamState { SDL_Camera* c = nullptr; VideoFrame fr; bool wanted = false, inited = false; float idle = 0, retry = 0; std::string note; } cam;   // SOURCE CAMERA: opened while a STAGE wants it
  auto stageSrc0 = [&](UiMod* u, float fdt) { StageSrc s; Module* m = u->m; const ModuleDef* d = m->def;
    auto E = [&](const char* k) { const int i = d->paramIndex(k); return i < 0 ? 0.f : !d->params[(size_t)i].opts.empty() ? m->p[i].load(std::memory_order_relaxed) : m->eff[i].load(std::memory_order_relaxed); };   /* (a choice: as set; the rest as modulated) */
    s.px = std::max(1, std::min(12, (int)std::lround(E("pix")))); s.pxB = std::max(1, std::min(12, (int)std::lround(E("pixb")))); s.fade = clampf(E("fade"), 0, 1);
    s.look.mode = std::max(0, std::min(2, (int)std::lround(E("colour")))); s.look.hue = E("hue"); s.look.sat = clampf(E("sat"), 0, 2); s.look.bright = clampf(E("bright"), -1, 1); s.look.contrast = clampf(E("contrast"), 0, 2);
    { StageRun& R0 = stageRuns[m]; if (R0.id != m->id) { R0 = StageRun(); R0.id = m->id; } StageRun& R = R0; StageFx& fx = s.fx; fx.dt = fdt; fx.seed = ++R.seed;   /* (a new STAGE: from the start) */
      fx.mix = clampf(E("mix"), 0, 1);
    }
    const int source = std::max(0, std::min(2, (int)std::lround(E("source"))));
    if (source > 0) {   // CAMERA or PIXELS: no clips
      bool nx = false; { const float c = m->disp[0].load(); auto it = nextSeen.find(m); if (it == nextSeen.end()) nextSeen[m] = c; else if (it->second != c) { it->second = c; nx = true; } }
      if (source == 2) { PixelSource& P = pixSrc[m]; P.step(fdt, nx ? 1 : 0); s.fr = &P.fr; s.name = "PIXELS"; return s; }
      cam.wanted = true; s.name = "CAMERA"; if (!cam.note.empty()) s.note = cam.note; else if (cam.fr.w > 0) s.fr = &cam.fr; else s.note = "WAITING FOR THE CAMERA"; return s; }
    const int n = (int)clips.size(); if (!n) { s.note = "NO VIDEOS YET. VIDEO FOLDER OPENS THE FOLDER FOR .MPG CLIPS"; return s; }
    const int ci = d->paramIndex("clip"); const int c0 = (int)std::lround(m->p[ci].load()); if (c0 > n) m->p[ci].store((float)((c0 - 1) % n + 1));   // past the last: round to the first
    bool gotNext = false; { const float nx = m->disp[0].load(); auto it = nextSeen.find(m); if (it == nextSeen.end()) nextSeen[m] = nx; else if (it->second != nx) { it->second = nx; gotNext = true; } }
    if (gotNext && E("nextdoes") > 1.5f && n > 1) {   // ON NEXT: RANDOM: any other clip, by chance
      const int cur = ((int)std::lround(m->p[ci].load()) - 1 + n) % n; int r = (int)(rand01() * (n - 1)); if (r >= n - 1) r = n - 2; if (r >= cur) r++; m->p[ci].store((float)(r + 1)); }
    const int c = (((int)std::lround(E("clip")) - 1) % n + n) % n; const std::string path = videoDir + clips[(size_t)c];
    const bool rnd = E("startat") > 0.5f;
    VSlot& v = vids[path]; if (!v.vp) v.vp.reset(new VideoPlayer(path, rnd ? rand01() : -1.f)); v.used = true; v.vp->speed.store(clampf(E("speed"), 0, 2)); v.vp->dir.store(E("dir") >= 0.5f ? -1 : 1); v.vp->bounce.store(E("ends") > 0.5f);
    if (gotNext && rnd) v.vp->jump(rand01());   // a NEXT: somewhere new in it, if asked
    v.vp->latest(v.fr);
    s.name = clips[(size_t)c].substr(0, clips[(size_t)c].find_last_of('.')); for (auto& ch : s.name) ch = (char)std::toupper((unsigned char)ch);
    if (v.vp->failed()) { s.note = "COULD NOT PLAY " + s.name + ". IS IT AN MPEG-1 .MPG? (THE CONVERT SCRIPT MAKES THEM)"; return s; }
    if (v.fr.w > 0 && v.fr.h > 0 && !v.fr.y.empty()) s.fr = &v.fr;
    const int cb = (int)std::lround(E("clipb"));   // VIDEO B: a second clip, mixed in by MIX
    if (cb >= 1 && s.fx.mix > 0.001f) { const std::string pb = videoDir + clips[(size_t)((cb - 1) % n)]; VSlot& w = vids[pb]; if (!w.vp) w.vp.reset(new VideoPlayer(pb, rnd ? rand01() : -1.f)); w.used = true;
      if (pb != path) { w.vp->speed.store(clampf(E("speed"), 0, 2)); w.vp->dir.store(E("dir") >= 0.5f ? -1 : 1); w.vp->bounce.store(E("ends") > 0.5f); }
      w.vp->latest(w.fr); if (!w.vp->failed() && w.fr.w > 0 && !w.fr.y.empty()) s.frB = &w.fr;
      std::string nb = clips[(size_t)((cb - 1) % n)]; nb = nb.substr(0, nb.find_last_of('.')); for (auto& ch : nb) ch = (char)std::toupper((unsigned char)ch); s.name += " + " + nb; }   // (both names under the picture)
    return s; };
  // BRIGHT and MOVEMENT: how light the picture is, and how much it changed since the last frame (on a 40 x 24 grid), for STAGE's outputs
  // and HIT: the moment something in it jumps. A change of clip isn't one (so HIT can be plugged into NEXT without running away)
  auto measure = [&](Module* m, const VideoFrame* f, float fdt) { StageRun& R = stageRuns[m]; R.sinceFrame += fdt;
    { const float nx = m->disp[0].load(); if (nx != R.nextAt) { R.nextAt = nx; R.hit.restart(); R.hit.quiet = 0.5f; } }
    if (!f || f->w <= 0 || f->y.empty()) { m->disp[10].store(0); m->disp[11].store(0); R.small.clear(); R.hit.restart(); return; }
    if (f == R.lastFr && f->seq == R.lastSeq) return; const bool other = f != R.lastFr; R.lastFr = f; R.lastSeq = f->seq;
    const int GW = 40, GH = 24; std::vector<float> g((size_t)GW * GH); double tot = 0;
    for (int j = 0; j < GH; j++) for (int i = 0; i < GW; i++) { const float v = (f->y[(size_t)((j * 2 + 1) * f->h / (GH * 2)) * f->w + (size_t)((i * 2 + 1) * f->w / (GW * 2))] - 16) / 219.f; g[(size_t)j * GW + i] = v; tot += v; }
    double mv = 0; if (R.small.size() == g.size()) for (size_t k = 0; k < g.size(); k++) mv += std::fabs(g[k] - R.small[k]);
    m->disp[10].store(clampf((float)(tot / g.size()), 0, 1)); m->disp[11].store(R.small.size() == g.size() ? clampf((float)(mv / g.size()) * 6, 0, 1) : 0.f); 
    if (other) R.hit.restart(); const int hk = m->def->paramIndex("hitsens"); const float hv = hk < 0 ? 0.f : R.hit.look(g, R.sinceFrame, clampf(m->eff[hk].load(std::memory_order_relaxed), 0, 1)); R.sinceFrame = 0;
    if (hv > 0) { m->disp[14].store(hv); m->disp[13].store(m->disp[13].load() + 1, std::memory_order_release); }
    R.small.swap(g); };
  // MOSH: each STAGE's VIDEO and VIDEO B moshed (each its own), snapped clean by a trigger into MOSH
  std::map<const Module*, std::pair<Mosher, Mosher>> moshers; std::map<const Module*, float> moshSeen;
  auto stageSrc = [&](UiMod* u, float fdt) { StageSrc s = stageSrc0(u, fdt); measure(u->m, s.fr, fdt);
    Module* m = u->m; const int mi = m->def->paramIndex("mosh"); const float amt = mi < 0 ? 0.f : clampf(m->eff[mi].load(std::memory_order_relaxed), 0, 1);
    bool snap = false; { const float c = m->disp[12].load(); auto it = moshSeen.find(m); if (it == moshSeen.end()) moshSeen[m] = c; else if (it->second != c) { it->second = c; snap = true; } }
    auto& M = moshers[m]; if (amt <= 0.001f) { M.first.reset(); M.second.reset(); return s; }
    if (s.fr) s.fr = M.first.step(s.fr, amt, snap); if (s.frB) s.frB = M.second.step(s.frB, amt, snap); return s; };
  auto findStage = [](const std::vector<std::unique_ptr<UiMod>>& ms) -> UiMod* { for (auto& up : ms) if (up->m->def->type == "stage") return up.get(); return nullptr; };
  letterReport = [&]() -> std::string { char sc[16]; std::snprintf(sc, 16, "%.1fX", scale);
    if (letters == 2) return "THE CLASSIC LETTERS";
    if (scale < 1.95f) return std::string("THE MENUS ARE DRAWN AT ") + sc + ": TOO SMALL FOR THE FINER LETTERS, SO THE CLASSIC ONES (A BIGGER MENU SIZE IN SETTINGS)";
    std::string e = atlasErr; for (auto& ch : e) ch = (char)std::toupper((unsigned char)ch); if (e.size() > 60) e = e.substr(0, 60);
    return std::string(letters == 1 ? "FINER CAPITALS" : "FINER LOWERCASE") + " AT " + sc + (atlas ? "" : "  (DRAWN DOT BY DOT: " + (e.empty() ? std::string("NO LETTER TEXTURE") : e) + ")"); };
  bool texting = false;
  // ZOOM: small steps of about 8%, remembered between launches. The pixels are scaled up sharply at any size.
  int zoom = std::max(-18, std::min(18, (int)settings.num("zoom", 0)));
  int pendingZoom = 0; float pinchAcc = 0, wheelAcc = 0;
  ui.onZoom = [&](int k) { pendingZoom += k; };

  Turns turns; turns.ask = [](const char* w, int x) { return phoneAsk(w, x); }; ui.onPhoneNote = [&] { if (turns.st == Turns::LOST || turns.st == Turns::PAUSED) turns.event(10, SDL_GetTicks() / 1000.0); };   // (taking turns with other apps)
  Touch touch; bool away = false;   // fingers (a phone); away: another app is in front, or the screen is off
  { auto X = [&](float v) { return v / scale; }; touch.kind = [&, X](float x, float y) { return ui.touchKind(X(x), X(y)); }; touch.panning = [&] { return ui.panningNow(); };
    touch.down = [&, X](float x, float y) { ui.shiftHeld = ui.stickyShift > 0; ui.pointerDown(X(x), X(y)); }; touch.move = [&, X](float x, float y) { ui.pointerMove(X(x), X(y)); }; touch.up = [&, X](float x, float y) { ui.pointerUp(X(x), X(y)); };
    touch.menu = [&, X](float x, float y) { ui.contextAt(X(x), X(y)); }; }
  float panAX = 0, panAY = 0, zoomX = -1, zoomY = -1;
  bool running = true, hidden = false, held = false; float busyT = 1; Uint64 last = SDL_GetTicksNS(), lastLoop = last;
  while (running) {
    const Uint64 tl = SDL_GetTicksNS(); const float ldt = std::min(0.25f, (tl - lastLoop) / 1e9f); lastLoop = tl; busyT -= ldt;
    if (stageWant && !stWin) stageOpen(); else if (!stageWant && stWin) stageClose();
    if (stageRec.on() && (!recWant || !stWin)) { const bool made = stageRec.stop(); recWant = false; std::string nm = stageRec.path.substr(stageRec.path.find_last_of("/\\") + 1); for (auto& ch : nm) ch = (char)std::toupper((unsigned char)ch);
      ui.status(made ? "SAVED " + nm + " IN VIDEOS / TIMBIENT MODULES / RECORDINGS" : "THE RECORDING DIDN'T WORK: FFMPEG'S NOTE ON WHY IS IN VIDEOS / TIMBIENT MODULES / RECORDINGS", 8); }
    ui.stageRec = stageRec.on() || recWant;
    int pw = 0, ph = 0; SDL_GetCurrentRenderOutputSize(ren, &pw, &ph);
    float dens = SDL_GetWindowPixelDensity(win); if (dens <= 0) dens = 1;
    // apply a zoom change, keeping the middle of the view where it was
    if (pendingZoom) { const int nz = std::max(-18, std::min(18, zoom + pendingZoom)); pendingZoom = 0;
      if (nz != zoom) { const float base = (float)std::max(2, (int)std::lround(std::min(pw, ph) / 250.f));
        const float s0 = clampf(base * std::pow(2.f, zoom / 9.f), 1, 16), s1 = clampf(base * std::pow(2.f, nz / 9.f), 1, 16);
        const float zx = zoomX >= 0 ? zoomX : pw / 2.f, zy = zoomX >= 0 ? zoomY : ph / 2.f; zoomX = -1;   // (a pinch: about the fingers)
        ui.viewX += (int)std::lround(zx / s0 - zx / s1); ui.viewY += (int)std::lround(zy / s0 - zy / s1);
        zoom = nz; settings.set("zoom", Json::number(zoom)); saveSettings(); char b[32]; std::snprintf(b, 32, "ZOOM %d%%", (int)std::lround(std::pow(2.f, zoom / 9.f) * 100)); ui.status(b, 1.5f); } }
    // two scales: the patch's (ZOOM) and the top bar's, menus' and panels' (MENU SIZE), each from the screen's natural one
    { const float base = (float)std::max(2, (int)std::lround(std::min(pw, ph) / 250.f));
      pscale = clampf(base * std::pow(2.f, zoom / 9.f), 1, 16); scale = clampf(base * menuSize / 100.f, 1, 16); }
    const int W = std::max(64, (int)(pw / scale)), H = std::max(48, (int)(ph / scale));
    const int PW = std::max(64, (int)std::ceil(pw / pscale)), PH = std::max(48, (int)std::ceil(ph / pscale));
    ui.pz = scale / pscale;
    if (PHONE) { touch.slop = std::min(pw, ph) * 0.012f;
      touch.pan = [&](float dx, float dy) { panAX += dx / pscale; panAY += dy / pscale; const int ix = (int)panAX, iy = (int)panAY; panAX -= ix; panAY -= iy; ui.viewX -= ix; ui.viewY -= iy; }; touch.zoom = [&](int z, float x, float y) { pendingZoom += z; zoomX = x; zoomY = y; }; }
    SDL_Event ev;
    while (SDL_PollEvent(&ev)) {
      if (PHONE) { const auto t = ev.type;
        if (t == SDL_EVENT_FINGER_DOWN || t == SDL_EVENT_FINGER_MOTION || t == SDL_EVENT_FINGER_UP || t == SDL_EVENT_FINGER_CANCELED) { busyT = 0.6f; const float fx = ev.tfinger.x * pw, fy = ev.tfinger.y * ph; const SDL_FingerID id = ev.tfinger.fingerID;
          if (t == SDL_EVENT_FINGER_DOWN) touch.onDown(id, fx, fy, SDL_GetTicksNS()); else if (t == SDL_EVENT_FINGER_MOTION) touch.onMove(id, fx, fy); else touch.onUp(id, t == SDL_EVENT_FINGER_CANCELED); held = !touch.f.empty(); continue; }
        if (t == SDL_EVENT_PINCH_BEGIN || t == SDL_EVENT_PINCH_UPDATE || t == SDL_EVENT_PINCH_END) continue;   // (Touch has its own)
        if (t == SDL_EVENT_DID_ENTER_BACKGROUND) { away = true; store.writeAutosave(autosaveData()); dirty = false; } if (t == SDL_EVENT_DID_ENTER_FOREGROUND) { away = false; hidden = false; busyT = 1; }
        if (t == SDL_EVENT_KEY_DOWN && ev.key.key == SDLK_AC_BACK) {   // BACK: closes whatever's open; with nothing open, out of the app (which plays on)
          if (ui.ask) ui.keyEscape(); else if (ui.ed.open) ui.editorKey(27); else if (ui.br.open) ui.closeBrowser(); else if (ui.menuUp()) ui.closeMenus(); else if (ui.isFullscreen) ui.wantFullscreen = false; else SDL_MinimizeWindow(win);
          busyT = 0.6f; continue; } }
      if (stWin && SDL_GetWindowFromEvent(&ev) == stWin) {   // the stage window: close it, or full screen (a double-click, F or F11; Esc leaves it). Nothing else is played from it
        if (ev.type == SDL_EVENT_MOUSE_MOTION) SDL_HideCursor();   // no pointer over the picture
        if (ev.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED) stageWant = false;
        else if ((ev.type == SDL_EVENT_MOUSE_BUTTON_DOWN && ev.button.clicks >= 2) || (ev.type == SDL_EVENT_KEY_DOWN && (ev.key.key == SDLK_F || ev.key.key == SDLK_F11))) { stFull = !stFull; SDL_SetWindowFullscreen(stWin, stFull); }
        else if (ev.type == SDL_EVENT_KEY_DOWN && ev.key.key == SDLK_ESCAPE && stFull) { stFull = false; SDL_SetWindowFullscreen(stWin, false); }
        else if (ev.type == SDL_EVENT_WINDOW_ENTER_FULLSCREEN) stFull = true; else if (ev.type == SDL_EVENT_WINDOW_LEAVE_FULLSCREEN) stFull = false;
        continue; }
      if (ev.type == SDL_EVENT_KEY_UP) { for (int j = 0; j < 36; j++) if (qwMap[j] && qwMap[j] == ev.key.key) ui.qwertyUp(j); } else if (ev.type == SDL_EVENT_WINDOW_FOCUS_LOST) ui.qwertyUp(-1);   // QWERTY MIDI: a key let go
      if (ev.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED && SDL_GetWindowFromEvent(&ev) == win) running = false;
      if (ev.type == SDL_EVENT_MOUSE_MOTION && !SDL_CursorVisible()) SDL_ShowCursor();   // (with the stage window open, closing this one doesn't quit by itself)
      if (ev.type == SDL_EVENT_MOUSE_BUTTON_DOWN) held = true; if (ev.type == SDL_EVENT_MOUSE_BUTTON_UP) held = false;
      if (ev.type == SDL_EVENT_MOUSE_BUTTON_DOWN || ev.type == SDL_EVENT_MOUSE_MOTION || ev.type == SDL_EVENT_MOUSE_WHEEL || ev.type == SDL_EVENT_KEY_DOWN || ev.type == SDL_EVENT_PINCH_UPDATE || ev.type == SDL_EVENT_TEXT_INPUT) { busyT = 0.6f; hidden = false; }
      switch (ev.type) {
        case SDL_EVENT_QUIT: running = false; break;
        case SDL_EVENT_TEXT_INPUT: ui.typed(ev.text.text); break;
        case SDL_EVENT_KEY_DOWN:
          if (ui.ask) { if (ev.key.key == SDLK_RETURN || ev.key.key == SDLK_KP_ENTER) ui.keyEnter(); else if (ev.key.key == SDLK_BACKSPACE) ui.keyBackspace(); else if (ev.key.key == SDLK_ESCAPE) ui.keyEscape(); break; }
          if (ui.noteEdit) {   // NOTES and the NOTEPAD, as in a text editor (letters come as text). Shift extends the selection; by word with
            // Option (Mac) or Ctrl (Windows), to the line's or note's ends with Cmd (Mac); Cmd/Ctrl+A, C, X, V, Z (Shift+Z or Ctrl+Y: redo)
            const SDL_Keycode k = ev.key.key; const SDL_Keymod km = ev.key.mod; static const bool mac = std::string(SDL_GetPlatform()) == "macOS";
            const bool cmd = km & (SDL_KMOD_GUI | SDL_KMOD_CTRL);
            if (cmd && k == SDLK_A) { ui.noteSelectAll(); break; }
            if (cmd && k == SDLK_C) { const std::string t = ui.noteText(); if (!t.empty()) SDL_SetClipboardText(t.c_str()); break; }
            if (cmd && k == SDLK_X) { const std::string t = ui.noteText(); if (!t.empty()) { SDL_SetClipboardText(t.c_str()); ui.noteCut(); } break; }
            if (cmd && k == SDLK_V) { if (char* t = SDL_GetClipboardText()) { ui.notePaste(t); SDL_free(t); } break; }
            if (cmd && k == SDLK_Z) { ui.noteUndo(km & SDL_KMOD_SHIFT); break; }
            if ((km & SDL_KMOD_CTRL) && k == SDLK_Y) { ui.noteUndo(true); break; }
            const int nk = k == SDLK_UP ? 1 : k == SDLK_DOWN ? 2 : k == SDLK_LEFT ? 3 : k == SDLK_RIGHT ? 4 : k == SDLK_BACKSPACE ? 5 : k == SDLK_DELETE ? 6 : (k == SDLK_RETURN || k == SDLK_KP_ENTER) ? 7 : k == SDLK_HOME ? 8 : k == SDLK_END ? 9 : k == SDLK_ESCAPE ? 27 : 0;
            if (nk) { int m = (km & SDL_KMOD_SHIFT) ? Ui::NK_SHIFT : 0;
              if (mac) { if (km & SDL_KMOD_ALT) m |= Ui::NK_WORD; if (km & SDL_KMOD_GUI) m |= Ui::NK_LINE; } else if (km & SDL_KMOD_CTRL) m |= Ui::NK_WORD;
              ui.noteKey(nk, m); break; }
            if (!cmd) break; }   // (anything else: typed text, which comes as its own event; other Cmd/Ctrl keys still reach the app)
          if (ui.qwLearn >= 0) {   // QWERTY MIDI: the key for the note picked
            const int i = ui.qwLearn; ui.qwLearn = -1; static const char* NM[12] = {"C-", "C#", "D-", "D#", "E-", "F-", "F#", "G-", "G#", "A-", "A#", "B-"};
            const std::string nn = std::string(NM[i % 12]) + std::to_string(i / 12);
            if (ev.key.key == SDLK_ESCAPE) { ui.status("NO CHANGE", 1); break; }
            if (ev.key.key == SDLK_DELETE || ev.key.key == SDLK_BACKSPACE) { qwMap[i] = 0; qwSave(); ui.status(nn + " HAS NO KEY NOW", 2); break; }
            std::string was; for (int j = 0; j < 36; j++) if (j != i && qwMap[j] == ev.key.key) { qwMap[j] = 0; was = std::string(NM[j % 12]) + std::to_string(j / 12); }   // a key plays one note
            qwMap[i] = ev.key.key; qwSave(); ui.status(ui.qwKeys[i] + " PLAYS " + nn + (was.empty() ? "" : "  (IT WAS " + was + ")"), 3); break; }
          if (!(ev.key.mod & (SDL_KMOD_GUI | SDL_KMOD_CTRL | SDL_KMOD_ALT)) && !ui.br.open && !ui.ed.open && ui.hasQwerty()) {   // QWERTY MIDI: its keys play notes (before any shortcut)
            int i = -1; for (int j = 0; j < 36; j++) if (qwMap[j] && qwMap[j] == ev.key.key) i = j;
            if (i >= 0) { if (!ev.key.repeat) ui.qwertyPlay(i); break; } }
          if ((ev.key.key == SDLK_DELETE || ev.key.key == SDLK_BACKSPACE) && !ui.ask && ui.unplugSelected()) break;   // a picked cable
          if ((ev.key.key == SDLK_DELETE || ev.key.key == SDLK_BACKSPACE) && !ui.ask && !ui.br.open && !ui.ed.open && !ui.picked.empty()) { ui.deletePicked(); break; }   // the selected modules (asks first)
          if (ev.key.key == SDLK_ESCAPE && ui.sixLearning()) { ui.cancelSixLearn(); ui.status("LEARN CANCELLED", 2); break; }
          if (ev.key.key == SDLK_ESCAPE && !ui.picked.empty() && !ui.br.open && !ui.ed.open && !ui.learning()) { ui.picked.clear(); ui.status("NOTHING SELECTED", 1); break; }
          if (!ui.ask && !ui.br.open && !ui.ed.open) {   // the Tracker last touched: arrows move its cursor; Delete, Return, Backspace, [ and ]
            const SDL_Keycode kk = ev.key.key; const int tk = kk == SDLK_UP ? 1 : kk == SDLK_DOWN ? 2 : kk == SDLK_LEFT ? 3 : kk == SDLK_RIGHT ? 4 : kk == SDLK_DELETE ? 5 : (kk == SDLK_RETURN || kk == SDLK_KP_ENTER) ? 6 : kk == SDLK_BACKSPACE ? 7 : kk == SDLK_LEFTBRACKET ? 8 : kk == SDLK_RIGHTBRACKET ? 9 : kk == SDLK_COMMA ? 10 : kk == SDLK_PERIOD ? 11 : 0;   // DELETE: empty the note; RETURN, BACKSPACE: a step in, a step out; [ ]: its RANDOM NOTE; , .: its velocity
            if (tk && ui.trackerKey(tk)) break; }
          if (ui.learning() && ev.key.key == SDLK_ESCAPE) { ui.cancelLearn(); ui.status("MIDI LEARN CANCELLED", 2); break; }
          if (ui.ed.open && (ev.key.key == SDLK_ESCAPE || ev.key.key == SDLK_SPACE)) { ui.editorKey(ev.key.key == SDLK_ESCAPE ? 27 : ' '); break; }
          if (ui.br.open) {   // the sound browser: arrows step through, Enter loads, Escape closes
            if (ev.key.key == SDLK_DOWN) { ui.browserKey(1); break; } if (ev.key.key == SDLK_UP) { ui.browserKey(-1); break; }
            if (ev.key.key == SDLK_ESCAPE) { ui.closeBrowser(); break; }
            if (ev.key.key == SDLK_RETURN || ev.key.key == SDLK_KP_ENTER) { ui.browserLoad(); break; }
            if (ev.key.key == SDLK_SPACE) { ui.browserPreview(); break; } }
          if (ev.key.key == SDLK_F11 || (ev.key.key == SDLK_F && (ev.key.mod & (SDL_KMOD_GUI | SDL_KMOD_CTRL)))) ui.wantFullscreen = !ui.isFullscreen;
          if (ev.key.key == SDLK_ESCAPE && ui.isFullscreen) ui.wantFullscreen = false;
          if (ev.key.key == SDLK_S && (ev.key.mod & (SDL_KMOD_GUI | SDL_KMOD_CTRL)) && !ui.ask) {   // Cmd/Ctrl+S saves to the session's file (Shift: SAVE AS)
            if (curFile.empty() || (ev.key.mod & SDL_KMOD_SHIFT)) saveAs(); else if (writeFile(curFile, sessionFile(serializePatch(ui)))) { savedNow(); ui.status("SAVED " + fileName(curFile), 4); } else ui.status("COULD NOT SAVE THE FILE", 4); break; }
          { const bool cmd = ev.key.mod & (SDL_KMOD_GUI | SDL_KMOD_CTRL); const bool free = !ui.ask && !ui.br.open && !ui.ed.open;
            if (cmd && free && ev.key.key == SDLK_C) { const auto ids = ui.pickedOrTouched(); if (!ids.empty()) ui.onCopy(ids); else ui.status("SELECT SOME MODULES TO COPY (SHIFT-DRAG A BOX ROUND THEM)", 3); break; }
            if (cmd && free && ev.key.key == SDLK_V) { ui.onPaste(); break; }
            if (cmd && free && ev.key.key == SDLK_A) { ui.pickAll(); break; }
            if (cmd && free && ev.key.key == SDLK_D && ui.picked.size() > 1) { ui.onDuplicateMany(ui.picked); break; }
            if (cmd && free && ev.key.key == SDLK_O) { if (!blendBusy(true)) pickSession(false); break; }   // Cmd/Ctrl+O: OPEN
            if (cmd && free && ev.key.key == SDLK_B) {   // Cmd/Ctrl+B: BLEND TO (while a blend goes on: pause it, or let it carry on)
              if (curEng->blending() && blendClearT < 0 && ui.blendAt >= 0) ui.onBlendPause(); else if (!blendBusy(true)) pickSession(true); break; } }
          if (ev.key.key == SDLK_D && (ev.key.mod & (SDL_KMOD_GUI | SDL_KMOD_CTRL)) && !ui.ask) { if (UiMod* u = ui.byId(ui.lastTouched)) if (!u->m->def->fixed) ui.onDuplicate(u); break; }   // Cmd/Ctrl+D: duplicate
          if (ui.ed.open && ((ev.key.key == SDLK_Z && (ev.key.mod & (SDL_KMOD_GUI | SDL_KMOD_CTRL))) || (ev.key.key == SDLK_Y && (ev.key.mod & SDL_KMOD_CTRL)))) {   // the editor open: its own undo
            ui.editorUndo(ev.key.key == SDLK_Y || (ev.key.mod & SDL_KMOD_SHIFT) ? 1 : -1); break; }
          if (ev.key.key == SDLK_Z && (ev.key.mod & (SDL_KMOD_GUI | SDL_KMOD_CTRL))) { restoreStep((ev.key.mod & SDL_KMOD_SHIFT) ? hpos + 1 : hpos - 1); break; }   // Cmd/Ctrl+Z, and with Shift to redo
          if (ev.key.key == SDLK_Y && (ev.key.mod & SDL_KMOD_CTRL)) { restoreStep(hpos + 1); break; }
          if (ev.key.key == SDLK_EQUALS || ev.key.key == SDLK_PLUS || ev.key.key == SDLK_KP_PLUS) pendingZoom++;
          if (ev.key.key == SDLK_MINUS || ev.key.key == SDLK_KP_MINUS) pendingZoom--;
          if (ev.key.key == SDLK_0 && (ev.key.mod & (SDL_KMOD_GUI | SDL_KMOD_CTRL))) pendingZoom = -zoom;
          // (SPACE no longer freezes everything: too easy to hit by accident mid-set)
          break;
        case SDL_EVENT_MOUSE_BUTTON_DOWN:   // right click, or Ctrl-click (a Mac trackpad): the module's menu
          if (ev.button.button == SDL_BUTTON_RIGHT || (ev.button.button == SDL_BUTTON_LEFT && (SDL_GetModState() & SDL_KMOD_CTRL))) { ui.contextAt(ev.button.x * dens / scale, ev.button.y * dens / scale); ctxClick = true; break; }
          if (ev.button.button == SDL_BUTTON_LEFT) { ui.shiftHeld = (SDL_GetModState() & SDL_KMOD_SHIFT) != 0 || ui.stickyShift > 0; ui.pointerDown(ev.button.x * dens / scale, ev.button.y * dens / scale); } break;
        case SDL_EVENT_MOUSE_MOTION: ui.pointerMove(ev.motion.x * dens / scale, ev.motion.y * dens / scale); break;
        case SDL_EVENT_MOUSE_BUTTON_UP: if (ctxClick) { ctxClick = false; break; } if (ev.button.button == SDL_BUTTON_LEFT) ui.pointerUp(ev.button.x * dens / scale, ev.button.y * dens / scale); break;
        case SDL_EVENT_MOUSE_WHEEL:   // with Ctrl or Cmd held: zoom. Otherwise: move around the patch
          if (SDL_GetModState() & (SDL_KMOD_GUI | SDL_KMOD_CTRL)) { wheelAcc += ev.wheel.y; if (std::fabs(wheelAcc) >= 1) { pendingZoom += wheelAcc > 0 ? 1 : -1; wheelAcc = 0; } }
          else if (ui.ed.open) ui.editorWheel(ev.wheel.mouse_x * dens / scale, ev.wheel.y);   // the sound editor: zoom
          else if (ui.br.open) ui.browserScroll(-ev.wheel.y * 2);   // over the sound browser: scroll its list
          else if (ui.noteWheel(ev.wheel.mouse_x * dens / scale, ev.wheel.mouse_y * dens / scale, ev.wheel.y)) {}   // over a note: scroll it
          else { ui.viewX -= (int)std::lround(ev.wheel.x * 12); ui.viewY -= (int)std::lround(ev.wheel.y * 12); }
          break;
        case SDL_EVENT_PINCH_UPDATE:   // a trackpad pinch
          pinchAcc += std::log(std::max(0.01f, ev.pinch.scale)); if (std::fabs(pinchAcc) > 0.077f) { pendingZoom += pinchAcc > 0 ? 1 : -1; pinchAcc = 0; } break;
        case SDL_EVENT_PINCH_END: pinchAcc = 0; break;
        case SDL_EVENT_WINDOW_MINIMIZED: case SDL_EVENT_WINDOW_HIDDEN: case SDL_EVENT_WINDOW_OCCLUDED: hidden = true; break;   // nothing to see: stop drawing
        case SDL_EVENT_WINDOW_RESTORED: case SDL_EVENT_WINDOW_SHOWN: case SDL_EVENT_WINDOW_EXPOSED: case SDL_EVENT_WINDOW_MAXIMIZED: case SDL_EVENT_WINDOW_FOCUS_GAINED: case SDL_EVENT_WINDOW_RESIZED: hidden = false; break;
        case SDL_EVENT_WINDOW_ENTER_FULLSCREEN: ui.isFullscreen = true; ui.wantFullscreen = true; break;
        case SDL_EVENT_WINDOW_LEAVE_FULLSCREEN: ui.isFullscreen = false; ui.wantFullscreen = false; break;
        default: break;
      }
    }
    if (PHONE) { const double tn = SDL_GetTicks() / 1000.0; for (int e : phoneEvents()) turns.event(e, tn); turns.tick(tn, gPhonePeak.exchange(0)); gPhoneGain.store(turns.gain()); ui.phoneNote = turns.note();
      { static double askT = 0; if (!away && tn > askT) { askT = tn + 0.5; for (std::string u = phoneStr("takeFile", ""); !u.empty(); u = phoneStr("takeFile", "")) { std::lock_guard<std::mutex> l(dlgMx); DialogResult r{true, u}; r.target = -11; dlgResults.push_back(r); } } }   // (sessions shared to the app)
      if (!settings.get("keepTold") && !away && tn > 4 && !ui.menuUp() && !ui.br.open && !ui.ask) { settings.set("keepTold", Json::number(1)); saveSettings(); if ((phoneAsk("keepStatus") & 3) != 3) openKeep(); } }
    if (PHONE && sound.open) {   // the watchdog: no sound asked for in three seconds? Stuck inside a module, it says which; otherwise Android has stopped asking, and the sound is started again
      static unsigned was = 0; static double lastN = 0, lastLook = 0, told = -99; const double tn = SDL_GetTicks() / 1000.0; const unsigned n = gAskedFor.load(); if (n != was || tn - lastLook > 1) { was = n; lastN = tn; } lastLook = tn;
      if (tn - lastN > 3 && tn - told > 8) { told = tn; char when[16]; { const std::time_t tt = std::time(nullptr); std::strftime(when, sizeof when, "%H:%M:%S", std::localtime(&tt)); }
        const bool stuck = gWorking.load(); std::string what = stuck ? std::string("STUCK IN ") + curEng->at.load() : std::string("STOPPED BY ITSELF");
#ifdef __ANDROID__
        if (stuck) what += stuckWhere();
#endif
        if (!stuck) { sound.stop(); what += sound.start(*curEng, (unsigned)(*curEng).sr) ? ": STARTED AGAIN" : ": COULDN'T START AGAIN"; lastN = tn; }
        SDL_Log("THE SOUND: %s", what.c_str()); dropLog.push_back(std::string(when) + "  " + what); if (dropLog.size() > 12) dropLog.erase(dropLog.begin()); ui.status("THE SOUND: " + what, 8); } }
    if (PHONE) { static float oddWas = 0; if (const float o = tb::gOddDelay.load(); o != 0 && o != oddWas && oddWas == 0) { oddWas = o; char b[80]; std::snprintf(b, 80, "AN ODD NUMBER IN %s: %.3g", curEng->at.load(), o); SDL_Log("THE SOUND: %s", b); dropLog.push_back(b); ui.status(std::string(b) + ". THE DROPOUT LOG KEEPS IT", 8); } }
    if (PHONE) touch.tick(SDL_GetTicksNS());   // (after all that's come in: on a slow frame, a finger already lifted isn't a long press)
    if (ui.wantFullscreen != ui.isFullscreen) { SDL_SetWindowFullscreen(win, ui.wantFullscreen); ui.isFullscreen = ui.wantFullscreen; }
    if (ui.typing() != texting) { texting = ui.typing(); if (texting) SDL_StartTextInput(win); else SDL_StopTextInput(win); }
    // files chosen in the system dialogs
    { std::vector<DialogResult> rs; { std::lock_guard<std::mutex> l(dlgMx); rs.swap(dlgResults); }
      for (auto& r : rs) {
        if (PHONE && !r.open && isUri(r.path)) {   // out to where the system's window said: a recording, an export, or a copy of the session
          const bool ok = !r.recFrom.empty() && phoneExport(r.recFrom, r.path); ui.status(ok ? "SAVED" : "COULDN'T SAVE THERE", 4); if (r.temp) std::remove(r.recFrom.c_str()); continue; }
        if (PHONE && r.recording && r.temp) continue;   // (a copy, not wanted after all)
        if (PHONE && r.open && isUri(r.path)) {   // in from there: sessions into the app's list, sounds just to read
          const bool ses = r.target == 0 || r.target == -2 || r.target <= -10; const std::string dir = ses ? sessionsDir() : store.dir + "imported/"; ui.status("FETCHING IT...", 20);   // (from Google Drive, say, it can take a while: on a thread of its own, and then it comes round again as a file)
          std::thread([r, dir]() mutable { const std::string p = phoneImport(r.path, dir); r.path = p; r.fetched = true; std::lock_guard<std::mutex> l(dlgMx); dlgResults.push_back(r); }).detach(); continue; }
        if (PHONE && r.fetched) { ui.status("", 0); const std::string p = r.path; if (p.empty()) { ui.status("THAT FILE COULD NOT BE READ", 5); continue; } const bool ses = r.target == 0 || r.target == -2 || r.target <= -10;
          if (ses && (p.size() < 6 || p.substr(p.size() - 6) != ".tmbnt")) { Json f; const bool good = Json::parse(readFile(p), f) && (f.get("data") || f.get("mods") || f.get("sessions")); if (!good) { std::remove(p.c_str()); ui.status("THAT IS NOT A TIMBIENT SESSION", 5); continue; } const size_t dt = p.rfind('.'), sl = p.find_last_of('/'); const std::string q = (dt != std::string::npos && dt > sl ? p.substr(0, dt) : p) + ".tmbnt"; if (std::rename(p.c_str(), q.c_str()) == 0) r.path = q; } }
        if (r.target == -10) continue;
        if (r.target == -11) {   // shared to the app: into the list, and picked there, to OPEN or BLEND TO
          ui.openSessions(sessionsDir(), false); const std::string nm = r.path.substr(r.path.find_last_of('/') + 1); for (size_t k = 0; k < ui.br.items.size(); k++) if (ui.br.items[k].name == nm) ui.br.sel = (int)k; busyT = 1; continue; }
        if (r.recording) {   // a recording: moved where it was asked to go, or left in Documents / Timbient Modules / Recordings
          std::string nm = r.recFrom.substr(r.recFrom.find_last_of("/\\") + 1); for (auto& ch : nm) ch = (char)std::toupper((unsigned char)ch);
          if (r.path.empty() || r.path == r.recFrom) { ui.status("KEPT " + nm + " IN DOCUMENTS / TIMBIENT MODULES / RECORDINGS", 6); continue; }
          std::string to = r.path; if (to.size() < 4 || (to.substr(to.size() - 4) != ".wav" && to.substr(to.size() - 4) != ".WAV")) to += ".wav";
          bool ok = std::rename(r.recFrom.c_str(), to.c_str()) == 0;
          if (!ok) { std::ifstream a(r.recFrom, std::ios::binary); std::ofstream b(to, std::ios::binary); b << a.rdbuf(); ok = a.good() && b.good(); b.close(); if (ok) std::remove(r.recFrom.c_str()); }   // another drive: copied across
          std::string shown = to.substr(to.find_last_of("/\\") + 1); for (auto& ch : shown) ch = (char)std::toupper((unsigned char)ch);
          ui.status(ok ? "SAVED " + shown : "COULDN'T SAVE THERE: KEPT " + nm + " IN DOCUMENTS / TIMBIENT MODULES / RECORDINGS", 6); continue; }
        if (r.exporting) {   // EXPORT WAV: copied where it was asked to go
          if (r.path.empty()) { if (r.temp) std::remove(r.recFrom.c_str()); continue; }
          std::string to = r.path; if (to.size() < 4 || (to.substr(to.size() - 4) != ".wav" && to.substr(to.size() - 4) != ".WAV")) to += ".wav";
          const bool ok = SDL_CopyFile(r.recFrom.c_str(), to.c_str()); if (r.temp) std::remove(r.recFrom.c_str());
          const size_t sl = to.find_last_of("/\\"); if (ok && sl != std::string::npos) { settings.set("exportDir", Json::string(to.substr(0, sl + 1))); saveSettings(); }
          std::string shown = to.substr(sl == std::string::npos ? 0 : sl + 1); for (auto& ch : shown) ch = (char)std::toupper((unsigned char)ch);
          ui.status(ok ? "EXPORTED " + shown : std::string("COULD NOT EXPORT THERE"), 5); continue; }
        if (r.target == -3) { addGroupFile(r.path); continue; }   // a group file
        if (r.target == -4) { if (!StageRecorder::findFfmpeg(r.path).empty()) { settings.set("ffmpeg", Json::string(r.path)); saveSettings(); ui.status("FFMPEG FOUND: TAP RECORD STAGE AGAIN", 5); } else ui.status("THAT ISN'T A FILE THE APP CAN USE", 4); continue; }
        if (r.folder && r.target == -1) {   // the old in-app sessions, each as its own .tmbnt in this folder
          int n = 0; for (auto& ss : store.list) { std::string nm; for (char ch : ss.name) nm += (std::isalnum((unsigned char)ch) || ch == ' ' || ch == '-' || ch == '_') ? ch : '_';
            if (nm.empty()) nm = "SESSION"; std::string path = r.path + "/" + nm + ".tmbnt"; for (int k = 2; !readFile(path).empty(); k++) path = r.path + "/" + nm + " " + std::to_string(k) + ".tmbnt";
            if (writeFile(path, sessionFile(ss.data))) n++; }
          ui.status(n == (int)store.list.size() ? "SAVED " + std::to_string(n) + " SESSIONS. YOU CAN NOW REMOVE THEM FROM THE APP" : "SAVED " + std::to_string(n) + " OF " + std::to_string(store.list.size()), 6); continue; }
        if (r.folder) { if (ui.br.open) ui.browseTo(r.path); settings.set("browseDir", Json::string(r.path)); saveSettings(); continue; }
        if (r.target == -2) { blendLoad(r.path); continue; }   // BLEND TO
        if (r.target) { UiMod* u = ui.byId(r.target); if (!u) continue; std::string err;   // a sound for a Sample or Grain Looper
          int slot = r.slot; if (slot < 0) { for (int k = 0; k < UiMod::SLOTS; k++) if (u->snd[k].id.empty()) { slot = k; break; } if (slot < 0) { ui.status("ALL 8 PLACES ARE FULL: TAP A NUMBER TO REPLACE ONE", 5); continue; } }
          const int ci = u->m->def->paramIndex("chan"); const bool st = ci >= 0 && u->m->p[ci].load() > 0.5f;   // CHANNELS: STEREO keeps a file's left and right
          AudioBuf* b = decodeAudio(r.path, u->m->def->type == "looper" ? 60 : 600, err, st); if (!b) { ui.status(err, 5); continue; }
          if (u->m->def->type == "sample" || u->m->def->type == "stretch" || u->m->def->type == "breaks") { float mx = 0; for (float v : b->d) mx = std::max(mx, std::fabs(v)); for (float v : b->r) mx = std::max(mx, std::fabs(v)); if (mx > 1e-4f) { for (auto& v : b->d) v *= 0.9f / mx; for (auto& v : b->r) v *= 0.9f / mx; } }   // quiet recordings come in at full level
          std::string nm = r.path.substr(r.path.find_last_of("/\\") + 1); for (auto& ch : nm) ch = (char)std::toupper((unsigned char)ch);
          const int rn = noteInName(r.path); u->snd[slot].root = rn >= 0 ? (float)rn : 60.f; u->shown = slot;   // MULTI: the ROOT note from the file name, if it names one
          if (u->m->def->type == "breaks") { const int bt = breakBeats(b->dur()), bk = u->m->def->paramIndex("beats"); if (bk >= 0) u->m->p[bk].store((float)bt);   // BREAKS: how many beats it holds, guessed from its length
            const int secs = (int)std::lround(b->dur()); giveSound(u, b, true, slot, nm); (void)secs; char bb[96]; std::snprintf(bb, 96, "LOADED: %d BEATS, A %.0f BPM BREAK (CHANGE BEATS IF THAT'S WRONG)", bt, bt * 60.0 / std::max(0.01, (double)u->snd[slot].secs)); ui.status(bb, 5); continue; }
          const int secs = (int)std::lround(b->dur()); giveSound(u, b, true, slot, nm);
          ui.status("LOADED " + std::to_string(secs) + "S" + (u->m->def->type == "sample" && u->m->p[1].load() >= 2 ? " INTO PLACE " + std::to_string(slot + 1) + (rn >= 0 ? ", ROOT " + noteName(rn) : "") : "")); continue; }
        if (r.open) { Json f; if (!Json::parse(readFile(r.path), f)) { ui.status("THAT FILE COULD NOT BE READ", 5); continue; }
          unpackSounds(f);   // its sounds, packed in
          const Json* data = patchIn(f); if (!data) { ui.status("THAT IS NOT A TIMBIENT SESSION", 5); continue; }
          loadData(*data, fileName(r.path)); curFile = r.path; neverSaved = false;
          if (f.str("timbient") == "sessions") ui.status("THAT FILE HOLDS " + std::to_string(f.get("sessions")->a.size()) + " SESSIONS: THIS IS THE FIRST", 6); }
        else { std::string p = r.path; const size_t sl = p.find_last_of("/\\"); if (p.find('.', sl == std::string::npos ? 0 : sl) == std::string::npos) p += ".tmbnt";
          if (writeFile(p, sessionFile(serializePatch(ui)))) { curFile = p; savedNow(); ui.status("SAVED " + fileName(p), 4); } else ui.status("COULD NOT SAVE THE FILE", 5); }
      } }
    engA.collectGarbage(); engB.collectGarbage(); blendFrame(ldt);
    if (ui.knobSetDirty) { ui.knobSetDirty = false; const auto& K = ui.knobSet; Json o = Json::object(); o.set("dev", Json::string(K.dev)); o.set("ch", Json::number(K.ch)); o.set("cc", Json::number(K.cc)); o.set("mode", Json::number(K.mode)); o.set("pk", Json::number(K.pk)); o.set("pn", Json::number(K.pn)); settings.set("knobs", o); saveSettings(); }   // KNOBS: the controller it learned
    if (ui.foldsDirty) { ui.foldsDirty = false; Json o = Json::object(); for (auto& f : ui.lastFolds) { Json a = Json::array(); for (auto& n : f.second) a.push(Json::string(n)); o.set(f.first, a); } settings.set("folds", o); saveSettings(); }   // how each kind of module's sections were last left
    if (ui.padDirty) { ui.padDirty = false; padSaveT = 1.0f; } if (padSaveT > 0 && (padSaveT -= ldt) <= 0) savePad();
    { std::string t = curFile.empty() ? std::string("NEW SESSION") : fileName(curFile); const size_t dot = t.rfind('.'); if (!curFile.empty() && dot != std::string::npos && dot > 0) t = t.substr(0, dot);
      ui.sessionTitle = t; ui.sessionChanged = sessionChanged(); }
    pumpInfo();
    if (rec.on()) { if (Engine* src = curEng->blending()) rec.pump(*src); rec.pump(*curEng); if (Module* o = outMod()) { o->disp[1].store(1); o->disp[2].store(rec.frames / rec.sr); } }
    // MIDI: notice devices coming and going; give MIDI OUT modules their device
    { int dv; MidiMsg mm; ui.midiDevNames = midi.inputNames(); while (midi.popUi(dv, mm)) ui.midiIn(dv, mm.st, mm.d1, mm.d2); ui.midiFrame(ldt); }   // MIDI LEARN
    { // SETTINGS > MIDI > DEVICES: every input and output, which are open, which are sending (a light) and which are off
      static float outT = 0; static std::vector<std::string> outsNow; static std::map<std::string, std::pair<uint32_t, float>> seen; static std::map<std::string, std::pair<uint32_t, float>> clk;
      if ((outT -= ldt) <= 0) { outT = 2; outsNow = midi.outputs(); }
      const auto& open = midi.inputNames(); const auto& off = midi.offList(); const auto inUse = midi.outputsInUse(); std::vector<Ui::MidiDev> v;
      for (auto& n : midi.allInputs()) { Ui::MidiDev d; d.name = n; d.input = true; d.on = std::find(off.begin(), off.end(), n) == off.end(); d.open = std::find(open.begin(), open.end(), n) != open.end();
        const uint32_t m = midi.messagesFrom(n), c = midi.clockFrom(n); auto& s1 = seen[n]; if (m != s1.first) { s1.first = m; s1.second = 0; } else s1.second += ldt; d.seen = s1.second;
        auto& s2 = clk[n]; if (c != s2.first) { s2.first = c; s2.second = 0; } else s2.second += ldt; d.clock = s2.second < 0.5f; v.push_back(d); }
      for (auto& n : outsNow) { if (n.find("Timbient Modules") != std::string::npos) continue; Ui::MidiDev d; d.name = n; d.input = false; d.inUse = std::find(inUse.begin(), inUse.end(), n) != inUse.end(); v.push_back(d); }
      ui.midiDevs = std::move(v); }
    { static float mt = 0; midi.poll(ldt); ui.midiState = midi.state(); mt -= ldt;
      if (mt <= 0) { mt = 2; std::vector<std::string> names; bool listed = false;
        for (auto& up : ui.mods) if (up->m->def->type == "midiout" && up->m->devSlot.load() < 0) { if (!listed) { names = midi.outputs(); listed = true; }
          const std::string want = up->dev.empty() ? (names.empty() ? std::string() : names[0]) : up->dev; if (!want.empty()) up->m->devSlot.store(midi.openOutput(want)); } } }
    { static float armT = 0, quietT = 0; static unsigned seen = 0; quietT -= ldt;   // DROPOUTS: said on screen (at most every few seconds)
      if (!gDropArm.load()) { armT += ldt; if (armT > 2) { armT = 0; gDropArm.store(true); seen = gDropouts.load(); } }
      const unsigned n = gDropouts.load(); if (n != seen) { const unsigned k = n - seen; seen = n; ui.dropouts += (int)k;   // (kept in the top bar too, until tapped)
        // which kind: TOO SLOW (working it out took longer than the sound lasts) or LATE (the computer asked for it late: held up)
        const float took = gDropTook.exchange(0), had = gDropHad.exchange(0), late = gDropLate.exchange(0); char what[64];
        if (took > 0) std::snprintf(what, sizeof what, "TOO SLOW: TOOK %.0f MS OF %.0f", took, had); else if (PHONE) std::snprintf(what, sizeof what, "AUDIO AT %d%%", (int)std::lround(curEng->cpuLoad.load() * 100)); else std::snprintf(what, sizeof what, "LATE BY %.0f MS", late);
        char when[16]; { const std::time_t tt = std::time(nullptr); std::strftime(when, sizeof when, "%H:%M:%S", std::localtime(&tt)); }
        const bool bl = curEng->blending() != nullptr; const float bat = bl ? ui.blendAt : -1;
        std::string line = std::string(when) + "  " + (k > 1 ? std::to_string(k) + " " : "") + what + (bl ? (bat < 0.02f ? "  BLEND STARTING" : "  MID-BLEND") : "");
        dropLog.push_back(line); if (dropLog.size() > 12) dropLog.erase(dropLog.begin()); ui.dropLast = line;
        if (quietT <= 0) { quietT = 4; ui.status(std::string(k > 1 ? "SOUND DROPOUTS" : "A SOUND DROPOUT") + (bl ? " AS A BLEND WENT ON" : "") + ", " + what + ". SETTINGS > DROPOUT LOG KEEPS THEM", 6); } } }
    // a Grain Looper with nothing in it catches what it hears, every couple of seconds, until it has something
    { bool want = false; for (auto& up : ui.mods) if (up->m->def->type == "audioin") want = true;   // AUDIO IN: the input open while there's one (closed a little after the last goes)
      captureT -= ldt; if (want) captureIdle = 0; else captureIdle += ldt;
      if (want && !capture.open && captureT <= 0) { captureT = 5; if (!capture.start(*curEng, settings.str("inputDevice"), BUFFERS[sound.bufIdx]))
          ui.status("COULD NOT OPEN THE INPUT. ON A MAC, ALLOW THE MICROPHONE FOR TIMBIENT MODULES IN SYSTEM SETTINGS > PRIVACY", 8); }
      if (!want && capture.open && captureIdle > 2) capture.stop();
      ui.inputName = capture.open ? capture.name : std::string(); }
    for (auto& up : ui.mods) if (up->m->def->type == "sample") {   // SAMPLER: somewhere to record (once it could), each take kept as its sound, and the feedback guard
      UiMod* u = up.get(); Module* m = u->m; const ModuleDef* d = m->def; bool inUse = m->p[d->paramIndex("rec")].load() > 0.5f;
      for (auto& c : ui.cables) if (c.to == m->id && (c.toPort == 2 || c.toPort == 3)) inUse = true;
      u->recGiveT -= ldt;
      if (inUse && !m->recBuf.load() && u->recGiveT <= 0) { u->recGiveT = 1; AudioBuf* b = new AudioBuf(); b->sr = (*curEng).sr; const size_t cap = (size_t)(60.0 * (*curEng).sr); b->d.assign(cap, 0.f); b->r.assign(cap, 0.f); (*curEng).setBuffer(m->id, b, 99); }
      const int seq = (int)m->disp[42].load(); AudioBuf* rb = m->recBuf.load();
      if (seq != u->lastTake && rb) { u->lastTake = seq; const size_t n = std::min(rb->d.size(), (size_t)m->disp[43].load());
        if (n > 64) { AudioBuf* b = new AudioBuf(); b->sr = rb->sr; b->d.assign(rb->d.begin(), rb->d.begin() + n); const int ci = d->paramIndex("chan");
          if (ci >= 0 && m->p[ci].load() > 0.5f) { bool same = true; for (size_t i = 0; i < n && same; i++) if (std::fabs(rb->d[i] - rb->r[i]) > 1e-6f) same = false; if (!same) b->r.assign(rb->r.begin(), rb->r.begin() + n); }   // STEREO: both sides, unless they were the same
          char nm[32]; const std::time_t tt = std::time(nullptr); std::strftime(nm, 32, "TAKE %H.%M.%S", std::localtime(&tt));
          giveSound(u, b, true, 0, nm); const int ks = d->paramIndex("start"), kl = d->paramIndex("len"); if (ks >= 0) m->p[ks].store(0); if (kl >= 0) m->p[kl].store(1);
          char t[48]; std::snprintf(t, 48, "RECORDED %.1fS", n / rb->sr); ui.status(t, 3); histDirty = true; histT = 0.2f; }
        (*curEng).action(m->id, "taken"); }
      // the feedback guard: its own sound finding its way back into its IN
      const bool loop = ui.feedsBack(m->id, 2);
      if ((int)loop != u->fbSent) { u->fbSent = loop; (*curEng).action(m->id, loop ? "fb:1" : "fb:0"); if (loop) ui.status("SAMPLER: ITS OWN OUT LEADS BACK INTO ITS IN (THROUGH THE CABLES), SO IT WON'T MONITOR. IT STILL RECORDS", 6); } }
    { static float catchT = 0; catchT += ldt; if (catchT > 2) { catchT = 0; for (auto& up : ui.mods) if (up->m->def->type == "looper" && up->m->p[0].load() > 0.5f && up->snd[0].peaks.empty() && up->snd[0].id.empty()) catchSound(up.get(), true); } }   // HELD with nothing held yet: what came in

    if (dirty) { saveT -= ldt; if (saveT <= 0) { store.writeAutosave(autosaveData()); dirty = false; } }
    if (histDirty) { histT -= ldt; if (histT <= 0) { snapshot(); histDirty = false; } }
    // draw only when it's time: never while the window can't be seen; at the chosen rate when idle; at full speed while you work
    { const bool lensOn = ui.hasLens() || ui.hasScenes(), stageOn = lensOn || stWin != nullptr || findStage(ui.mods) != nullptr;   // a video playing (in the stage window or a STAGE module): at least 30 times a second, even with this window hidden
      const float every = away ? 1e9f : hidden && !stWin ? (lensOn ? 1.f / 30 : 1e9f) : (busyT > 0 || held || ui.typing()) ? 0.f : stageOn ? std::min(1.f / 30, 1.f / FPS[fpsIdx]) : 1.f / FPS[fpsIdx], since = (SDL_GetTicksNS() - last) / 1e9f;
      if (since < every) { SDL_WaitEventTimeout(nullptr, (Sint32)std::max(1.f, std::min(100.f, (every - since) * 1000))); continue; } }
    const Uint64 now = SDL_GetTicksNS(); const float dt = std::min(0.1f, (now - last) / 1e9f); last = now;
    if (W != canvas.W || H != canvas.H) canvas.resize(W, H);
    if (PW != pcv.W || PH != pcv.H) pcv.resize(PW, PH);
    canvas.fine = letters < 2 && scale >= 1.95f; canvas.letterCase = letters;   // below 2x: the classic ones (they'd be too small to read)
    pcv.fine = letters < 2 && pscale >= 1.95f; pcv.letterCase = letters;
    std::memcpy(pcv.pal, canvas.pal, sizeof pcv.pal); canvas.pal[CLEAR_PX] = 0; ui.patchCv = &pcv;
    ui.shiftHeld = (SDL_GetModState() & SDL_KMOD_SHIFT) != 0 || ui.stickyShift > 0;   // (the top bar's SHIFT counts as held)
    // STAGE: the clips there are (looked at every few seconds), each STAGE module's video small on the module, the players no one wants any more stopped
    if ((clipsT -= dt) <= 0) { clipsT = 3; clips = listVideos(videoDir); ui.stageClipNames.clear();
      for (auto& c : clips) { std::string n = c.substr(0, c.find_last_of('.')); for (auto& ch : n) ch = (char)std::toupper((unsigned char)ch); ui.stageClipNames.push_back(n); } }
    // SOURCE CAMERA: open the first camera while a STAGE wants it (the system may ask first), its newest picture each frame; shut it a few seconds after
    if (cam.wanted) { cam.idle = 0;
      if (!cam.c && (cam.retry -= dt) <= 0) { cam.retry = 3; cam.note.clear(); if (!cam.inited) cam.inited = SDL_InitSubSystem(SDL_INIT_CAMERA);
        int nc = 0; SDL_CameraID* ids = cam.inited ? SDL_GetCameras(&nc) : nullptr; if (ids && nc > 0) cam.c = SDL_OpenCamera(ids[0], nullptr); if (ids) SDL_free(ids);
        if (!cam.c) cam.note = "NO CAMERA FOUND"; }
      if (cam.c) { const SDL_CameraPermissionState ps = SDL_GetCameraPermissionState(cam.c);
        if (ps == SDL_CAMERA_PERMISSION_STATE_DENIED) cam.note = "THE CAMERA ISN'T ALLOWED: SEE YOUR SYSTEM'S PRIVACY SETTINGS"; else cam.note.clear();
        if (ps == SDL_CAMERA_PERMISSION_STATE_APPROVED) { Uint64 ts = 0; SDL_Surface* f = SDL_AcquireCameraFrame(cam.c, &ts);
          if (f) { SDL_Surface* cv = SDL_ConvertSurface(f, SDL_PIXELFORMAT_RGBA32); if (cv) { frameFromRGBA((const uint8_t*)cv->pixels, cv->w, cv->h, cv->pitch, cam.fr); SDL_DestroySurface(cv); } SDL_ReleaseCameraFrame(cam.c, f); } } } }
    else if (cam.c && (cam.idle += dt) > 3) { SDL_CloseCamera(cam.c); cam.c = nullptr; cam.fr = VideoFrame(); }
    cam.wanted = false;
    for (auto& kv : vids) kv.second.used = false;
    ui.stageOpen = stWin != nullptr;
    StageSrc srcNew, srcOld; UiMod* stNew = findStage(ui.mods); UiMod* stOld = curEng->blending() && blendStash.held ? findStage(blendStash.mods) : nullptr;
    if (stOld) srcOld = stageSrc(stOld, dt); if (stNew) srcNew = stageSrc(stNew, dt);   /* (a clip both use: this session's SPEED) */
    { std::set<int> live; for (UiMod* sm : {stNew}) if (sm) { live.insert(sm->m->id); Ui::StagePrev& sp = ui.stagePrev[sm->m->id]; sp.name = srcNew.name; sp.note = srcNew.note; sp.open = stWin != nullptr;
        if (srcNew.fr || srcNew.frB) { sp.w = 64; sp.h = 36; sp.px.resize(64 * 36); stagePicture(srcNew, 1, std::max(1, srcNew.pxB / std::max(1, srcNew.px)), 1.f, &trPrev, &trPrevB, canvas.pal, -1, sp.px.data(), 64, 36); } else { sp.w = sp.h = 0; sp.px.clear(); } }
      for (auto it = ui.stagePrev.begin(); it != ui.stagePrev.end();) if (!live.count(it->first)) it = ui.stagePrev.erase(it); else ++it; }
    for (auto it = vids.begin(); it != vids.end();) if (!it->second.used) it = vids.erase(it); else ++it;
    canvas.beginFrame(); pcv.beginFrame();
    // LENS: the video as it lies behind the patch on the stage (with no stage window: as if it were the patch's own size), for lenses to see
    { bool oldLens = false; if (stOld) for (auto& u : blendStash.mods) if (u->lens) oldLens = true;
      auto behind = [&](bool want, const StageSrc& s, StageTrail* a, StageTrail* b, int slot, Ui::LensBack& L) { if (!want || (!s.fr && !s.frB)) { L.W = L.H = 0; return; }
        int SW = PW, SH = PH; if (stWin) { int spw = 0, sph = 0; SDL_GetCurrentRenderOutputSize(stRen, &spw, &sph); if (spw > 0 && sph > 0) { const float ss = std::min((float)spw / PW, (float)sph / PH); SW = std::max(PW, (int)std::ceil(spw / ss)); SH = std::max(PH, (int)std::ceil(sph / ss)); } }
        L.W = SW; L.H = SH; L.ox = (SW - PW) / 2; L.oy = (SH - PH) / 2; L.px.resize((size_t)SW * SH); stagePicture(s, s.px, s.pxB, s.fade, a, b, pcv.pal, slot, L.px.data(), SW, SH); };
      behind(ui.hasLens(), srcNew, &trLens, &trLensB, 128, ui.lensBack); behind(oldLens, srcOld, &trLensO, &trLensOB, 192, ui.lensBackOld); if (curEng->blending()) ui.lensStashed(blendStash, dt); }
    ui.draw(canvas, dt);
    if (!tex || texW != W || texH != H) { if (tex) SDL_DestroyTexture(tex); tex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_STREAMING, W, H); SDL_SetTextureScaleMode(tex, SDL_SCALEMODE_PIXELART); texW = W; texH = H; }
    if (!ptex || ptexW != PW || ptexH != PH) { if (ptex) SDL_DestroyTexture(ptex); ptex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_STREAMING, PW, PH); SDL_SetTextureScaleMode(ptex, SDL_SCALEMODE_PIXELART); ptexW = PW; ptexH = PH; }
    SDL_UpdateTexture(ptex, nullptr, pcv.rgba.data(), PW * 4); SDL_UpdateTexture(tex, nullptr, canvas.rgba.data(), W * 4); SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_BLEND);
    SDL_SetRenderDrawColor(ren, 0, 0, 0, 255); SDL_RenderClear(ren);
    // the patch (at the zoom's scale) and its letters, then the top bar, menus and panels over it (at theirs) and their letters
    SDL_FRect pdst{0, 0, (float)(PW * pscale), (float)(PH * pscale)}; SDL_RenderTexture(ren, ptex, nullptr, &pdst);
    if (pcv.fine) drawLetters(ren, atlas, pcv, pscale, true);
    SDL_FRect dst{0, 0, (float)(W * scale), (float)(H * scale)}; SDL_RenderTexture(ren, tex, nullptr, &dst);
    if (canvas.fine) drawLetters(ren, atlas, canvas, scale, true);
    SDL_RenderPresent(ren);
    // the STAGE WINDOW: the patch as it was drawn (no top bar or menus), in the middle, scaled to fit; around and behind it the video
    if (stWin && snapW > 0 && snapH > 0 && (int)snapBuf.size() == snapW * snapH) {
      int spw = 0, sph = 0; SDL_GetCurrentRenderOutputSize(stRen, &spw, &sph);
      if (spw > 0 && sph > 0) {
        const float ss = std::min((float)spw / snapW, (float)sph / snapH); const int SW = std::max(snapW, (int)std::ceil(spw / ss)), SH = std::max(snapH, (int)std::ceil(sph / ss));
        if (stCv.W != SW || stCv.H != SH) stCv.resize(SW, SH);
        std::memcpy(stCv.pal, pcv.pal, sizeof stCv.pal); stCv.fine = pcv.fine; stCv.letterCase = canvas.letterCase;
        const size_t NN = (size_t)SW * SH; bgNew.resize(NN); bgOld.resize(NN); pasted.assign(NN, 0);
        const bool vid = srcNew.fr || srcOld.fr || srcNew.frB || srcOld.frB;
        stagePicture(srcNew, srcNew.px, srcNew.pxB, srcNew.fade, &trNew, &trNewB, stCv.pal, 128, bgNew.data(), SW, SH);   /* (its colours in 128 on; the last session's in 192 on) */
        if (stOld && ui.blendAt >= 0) { stagePicture(srcOld, srcOld.px, srcOld.pxB, srcOld.fade, &trOld, &trOldB, stCv.pal, 192, bgOld.data(), SW, SH); stageDissolve(bgOld.data(), bgNew.data(), ui.blendAt, stCv.buf.data(), SW, SH); }
        else std::memcpy(stCv.buf.data(), bgNew.data(), NN);
        // the patch on top: every pixel that isn't the background, and the whole of each module (a display's dark parts too).
        // While blending: the last session's patch too, dissolving into this one's (its letters until halfway, then this one's)
        const int ox = (SW - snapW) / 2, oy = (SH - snapH) / 2;
        // MODULES FOLDED: the stage window's patch drawn again with every module folded shut (your screen stays as it is)
        const bool folded = stageFoldAll;
        if (folded || ui.anyStageHidden()) {   /* (also: some modules hidden on stage) */ if (foldCv.W != snapW || foldCv.H != snapH) foldCv.resize(snapW, snapH); std::memcpy(foldCv.pal, canvas.pal, sizeof foldCv.pal); foldCv.fine = pcv.fine; foldCv.letterCase = canvas.letterCase;
          foldCv.beginFrame(); ui.drawPatch(foldCv, folded); snapBuf = foldCv.buf; snapStamp = foldCv.stamp; snapRuns = foldCv.runs; snapPrev = ui.stagePrevAt; }
        auto modMask = [&](const std::vector<std::unique_ptr<UiMod>>& ms, int vx, int vy) { std::vector<uint8_t> m((size_t)snapW * snapH, 0);
          std::vector<char> f0; for (auto& up : ms) { f0.push_back(up->fold); if (folded) up->fold = true; }
          for (auto& up : ms) { if (up->stageHide) continue; const Ui::Geom g = ui.geom(*up); const int x0 = std::max(0, up->x - vx), y0 = std::max(0, up->y - vy), x1 = std::min(snapW, up->x - vx + g.w), y1 = std::min(snapH, up->y - vy + g.h);
            for (int y = y0; y < y1; y++) std::memset(&m[(size_t)y * snapW + x0], 1, (size_t)std::max(0, x1 - x0)); } { size_t fi = 0; for (auto& up : ms) up->fold = f0[fi++] != 0; } return m; };
        const std::vector<uint8_t> inMod = modMask(ui.mods, ui.viewX, ui.viewY);
        for (size_t i = 0; i < snapBuf.size() && i < inMod.size(); i++) if (snapBuf[i] >= 128 && !inMod[i]) snapBuf[i] = 25;   // (the video shown inside LENS frames on your own screen: here the real one is behind)
        const bool two = blendStash.held && ui.blendAt >= 0 && !blendStash.mods.empty();
        std::vector<uint8_t> inOld;
        if (two) { if (oldCv.W != snapW || oldCv.H != snapH) oldCv.resize(snapW, snapH); std::memcpy(oldCv.pal, canvas.pal, sizeof oldCv.pal); oldCv.fine = pcv.fine; oldCv.letterCase = canvas.letterCase;
          oldCv.beginFrame(); ui.drawStashed(oldCv, blendStash, dt, folded); oldPrev = ui.stagePrevAt; inOld = modMask(blendStash.mods, blendStash.viewX, blendStash.viewY); }
        // the STAGE modules' small pictures aren't shown on the stage (the video's all round them): the module's own panel there instead
        // (only where it's still to be seen: not a module that's over it, nor a LENS frame's corner)
        auto hidePrev = [&](std::vector<uint8_t>& b, const std::vector<Ui::Rect>& rs, const std::vector<std::unique_ptr<UiMod>>& ms, int vx, int vy) { for (const auto& r : rs) { std::vector<SDL_Rect> over; bool past = false;
            for (auto& up : ms) { if (past && !up->stageHide) { const bool f0 = up->fold; if (folded) up->fold = true; const Ui::Geom g = ui.geom(*up); up->fold = f0; over.push_back({up->x - vx, up->y - vy, g.w, g.h}); } if (up->m->id == r.id) past = true; }
            for (int j = 0; j < r.h; j++) { const int y = r.y + j; if (y < 0 || y >= snapH) continue; for (int i = 0; i < r.w; i++) { const int x = r.x + i; if (x < 0 || x >= snapW) continue; bool cov = false; for (auto& o : over) if (x >= o.x && x < o.x + o.w && y >= o.y && y < o.y + o.h) { cov = true; break; } uint8_t& q = b[(size_t)y * snapW + x]; if (!cov && q == r.px[(size_t)j * r.w + i]) q = r.panel; } } } };
        hidePrev(snapBuf, snapPrev, ui.mods, ui.viewX, ui.viewY); if (two) hidePrev(oldCv.buf, oldPrev, blendStash.mods, blendStash.viewX, blendStash.viewY);
        // the letters dissolve too: each set shows only where its patch does (elsewhere marked as drawn over)
        if (two) { if (oldTxt.W != SW || oldTxt.H != SH) oldTxt.resize(SW, SH); std::memcpy(oldTxt.pal, stCv.pal, sizeof oldTxt.pal); oldTxt.letterCase = stCv.letterCase; oldTxt.fine = stCv.fine;
          std::fill(oldTxt.stamp.begin(), oldTxt.stamp.end(), 0u); oldTxt.runs = oldCv.runs; for (auto& r : oldTxt.runs) { r.x += ox; r.y += oy; } }
        std::fill(stCv.stamp.begin(), stCv.stamp.end(), 0u);
        for (int y = 0; y < snapH; y++) for (int x = 0; x < snapW; x++) { const size_t si = (size_t)y * snapW + x, di = (size_t)(y + oy) * SW + x + ox;
          const bool useNew = !two || stagePick(x + ox, y + oy, ui.blendAt);
          const uint8_t px = useNew ? snapBuf[si] : oldCv.buf[si]; const bool mod = useNew ? inMod[si] : inOld[si];
          if (px != 25 || mod) { stCv.buf[di] = px; pasted[di] = 1; }
          const uint32_t sn = snapStamp.size() == snapBuf.size() ? snapStamp[si] : 0;
          stCv.stamp[di] = useNew ? sn : 0xffffffffu; if (two) oldTxt.stamp[di] = useNew ? 0xffffffffu : oldCv.stamp[si]; }
        if (vid || two) for (int y = 1; y < SH - 1; y++) for (int x = 1; x < SW - 1; x++) { const size_t i = (size_t)y * SW + x; if (pasted[i]) continue;   // a dark edge round the patch, so it stands clear of the picture
          if (pasted[i - 1] || pasted[i + 1] || pasted[i - SW] || pasted[i + SW] || pasted[i - SW - 1] || pasted[i - SW + 1] || pasted[i + SW - 1] || pasted[i + SW + 1]) stCv.buf[i] = vid ? 26 : stCv.buf[i]; }
        stCv.runs = snapRuns; for (auto& r : stCv.runs) { r.x += ox; r.y += oy; }
        stCv.toRGBA();
        if (!stTex || stTexW != SW || stTexH != SH) { if (stTex) SDL_DestroyTexture(stTex); stTex = SDL_CreateTexture(stRen, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_STREAMING, SW, SH); SDL_SetTextureScaleMode(stTex, SDL_SCALEMODE_PIXELART); stTexW = SW; stTexH = SH; }
        SDL_UpdateTexture(stTex, nullptr, stCv.rgba.data(), SW * 4);
        SDL_SetRenderDrawColor(stRen, 0, 0, 0, 255); SDL_RenderClear(stRen);
        SDL_FRect sd{0, 0, SW * ss, SH * ss}; SDL_RenderTexture(stRen, stTex, nullptr, &sd);
        if (stCv.fine) drawLetters(stRen, stAtlas, stCv, ss, false, two ? &oldTxt : nullptr);
        // RECORD STAGE: start (at the window's size, at most 1280 across), then each frame as shown
        if (recWant && !stageRec.on()) { const float rs = std::min(1.f, 1280.f / spw); const std::string rd = videoDir + "Recordings/"; SDL_CreateDirectory(rd.c_str());
          SDL_Time tn = 0; SDL_DateTime dtm{}; SDL_GetCurrentTime(&tn); SDL_TimeToDateTime(tn, &dtm, true); char nm[64]; std::snprintf(nm, sizeof nm, "stage %04d-%02d-%02d %02d.%02d.%02d.mp4", dtm.year, dtm.month, dtm.day, dtm.hour, dtm.minute, dtm.second);
          if (stageRec.start(ffmpegAt, rd + nm, (int)(spw * rs), (int)(sph * rs))) ui.status("RECORDING THE STAGE WINDOW: PRESS RECORD STAGE AGAIN TO STOP", 4); else { ui.status("COULD NOT START FFMPEG TO RECORD", 6); recWant = false; } }
        if (stageRec.on()) { if (SDL_Surface* sf = SDL_RenderReadPixels(stRen, nullptr)) { if (SDL_Surface* c = SDL_ConvertSurface(sf, SDL_PIXELFORMAT_RGB24)) { stageRec.frame((const uint8_t*)c->pixels, c->pitch, c->w, c->h, dt); SDL_DestroySurface(c); } SDL_DestroySurface(sf); } }
        SDL_RenderPresent(stRen); } }
  }
  store.writeAutosave(autosaveData());
  if (rec.on()) rec.stop(*curEng);
  if (ui.pad) savePad();
  if (bl.th.joinable()) bl.th.join();
  capture.stop(); sound.stop(); if (gCtxOk) ma_context_uninit(&gCtx);
  { std::lock_guard<std::mutex> l(job.mx); job.stop = true; job.cv.notify_one(); } if (infoThread.joinable()) infoThread.join();
  stageRec.stop(); stageClose(); vids.clear(); if (cam.c) SDL_CloseCamera(cam.c);
  SDL_DestroyTexture(tex); SDL_DestroyRenderer(ren); SDL_DestroyWindow(win); SDL_Quit();
  if (PHONE) std::_Exit(0);   // (Android would keep what's left of it, and start the next one on top)
  return 0;
}
