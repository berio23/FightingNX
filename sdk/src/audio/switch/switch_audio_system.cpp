/**
 * @file        audio/switch/switch_audio_system.cpp
 * @brief       Audio output for Nintendo Switch through libnx audout
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#include <rex/audio/switch/switch_audio_system.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <string>

#include <rex/assert.h>
#include <rex/audio/conversion.h>
#include <rex/audio/flags.h>
#include <rex/audio/host_mix.h>  // fnc-nx (2026-12-11)
#include <rex/cvar.h>
#include <rex/logging.h>

#include <switch.h>
#if defined(__aarch64__)
#include <arm_neon.h>
#endif

// Passive counters: the audio thread neither writes reports nor pauses the game.
extern "C" void RexSwitchPerfAdd(unsigned id, u64 value);
extern "C" void RexSwitchPerfMax(unsigned id, u64 value);

REXCVAR_DEFINE_BOOL(audio_mute, false, "Audio", "Mute audio output");
REXCVAR_DEFINE_BOOL(audio_switch_pump, true, "Audio",
                    "Ask the game for one frame every 5.333 ms (187.5 Hz pump, like "
                    "MarathonRecomp-NX) instead of 4 in a row when each audout buffer is consumed, which "
                    "left the game's audio server voice without a packet (robotic audio); "
                    "read when the audio is opened");
REXCVAR_DEFINE_INT32(audio_switch_frames_in_queue, 10, "Audio",
                     "With audio_switch_pump: game frames kept queued before audout "
                     "(cushion; 10 = 53 ms, 6 up to build 105). A longer queue lets the game wait without cutting the "
                     "output, at the cost of latency: sa2_audio_wait_server_ms waits up to 30 ms; read "
                     "when the audio is opened");
REXCVAR_DEFINE_BOOL(audio_switch_conceal_gaps, false, "Audio",
                    "Smooth silent 256-sample gaps in the stereo mix with one block of lookahead");
REXCVAR_DEFINE_BOOL(fnc_audio_retry_silent_frames, false, "Audio",
                    "Sanitize mixer samples and retry brief dropouts while the Switch has buffered audio")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

namespace rex::audio::nx {

namespace {

// Guest frames per audout buffer, and buffers kept queued in the device.
// 4 frames are 1024 samples (21.3 ms), the block size MarathonRecomp-NX found
// to be safe on the shared cores; three buffers cap the latency at ~64 ms.
constexpr uint32_t kFramesPerBuffer = 4;
constexpr uint32_t kBufferCount = 3;
constexpr uint32_t kBufferSamples = kFramesPerBuffer * SwitchAudioDriver::kChannelSamples;
constexpr uint32_t kBufferBytes = kBufferSamples * 2 * sizeof(s16);
// audout wants page-aligned sample memory.
constexpr uint32_t kBufferAllocBytes = (kBufferBytes + 0xFFF) & ~0xFFFu;

// Above guest threads (0x3B) so the device is never starved, like the audio
// pump of MarathonRecomp-NX (0x2B).
constexpr int kOutputThreadPriority = 0x2B;
constexpr size_t kOutputThreadStack = 0x10000;
// Bounded so the thread notices shutdown even if the device stops releasing.
constexpr u64 kWaitTimeoutNs = 100'000'000;
constexpr u64 kRetryTimeoutNs = 5'000'000;
// audio_switch_pump: one frame (256 samples) every 5.333 ms with absolute deadlines. With this many
// frames queued or fewer, another one is requested on each tick, and below the minimum one more is
// requested to catch up (the system clock and the audio clock do not match exactly).
constexpr size_t kTargetQueuedFrames = 6;
constexpr size_t kMinQueuedFrames = 2;
constexpr unsigned kMaxSilentRetries = 2;

// Mixer samples are still big-endian here. Drop NaNs and infinities per channel
// so one invalid channel cannot mute a whole stereo sample during the downmix.
bool SanitizeMixerFrame(float* frame) {
  constexpr uint32_t kExponentMask = rex::byte_swap(uint32_t{0x7F800000});
  constexpr uint32_t kMagnitudeMask = rex::byte_swap(uint32_t{0x7FFFFFFF});
  uint32_t valid_magnitude = 0;
  for (size_t i = 0; i < SwitchAudioDriver::kFrameSamples; ++i) {
    const auto sample = std::bit_cast<uint32_t>(frame[i]);
    if ((sample & kExponentMask) == kExponentMask) {
      frame[i] = 0.0f;
    } else {
      valid_magnitude |= sample & kMagnitudeMask;
    }
  }
  return valid_magnitude == 0;
}

// The fight mixer can hand us a whole silent block between two active blocks.
// A reflected, tapered copy of each neighboring block joins the waveforms
// without changing active PCM or the playback rate. A longer silence still
// goes quiet after the first block and ramps back in on the last block.
class AudioGapConcealer {
 public:
  bool Process(int16_t* samples, uint32_t* concealed_blocks = nullptr) {
    bool nonzero = false;
    uint32_t concealed = 0;
    for (size_t frame = 0; frame < kFramesPerBuffer; ++frame, samples += kBlockSize) {
      Block next;
      std::copy_n(samples, kBlockSize, next.begin());
      const bool next_active = std::any_of(next.begin(), next.end(), [](int16_t s) { return s != 0; });
      if (pending_active_) {
        std::copy(pending_.begin(), pending_.end(), samples);
        previous_ = pending_;
        nonzero = true;
      } else if (previous_active_ || next_active) {
        ++concealed;
        for (size_t i = 0; i < kBlockSize; i += 2) {
          const size_t mirrored = kBlockSize - 2 - i;
          const float position = float(i) / float(kBlockSize - 2);
          const float weight = position * position * (3.0f - 2.0f * position);
          for (size_t channel = 0; channel < 2; ++channel) {
            const float tail = previous_active_ ? previous_[mirrored + channel] : 0;
            const float head = next_active ? next[mirrored + channel] : 0;
            const auto value = static_cast<int16_t>(std::lrint(std::lerp(tail, head, weight)));
            samples[i + channel] = value;
            nonzero |= value != 0;
          }
        }
      } else {
        std::fill_n(samples, kBlockSize, int16_t{0});
      }
      previous_active_ = pending_active_;
      pending_ = next;
      pending_active_ = next_active;
    }
    if (concealed_blocks) {
      *concealed_blocks = concealed;
    }
    return nonzero;
  }

  void Reset() {
    previous_active_ = false;
    pending_active_ = false;
  }

 private:
  static constexpr size_t kBlockSize = SwitchAudioDriver::kChannelSamples * 2;
  using Block = std::array<int16_t, kBlockSize>;
  Block previous_{};
  Block pending_{};
  bool previous_active_ = false;
  bool pending_active_ = false;
};

}  // namespace

/* --- driver ------------------------------------------------------------------ */

