// Spider-Man 3: how the threads of the game's job queue sleep and wake.
//
// Five workers and the main thread share one queue. A worker with nothing to do waits for an event,
// 1 ms at a time, and looks at the queue again. A thread that waits for a group of jobs sets that
// event and leaves it set until the group is done, so that no worker sleeps meanwhile, and runs jobs
// itself in a loop with a Sleep(0). Every one of these threads then looks at the queue without a
// pause, also when the last job of the group is a long one: during a movie five threads used about
// 69% of a core each.
//
// Here all of them sleep on one counter, which changes when a job is added and when the last job of
// a group ends. A thread remembers the value it last saw. If the counter has moved since, the thread
// looks at the queue again at once, so a change that comes between its last look and its sleep is not
// lost. The time limits are only a safety net.
#pragma once

#include <os/os_sync_wait_on_address.h>

#include <atomic>
#include <cstdint>

namespace spiderman3 {

class JobWaits {
 public:
  static void Changed() {
    changes_.fetch_add(1);
    if (sleeping_.load() != 0) {
      os_sync_wake_by_address_all(&changes_, sizeof(changes_), OS_SYNC_WAKE_BY_ADDRESS_NONE);
    }
  }

  static void Wait(uint64_t limit_ns) {
    thread_local uint32_t seen = 0;
    const uint32_t now = changes_.load();
    if (now == seen) {
      sleeping_.fetch_add(1);
      os_sync_wait_on_address_with_timeout(&changes_, now, sizeof(changes_),
                                           OS_SYNC_WAIT_ON_ADDRESS_NONE,
                                           OS_CLOCK_MACH_ABSOLUTE_TIME, limit_ns);
      sleeping_.fetch_sub(1);
    }
    seen = changes_.load();
  }

 private:
  static inline std::atomic<uint32_t> changes_{1};
  static inline std::atomic<uint32_t> sleeping_{0};
};

}  // namespace spiderman3
