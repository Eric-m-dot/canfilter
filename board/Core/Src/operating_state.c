#include "operating_state.h"

OperatingState selected_mode(uint16_t value)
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

bool bench_window(const volatile Operation *op, uint32_t uptime_ms)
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
  op->request_ms = uptime_ms;
  op->steps = 0;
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
