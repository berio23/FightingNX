/*
 * Horizon console performance profile (apm).
 *
 * Why
 *   The GPU runs at 307.2 MHz in handheld mode and it is one of the two walls of the port (the other
 *   is the CPU, with three cores at 85-99 %). Nintendo later released the 460.8 MHz handheld profile
 *   precisely for games that need it, and this one does: 25 FPS with the GPU at its limit. It is not
 *   an overclock: no KIP or sysmodule is touched, it is requested through Horizon's official API
 *   (apm), the same one any commercial game uses. That is why not every game requests it: those that
 *   do not need it get longer battery life.
 *
 *   307.2 -> 460.8 MHz is +50 % of GPU.
 *
 * Memory is not touched
 *   The first version raised the memory from 1331.2 to 1597.5 MHz by accident: apm does not take MHz,
 *   it takes a configuration number, and the high-GPU configurations come in two flavors, with EMC
 *   1331.2 and with EMC 1600. The 1600 one got in. A clock overlay showed it, and a commercial game
 *   runs at GPU 460.8 with MEM 1331.2: so that combination exists and it is the one we want.
 *
 *   Raising the memory clock uses more battery and heat without giving us anything: our own
 *   measurements say bandwidth is at 27 % and what saturates is the fragment ALU.
 *
 * The three rounds it took, and what each one taught
 *
 *   1. It applied the configuration and read the clocks on the next line. The log said "the
 *      memory stays at 1331.2" and the session profile recorded 1600.0 in every sample. They
 *      did not contradict each other: it was checked too early. apm hands the change to pcv and
 *      the clocks are applied later, so the immediate read returned the old value. The same bug
 *      left dead a fix that only lowered the EMC by hand "if it is detected that it went up": it
 *      was never detected.
 *
 *   2. A 250 ms wait plus a once-per-second watchdog that lowered the EMC with clkrst. The log said
 *      the two things that needed knowing:
 *        - after 250 ms the memory was still at 1331.2 (so the raise takes between 0.25 and ~1 s,
 *          and 250 ms was not enough either);
 *        - the watchdog found it at 1600 and lowered it eight times with clkrst; all eight were
 *          accepted and all eight were reverted by the system. pcv reimposes the EMC of the active
 *          apm configuration, and clkrst cannot fight that.
 *
 *   3. So the problem was never how to lower the memory, but which configuration is requested.
 *      0x92220007 is "GPU 460.8 + EMC 1600", and its sibling 0x92220008 is "GPU 460.8 + EMC
 *      1331.2": that is the right one, and it was missing from the list (a nonexistent 0x92220006
 *      was there instead). Now:
 *        1. the table has the real IDs, sorted with the low EMC first;
 *        2. the check is a 1.5 s poll (StillMemoryDuring), not a single read;
 *        3. the watchdog stays as a safety net, in case the system reimposes the EMC on a mode
 *           change or when waking from sleep.
 *
 *   It only ever lowers back to what the console had at the start: nothing is ever raised above
 *   that. And if this firmware did not have the "high GPU + unchanged RAM" pair, the GPU is left
 *   as it was rather than raising the RAM; sa2_switch_ram_1600 opts into that trade.
 */

#include "rex/ui/switch_apm.h"

#if REX_PLATFORM_SWITCH

#include <switch.h>

#include <atomic>
#include <cstdio>

