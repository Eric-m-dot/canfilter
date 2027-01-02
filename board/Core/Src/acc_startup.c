#include "acc_startup.h"
#include "control.h"

/* reset_flags() returns RCC_CSR bits 31:26. Cold initialization may add a
 * software reset and a pin flag. A warm reset alone cannot mean ignition. */
enum { RESET_POWER = 2U, RESET_WATCHDOG_OR_LOW_POWER = 0x38U, TICK_MS = 10U };

void acc_startup_init(AccStartup *s, uint8_t flags, uint8_t boots)
{
  const bool power = (flags & RESET_POWER) && !(flags & RESET_WATCHDOG_OR_LOW_POWER);
  *s = (AccStartup){.selection = power && boots == 1U ? ACC_LISTENING : ACC_STOCK_RESET};
}

void acc_startup_poll(AccStartup *s, uint32_t now, bool timer_tick)
{
  if (s->selection == ACC_LISTENING) {
    /* Age a partial sequence, never the opportunity to acquire. Retire
     * stale evidence even if no more CAN arrives before the clock wraps. */
    if (!s->streak) return;
    if (timer_tick) ++s->timer_ticks;
    if (now - s->last_direct_ms > ACC_STARTUP_MAX_GAP_MS ||
        s->timer_ticks > ACC_STARTUP_MAX_GAP_MS / TICK_MS) {
      s->streak = 0U;
    }
    return;
  }
  if (s->selection != ACC_FILTER) return;
  if (timer_tick) ++s->timer_ticks;
  if (now - s->last_direct_ms >= CONTROL_ACC_TIMEOUT_MS ||
      s->timer_ticks >= CONTROL_ACC_TIMEOUT_MS / TICK_MS) {
    s->selection = ACC_STOCK_LOSS;
  }
}

void acc_startup_interrupt(AccStartup *s)
{
  s->streak = 0U;
}

/* Input is a vehicle-side, standard, checksummed non-cancel only. Observe
 * controller presence separately from permission to suppress a duplicate.
 * A valid stream during PCS must never clear its hold or queue a command. */
void acc_startup_command(AccStartup *s, uint32_t now, bool eligible)
{
  acc_startup_poll(s, now, false);
  if (s->selection == ACC_LISTENING) {
    if (!eligible) {
      acc_startup_interrupt(s);
      return;
    }
    const uint32_t gap = now - s->last_direct_ms;
    if (gap < ACC_STARTUP_MIN_GAP_MS) s->streak = 0U;
    s->last_direct_ms = now;
    s->timer_ticks = 0U;
    if (++s->streak < ACC_STARTUP_FRAMES) return;
    s->selection = ACC_FILTER;
  } else if (s->selection == ACC_FILTER) {
    s->last_direct_ms = now;
    s->timer_ticks = 0U;
  } else if (s->selection != ACC_DISABLED) {
    s->late_direct = true;
  }
}
