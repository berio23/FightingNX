// fnc-nx (2026-12-11): FightingNX's studio intro (fnc_intro.h). A thread decodes the video of app/intro/intro.fnxi
// (tools/make_intro.py: 960x540 YUV 4:2:0 frames, each the change from the one before, zstd) in step with the song,
// which the audio output mixes in over the game's (rex/audio/host_mix.h). The UI thread draws the latest frame full
// screen on the overlay's foreground list, fades it to black at the end and closes. The game starts only then, so its
// own logos follow the intro instead of playing under it.

#include "fnc/fnc_intro.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include <imgui.h>
#include <zstd.h>

#include <rex/audio/host_mix.h>
#include <rex/cvar.h>
#include <rex/logging.h>
#include <rex/platform.h>
#include <rex/ui/imgui_dialog.h>
#include <rex/ui/imgui_drawer.h>
#include <rex/ui/immediate_drawer.h>

REXCVAR_DEFINE_BOOL(fnc_intro, true, "Game",
                    "FightingNX's intro (berio23, the GitHub page) with its song before the game's logos; false "
                    "skips it")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

#if REX_PLATFORM_SWITCH
// The intro, in the NRO's read-only data (FNC_INTRO_PATH: app/CMakeLists.txt).
__asm__(".section .rodata.fnc_intro,\"a\"\n"
        ".global g_fnc_intro\n"
        ".type g_fnc_intro, %object\n"
        ".balign 16\n"
        "g_fnc_intro:\n"
        ".incbin \"" FNC_INTRO_PATH "\"\n"
        ".global g_fnc_intro_end\n"
        "g_fnc_intro_end:\n"
        ".previous\n");
extern "C" const uint8_t g_fnc_intro[];
extern "C" const uint8_t g_fnc_intro_end[];
#endif

namespace fnc_intro {
namespace {

using Clock = std::chrono::steady_clock;

struct Header {
  char magic[4];
  uint32_t version, width, height, frames, fps, fade_start_ms, fade_ms, audio_rate, audio_frames, audio_bytes, end_ms;
};
static_assert(sizeof(Header) == 48);

constexpr uint64_t kRate = 48000;
constexpr uint64_t kDuckRampFrames = kRate / 4;  // the game's sound comes back over 0.25 s after the intro

enum State : int { kIdle, kPlaying, kDone };

struct Intro {
  std::vector<uint8_t> file;  // PC: read from FNC_INTRO_PATH
  const uint8_t* data = nullptr;
  size_t size = 0;
  Header h{};
  const uint32_t* sizes = nullptr;
  const uint8_t* frames = nullptr;
  const uint8_t* audio = nullptr;

  std::vector<int16_t> pcm;
  uint64_t audio_end = 0;  // output frames the host mix runs for: end_ms and the duck ramp
  std::atomic<uint64_t> mixed{0};
  std::atomic<bool> audio_on{false};
  std::atomic<bool> clock_started{false};
  Clock::time_point start{};

  std::atomic<int> state{kIdle};
  std::mutex done_mutex;
  std::condition_variable done_cv;