namespace {

std::atomic<int> g_request{0};
std::atomic<bool> g_done{false};
/*
 * The escape hatch. By default no configuration that raises the RAM clock is accepted, even if that
 * means staying with the low GPU clock. If the firmware turned out not to have the "high GPU +
 * unchanged RAM" pair, setting this to true takes the RAM 1600 one anyway.
 */
std::atomic<bool> g_allow_ram_1600{false};
/*
 * fnc-nx (2026-11-21): try the RAM 1600 configuration of the requested GPU clock FIRST (0x92220007, Nintendo's
 * official handheld GPU 460.8 + EMC 1600 profile), then the others. Implies g_allow_ram_1600.
 */
std::atomic<bool> g_prefer_ram_1600{false};

/*
 * Watchdog state. g_emc_original is the memory clock the console had before we touched anything, in
 * Hz, and it is 0 while we have not changed the configuration: with 0 the watchdog does nothing at
 * all (it does not even open clkrst).
 */
std::atomic<u32> g_emc_original{0};
std::atomic<int> g_ticks_emc{0};
std::atomic<int> g_fixes_emc{0};
std::atomic<bool> g_warning_emc{false};
std::atomic<bool> g_up_given_emc{false};

/*
 * How often the watchdog looks. For the first kConsecutiveTicks ticks (one second each) it always looks,
 * which is when the system finishes applying the change (the profile already saw 1600 in its first
 * sample, at 8 s). From then on, one of every kSpacedTicks, to catch late raises (mode change,
 * waking from sleep) without opening clkrst every second for the whole session.
 */
constexpr int kConsecutiveTicks = 20;
constexpr int kSpacedTicks = 30;
/*
 * And a cap on corrections. Measured: eight clkrst reductions were all accepted and all reverted by
 * pcv, which reimposes the EMC of the active apm configuration. With the corrected table this should
 * never fire; if it does, the chosen configuration is not the one we thought, and insisting fixes
 * nothing. It is logged and left alone.
 */
constexpr int kMaxFixesEmc = 3;

/*
 * What is watched after requesting the configuration, before accepting anything.
 *
 * Waiting 250 ms was still not enough: the log said "the memory stays at 1331.2 MHz (checked
 * 250 ms later)" and one second later the watchdog already found it at 1600. So the raise takes
 * between 0.25 and ~1 s. Now it polls every 150 ms for 1.5 s, and a single read that sees it moved
 * is enough to reject the configuration. It only costs that second and a half when the candidate is
 * good; when it is bad it stops as soon as it shows.
 */
constexpr u64 kPollStepNs = 150000000ULL;
constexpr int kPollSteps = 10;  // 10 x 150 ms = 1,5 s
constexpr u32 kMarginHz = 20000000u;  // 20 MHz: 1597.5 and 1331.2 are nowhere near each other

/*
 * Real hardware clocks, in Hz. Returns false if clkrst is not available. It is opened and closed on
 * every call on purpose: this runs only a few times per session.
 */
bool ReadClocks(u32& gpu_hz, u32& emc_hz) {
  gpu_hz = 0;
  emc_hz = 0;
  if (R_FAILED(clkrstInitialize())) {
    return false;
  }
  bool ok = true;
  ClkrstSession ses_gpu{};
  ClkrstSession ses_emc{};
  if (R_SUCCEEDED(clkrstOpenSession(&ses_gpu, PcvModuleId_GPU, 3))) {
    if (R_FAILED(clkrstGetClockRate(&ses_gpu, &gpu_hz))) ok = false;
    clkrstCloseSession(&ses_gpu);
  } else {
    ok = false;
  }
  if (R_SUCCEEDED(clkrstOpenSession(&ses_emc, PcvModuleId_EMC, 3))) {
    if (R_FAILED(clkrstGetClockRate(&ses_emc, &emc_hz))) ok = false;
    clkrstCloseSession(&ses_emc);
  } else {
    ok = false;
  }
  clkrstExit();
  return ok;
}

/*
 * Polls the clocks for kPollSteps x kPollStepNs and returns true if the memory clock stayed where
 * it was the whole time. As soon as one read sees it moved, it stops and returns false, leaving the
 * last values read in gpu/emc. A single read is not enough: one read at 250 ms said the memory was
 * unchanged when it was about to go up a moment later.
 */
bool StillMemoryDuring(u32 emc0, u32& gpu, u32& emc) {
  for (int i = 0; i < kPollSteps; ++i) {
    svcSleepThread(kPollStepNs);
    if (!ReadClocks(gpu, emc)) {
      return false;
    }
    if ((emc > emc0 ? emc - emc0 : emc0 - emc) > kMarginHz) {
      return false;
    }
  }
  return true;
}

/*
 * Sets the memory module clock to hz. Returns whether the request was accepted (not whether the clock
 * already changed: that is checked later, which is exactly the lesson of the first attempt).
 */
bool PinMemory(u32 hz) {
  bool ok = false;
  if (R_SUCCEEDED(clkrstInitialize())) {
    ClkrstSession ses{};
    if (R_SUCCEEDED(clkrstOpenSession(&ses, PcvModuleId_EMC, 3))) {
      ok = R_SUCCEEDED(clkrstSetClockRate(&ses, hz));
      clkrstCloseSession(&ses);
    }
    clkrstExit();
  }
  return ok;
}

struct Candidate {
  int mhz;
  uint32_t config;
  int emc;  // log only: what Horizon's table says this configuration sets
};
/*
 * The correct table. The first two are confirmed by a console log:
 *
 *   0x00020003  GPU 307.2  EMC 1331.2   <- "starting point: config 0x00020003 ... memory 1331.2"
 *   0x92220007  GPU 460.8  EMC 1600     <- "SET 0x92220007" and the memory ended at 1600
 *
 * and they match Horizon's PerformanceConfiguration table exactly. The one we want is the sibling of
 * the last one, 0x92220008 = GPU 460.8 with EMC 1331.2, which is exactly the pair a commercial game
 * uses. An earlier list lacked it (it had 0x92220006, which does not exist), so the 1600 one always
 * got in.
 *
 * They are sorted by EMC: first the one that does not touch the memory. Requesting one that does not
 * exist returns an error and changes nothing, so it is enough to list them and let the check decide.
 */
constexpr Candidate kCandidate[] = {
    {460, 0x92220008u, 1331},  // GPU 460.8 + EMC 1331.2: the right one
    {460, 0x92220007u, 1600},  // GPU 460.8 + EMC 1600: raises the RAM clock
    {384, 0x00020004u, 1331},  // GPU 384 + EMC 1331,2
    {384, 0x00010000u, 1600},  // GPU 384 + EMC 1600
};


}  // namespace