SwitchAudioDriver::SwitchAudioDriver(memory::Memory* memory, rex::thread::Semaphore* semaphore,
                                     bool retry_silent_frames)
    : AudioDriver(memory), semaphore_(semaphore), retry_silent_frames_(retry_silent_frames) {}

SwitchAudioDriver::~SwitchAudioDriver() {
  std::lock_guard<std::mutex> guard(frames_mutex_);
  if (retry_silent_frames_) {
    REXLOG_INFO("[fnc audio] requested replacements for {} silent mixer blocks", silent_frames_retried_);
  }
  while (!frames_unused_.empty()) {
    delete[] frames_unused_.top();
    frames_unused_.pop();
  }
  while (!frames_queued_.empty()) {
    delete[] frames_queued_.front();
    frames_queued_.pop();
  }
}

void SwitchAudioDriver::SubmitFrame(uint32_t frame_ptr) {
  // Runs inside the guest callback while it holds the global critical region:
  // copy and return, never block on the device.
  const auto input_frame = memory_->TranslateVirtual<float*>(frame_ptr);
  float* output_frame;
  {
    std::lock_guard<std::mutex> guard(frames_mutex_);
    if (frames_unused_.empty()) {
      output_frame = new float[kFrameSamples];
    } else {
      output_frame = frames_unused_.top();
      frames_unused_.pop();
    }
  }
  std::memcpy(output_frame, input_frame, kFrameSamples * sizeof(float));
  const bool silent = retry_silent_frames_ && SanitizeMixerFrame(output_frame);
  {
    std::lock_guard<std::mutex> guard(frames_mutex_);
    if (!retry_silent_frames_) {
      frames_queued_.push(output_frame);
      return;
    }
    // During a short dropout the mixer can continue the interrupted waveform on its next
    // callback. Retry while a whole buffer remains queued, at most twice after real PCM.
    // A sustained pause, or a draining queue, must still be served at the device rate.
    if (silent && silent_retries_left_ && frames_queued_.size() >= kFramesPerBuffer) {
      --silent_retries_left_;
      ++silent_frames_retried_;
      frames_unused_.push(output_frame);
    } else {
      silent_retries_left_ = silent ? 0 : kMaxSilentRetries;
      frames_queued_.push(output_frame);
      return;
    }
  }
  RequestFrame();
}

