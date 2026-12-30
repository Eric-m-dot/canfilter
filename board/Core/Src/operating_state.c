#include "operating_state.h"

static OperatingState selected_mode(uint16_t value)
{
  return (value & F_FORCE_PASSTHRU) ? STATE_PASSTHROUGH : STATE_NORMAL;
}

void operation_start(volatile Operation *op, uint16_t initial, ConfigResult loaded,
                     uint8_t crashes)
{
  *op = (Operation){ .features = initial, .loaded = loaded, .result = SAVE_NONE };
  bool valid = loaded == CONFIG_EMPTY || loaded == CONFIG_OK || loaded == CONFIG_RECOVERED;
  op->mode = valid && configuration_valid(initial) && crashes < CRASH_THRS_PASSTHRU
             ? selected_mode(initial) : STATE_FAULT;
}

static bool bench_window(const volatile Operation *op, uint32_t uptime_ms)
{
  /* A persistent request is for an isolated bench only. Any operational
     traffic closes this window for the rest of the boot, even at zero speed. */
  return !op->traffic_seen && uptime_ms >= BENCH_SETTLE_MS && uptime_ms < BENCH_END_MS;
}

void operation_request(volatile Operation *op, uint16_t value, uint8_t persist,
                       uint32_t uptime_ms)
{
  /* One outstanding request. A second request must not overwrite its result. */
  if (op->mode == STATE_MAINTENANCE || op->result == SAVE_PENDING) {
    return;
  }
  op->sequence++;
  op->requested = value;
  if (persist > 1U || !configuration_valid(value)) {
    op->result = CONFIG_INVALID;
  } else if (op->mode == STATE_FAULT || op->mode == STATE_INITIALIZING) {
    op->result = SAVE_DENIED;
  } else if (!persist) {
    op->features = value;
    op->mode = selected_mode(value);
    op->result = SAVE_TEMPORARY;
  } else {
    op->result = bench_window(op, uptime_ms) ? SAVE_PENDING : SAVE_DENIED;
  }
}

bool maintenance_begin(volatile Operation *op, uint32_t uptime_ms, bool idle)
{
  if (op->result != SAVE_PENDING) {
    return false;
  }
  if ((op->mode != STATE_NORMAL && op->mode != STATE_PASSTHROUGH) ||
      !idle || !bench_window(op, uptime_ms) || !configuration_valid(op->requested)) {
    op->result = SAVE_DENIED;
    return false;
  }
  op->mode = STATE_MAINTENANCE;
  return true;
}

void maintenance_finish(volatile Operation *op, ConfigResult result)
{
  if (op->mode != STATE_MAINTENANCE) {
    return;
  }
  op->result = (uint8_t)result;
  if (result == CONFIG_OK) {
    op->features = op->requested;
  }
  op->mode = (result == CONFIG_LOCK_ERROR || result == CONFIG_LAYOUT_ERROR ||
              result == CONFIG_CORRUPT) ? STATE_FAULT : selected_mode(op->features);
}
