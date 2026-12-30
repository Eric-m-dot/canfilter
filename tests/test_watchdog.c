#include "watchdog.h"
#include <assert.h>
#include <stdio.h>

static void simulate_loop(uint32_t hz, uint32_t delay_ms)
{
  Watchdog wd;
  watchdog_start(&wd, 0);
  WatchdogSample sample = {.can_ready = true};
  for (unsigned i = 0; i < 1000; ++i) {
    sample.now += delay_ms;
    sample.heartbeat = sample.now / 10U;
    sample.last_timer_ms = sample.heartbeat * 10U;
    for (unsigned j = 0; j < 4; ++j) {
      sample.io[j].pending = true;
      sample.io[j].completed += 40;
    }
    assert((sample.now - wd.last_feed) * 1000U < WD_PERIOD_US(hz));
    bool due = sample.heartbeat != wd.heartbeat;
    assert(watchdog_service_due(&wd, &sample) == due);
  }
  // A simulated hang stops all refreshes. Test the last whole millisecond
  // before expiry and the first at or after it.
  uint32_t deadline = (WD_PERIOD_US(hz) + 999U) / 1000U;
  assert((deadline - 1U) * hz < 1000U * WD_DIVISOR * (WD_RELOAD + 1U));
  assert(deadline * hz >= 1000U * WD_DIVISOR * (WD_RELOAD + 1U));
}

int main(void)
{
  assert(WD_PERIOD_US(WD_LSI_MIN_HZ) == 133333U);
  assert(WD_PERIOD_US(WD_LSI_NOMINAL_HZ) == 100000U);
  assert(WD_PERIOD_US(WD_LSI_MAX_HZ) == 66666U);
  const unsigned rates[] = {WD_LSI_MIN_HZ, WD_LSI_NOMINAL_HZ, WD_LSI_MAX_HZ};
  for (unsigned r = 0; r < 3; ++r) {
    simulate_loop(rates[r], MAIN_LOOP_DELAY_MS);
    simulate_loop(rates[r], MAIN_LOOP_DELAY_MS + 1U);
    simulate_loop(rates[r], 39U);
  }
  for (unsigned i = 0; i < 6; ++i)
    assert(reset_flags((1U << (26U + i)) | 3U) == (1U << i));
  assert(reset_flags(0xFC000003U) == 63U);
  for (unsigned bus = 0; bus < 4; ++bus) {
    Watchdog wd;
    watchdog_start(&wd, UINT32_MAX - 19U);
    WatchdogSample s = {.can_ready = true, .heartbeat = 1, .now = 19U, .last_timer_ms = 19U};
    s.io[bus].pending = true;
    assert(watchdog_service_due(&wd,&s));
    s.now++;
    s.heartbeat++;
    s.last_timer_ms = s.now;
    assert(!watchdog_service_due(&wd,&s) && wd.blocked == WD_STALLED);
    s.io[bus].completed++;
    assert(watchdog_service_due(&wd,&s));
    s.now += WD_PROGRESS_MS;
    s.io[bus].pending = false;
    assert(!watchdog_service_due(&wd,&s) && wd.blocked == WD_NO_TIMER);
    s.heartbeat++;
    s.last_timer_ms = s.now;
    s.flash_busy = true;
    assert(!watchdog_service_due(&wd,&s) && wd.blocked == WD_FLASH_BUSY);
    s.flash_busy = false;
    s.can_ready = false;
    assert(!watchdog_service_due(&wd,&s) && wd.blocked == WD_CAN_DOWN);
    s.can_ready = true;
    assert(watchdog_service_due(&wd,&s));
  }
  puts("Watchdog: theoretical periods, loop loads, stalls, rollover and flags passed");
  return 0;
}