extern "C" void RexSwitchApmRequestGpuMhz(int mhz) {
  g_request.store(mhz, std::memory_order_relaxed);
}

extern "C" void RexSwitchApmAllowRam1600(int allow) {
  g_allow_ram_1600.store(allow != 0, std::memory_order_relaxed);
}

extern "C" void RexSwitchApmPreferRam1600(int prefer) {
  g_prefer_ram_1600.store(prefer != 0, std::memory_order_relaxed);
  if (prefer) g_allow_ram_1600.store(true, std::memory_order_relaxed);
}

extern "C" void RexSwitchApmApply(void) {
  const int mhz = g_request.load(std::memory_order_relaxed);
  if (mhz <= 0 || g_done.exchange(true)) {
    return;
  }

  ApmPerformanceMode mode = ApmPerformanceMode_Invalid;
  if (R_FAILED(apmGetPerformanceMode(&mode))) {
    std::fprintf(stderr, "[apm] could not read the performance mode; nothing is touched\n");
    return;
  }
  if (mode != ApmPerformanceMode_Normal) {
    std::fprintf(stderr, "[apm] the console is docked (mode %d): nothing is requested\n", int(mode));
    return;
  }

  uint32_t config_original = 0;
  const bool has_original = R_SUCCEEDED(apmGetPerformanceConfiguration(mode, &config_original));

  u32 gpu0 = 0, emc0 = 0;
  if (!ReadClocks(gpu0, emc0)) {
    std::fprintf(stderr,
                 "[apm] cannot read the real clocks (clkrst): NOTHING is changed, because without "
                 "checking there is no way to guarantee the memory stays where it is\n");
    return;
  }
  std::fprintf(stderr, "[apm] starting point: config 0x%08X, GPU %.1f MHz, memory %.1f MHz\n",
               has_original ? config_original : 0u, double(gpu0) / 1e6, double(emc0) / 1e6);

  const u32 goal_gpu_hz = u32(mhz) * 1000000u;

  /*
   * They are tried in table order (low EMC first) and the first one that raises the GPU without
   * moving the memory is accepted. The check is the 1.5 s poll, not a single read: a read at 250 ms
   * once said the memory was still at 1331.2, and one second later it was at 1600.
   */
  const bool prefer_1600 = g_prefer_ram_1600.load(std::memory_order_relaxed);
  constexpr int kCount = int(sizeof(kCandidate) / sizeof(kCandidate[0]));
  for (int pass = prefer_1600 ? 0 : 1; pass < 2; ++pass)
  for (int ci = 0; ci < kCount; ++ci) {
    const Candidate& c = kCandidate[ci];
    if (c.mhz != mhz) {
      continue;
    }
    if (prefer_1600 && (pass == 0) != (c.emc == 1600)) {
      continue;  // pass 0: the RAM 1600 ones only; pass 1: the rest
    }
    if (R_FAILED(apmSetPerformanceConfiguration(mode, c.config))) {
      continue;  // that configuration does not exist on this firmware
    }
    u32 gpu1 = 0, emc1 = 0;
    const bool still_of_truth = StillMemoryDuring(emc0, gpu1, emc1);
    const bool still_memory =
        still_of_truth || g_allow_ram_1600.load(std::memory_order_relaxed);
    const bool gpu_rose = gpu1 + kMarginHz >= goal_gpu_hz;
    if (gpu_rose && still_memory) {
      if (!still_of_truth) {
        std::fprintf(stderr,
                     "[apm] 0x%08X raises the memory to %.1f MHz, but sa2_switch_ram_1600 is "
                     "true: it is accepted and the memory is NOT watched\n",
                     c.config, double(emc1) / 1e6);
        std::fprintf(stderr, "[apm] SET 0x%08X: GPU %.1f MHz (was %.1f), memory %.1f MHz\n",
                     c.config, double(gpu1) / 1e6, double(gpu0) / 1e6, double(emc1) / 1e6);
        return;  // watchdog not armed: lowering it would fight what the cvar asks for
      }
      /*
       * Accepted. The watchdog is armed anyway: the system may reimpose the EMC later,
       * on a mode change or when waking from sleep.
       */
      g_emc_original.store(emc0, std::memory_order_relaxed);
      std::fprintf(stderr,
                   "[apm] SET configuration 0x%08X (table: GPU %d, EMC %d): GPU %.1f MHz (was "
                   "%.1f) and the memory stays at %.1f MHz, checked for %.1f s in a row; "
                   "it stays watched\n",
                   c.config, c.mhz, c.emc, double(gpu1) / 1e6, double(gpu0) / 1e6,
                   double(emc1) / 1e6, double(kPollStepNs) * kPollSteps / 1e9);
      return;
    }
    std::fprintf(stderr, "[apm] discarded 0x%08X: GPU %.1f MHz, memory %.1f MHz (%s)\n", c.config,
                 double(gpu1) / 1e6, double(emc1) / 1e6,
                 !gpu_rose ? "the GPU does not reach the requested clock" : "IT MOVES THE MEMORY");
  }

  /*
   * None worked. The memory is not lowered by hand: that was tried eight times with clkrst, all
   * eight were accepted and all eight were reverted by the system in under a second. pcv reimposes
   * the EMC of the active apm configuration, and clkrst cannot fight that.
   *
   * So the console is left as it was, and the log says exactly what trade is available and how to
   * take it (sa2_switch_ram_1600).
   */
  if (has_original && R_SUCCEEDED(apmSetPerformanceConfiguration(mode, config_original))) {
    u32 gpu2 = 0, emc2 = 0;
    StillMemoryDuring(emc0, gpu2, emc2);
    std::fprintf(stderr,
                 "[apm] this firmware has NO %d MHz configuration that leaves the memory "
                 "at %.1f MHz; going back to the original 0x%08X (GPU %.1f MHz, memory %.1f MHz).\n"
                 "[apm] IF YOU PREFER THE HIGH GPU CLOCK EVEN IF THE RAM GOES UP TO 1600: set "
                 "sa2_switch_ram_1600 = true in sa2.toml\n",
                 mhz, double(emc0) / 1e6, config_original, double(gpu2) / 1e6, double(emc2) / 1e6);
  } else {
    std::fprintf(stderr, "[apm] no %d MHz configuration worked and the original could NOT be restored: "
                         "check the clocks in the overlay\n",
                 mhz);
  }
}

