// Spider-Man 3: game-specific host code.
//
// Every address belongs to default.xex 0.0.0.1 (title 415607E2, media 5E753988),
// as pinned in disc-manifest.json.

#include "spiderman3_pch.h"

#include "job_waits.h"

#include <sched.h>
#include <time.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <thread>

#include <rex/logging/log_category.h>

namespace {
using Clock = std::chrono::steady_clock;
thread_local Clock::time_point g_gpu_wait_started;

int64_t NowMs() {
  return Clock::now().time_since_epoch() / std::chrono::milliseconds(1);
}

// The job queue (job_waits.h). kJobs is its shared block: +60 the table of groups (32 bytes each:
// +0 jobs waiting, +28 jobs running), +72 and +76 the same two counts over all groups.
constexpr uint32_t kJobs = 0x82FEA3C8;
constexpr uint32_t kJobEvent = 0x82FEA418;  // handle of the "work available" event
constexpr uint32_t kWorkerWaitReturn = 0x828A440C;  // sub_828A4378: an idle worker's wait
constexpr uint32_t kNoJobTakenReturn = 0x828A4A88;  // sub_828A4840: no job this thread may run

std::atomic<uint8_t*> g_base{nullptr};  // guest memory, for the functions the manifest calls

// SPIDERMAN3_JOB_WAITS=0 in the environment keeps the game's own waits, for comparison.
bool JobWaitsEnabled() {
  static const bool enabled = [] {
    const char* given = std::getenv("SPIDERMAN3_JOB_WAITS");
    return !given || *given != '0';
  }();
  return enabled;
}

// The runtime stops a thread at its next kernel wait, so a thread asked to stop takes that one.
bool Stopping(const PPCContext& ctx) {
  return ctx.stop_requested && ctx.stop_requested->load(std::memory_order_acquire);
}
}  // namespace

// The XDK Direct3D library waits for the GPU (ring buffer space, fences, the swap) in loops that
// start with sub_829C5058 and then call sub_829C5208 until the GPU has caught up. The check pauses
// with db16cyc instructions, which translate to nothing, looks for a GPU hang and returns 1 to keep
// waiting, so the waiting thread would spin a host core. A check that says "keep waiting" yields
// during the first millisecond of a wait, so short waits end as soon as the GPU catches up, and
// sleeps 0.1 ms at a time after that.
REX_EXTERN(__imp__sub_829C5058);
REX_HOOK_RAW(sub_829C5058) {
  g_gpu_wait_started = Clock::now();
  __imp__sub_829C5058(ctx, base);
}

REX_EXTERN(__imp__sub_829C5208);
REX_HOOK_RAW(sub_829C5208) {
  __imp__sub_829C5208(ctx, base);
  if (ctx.r3.u32 == 0) {
    return;
  }
  if (Clock::now() - g_gpu_wait_started < std::chrono::milliseconds(1)) {
    sched_yield();
  } else {
    const timespec pause = {0, 100000};
    nanosleep(&pause, nullptr);
  }
}

// Direct3D's swap scheduler, called from the graphics interrupt when a picture is ready. Bits 8-11
// of its argument are the display refreshes a picture stays up for (1: 60 FPS, 2: 30 FPS). Logs
// each change, so a frame rate in the log can be read next to the cap that was active.
REX_EXTERN(__imp__sub_829C7688);
REX_HOOK_RAW(sub_829C7688) {
  static std::atomic<uint32_t> last{~0u};
  const uint32_t interval = ctx.r3.u32 >> 8 & 0xF;
  if (last.exchange(interval, std::memory_order_relaxed) != interval) {
    REXLOG_INFO("Pacing: the game asks for {} refreshes per picture", interval);
  }
  __imp__sub_829C7688(ctx, base);
}

// Direct3D's Swap. One log line for every 300 pictures: how far apart they came, in milliseconds.
REX_EXTERN(__imp__sub_829C7CC0);
REX_HOOK_RAW(sub_829C7CC0) {
  static Clock::time_point last;
  static std::array<uint32_t, 6> count = {};
  static uint32_t pictures = 0;
  const auto now = Clock::now();
  const double ms = std::chrono::duration<double, std::milli>(now - last).count();
  last = now;
  ++count[ms < 15 ? 0 : ms < 19 ? 1 : ms < 31 ? 2 : ms < 36 ? 3 : ms < 51 ? 4 : 5];
  if (++pictures % 300 == 0) {
    REXLOG_INFO("Pacing: ms between pictures: under 15 {}, 15-19 {}, 19-31 {}, 31-36 {}, 36-51 {}, "
                "over 51 {}", count[0], count[1], count[2], count[3], count[4], count[5]);
    count.fill(0);
  }
  __imp__sub_829C7CC0(ctx, base);
}

