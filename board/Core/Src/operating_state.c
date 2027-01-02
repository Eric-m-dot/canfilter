#include "operating_state.h"

OperatingState selected_mode(uint16_t value)
{
  if (value == STOCK_MIRROR_PROFILE) return STATE_STOCK_MIRROR;
  return (value & F_FORCE_PASSTHRU) ? STATE_PASSTHROUGH : STATE_NORMAL;
}

bool persistent_profile(uint16_t value)
{
#ifdef CANFILTER_ACC_REFERENCE
  return configuration_valid(value);
#else
  return value == 0U || value == FILTER_PROFILE || value == F_FORCE_PASSTHRU;
#endif
}

void operation_start(volatile Operation *op, uint16_t initial, ConfigResult loaded,
                     uint8_t crashes)
{
  /* Validate the original word, including unknown bits. Restrict only the
   * active copy so a boot never migrates or writes a legacy configuration. */
  const uint16_t active = persistent_profile(initial) ? initial : (initial & F_FORCE_PASSTHRU);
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
  const bool mirror = value == STOCK_MIRROR_PROFILE;
  if (persist > 1U || (mirror ? persist != 0U : !configuration_valid(value))) {
    op->result = CONFIG_INVALID;
  } else if ((!mirror && !persistent_profile(value)) || op->mode == STATE_FAULT ||
             op->mode == STATE_INITIALIZING) {
    op->result = SAVE_DENIED;
  } else if ((mirror || op->mode == STATE_STOCK_MIRROR) &&
             (persist || !bench_window(op, uptime_ms))) {
    op->result = SAVE_DENIED;
  } else if ((value == FILTER_PROFILE || op->features == FILTER_PROFILE) &&
             !bench_window(op, uptime_ms)) {
    /* No live switch between controllers. Silence is not a mode request. */
    op->result = SAVE_DENIED;
  } else if (!persist) {
    op->features = value;
    op->mode = selected_mode(value);
    op->result = SAVE_TEMPORARY;
  } else {
    op->result = bench_window(op, uptime_ms) ? SAVE_PENDING : SAVE_DENIED;
  }
}