extern "C" void RexSwitchApmWatch(void) {
  const u32 emc0 = g_emc_original.load(std::memory_order_relaxed);
  if (emc0 == 0 || g_up_given_emc.load(std::memory_order_relaxed)) {
    return;  // nothing changed, or we already know this firmware does not allow it
  }

  const int tic = g_ticks_emc.fetch_add(1, std::memory_order_relaxed);
  if (tic >= kConsecutiveTicks && (tic % kSpacedTicks) != 0) {
    return;
  }

  u32 gpu = 0, emc = 0;
  if (!ReadClocks(gpu, emc) || emc <= emc0 + kMarginHz) {
    return;  // where it should be
  }

  /* It moved: the configuration raised it after we checked. */
  const bool drop = PinMemory(emc0);
  const int n = g_fixes_emc.fetch_add(1, std::memory_order_relaxed) + 1;
  if (!g_warning_emc.exchange(true)) {
    std::fprintf(stderr,
                 "[apm] the memory had gone up by itself to %.1f MHz (t=%d s): lowering it to %.1f with clkrst "
                 "(%s)\n",
                 double(emc) / 1e6, tic, double(emc0) / 1e6, drop ? "accepted" : "REJECTED");
  }
  if (!drop || n >= kMaxFixesEmc) {
    g_up_given_emc.store(true, std::memory_order_relaxed);
    std::fprintf(stderr,
                 "[apm] giving up on the memory after %d attempt(s): this firmware "
                 "reimposes it. The GPU stays at the requested clock; the RAM at whatever the system dictates\n",
                 n);
  }
}


