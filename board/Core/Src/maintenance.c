#include "maintenance.h"

bool maintenance_begin(volatile Operation *op, uint32_t now, bool healthy, bool idle)
{
  if (op->result != SAVE_PENDING) return false;
  bool ongoing = op->mode == STATE_MAINTENANCE;
  bool eligible = ongoing || op->mode == STATE_NORMAL || op->mode == STATE_PASSTHROUGH;
  if (!eligible || !healthy || !bench_window(op, now) ||
      now - op->request_ms >= MAINTENANCE_REQUEST_MS ||
      !persistent_profile(op->requested) ||
      (!ongoing && !idle)) {
    if (ongoing) op->mode = selected_mode(op->features);
    op->result = SAVE_DENIED;
    return false;
  }
  /* A diagnostic poll between steps may still be finishing. Operational
     traffic closes bench_window permanently and never reaches this wait. */
  if (!idle) return false;
  op->mode = STATE_MAINTENANCE;
  ++op->steps;
  return true;
}

void maintenance_finish(volatile Operation *op, ConfigResult result)
{
  if (op->mode != STATE_MAINTENANCE) return;
  if (result == CONFIG_PENDING) {
    if (op->steps < MAINTENANCE_MAX_STEPS) return;
    /* At most one erase and one append per page. Never retry indefinitely. */
    result = CONFIG_VERIFY_ERROR;
  }
  op->result = (uint8_t)result;
  if (result == CONFIG_OK) op->features = op->requested;
  op->mode = (result == CONFIG_LOCK_ERROR || result == CONFIG_LAYOUT_ERROR ||
              result == CONFIG_CORRUPT) ? STATE_FAULT : selected_mode(op->features);
}