// WaitForSingleObjectEx(handle, milliseconds, alertable)
REX_EXTERN(__imp__sub_82A18478);
REX_HOOK_RAW(sub_82A18478) {
  if (static_cast<uint32_t>(ctx.lr) != kWorkerWaitReturn || !JobWaitsEnabled() || Stopping(ctx)) {
    __imp__sub_82A18478(ctx, base);
    return;
  }
  spiderman3::JobWaits::Wait(5'000'000);
  ctx.r3.u64 = 0;
}

// Sleep(milliseconds)
REX_EXTERN(__imp__sub_82A168B8);
REX_HOOK_RAW(sub_82A168B8) {
  if (static_cast<uint32_t>(ctx.lr) != kNoJobTakenReturn || !JobWaitsEnabled() || Stopping(ctx)) {
    __imp__sub_82A168B8(ctx, base);
    return;
  }
  spiderman3::JobWaits::Wait(1'000'000);
}

// PulseEvent(handle). Only the job queue uses it, after adding a job. The runtime's pulse also
// sleeps for 10 us so that waiting threads can see it.
REX_EXTERN(__imp__sub_82A18960);
REX_HOOK_RAW(sub_82A18960) {
  g_base.store(base, std::memory_order_relaxed);
  if (ctx.r3.u32 != REX_LOAD_U32(kJobEvent) || !JobWaitsEnabled()) {
    __imp__sub_82A18960(ctx, base);
    return;
  }
  spiderman3::JobWaits::Changed();
  ctx.r3.u64 = 1;
}

// Called by the manifest where a thread has finished a job and counted it off; job + 32 is its
// group, or -1 for none. The last job of a group wakes the threads that wait for the group and
// makes jobs of groups that depend on it available.
static void JobFinished(uint32_t job) {
  uint8_t* base = g_base.load(std::memory_order_relaxed);
  if (!base || !JobWaitsEnabled()) {
    return;
  }
  const auto idle = [base](uint32_t waiting, uint32_t running) {
    return static_cast<int32_t>(REX_LOAD_U32(waiting) + REX_LOAD_U32(running)) <= 0;
  };
  const uint32_t group = REX_LOAD_U32(job + 32);
  bool done = idle(kJobs + 72, kJobs + 76);
  if (group != ~0u) {
    const uint32_t entry = REX_LOAD_U32(kJobs + 60) + group * 32;
    done = done || idle(entry, entry + 28);
  }
  if (done) {
    spiderman3::JobWaits::Changed();
  }
}

void Spiderman3JobFinished(PPCRegister& job) { JobFinished(job.u32); }
void Spiderman3BatchJobFinished(PPCRegister& job) { JobFinished(job.u32 - 28); }

// XInputGetState(user, state). Every read asks the app's UI thread for news of the controllers and
// waits for it, and the game reads all four players every frame. A player without a controller is
// asked again only twice a second.
REX_EXTERN(__imp__sub_82A17418);
REX_HOOK_RAW(sub_82A17418) {
  constexpr uint32_t kNotConnected = 1167;
  static std::array<std::atomic<int64_t>, 4> ask_again{};
  const uint32_t user = ctx.r3.u32;
  const int64_t now = NowMs();
  if (user < 4 && now < ask_again[user].load(std::memory_order_relaxed)) {
    ctx.r3.u64 = kNotConnected;
    return;
  }
  __imp__sub_82A17418(ctx, base);
  if (user < 4) {
    ask_again[user].store(ctx.r3.u32 == kNotConnected ? now + 500 : 0, std::memory_order_relaxed);
  }
}

// FMOD mixes into a ring of four 256-sample blocks that XAudio plays in a loop, and its mixer thread
// asks for the play position about every 1.3 ms to see which blocks have been played. XAudio moves
// that position by one block per request for sound, which the console makes every 5.33 ms. A host
// device that takes 1024 samples at a time makes four requests at once: the position goes once
// around the ring between two looks, the mixer sees no movement, and every sound runs several times
// too slowly (the story waits for its narrator, so the tutorial stops). Requests are therefore
// spaced out here: 5 ms apart, at most one of them early, which is still faster than the host takes
// them. SPIDERMAN3_AUDIO_PACING=0 in the environment turns it off, for comparison.
REX_EXTERN(__imp__sub_8299A028);
REX_HOOK_RAW(sub_8299A028) {
  static const bool enabled = [] {
    const char* given = std::getenv("SPIDERMAN3_AUDIO_PACING");
    return !given || *given != '0';
  }();
  if (enabled) {
    constexpr auto kSpacing = std::chrono::microseconds(5000);
    static Clock::time_point due;  // one client, so one thread
    const auto now = Clock::now();
    due = std::max(due + kSpacing, now - kSpacing);
    if (due > now && !Stopping(ctx)) {
      std::this_thread::sleep_until(due);
    }
  }
  __imp__sub_8299A028(ctx, base);
}
