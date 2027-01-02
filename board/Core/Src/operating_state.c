#include "operating_state.h"

OperatingState selected_mode(uint16_t value)
{
#ifdef CANFILTER_ACC_REFERENCE
  return (value & F_FORCE_PASSTHRU) ? STATE_PASSTHROUGH : STATE_NORMAL;
#else
  return value == F_FORCE_PASSTHRU ? STATE_PASSTHROUGH : STATE_NORMAL;
#endif
}

bool persistent_profile(uint16_t value)
{
#ifdef CANFILTER_ACC_REFERENCE
  return configuration_valid(value);
#else
  return value == STOCK_PROFILE || value == FILTER_PROFILE;
#endif
}

void operation_start(volatile Operation *op, uint16_t initial, ConfigResult loaded,
                     uint8_t crashes)
{
  /* Old passthrough or mixed masks load as STOCK without rewriting flash.
   * Only an explicit, successfully loaded FILTER record can enable filtering.
   * Validate the unmodified word below so malformed settings still fault. */
  bool saved = loaded == CONFIG_OK || loaded == CONFIG_RECOVERED;
  uint16_t active = saved && persistent_profile(initial) ? initial : STOCK_PROFILE;
#ifdef CANFILTER_ACC_REFERENCE
  if (loaded == CONFIG_EMPTY) active = initial;
#endif
  *op = (Operation){ .features = active, .loaded = loaded, .result = SAVE_NONE };
  bool valid = loaded == CONFIG_EMPTY || loaded == CONFIG_OK || loaded == CONFIG_RECOVERED;
  op->mode = valid && configuration_valid(initial) && crashes < CRASH_THRS_PASSTHRU
             ? selected_mode(op->features) : STATE_FAULT;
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
  } else if (op->mode == STATE_FAULT || op->mode == STATE_INITIALIZING ||
             (!persistent_profile(value) && (persist || value != F_FORCE_PASSTHRU))) {
    op->result = SAVE_DENIED;
#ifdef CANFILTER_ACC_REFERENCE
  } else if (persist && !bench_window(op, uptime_ms)) {
#else
  } else if (!bench_window(op, uptime_ms)) {
#endif
    /* Even temporary diagnostics are unavailable once ordinary traffic starts. */
    op->result = SAVE_DENIED;
  } else if (!persist) {
    op->features = value;
    op->mode = selected_mode(value);
    op->result = SAVE_TEMPORARY;
  } else {
    op->result = SAVE_PENDING;
  }
}