bool SwitchAudioDriver::MixFrameInto(float* stereo_out, const StereoFold& fold, float gain,
                                     bool release) {
  float* frame;
  {
    std::lock_guard<std::mutex> guard(frames_mutex_);
    if (frames_queued_.empty()) {
      return false;
    }
    frame = frames_queued_.front();
    frames_queued_.pop();
  }
  conversion::sequential_6_BE_to_interleaved_2_LE_accumulate(stereo_out, frame, kChannelSamples,
                                                             fold, gain);
  {
    std::lock_guard<std::mutex> guard(frames_mutex_);
    frames_unused_.push(frame);
  }
  // Exactly one release per frame really consumed: that is what lets the guest
  // render the next one. With audio_switch_pump, PumpTick requests them at a fixed rate.
  if (release) {
    auto released = semaphore_->Release(1, nullptr);
    assert_true(released);
  }
  return true;
}

size_t SwitchAudioDriver::QueuedFrames() {
  std::lock_guard<std::mutex> guard(frames_mutex_);
  return frames_queued_.size();
}

void SwitchAudioDriver::RequestFrame() {
  // The semaphore has a maximum: if the game does not serve the requests, the excess ones are lost.
  semaphore_->Release(1, nullptr);
}

/* --- system ------------------------------------------------------------------ */

struct SwitchAudioSystem::Output {
  Thread thread{};
  bool thread_created = false;
  bool thread_started = false;
  std::atomic<bool> running{false};
  bool pump = false;  // audio_switch_pump, read when audio is opened
  bool conceal_gaps = false;
  size_t frames_in_queue = kTargetQueuedFrames;  // audio_switch_frames_in_queue, read when audio is opened
  bool audout_initialized = false;
  bool audout_started = false;
  std::array<AudioOutBuffer, kBufferCount> buffers{};
  std::array<s16*, kBufferCount> samples{};
  std::array<float, kBufferSamples * 2> mix{};
  AudioGapConcealer gap_concealer;
  // Output-thread-only 10s telemetry: counts raw 256-sample silent blocks & mid-audio dropouts
  // before gap concealment so regressions cannot hide behind 4-block audout averages or concealment.
  u64 diag_last_report_tick = 0;
  uint32_t diag_mixed = 0;
  uint32_t diag_missing = 0;
  uint32_t diag_silent_raw = 0;
  uint32_t diag_dropouts_raw = 0;
  uint32_t diag_dropout_blocks_raw = 0;
  uint32_t diag_max_dropout_run = 0;
  uint32_t diag_concealed = 0;
  uint32_t diag_current_silent_run = 0;
  bool diag_seen_active = false;
  uint32_t diag_q_min = UINT32_MAX;
  uint32_t diag_q_max = 0;
};

std::unique_ptr<AudioSystem> SwitchAudioSystem::Create(
    runtime::FunctionDispatcher* function_dispatcher) {
  return std::make_unique<SwitchAudioSystem>(function_dispatcher);
}

namespace {
// fnc-nx (2026-12-11): the system rex::audio::StartHostMixOutput opens (host_mix.h).
std::atomic<SwitchAudioSystem*> g_host_mix_system{nullptr};
}  // namespace