  std::mutex frame_mutex;  // the latest frame for the UI thread
  std::vector<uint8_t> rgba;
  int rgba_index = -1;
};

Intro& I() {
  static Intro intro;
  return intro;
}

bool Load(Intro& s) {
#if REX_PLATFORM_SWITCH
  s.data = g_fnc_intro;
  s.size = size_t(g_fnc_intro_end - g_fnc_intro);
#else
  std::ifstream in(FNC_INTRO_PATH, std::ios::binary);
  if (!in) return false;
  s.file.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
  s.data = s.file.data();
  s.size = s.file.size();
#endif
  if (s.size < sizeof(Header)) return false;
  std::memcpy(&s.h, s.data, sizeof(Header));
  const Header& h = s.h;
  if (std::memcmp(h.magic, "FNXI", 4) != 0 || h.version != 1 || h.frames == 0 || h.fps == 0 || h.width % 2 ||
      h.height % 2 || h.audio_rate != kRate)
    return false;
  size_t pos = sizeof(Header) + size_t(h.frames) * 4;
  if (pos > s.size) return false;
  s.sizes = reinterpret_cast<const uint32_t*>(s.data + sizeof(Header));
  s.frames = s.data + pos;
  for (uint32_t i = 0; i < h.frames; ++i) pos += s.sizes[i];
  if (pos + h.audio_bytes != s.size) return false;
  s.audio = s.data + pos;
  s.audio_end = uint64_t(h.end_ms) * kRate / 1000 + kDuckRampFrames;
  return true;
}

// Milliseconds into the intro: the song's position while it plays (the picture follows the sound), the wall clock
// otherwise, and never far behind the wall clock should the output stall.
double NowMs(Intro& s) {
  if (!s.clock_started.load(std::memory_order_acquire)) return -1.0;
  const double wall = std::chrono::duration<double, std::milli>(Clock::now() - s.start).count();
  if (!s.audio_on.load(std::memory_order_acquire)) return wall;
  const double song = double(s.mixed.load(std::memory_order_relaxed)) * 1000.0 / kRate;
  return std::max(song, wall - 250.0);
}

// The audio output thread: the song over the game's sound, which is silent while the intro plays and comes back
// over kDuckRampFrames after it.
void Mix(float* stereo, uint32_t frames) {
  Intro& s = I();
  const uint64_t pos = s.mixed.load(std::memory_order_relaxed);
  const uint64_t song_frames = s.pcm.size() / 2;
  const uint64_t intro_end = s.audio_end - kDuckRampFrames;
  for (uint32_t i = 0; i < frames; ++i) {
    const uint64_t p = pos + i;
    const float game = p < intro_end ? 0.0f : std::min(1.0f, float(p - intro_end) / float(kDuckRampFrames));
    float l = stereo[i * 2] * game, r = stereo[i * 2 + 1] * game;
    if (p < song_frames) {
      l += float(s.pcm[p * 2]) * (1.0f / 32768.0f);
      r += float(s.pcm[p * 2 + 1]) * (1.0f / 32768.0f);
    }
    stereo[i * 2] = l;
    stereo[i * 2 + 1] = r;
  }
  s.mixed.store(pos + frames, std::memory_order_relaxed);
}

// BT.601, limited range (what make_intro.py writes).
void ToRgba(const uint8_t* yuv, uint32_t w, uint32_t h, uint8_t* out) {
  const uint8_t* ys = yuv;
  const uint8_t* us = yuv + size_t(w) * h;
  const uint8_t* vs = us + size_t(w / 2) * (h / 2);
  const auto clamp = [](int v) { return uint8_t(v < 0 ? 0 : v > 255 ? 255 : v); };
  for (uint32_t y = 0; y < h; ++y) {
    const uint8_t* yrow = ys + size_t(y) * w;
    const uint8_t* urow = us + size_t(y / 2) * (w / 2);
    const uint8_t* vrow = vs + size_t(y / 2) * (w / 2);
    uint8_t* o = out + size_t(y) * w * 4;
    for (uint32_t x = 0; x < w; ++x) {
      const int c = 298 * (int(yrow[x]) - 16) + 128;
      const int d = int(urow[x / 2]) - 128, e = int(vrow[x / 2]) - 128;
      o[0] = clamp((c + 409 * e) >> 8);
      o[1] = clamp((c - 100 * d - 208 * e) >> 8);
      o[2] = clamp((c + 516 * d) >> 8);
      o[3] = 255;
      o += 4;
    }
  }
}

void Finish(Intro& s) {
  {
    std::lock_guard lock(s.done_mutex);
    s.state.store(kDone, std::memory_order_release);
  }
  s.done_cv.notify_all();
}

void Run() {
  Intro& s = I();
  const Header& h = s.h;
  const size_t frame_bytes = size_t(h.width) * h.height * 3 / 2;

  s.pcm.resize(size_t(h.audio_frames) * 2);
  const size_t pcm_bytes = s.pcm.size() * 2;
  if (ZSTD_decompress(s.pcm.data(), pcm_bytes, s.audio, h.audio_bytes) != pcm_bytes) {
    REXLOG_WARN("[intro] the song does not decompress; the intro plays without it");
    s.pcm.clear();
  }

  // The frames apply in order: each adds its change (mod 256) to the one before.
  std::vector<uint8_t> yuv(frame_bytes, 0), residual(frame_bytes), rgba(size_t(h.width) * h.height * 4);
  const uint8_t* next = s.frames;
  uint32_t decoded = 0;  // frames applied
  const auto apply = [&]() {
    const uint32_t n = s.sizes[decoded];
    if (ZSTD_decompress(residual.data(), frame_bytes, next, n) == frame_bytes)
      for (size_t i = 0; i < frame_bytes; ++i) yuv[i] = uint8_t(yuv[i] + residual[i]);
    next += n;
    ++decoded;
  };
  const auto publish = [&]() {
    ToRgba(yuv.data(), h.width, h.height, rgba.data());
    std::lock_guard lock(s.frame_mutex);
    s.rgba.swap(rgba);
    if (rgba.size() != s.rgba.size()) rgba.resize(s.rgba.size());
    s.rgba_index = int(decoded) - 1;
  };
  apply();
  publish();

  // The Switch's output only plays once something opened it: the game does when it makes its first voice, about
  // two seconds after this. Open it now, so the song starts with the picture.
  // The audio system may not exist yet (the runtime is made after the dialogs): wait up to 10 s, which the game
  // cannot outrun (it starts after the intro). Only the Switch's output mixes the host's sound (the PC bench: silent).
  bool audio = false;
  if (!s.pcm.empty() && REX_PLATFORM_SWITCH) {
    for (int tries = 0; tries < 200 && !audio; ++tries) {
      audio = rex::audio::StartHostMixOutput();
      if (!audio) std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    if (!audio) REXLOG_INFO("[intro] no audio output that plays the song: the intro plays without it");
  }
  if (audio) {
    rex::audio::SetHostMix(&Mix);
    s.audio_on.store(true, std::memory_order_release);
  }
  s.start = Clock::now();
  s.clock_started.store(true, std::memory_order_release);
  REXLOG_INFO("[intro] playing: {} frames {}x{} at {} fps, song {}", h.frames, h.width, h.height, h.fps,
              audio ? "on" : "off");

  for (;;) {
    const double t = NowMs(s);
    if (t >= h.end_ms) break;
    const uint32_t target = std::min<uint32_t>(h.frames, uint32_t(t * h.fps / 1000.0) + 1);
    if (target > decoded) {
      while (decoded < target) apply();
      publish();
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(4));
  }
  REXLOG_INFO("[intro] done after {:.0f} ms", NowMs(s));
  Finish(s);

  if (audio) {
    // The game's sound back to full, then the output without the intro.
    const auto deadline = Clock::now() + std::chrono::seconds(2);
    while (s.mixed.load(std::memory_order_relaxed) < s.audio_end && Clock::now() < deadline)
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    rex::audio::SetHostMix(nullptr);
  }
}

// Full screen, over everything else of the overlay; closes itself (Close deletes it) when the intro is done.
class IntroDialog final : public rex::ui::ImGuiDialog {
 public:
  explicit IntroDialog(rex::ui::ImGuiDrawer* drawer) : rex::ui::ImGuiDialog(drawer) {}

 protected:
  void OnDraw(ImGuiIO& io) override {
    Intro& s = I();
    if (s.state.load(std::memory_order_acquire) == kDone) {
      texture_.reset();
      Close();
      return;
    }
    const Header& h = s.h;
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    const ImVec2 screen = io.DisplaySize;
    dl->AddRectFilled(ImVec2(0, 0), screen, IM_COL32(0, 0, 0, 255));

    {
      std::lock_guard lock(s.frame_mutex);
      if (s.rgba_index != shown_ && !s.rgba.empty()) {
        if (rex::ui::ImmediateDrawer* drawer = imgui_drawer()->immediate_drawer()) {
          texture_ = drawer->CreateTexture(h.width, h.height, rex::ui::ImmediateTextureFilter::kLinear, false,
                                           s.rgba.data());
          shown_ = s.rgba_index;
        }
      }
    }
    const double t = NowMs(s);
    if (!texture_ || t < 0.0) return;

    const float scale = std::min(screen.x / float(h.width), screen.y / float(h.height));
    const float w = float(h.width) * scale, ht = float(h.height) * scale;
    const ImVec2 p0((screen.x - w) * 0.5f, (screen.y - ht) * 0.5f);
    const ImVec2 p1(p0.x + w, p0.y + ht);
    dl->AddImage(ImTextureID(reinterpret_cast<uintptr_t>(texture_.get())), p0, p1);

    // The end: the last frame fades to black (smoothstep).
    float k = float((t - h.fade_start_ms) / std::max<uint32_t>(h.fade_ms, 1));
    k = std::clamp(k, 0.0f, 1.0f);
    k = k * k * (3.0f - 2.0f * k);
    if (k > 0.0f) dl->AddRectFilled(ImVec2(0, 0), screen, IM_COL32(0, 0, 0, int(k * 255.0f + 0.5f)));
  }

 private:
  std::unique_ptr<rex::ui::ImmediateTexture> texture_;
  int shown_ = -1;
};

}  // namespace

void Install(rex::ui::ImGuiDrawer* drawer) {
  Intro& s = I();
  if (s.state.load() != kIdle || !REXCVAR_GET(fnc_intro)) return;
  if (!Load(s)) {
    REXLOG_WARN("[intro] {} is missing or not an intro file: no intro", FNC_INTRO_PATH);
    return;
  }
  s.state.store(kPlaying, std::memory_order_release);
  new IntroDialog(drawer);  // registers itself with the drawer
  // Never joined nor destroyed: libnx has no pthread_detach (std::thread::detach throws "Function not implemented").
  static std::thread* const runner = new std::thread(Run);
  (void)runner;
}

void WaitBeforeGuestStart() {
  Intro& s = I();
  if (s.state.load(std::memory_order_acquire) != kPlaying) return;
  const auto t0 = Clock::now();
  std::unique_lock lock(s.done_mutex);
  // Bounded: the intro must never keep the game from starting.
  s.done_cv.wait_for(lock, std::chrono::milliseconds(s.h.end_ms + 8000),
                     [&] { return s.state.load(std::memory_order_acquire) == kDone; });
  REXLOG_INFO("[intro] the game started after waiting {} ms for the intro",
              std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t0).count());
}

}  // namespace fnc_intro
