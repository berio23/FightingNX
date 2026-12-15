// Game-specific function overrides for Fight Night Champion (default.xex v0.0.0.3,
// media 2DC50868). Addresses are only valid for that executable.
//
// Recompiled functions are weak symbols; defining one here replaces it, and
// __imp__<name> is always the original.

#include <atomic>
#include <chrono>
#include <cstring>

#include <rex/cvar.h>
#include <rex/platform.h>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_set>

#include "fnc/fnc_mod_menu.h"
#include "sa2_dlc.h"
#include <rex/logging.h>
#include <rex/ppc.h>

// fnc-nx (2026-11-21): handheld, Nintendo's official 460.8 MHz GPU profile (FncApp::OnPreSetup).
REXCVAR_DEFINE_BOOL(fnc_gpu_boost, true, "Game",
                    "Handheld Switch: ask for the official 460.8 MHz GPU profile (memory clock unchanged, checked; "
                    "nothing when docked)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(fnc_ram_1600, true, "Game",
                    "Handheld Switch, with fnc_gpu_boost: prefer Nintendo's official GPU 460.8 + memory 1600 MHz profile "
                    "(0x92220007; more memory bandwidth, a little more power) over the memory-unchanged one")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// fnc-nx (2026-11-30): overclock from inside the game (sdk/src/ui/switch_apm.cpp, RexSwitchClockBoost); the
// installer asks, the mod menu switches it live.
REXCVAR_DEFINE_BOOL(fnc_overclock, false, "Game",
                    "Switch: CPU 1785, GPU 768 and memory 1600 MHz while the game runs (no sys-clk needed); the "
                    "system's clocks come back when it is off or the game closes");
REXCVAR_DEFINE_DOUBLE(fnc_frame_rate, 60.0, "Game",
                      "Frame rate cap. The retail game runs at 30. Set 30 to restore it.");
REXCVAR_DEFINE_DOUBLE(fnc_simulation_rate, 60.0, "Game",
                      "Fight simulation ticks per second (30 to 60), or 0 for automatic Switch timing.")
    .range(0.0, 60.0)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// fnc-nx (2026-12-01, mod menu): runtime settings the menu changes (fnc_mod_menu.cpp) and FNCReborn.toml keeps.
REXCVAR_DEFINE_BOOL(fnc_crowd, true, "Game", "Draw the arena crowd (the mod menu's Crowd line)");
REXCVAR_DEFINE_BOOL(fnc_unlock_all, false, "Game",
                    "Every boxer and arena available, without writing the save (the mod menu's Unlock all line)");

// ---------------------------------------------------------------------------
// 60 FPS.
// sub_827C6380 builds one of the game's fixed-rate frame timers; f1 = rate in Hz,
// which sub_827C5E60 turns into a tick period (timebase / rate). The game makes
// exactly two, each once:
//   sub_822A9570 -> 30 Hz render timer (constant 0x82008430, mode 1)
//   sub_822AA558 -> 60 Hz simulation timer (constant 0x82008454, mode 0)
// The community "Unlock FPS" patch for TU2 (illusion, xenia-canary/game-patches)
// raises the same 30.0 constant (it sits at 0x82008574 in TU2).
// ---------------------------------------------------------------------------
//
// fnc-nx (2026-11-21): the caller is told by a flag set around sub_822A9570, not by ctx.lr == 0x822A9594 as in FNC
// Reborn: the optimised codegen flavour (elide_lr_stores) no longer stores the return address in ctx.lr. Same
// selection: sub_822A9570 is the only function whose call to sub_827C6380 returns to 0x822A9594, and it makes only
// that one call (it is the 30 Hz timer's constructor).
static thread_local bool g_fnc_in_30hz_timer = false;
extern "C" void __imp__sub_822A9570(PPCContext& __restrict ctx, uint8_t* base);
extern "C" void sub_822A9570(PPCContext& __restrict ctx, uint8_t* base) {
  g_fnc_in_30hz_timer = true;
  __imp__sub_822A9570(ctx, base);
  g_fnc_in_30hz_timer = false;
}
// fnc-nx (2026-11-29): the fixed-rate timers' updates per second, by mode, every 10 s ([FNC timing] ticks). sub_827C6180
// updates one timer (r3): mode (+56) 0 is the fixed simulation timer, which advances exactly one period (+72) a call
// and drops any time past one period, so its updates a second are the fight's simulation ticks a second (60 retail).
// fnc-nx (2026-12-01, mod menu): the frame timer (mode 1, built once by sub_822A9570) and the rate it runs at.
static std::atomic<uint32_t> g_fnc_frame_timer{0};
static std::atomic<double> g_fnc_frame_timer_rate{0.0};