SwitchAudioSystem::SwitchAudioSystem(runtime::FunctionDispatcher* function_dispatcher)
    : AudioSystem(function_dispatcher) {
  g_host_mix_system.store(this, std::memory_order_release);
  rex::audio::SetHostMixStarter([] {
    SwitchAudioSystem* system = g_host_mix_system.load(std::memory_order_acquire);
    return system && system->EnsureOutput();
  });
}

SwitchAudioSystem::~SwitchAudioSystem() {
  rex::audio::SetHostMixStarter(nullptr);
  g_host_mix_system.store(nullptr, std::memory_order_release);
  StopOutput();
}

bool SwitchAudioSystem::EnsureOutput() {
  std::lock_guard<std::mutex> guard(output_start_mutex_);
  return output_ || StartOutput();
}

X_STATUS SwitchAudioSystem::CreateDriver([[maybe_unused]] size_t index,
                                         rex::thread::Semaphore* semaphore,
                                         AudioDriver** out_driver) {
  assert_not_null(out_driver);
  // The device opens with the first client and then stays open, playing
  // silence while nobody renders.
  if (!EnsureOutput()) {
    return X_STATUS_UNSUCCESSFUL;
  }
  auto driver = new SwitchAudioDriver(memory_, semaphore,
                                      output_->pump && REXCVAR_GET(fnc_audio_retry_silent_frames));
  {
    std::lock_guard<std::mutex> guard(drivers_mutex_);
    drivers_.push_back(driver);
  }
  *out_driver = driver;
  return X_STATUS_SUCCESS;
}

void SwitchAudioSystem::DestroyDriver(AudioDriver* driver) {
  assert_not_null(driver);
  auto switch_driver = static_cast<SwitchAudioDriver*>(driver);
  {
    std::lock_guard<std::mutex> guard(drivers_mutex_);
    drivers_.erase(std::remove(drivers_.begin(), drivers_.end(), switch_driver), drivers_.end());
  }
  delete switch_driver;
}

bool SwitchAudioSystem::StartOutput() {
  auto output = std::make_unique<Output>();
  output->pump = REXCVAR_GET(audio_switch_pump);
  output->conceal_gaps = REXCVAR_GET(audio_switch_conceal_gaps);
  output->frames_in_queue = static_cast<size_t>(std::clamp(REXCVAR_GET(audio_switch_frames_in_queue), 2, 32));
  REXLOG_INFO("SwitchAudioSystem: 187.5 Hz pump {}, {} frames queued, gap concealment {}",
              output->pump ? "active" : "off", output->frames_in_queue,
              output->conceal_gaps ? "on" : "off");

  Result rc = audoutInitialize();
  if (R_FAILED(rc)) {
    REXLOG_ERROR("SwitchAudioSystem: audoutInitialize failed: 0x{:08X}", rc);
    return false;
  }
  output->audout_initialized = true;
  REXLOG_INFO("SwitchAudioSystem: audout {} Hz, {} channels, PCM format {}",
              audoutGetSampleRate(), audoutGetChannelCount(), int(audoutGetPcmFormat()));
  if (audoutGetSampleRate() != 48000 || audoutGetChannelCount() != 2 ||
      audoutGetPcmFormat() != PcmFormat_Int16) {
    REXLOG_ERROR("SwitchAudioSystem: unexpected audout format");
    audoutExit();
    return false;
  }

  for (size_t i = 0; i < kBufferCount; ++i) {
    output->samples[i] = static_cast<s16*>(std::aligned_alloc(0x1000, kBufferAllocBytes));
    if (!output->samples[i]) {
      REXLOG_ERROR("SwitchAudioSystem: out of memory for audio buffers");
      output_ = std::move(output);
      StopOutput();
      return false;
    }
    std::memset(output->samples[i], 0, kBufferAllocBytes);
    AudioOutBuffer& buffer = output->buffers[i];
    buffer.next = nullptr;
    buffer.buffer = output->samples[i];
    buffer.buffer_size = kBufferAllocBytes;
    buffer.data_size = kBufferBytes;
    buffer.data_offset = 0;
  }

  rc = audoutStartAudioOut();
  if (R_FAILED(rc)) {
    REXLOG_ERROR("SwitchAudioSystem: audoutStartAudioOut failed: 0x{:08X}", rc);
    output_ = std::move(output);
    StopOutput();
    return false;
  }
  output->audout_started = true;

  output_ = std::move(output);
  output_->running = true;
  rc = threadCreate(
      &output_->thread,
      [](void* arg) { static_cast<SwitchAudioSystem*>(arg)->OutputThreadMain(); }, this, nullptr,
      kOutputThreadStack, kOutputThreadPriority, -2);
  if (R_FAILED(rc)) {
    REXLOG_ERROR("SwitchAudioSystem: threadCreate failed: 0x{:08X}", rc);
    output_->running = false;
    StopOutput();
    return false;
  }
  output_->thread_created = true;
  rc = threadStart(&output_->thread);
  if (R_FAILED(rc)) {
    REXLOG_ERROR("SwitchAudioSystem: threadStart failed: 0x{:08X}", rc);
    output_->running = false;
    StopOutput();
    return false;
  }
  output_->thread_started = true;
  return true;
}

