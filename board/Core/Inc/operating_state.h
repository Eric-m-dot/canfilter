#ifndef CANFILTER_OPERATING_STATE_H
#define CANFILTER_OPERATING_STATE_H
#include "configuration.h"

#define F_FORCE_PASSTHRU (1U << 4)
#define F_MIRROR_ACC_MSG (1U << 5)
#define F_SET_DISTANCE_REQ (1U << 6)
#define FILTER_PROFILE (F_MIRROR_ACC_MSG | F_SET_DISTANCE_REQ)
#define STOCK_MIRROR_PROFILE (0x0080U | F_FORCE_PASSTHRU | F_MIRROR_ACC_MSG)

/* Legacy synthetic ACC generation is only retained for host comparisons. */
#ifdef CANFILTER_ACC_REFERENCE
#if !defined(CANFILTER_HOST_BUILD) || defined(STM32F105xC) || defined(__arm__) || defined(__thumb__)
#error "ACC reference is restricted to offline host regressions"
#endif
#endif

#define CRASH_THRS_PASSTHRU 10U
#define BENCH_SETTLE_MS 2000U
#define BENCH_END_MS 60000U

typedef enum {
  STATE_INITIALIZING, STATE_NORMAL, STATE_PASSTHROUGH, STATE_MAINTENANCE, STATE_FAULT,
  STATE_STOCK_MIRROR = 5
} OperatingState;

enum {
  SAVE_NONE = 0x80, SAVE_PENDING, SAVE_DENIED, SAVE_TEMPORARY
};

typedef struct {
  OperatingState mode;
  ConfigResult loaded;
  uint16_t features;
  uint16_t requested;
  uint32_t request_ms;
  uint8_t steps;
  uint8_t result;
  uint8_t sequence;
  bool traffic_seen;
} Operation;

void operation_start(volatile Operation *op, uint16_t initial, ConfigResult loaded,
                     uint8_t crashes);
void operation_request(volatile Operation *op, uint16_t value, uint8_t persist,
                       uint32_t uptime_ms);
OperatingState selected_mode(uint16_t value);
bool persistent_profile(uint16_t value);
bool bench_window(const volatile Operation *op, uint32_t uptime_ms);

#endif
