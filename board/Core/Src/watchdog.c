#include "watchdog.h"

_Static_assert(WD_PROGRESS_MS * 1000U < WD_PERIOD_US(WD_LSI_MAX_HZ),
               "Progress budget exceeds minimum watchdog period");
_Static_assert(MAIN_LOOP_DELAY_MS < WD_PROGRESS_MS, "Loop delay exceeds budget");

uint8_t reset_flags(uint32_t csr)
{
  /* RM0008 RCC_CSR[31:26]. Multiple causes may be latched across boot. */
  return (uint8_t)(csr >> 26);
}

void watchdog_start(Watchdog *wd, uint32_t now)
{
  *wd = (Watchdog){0};
  wd->last_feed = now;
  for (unsigned i = 0; i < 4; ++i) {
    wd->last_progress[i] = now;
  }
}

bool watchdog_service_due(Watchdog *wd, const WatchdogSample *s)
{
  /* Require a new TIM6 interrupt since the previous reload. Bus silence is
     normal. Pending traffic with no RX or TX progress is different. */
  uint8_t blocked = 0;
  /* A pending heartbeat can age out while another fault prevents reloads
     or while the main loop is delayed. Measure from the interrupt itself. */
  if (s->now - s->last_timer_ms >= WD_PROGRESS_MS) {
    blocked |= WD_NO_TIMER;
  }
  if (!s->can_ready) {
    blocked |= WD_CAN_DOWN;
  }
  if (s->flash_busy) {
    blocked |= WD_FLASH_BUSY;
  }
  for (unsigned i = 0; i < 4; ++i) {
    if (!s->io[i].pending || s->io[i].completed != wd->completed[i]) {
      wd->last_progress[i] = s->now;
      wd->completed[i] = s->io[i].completed;
    } else if (s->now - wd->last_progress[i] >= WD_PROGRESS_MS) {
      blocked |= WD_STALLED;
    }
  }
  wd->blocked = blocked;
  if (blocked || s->heartbeat == wd->heartbeat || s->now == wd->last_feed) {
    return false;
  }
  wd->heartbeat = s->heartbeat;
  wd->last_feed = s->now;
  return true;
}