/*
 * fnc-nx (2026-11-30): overclock without sys-clk (RexSwitchClockBoost, switch_apm.h).
 *
 * The same thing sys-clk does, from inside the game: clkrst sets a module's clock, and a thread checks the real
 * clocks every 500 ms and sets them again when the system lowered them (pcv applies an apm configuration's clocks
 * again on a mode change, on waking, and when anything requests a configuration; measured 2026-11-21: clkrst
 * changes against the active configuration were accepted and undone within a second). Only clocks below the target
 * are raised; a higher clock (another tool) is left alone. Off: the active apm configuration is requested again,
 * which makes pcv apply its own clocks.
 */
namespace {

struct BoostModule {
  PcvModuleId id;
  const char* name;
  u32 target_hz;
};
constexpr BoostModule kBoost[] = {
    {PcvModuleId_CpuBus, "CPU", 1785000000u},
    {PcvModuleId_GPU, "GPU", 768000000u},
    {PcvModuleId_EMC, "memory", 1600000000u},
};
constexpr int kBoostModules = int(sizeof(kBoost) / sizeof(kBoost[0]));
constexpr u64 kBoostTickNs = 500000000ULL;

std::atomic<int> g_boost_want{0};
std::atomic<bool> g_boost_thread_started{false};
Thread g_boost_thread;

void BoostRestoreSystemClocks() {
  ApmPerformanceMode mode = ApmPerformanceMode_Invalid;
  u32 config = 0;
  if (R_SUCCEEDED(apmGetPerformanceMode(&mode)) && R_SUCCEEDED(apmGetPerformanceConfiguration(mode, &config))) {
    const Result rc = apmSetPerformanceConfiguration(mode, config);
    std::fprintf(stderr, "[overclock] off: the system's configuration 0x%08X requested again (0x%X)\n", config,
                 unsigned(rc));
  } else {
    std::fprintf(stderr, "[overclock] off: could not read the apm configuration; the system restores it on exit\n");
  }
}

void BoostThread(void*) {
  ClkrstSession ses[kBoostModules]{};
  bool open[kBoostModules]{};
  bool clkrst = false;
  bool was_on = false;
  int raises[kBoostModules]{};
  int ticks = 0;
  for (;;) {
    const bool on = g_boost_want.load(std::memory_order_relaxed) != 0;
    if (on && !clkrst) {
      clkrst = R_SUCCEEDED(clkrstInitialize());
      for (int i = 0; clkrst && i < kBoostModules; ++i)
        open[i] = R_SUCCEEDED(clkrstOpenSession(&ses[i], kBoost[i].id, 3));
      if (!clkrst)
        std::fprintf(stderr, "[overclock] clkrst is not available: the clocks stay as the system sets them\n");
    }
    if (on && clkrst) {
      u32 now[kBoostModules]{};
      for (int i = 0; i < kBoostModules; ++i) {
        if (!open[i] || R_FAILED(clkrstGetClockRate(&ses[i], &now[i])))
          continue;
        if (now[i] + kMarginHz >= kBoost[i].target_hz)
          continue;  // at the target or above it
        const Result rc = clkrstSetClockRate(&ses[i], kBoost[i].target_hz);
        if (++raises[i] <= 3 || (raises[i] % 100) == 0)
          std::fprintf(stderr, "[overclock] %s %.1f -> %.1f MHz (%s, %d time(s))\n", kBoost[i].name,
                       double(now[i]) / 1e6, double(kBoost[i].target_hz) / 1e6, R_SUCCEEDED(rc) ? "set" : "REFUSED",
                       raises[i]);
      }
      if (!was_on || (ticks % 20) == 0) {  // on, and every 10 s: the real clocks
        u32 r[kBoostModules]{};
        for (int i = 0; i < kBoostModules; ++i)
          if (open[i]) clkrstGetClockRate(&ses[i], &r[i]);
        std::fprintf(stderr, "[overclock] on: CPU %.1f, GPU %.1f, memory %.1f MHz (raised %d / %d / %d times)\n",
                     double(r[0]) / 1e6, double(r[1]) / 1e6, double(r[2]) / 1e6, raises[0], raises[1], raises[2]);
      }
    }
    if (!on && was_on) {
      for (int i = 0; i < kBoostModules; ++i)
        if (open[i]) {
          clkrstCloseSession(&ses[i]);
          open[i] = false;
        }
      if (clkrst) clkrstExit();
      clkrst = false;
      BoostRestoreSystemClocks();
    }
    was_on = on;
    ++ticks;
    svcSleepThread(kBoostTickNs);
  }
}

}  // namespace