void SwitchAudioSystem::StopOutput() {
  if (!output_) {
    return;
  }
  output_->running = false;
  if (output_->thread_started) {
    threadWaitForExit(&output_->thread);
  }
  if (output_->thread_created) {
    threadClose(&output_->thread);
  }
  if (output_->audout_started) {
    audoutStopAudioOut();
  }
  if (output_->audout_initialized) {
    audoutExit();
  }
  for (s16* samples : output_->samples) {
    std::free(samples);
  }
  output_.reset();
}

// fnc-nx (2026-11-21): the console's output, as it goes to audout, saved to a WAV (16-bit stereo, 48 kHz) the way
// the SDL driver's audio_dump_output_s does on the PC, so a console recording can be compared with the PC's. The
// first console test of FNC played static on the Switch with the pump delivering every buffer (no request without
// data, no clipping, peak 0.55), so the samples themselves are the question. Collected in memory, written once.
REXCVAR_DEFINE_INT32(audio_dump_output_s, 0, "Audio",
                     "Seconds of the console's audio output saved to audio_dump_output_path (0 = none)");
REXCVAR_DEFINE_INT32(audio_dump_output_from_s, 0, "Audio", "Seconds of output skipped before the dump starts");
REXCVAR_DEFINE_STRING(audio_dump_output_path, "logs/audio_output.wav", "Audio",
                      "Where the console's audio dump goes (relative to the NRO's folder)");

void SwitchAudioSystem::DumpOutput(const int16_t* samples, size_t count) {
  const int32_t seconds = REXCVAR_GET(audio_dump_output_s);
  if (seconds <= 0 || dump_written_) {
    return;
  }
  const uint64_t skip = uint64_t(std::max(REXCVAR_GET(audio_dump_output_from_s), 0)) * 48000 * 2;
  if (dump_skipped_ < skip) {
    dump_skipped_ += count;
    return;
  }
  const size_t want = size_t(seconds) * 48000 * 2;
  dump_.insert(dump_.end(), samples, samples + std::min(count, want - std::min(want, dump_.size())));
  if (dump_.size() < want) {
    return;
  }
  dump_written_ = true;
  const std::string path = REXCVAR_GET(audio_dump_output_path);
  FILE* file = std::fopen(path.c_str(), "wb");
  if (!file) {
    REXLOG_WARN("SwitchAudioSystem: audio dump: cannot open {}", path);
    dump_ = std::vector<int16_t>();
    return;
  }
  const uint32_t bytes = uint32_t(dump_.size() * sizeof(int16_t));
  const auto u32 = [&](uint32_t v) { std::fwrite(&v, 4, 1, file); };
  const auto u16 = [&](uint16_t v) { std::fwrite(&v, 2, 1, file); };
  std::fwrite("RIFF", 1, 4, file);
  u32(36 + bytes);
  std::fwrite("WAVEfmt ", 1, 8, file);
  u32(16);
  u16(1);  // PCM
  u16(2);
  u32(48000);
  u32(48000 * 2 * 2);
  u16(4);
  u16(16);
  std::fwrite("data", 1, 4, file);
  u32(bytes);
  std::fwrite(dump_.data(), 1, bytes, file);
  std::fclose(file);
  REXLOG_INFO("SwitchAudioSystem: audio dump: {} s of output after {} s, in {}", seconds,
              REXCVAR_GET(audio_dump_output_from_s), path);
  dump_ = std::vector<int16_t>();
}

