#ifndef CANFILTER_OPERATING_STATE_H
#define CANFILTER_OPERATING_STATE_H
#include "configuration.h"

#define F_FORCE_PASSTHRU (1U << 4)
#define CRASH_THRS_PASSTHRU 10U
#define BENCH_SETTLE_MS 2000U
#define BENCH_END_MS 60000U

typedef enum {
  STATE_INITIALIZING, STATE_NORMAL, STATE_PASSTHROUGH, STATE_MAINTENANCE, STATE_FAULT
} OperatingState;

enum {
  SAVE_NONE = 0x80, SAVE_PENDING, SAVE_DENIED, SAVE_TEMPORARY
};

typedef struct {
  OperatingState mode;
  ConfigResult loaded;
  uint16_t features;
  uint16_t requested;
  uint8_t result;
  uint8_t sequence;
  bool traffic_seen;
} Operation;

void operation_start(volatile Operation *op, uint16_t initial, ConfigResult loaded,
                     uint8_t crashes);
void operation_request(volatile Operation *op, uint16_t value, uint8_t persist,
                       uint32_t uptime_ms);
bool maintenance_begin(volatile Operation *op, uint32_t uptime_ms, bool idle);
void maintenance_finish(volatile Operation *op, ConfigResult result);

#endif