extern "C" void RexSwitchClockBoost(int on) {
  g_boost_want.store(on ? 1 : 0, std::memory_order_relaxed);
  std::fprintf(stderr, "[overclock] %s\n", on ? "requested: CPU 1785, GPU 768, memory 1600 MHz" : "off requested");
  if (on && !g_boost_thread_started.exchange(true)) {
    // The lowest priority an application thread may take (0x3B; 0x3C and above are refused), any core: it sleeps
    // nearly all the time.
    if (R_FAILED(threadCreate(&g_boost_thread, BoostThread, nullptr, nullptr, 0x4000, 0x3B, -2)) ||
        R_FAILED(threadStart(&g_boost_thread))) {
      std::fprintf(stderr, "[overclock] could not start the clock thread\n");
      g_boost_thread_started.store(false);
    }
  }
}

#else   // !REX_PLATFORM_SWITCH
extern "C" void RexSwitchClockBoost(int) {}
extern "C" void RexSwitchApmRequestGpuMhz(int) {}
extern "C" void RexSwitchApmAllowRam1600(int) {}
extern "C" void RexSwitchApmPreferRam1600(int) {}
extern "C" void RexSwitchApmApply(void) {}
extern "C" void RexSwitchApmWatch(void) {}
#endif  // REX_PLATFORM_SWITCH


extern "C" void RexSwitchApmCpuBoost(int mode) {
  if (mode <= 0) return;
  const Result rc = appletSetCpuBoostMode(ApmCpuBoostMode(mode));
  std::fprintf(stderr, "[apm] appletSetCpuBoostMode(%d) -> 0x%X\n", mode, unsigned(rc));
}