bool SwitchAudioSystem::FillBuffer(size_t buffer_index) {
  Output& output = *output_;
  output.mix.fill(0.0f);
  // Snapshot once, so a change mid-buffer cannot split it across two mixes.
  const StereoFold fold = GetStereoFold();
  const float gain = GetOutputGain();
  uint32_t frames_mixed = 0;
  uint32_t frames_missing = 0;
  {
    std::lock_guard<std::mutex> guard(drivers_mutex_);
    for (uint32_t frame = 0; frame < kFramesPerBuffer; ++frame) {
      float* out = output.mix.data() + frame * SwitchAudioDriver::kChannelSamples * 2;
      for (SwitchAudioDriver* driver : drivers_) {
        // A client with nothing queued contributes silence and gets no
        // release, exactly as the SDL driver does on underrun.
        if (driver->MixFrameInto(out, fold, gain, !output.pump)) {
          ++frames_mixed;
        } else {
          ++frames_missing;
        }
      }
    }
  }
  // fnc-nx (2026-12-11): the host app's own sound (the studio intro), over the game's mix.
  rex::audio::NoteHostMixOutputRunning();
  if (const auto host_mix = rex::audio::GetHostMix())
    host_mix(output.mix.data(), kBufferSamples);
  s16* samples = output.samples[buffer_index];
  bool pcm_nonzero = false;
  // How much the mix saturates before it is clipped (the crackling in handheld mode). Counting only.
  float pico = 0.0f;
  uint32_t saturated = 0;
  uint32_t concealed_blocks = 0;
  if (REXCVAR_GET(audio_mute)) {
    std::memset(samples, 0, kBufferBytes);
    output.gap_concealer.Reset();
    output.diag_seen_active = false;
    output.diag_current_silent_run = 0;
  } else {
    constexpr size_t kBlockStereoSamples = SwitchAudioDriver::kChannelSamples * 2;
    for (uint32_t frame = 0; frame < kFramesPerBuffer; ++frame) {
      const size_t base = size_t(frame) * kBlockStereoSamples;
      bool block_nonzero = false;
#if defined(__aarch64__)
      static_assert(kBlockStereoSamples % 8 == 0);
      const float32x4_t vzero = vdupq_n_f32(0.0f);
      const float32x4_t vlo = vdupq_n_f32(-1.0f);
      const float32x4_t vhi = vdupq_n_f32(1.0f);
      const float32x4_t vscale = vdupq_n_f32(32767.0f);
      float32x4_t vmax_mag = vzero;
      uint32x4_t vsat_neg = vdupq_n_u32(0);
      int16x8_t vnonzero = vdupq_n_s16(0);
      for (size_t j = 0; j < kBlockStereoSamples; j += 8) {
        const size_t i = base + j;
        float32x4_t v0 = vld1q_f32(&output.mix[i]);
        float32x4_t v1 = vld1q_f32(&output.mix[i + 4]);
        v0 = vreinterpretq_f32_u32(
            vandq_u32(vreinterpretq_u32_f32(v0), vceqq_f32(vsubq_f32(v0, v0), vzero)));
        v1 = vreinterpretq_f32_u32(
            vandq_u32(vreinterpretq_u32_f32(v1), vceqq_f32(vsubq_f32(v1, v1), vzero)));
        const float32x4_t m0 = vabsq_f32(v0);
        const float32x4_t m1 = vabsq_f32(v1);
        vmax_mag = vmaxq_f32(vmax_mag, vmaxq_f32(m0, m1));
        vsat_neg = vaddq_u32(vsat_neg, vcgtq_f32(m0, vhi));
        vsat_neg = vaddq_u32(vsat_neg, vcgtq_f32(m1, vhi));
        v0 = vmulq_f32(vminq_f32(vmaxq_f32(v0, vlo), vhi), vscale);
        v1 = vmulq_f32(vminq_f32(vmaxq_f32(v1, vlo), vhi), vscale);
        const int16x8_t s8 =
            vcombine_s16(vmovn_s32(vcvtnq_s32_f32(v0)), vmovn_s32(vcvtnq_s32_f32(v1)));
        vst1q_s16(&samples[i], s8);
        vnonzero = vorrq_s16(vnonzero, s8);
      }
      pico = std::max(pico, vmaxvq_f32(vmax_mag));
      saturated += uint32_t(-int32_t(vaddvq_u32(vsat_neg)));
      block_nonzero = vmaxvq_u16(vreinterpretq_u16_s16(vabsq_s16(vnonzero))) != 0;
#else
      for (size_t j = 0; j < kBlockStereoSamples; ++j) {
        const size_t i = base + j;
        const float value = std::isfinite(output.mix[i]) ? output.mix[i] : 0.0f;
        const float magnitude = std::fabs(value);
        pico = std::max(pico, magnitude);
        saturated += magnitude > 1.0f ? 1 : 0;
        const s16 s = static_cast<s16>(std::lrint(std::clamp(value, -1.0f, 1.0f) * 32767.0f));
        samples[i] = s;
        block_nonzero |= s != 0;
      }
#endif
      pcm_nonzero |= block_nonzero;
      if (block_nonzero) {
        if (output.diag_seen_active && output.diag_current_silent_run > 0) {
          // A silent run bounded on both sides by active PCM: count short runs (<= 16 blocks / 85 ms)
          // as mid-audio dropouts (longer runs are genuine scene/menu silences).
          if (output.diag_current_silent_run <= 16) {
            ++output.diag_dropouts_raw;
            output.diag_dropout_blocks_raw += output.diag_current_silent_run;
            output.diag_max_dropout_run =
                std::max(output.diag_max_dropout_run, output.diag_current_silent_run);
          }
        }
        output.diag_seen_active = true;
        output.diag_current_silent_run = 0;
      } else {
        ++output.diag_silent_raw;
        if (output.diag_seen_active) {
          ++output.diag_current_silent_run;
        }
      }
    }
    if (output.conceal_gaps) {
      pcm_nonzero = output.gap_concealer.Process(samples, &concealed_blocks);
    }
  }
  output.diag_mixed += frames_mixed;
  output.diag_missing += frames_missing;
  output.diag_concealed += concealed_blocks;
  const u64 now_tick = armGetSystemTick();
  if (output.diag_last_report_tick == 0) {
    output.diag_last_report_tick = now_tick;
  } else if (armTicksToNs(now_tick - output.diag_last_report_tick) >= 10'000'000'000ull) {
    const double secs = double(armTicksToNs(now_tick - output.diag_last_report_tick)) / 1e9;
    const uint32_t q_min = output.diag_q_min == UINT32_MAX ? 0 : output.diag_q_min;
    REXLOG_INFO("[audio] {:.1f} s: mixed {} blocks, underruns {}, raw silent {}, mid-audio dropouts {} "
                "({} blocks, max run {}), concealed {}, queue {}-{}",
                secs, output.diag_mixed, output.diag_missing, output.diag_silent_raw,
                output.diag_dropouts_raw, output.diag_dropout_blocks_raw, output.diag_max_dropout_run,
                output.diag_concealed, q_min, output.diag_q_max);
    output.diag_last_report_tick = now_tick;
    output.diag_mixed = 0;
    output.diag_missing = 0;
    output.diag_silent_raw = 0;
    output.diag_dropouts_raw = 0;
    output.diag_dropout_blocks_raw = 0;
    output.diag_max_dropout_run = 0;
    output.diag_concealed = 0;
    output.diag_q_min = UINT32_MAX;
    output.diag_q_max = 0;
  }
  DumpOutput(samples, output.mix.size());
  RexSwitchPerfAdd(21, saturated);
  RexSwitchPerfAdd(22, pico >= 0.98f ? 1 : 0);
  RexSwitchPerfMax(23, static_cast<u64>(std::min(pico, 100.0f) * 10000.0f));
  output.buffers[buffer_index].data_size = kBufferBytes;
  output.buffers[buffer_index].data_offset = 0;
  RexSwitchPerfAdd(24, frames_mixed);
  RexSwitchPerfAdd(25, frames_missing);
  return pcm_nonzero;
}

