#ifndef CANFILTER_MAINTENANCE_H
#define CANFILTER_MAINTENANCE_H
#include "operating_state.h"

/* Admission limits, not measurements of wall time while flash is stalled. */
#define FLASH_START_BUDGET_MS 5U
#define MAINTENANCE_REQUEST_MS 250U
#define MAINTENANCE_MAX_STEPS 4U

bool maintenance_begin(volatile Operation *op, uint32_t now, bool healthy, bool idle);
void maintenance_finish(volatile Operation *op, ConfigResult result);
#endif