#if REX_PLATFORM_SWITCH
extern "C" uint32_t RexSwitchProcessCoreMask();
static std::atomic<uint32_t> g_fnc_auto_sim_timer{0};

static double FncAutoSimulationRate() {
  static const bool four_cores = (RexSwitchProcessCoreMask() & 8) != 0;
  return four_cores && REXCVAR_GET(fnc_overclock) && REXCVAR_GET(fnc_frame_rate) < 45.0 ? 60.0 : 30.0;
}
#endif

static void FncWriteBe32(uint8_t* base, uint32_t va, uint32_t v) {
  v = __builtin_bswap32(v);
  std::memcpy(base + va, &v, 4);
}
static void FncWriteBe64(uint8_t* base, uint32_t va, uint64_t v) {
  v = __builtin_bswap64(v);
  std::memcpy(base + va, &v, 8);
}

extern "C" void __imp__sub_827C6180(PPCContext& __restrict ctx, uint8_t* base);
extern "C" void sub_827C6180(PPCContext& __restrict ctx, uint8_t* base) {
  static std::atomic<uint32_t> s_calls[4];
  static std::atomic<int64_t> s_window_start{0};
  uint32_t mode;
  const uint32_t timer = ctx.r3.u32;
  std::memcpy(&mode, base + timer + 56, 4);
  mode = __builtin_bswap32(mode);
  s_calls[mode < 4 ? mode : 3].fetch_add(1, std::memory_order_relaxed);
  const int64_t now = std::chrono::duration_cast<std::chrono::milliseconds>(
                          std::chrono::steady_clock::now().time_since_epoch()).count();
  int64_t start = s_window_start.load(std::memory_order_relaxed);
  if (start == 0) {
    s_window_start.compare_exchange_strong(start, now);
  } else if (now - start >= 10000 && s_window_start.compare_exchange_strong(start, now)) {
    const double secs = double(now - start) / 1000.0;
    REXLOG_INFO("[FNC timing] ticks over {:.1f} s: simulation (mode 0) {:.1f}/s, frame (mode 1) {:.1f}/s, mode 2 "
                "{:.1f}/s, mode 3+ {:.1f}/s",
                secs, s_calls[0].exchange(0) / secs, s_calls[1].exchange(0) / secs, s_calls[2].exchange(0) / secs,
                s_calls[3].exchange(0) / secs);
  }
  // Mod menu: the fight simulation waits on its own thread while the menu is open (the frame timer keeps running,
  // so the game keeps drawing the frozen scene). The update drops time past one period, so it resumes without a
  // burst of catch-up ticks.
  if (mode == 0) {
    // FGGameSim is the game's controller reader: while it waits it reads the pad itself, so the menu still gets its
    // buttons (fnc_menu::PumpInput -> the input system's state filter).
    while (fnc_menu::IsOpen()) {
      fnc_menu::PumpInput();
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
  } else if (mode == 1 && ctx.r3.u32 == g_fnc_frame_timer.load(std::memory_order_acquire)) {
    const double want = REXCVAR_GET(fnc_frame_rate) >= 45.0 ? 60.0 : 30.0;
    const double have = g_fnc_frame_timer_rate.load(std::memory_order_relaxed);
    if (have != 0.0 && want != have) {
      const float f = float(want);
      uint32_t bits;
      std::memcpy(&bits, &f, 4);
      FncWriteBe32(base, ctx.r3.u32 + 64, bits);
      FncWriteBe64(base, ctx.r3.u32 + 72, uint64_t(1e9 / want + 0.5));
      REXLOG_INFO("[mod menu] frame timer {:.0f} Hz -> {:.0f} Hz", have, want);
      g_fnc_frame_timer_rate.store(want, std::memory_order_relaxed);
    }
  }
  __imp__sub_827C6180(ctx, base);
#if REX_PLATFORM_SWITCH
  if (mode == 0 && timer == g_fnc_auto_sim_timer.load(std::memory_order_acquire)) {
    const double rate = FncAutoSimulationRate();
    uint32_t rate_bits;
    std::memcpy(&rate_bits, base + timer + 64, sizeof(rate_bits));
    float previous_rate;
    rate_bits = __builtin_bswap32(rate_bits);
    std::memcpy(&previous_rate, &rate_bits, sizeof(previous_rate));
    if (previous_rate != rate) {
      const uint64_t period = uint64_t(1e9 / rate + 0.5);
      const float rate_float = float(rate);
      std::memcpy(&rate_bits, &rate_float, sizeof(rate_bits));
      // The completed tick already wrote its delta at +132. Change the period used by the next tick.
      FncWriteBe32(base, timer + 64, rate_bits);
      FncWriteBe64(base, timer + 72, period);
      FncWriteBe64(base, timer + 88, 3 * period);
      REXLOG_INFO("[FNC timing] simulation timer {:.0f} Hz -> {:.0f} Hz (automatic)", previous_rate, rate);
    }
  }
#endif
}

extern "C" void __imp__sub_827C6380(PPCContext& __restrict ctx, uint8_t* base);
extern "C" void sub_827C6380(PPCContext& __restrict ctx, uint8_t* base) {
  if (g_fnc_in_30hz_timer && ctx.f1.f64 == 30.0) {
    double rate = REXCVAR_GET(fnc_frame_rate);
    if (rate >= 10.0 && rate <= 240.0 && rate != 30.0) {
      REXLOG_INFO("[FNC-60FPS] frame timer 30 Hz -> {:.0f} Hz (fnc_frame_rate)", rate);
      ctx.f1.f64 = rate;
    } else {
      REXLOG_INFO("[FNC-60FPS] frame timer left at 30 Hz (fnc_frame_rate = {})", rate);
    }
  } else if (!g_fnc_in_30hz_timer && ctx.r5.u32 == 0 && ctx.f1.f64 == 60.0) {
    // The fixed simulation timer supplies the tick duration to FGGameSim.
    // Apply the rate at construction so the scheduler and its tick duration agree.
    const double configured_rate = REXCVAR_GET(fnc_simulation_rate);
    double rate = configured_rate;
#if REX_PLATFORM_SWITCH
    if (rate == 0.0) {
      g_fnc_auto_sim_timer.store(ctx.r3.u32, std::memory_order_release);
      rate = FncAutoSimulationRate();
      REXLOG_INFO("[FNC timing] automatic simulation rate {:.0f} Hz", rate);
    }
#endif
    if (configured_rate >= 30.0 && configured_rate < 60.0) {
      REXLOG_INFO("[FNC timing] simulation timer 60 Hz -> {:.0f} Hz (fnc_simulation_rate)", rate);
    }
    if (rate >= 30.0 && rate <= 60.0)
      ctx.f1.f64 = rate;
  }
  const bool frame_timer = g_fnc_in_30hz_timer;
  const uint32_t timer = ctx.r3.u32;
  const double built_rate = ctx.f1.f64;
  __imp__sub_827C6380(ctx, base);
  if (frame_timer) {
    g_fnc_frame_timer.store(timer, std::memory_order_release);
    g_fnc_frame_timer_rate.store(built_rate, std::memory_order_relaxed);
  }
}

REXCVAR_DECLARE(bool, fnc_unlock_all);  // the hooks below (boxer lock check, arena list)

// fnc-nx (2026-12-01, unlock research, docs/fnc/unlock-all.md): the database query builder. With fnc_diag_db_fields
// every query part is logged (up to 3000 lines): sub_82E7DA60 a query on a table (r5 = its name), sub_82E7A0D0 a
// column by name (r4), sub_82E7A818 "column = value" (r4 = the value).
REXCVAR_DEFINE_BOOL(fnc_diag_db_fields, false, "Banjo/Diagnostics",
                    "Log the game's database queries: tables, columns and compared values");
extern "C" void __imp__sub_82E7A0D0(PPCContext& __restrict ctx, uint8_t* base);
extern "C" void __imp__sub_82E7A818(PPCContext& __restrict ctx, uint8_t* base);
extern "C" void __imp__sub_82E7DA60(PPCContext& __restrict ctx, uint8_t* base);
namespace {
bool FncDbTraceOn() {
  static const bool on = REXCVAR_GET(fnc_diag_db_fields);
  return on;
}
std::string FncGuestString(uint8_t* base, uint32_t va) {
  if (va < 0x40000000u)
    return "?";
  const char* p = reinterpret_cast<const char*>(base + va);
  return std::string(p, strnlen(p, 48));
}
thread_local std::string fnc_db_table;  // the table of this thread's latest query
void FncDbLog(const std::string& line) {
  // The boot load of every boxer record runs thousands of queries: only those 30 s after the first are logged.
  static const auto start = std::chrono::steady_clock::now();
  if (std::chrono::steady_clock::now() - start < std::chrono::seconds(30))
    return;
  static std::atomic<uint32_t> lines{0};
  if (lines.fetch_add(1, std::memory_order_relaxed) < 3000)
    REXLOG_INFO("[db] {}", line);
}
}  // namespace
extern "C" void sub_82E7DA60(PPCContext& __restrict ctx, uint8_t* base) {
  if (FncDbTraceOn()) {
    fnc_db_table = FncGuestString(base, ctx.r5.u32);
    FncDbLog("query on " + fnc_db_table);
  }
  __imp__sub_82E7DA60(ctx, base);
}
#ifdef _WIN32
namespace fnc_prof {
uint32_t GuestFunctionOf(uintptr_t host);  // fnc_sampler.cpp
}
#endif
// fnc-nx (2026-12-01, mod menu "Unlock all", arenas): sub_82D992E8(list, mode) builds the arena list from the venues
// table (pointer block 0x82F8F1E8: venues, ID, Unlocked, IsDLC, IsTraining, DisplayOrder, ...), keeping rows with
// Unlocked > 0. While it runs with fnc_unlock_all on, the column it names "Unlocked" is swapped for "ID" (always > 0),
// so every arena row is listed. The database is not changed.
namespace {
thread_local bool fnc_in_venue_list = false;
constexpr uint32_t kVenueUnlockedName = 0x821F8410;  // "Unlocked" (venues block)
constexpr uint32_t kVenueIdName = 0x821F840C;        // "ID" (venues block)
}  // namespace
extern "C" void __imp__sub_82D992E8(PPCContext& __restrict ctx, uint8_t* base);
extern "C" void sub_82D992E8(PPCContext& __restrict ctx, uint8_t* base) {
  const bool on = REXCVAR_GET(fnc_unlock_all);
  if (on) {
    static std::atomic<uint32_t> n{0};
    if (n.fetch_add(1, std::memory_order_relaxed) < 8)
      REXLOG_INFO("[mod menu] unlock all: arena list (mode {}) lists every arena", int32_t(ctx.r4.u32));
  }
  fnc_in_venue_list = on;
  __imp__sub_82D992E8(ctx, base);
  fnc_in_venue_list = false;
}
extern "C" void sub_82E7A0D0(PPCContext& __restrict ctx, uint8_t* base) {
  if (fnc_in_venue_list && ctx.r4.u32 == kVenueUnlockedName)
    ctx.r4.u64 = kVenueIdName;
  if (FncDbTraceOn()) {
    const std::string name = FncGuestString(base, ctx.r4.u32);
    std::string line = "  column " + name;
#ifdef _WIN32
    if (name.find("nlock") != std::string::npos || name.find("NLOCK") != std::string::npos || name == "IsDLC") {
      char caller[24];
      std::snprintf(caller, sizeof(caller), " from sub_%08X",
                    fnc_prof::GuestFunctionOf(reinterpret_cast<uintptr_t>(__builtin_return_address(0))));
      line += caller;
      // Each lock column's reader once, whenever it first runs (boot, roster, arena list).
      static std::mutex m;
      static std::unordered_set<std::string> seen;
      std::lock_guard<std::mutex> lock(m);
      if (seen.insert(line + fnc_db_table).second)
        REXLOG_INFO("[db reader] {} (latest query on {})", line, fnc_db_table);
    }
#endif
    FncDbLog(line);
  }
  __imp__sub_82E7A0D0(ctx, base);
}
extern "C" void sub_82E7A818(PPCContext& __restrict ctx, uint8_t* base) {
  if (FncDbTraceOn())
    FncDbLog("    = " + std::to_string(int32_t(ctx.r4.u32)));
  __imp__sub_82E7A818(ctx, base);
}

// fnc-nx (2026-12-01, mod menu "Unlock all", boxers): traced on the PC while the Fight Now roster opens
// (fnc_diag_db_fields, docs/fnc/unlock-all.md). sub_82D9B338(id) is the game's boxer lock check: it reads the boxer
// table's Unlocked column (sub_82D959B8, -1 when the boxer has no row) and the career achievement unlock
// (sub_82D5F2A8), and answers 1 unlocked, 0 locked, -1 not present (e.g. DLC whose content is not installed).
// With fnc_unlock_all on, 0 becomes 1; -1 stays, so boxers without data do not appear (answering them unlocked
// listed them with a stand-in model). The database itself is not changed.
extern "C" void __imp__sub_82D9B338(PPCContext& __restrict ctx, uint8_t* base);
extern "C" void sub_82D9B338(PPCContext& __restrict ctx, uint8_t* base) {
  const uint32_t id = ctx.r3.u32;
  __imp__sub_82D9B338(ctx, base);
  if (ctx.r3.u32 != 0)
    return;
  if (sa2::dlc::IsLicensedBoxer(id)) {
    ctx.r3.u64 = 1;
    return;
  }
  if (!REXCVAR_GET(fnc_unlock_all))
    return;
  static std::atomic<uint32_t> n{0};
  const uint32_t k = n.fetch_add(1, std::memory_order_relaxed) + 1;
  if (k <= 40 || k % 500 == 0)
    REXLOG_INFO("[mod menu] unlock all: boxer {} was locked, answered unlocked ({} answers)", id, k);
  ctx.r3.u64 = 1;
}

// fnc-nx (2026-12-13, issue #13, the Featherweight Pacquiao crash): sub_826BC6A8(name, length, out, size) copies the
// file name without folder and extension from a path, searching back from its last character. sub_8248AF88 and others
// call it with the name of each body part's effect, and pass 0 when a part has none (a boxer whose geometry or shader
// files are not there, e.g. DLC boxers opened with fnc_unlock_all without their whole package). The search then starts
// at 0 - 1 = 0xFFFFFFFF, above the start pointer 0, and reads it: a crash here and on the console. The name of a plain
// effect is answered instead. Not an empty one: the callers build the name of the part's G-buffer shader from it, and a
// missing "gp.fxo" makes the game show its dirty disc error and stop loading. player_leather has all the versions
// (player_leather.fxo, _gp, _cm) and none of the callers treats its name specially.
extern "C" void __imp__sub_826BC6A8(PPCContext& __restrict ctx, uint8_t* base);
extern "C" void sub_826BC6A8(PPCContext& __restrict ctx, uint8_t* base) {
  if (ctx.r3.u32 != 0) [[likely]] {
    __imp__sub_826BC6A8(ctx, base);
    return;
  }
  static std::atomic<uint32_t> n{0};
  if (n.fetch_add(1, std::memory_order_relaxed) < 8)
    REXLOG_WARN("[fnc] a body part without an effect name: using player_leather (missing boxer files?)");
  static constexpr char kPlainEffect[] = "player_leather";
  if (ctx.r5.u32 != 0)
    std::memcpy(base + ctx.r5.u32, kPlainEffect, sizeof(kPlainEffect));
}

// fnc-nx (2026-12-13, issue #13): sub_82499428(passes, part) makes the part's G-buffer effect from the file name of its
// own effect (x.fxo -> x_gp.fxo). Without one it asks for "gp" and a stray byte, an invalid file name: the loader
// reports a disc error and the fight never finishes loading. Such a part has no G-buffer effect to make.
extern "C" void __imp__sub_82499428(PPCContext& __restrict ctx, uint8_t* base);
extern "C" void sub_82499428(PPCContext& __restrict ctx, uint8_t* base) {
  if (ctx.r4.u32 == 0)
    return;
  uint32_t material = 0, effect = 0;
  std::memcpy(&material, base + ctx.r4.u32 + 28, sizeof(material));
  material = __builtin_bswap32(material);
  if (material != 0)
    std::memcpy(&effect, base + material + 12, sizeof(effect));
  if (effect != 0) [[likely]]
    __imp__sub_82499428(ctx, base);
}

// fnc-nx (2026-12-13, issue #13, DLC boxers stay locked): sub_82D3C0B8(store) goes over the items of the game's store
// and calls sub_82D66E30(LicenseID) for those marked as owned, which unlocks the item's rows of dlc_license_map
// (boxers, venues, gear). With DLC installed the pass was seen to run without a single item marked. The items of the
// installed packages are added here, by the license mask each package has.
extern "C" void __imp__sub_82D3C0B8(PPCContext& __restrict ctx, uint8_t* base);
extern "C" void sub_82D66E30(PPCContext& __restrict ctx, uint8_t* base);
extern "C" void sub_82D3C0B8(PPCContext& __restrict ctx, uint8_t* base) {
  const PPCContext entry = ctx;
  __imp__sub_82D3C0B8(ctx, base);
  for (const uint32_t license : sa2::dlc::InstalledLicenses()) {
    PPCContext call = entry;
    call.r3.u64 = license;
    sub_82D66E30(call, base);
  }
}