void SwitchAudioSystem::PumpTick() {
  std::lock_guard<std::mutex> guard(drivers_mutex_);
  for (SwitchAudioDriver* driver : drivers_) {
    const size_t queued = driver->QueuedFrames();
    const uint32_t q32 = static_cast<uint32_t>(queued);
    output_->diag_q_min = std::min(output_->diag_q_min, q32);
    output_->diag_q_max = std::max(output_->diag_q_max, q32);
    if (queued <= output_->frames_in_queue) {
      driver->RequestFrame();
    }
    if (queued < kMinQueuedFrames) {
      driver->RequestFrame();  // the queue has emptied: one more to catch up
    }
  }
}

void SwitchAudioSystem::OutputThreadMain() {
  Output& output = *output_;
  std::array<size_t, kBufferCount> pending{};
  size_t pending_count = kBufferCount;
  for (size_t i = 0; i < kBufferCount; ++i) {
    pending[i] = i;
  }
  bool front_prepared = false;
  bool front_nonzero = false;
  const u64 interval = armGetSystemTickFreq() * SwitchAudioDriver::kChannelSamples / 48000;
  u64 deadline = armGetSystemTick() + interval;
  while (output.running.load(std::memory_order_relaxed)) {
    // A failed append leaves this buffer owned by the mixer. Keep its samples and retry it
    // first so subsequent buffers play in order and the device never loses a buffer slot.
    while (pending_count) {
      const size_t index = pending[0];
      const bool retrying = front_prepared;
      if (!front_prepared) {
        front_nonzero = FillBuffer(index);
        front_prepared = true;
      }
      const Result rc = audoutAppendAudioOutBuffer(&output.buffers[index]);
      if (R_FAILED(rc)) {
        if (!retrying) {
          REXLOG_WARN("SwitchAudioSystem: audoutAppendAudioOutBuffer failed: 0x{:08X}; retrying", rc);
        }
        AudioOutState state = AudioOutState_Started;
        if (R_SUCCEEDED(audoutGetAudioOutState(&state)) && state == AudioOutState_Stopped) {
          const Result start_rc = audoutStartAudioOut();
          if (R_SUCCEEDED(start_rc)) {
            REXLOG_INFO("SwitchAudioSystem: restarted stopped audout service");
          } else if (!retrying) {
            REXLOG_WARN("SwitchAudioSystem: audoutStartAudioOut retry failed: 0x{:08X}", start_rc);
          }
        }
        break;
      }
      if (retrying) {
        REXLOG_INFO("SwitchAudioSystem: audio output recovered after an append failure");
      }
      RexSwitchPerfAdd(26, front_nonzero ? 1 : 0);
      RexSwitchPerfAdd(27, 1);
      std::move(pending.begin() + 1, pending.begin() + pending_count, pending.begin());
      --pending_count;
      front_prepared = false;
    }
    u64 timeout_ns = pending_count ? kRetryTimeoutNs : kWaitTimeoutNs;
    if (output.pump) {
      const u64 now = armGetSystemTick();
      if (now >= deadline) {
        PumpTick();
        deadline += interval;
        if (now >= deadline) {
          deadline = now + interval;  // more than one tick late: no catch-up burst
        }
        continue;
      }
      timeout_ns = std::min(timeout_ns, armTicksToNs(deadline - now));
    }
    AudioOutBuffer* released = nullptr;
    u32 released_count = 0;
    Result rc = audoutWaitPlayFinish(&released, &released_count, timeout_ns);
    // libnx hands back one released buffer per call; drain the rest so none is
    // left out of the rotation.
    while (R_SUCCEEDED(rc) && released && released_count && pending_count < kBufferCount) {
      const ptrdiff_t index = released - output.buffers.data();
      if (index >= 0 && index < ptrdiff_t(kBufferCount)) {
        pending[pending_count++] = size_t(index);
      }
      if (pending_count == kBufferCount) {
        break;
      }
      released = nullptr;
      released_count = 0;
      rc = audoutGetReleasedAudioOutBuffer(&released, &released_count);
    }
    if (R_FAILED(rc) && R_VALUE(rc) != KERNELRESULT(TimedOut)) {
      // Service errors can return immediately, unlike a timeout.
      svcSleepThread(kRetryTimeoutNs);
    }
  }
}

}  // namespace rex::audio::nx
