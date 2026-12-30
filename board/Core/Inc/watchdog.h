#ifndef CANFILTER_WATCHDOG_H
#define CANFILTER_WATCHDOG_H

#include <stdbool.h>
#include <stdint.h>

#define WD_LSI_MIN_HZ 30000U
#define WD_LSI_NOMINAL_HZ 40000U
#define WD_LSI_MAX_HZ 60000U
#define WD_DIVISOR 4U
#define WD_RELOAD 999U
#define WD_PERIOD_US(hz) (((WD_RELOAD + 1U) * WD_DIVISOR * 1000000U) / (hz))
#define MAIN_LOOP_DELAY_MS 5U
#define WD_PROGRESS_MS 40U

/* One sample per main-loop pass. Each CAN bus has independent RX/TX progress. */
typedef struct {
  uint32_t completed;
  bool pending;
} CanProgress;

typedef struct {
  uint32_t now;
  uint32_t heartbeat;
  uint32_t last_timer_ms;
  CanProgress io[4];
  bool can_ready;
  bool flash_busy;
} WatchdogSample;

typedef struct {
  uint32_t heartbeat;
  uint32_t last_feed;
  uint32_t completed[4];
  uint32_t last_progress[4];
  uint8_t blocked;
} Watchdog;

enum {
  WD_NO_TIMER = 1U, WD_CAN_DOWN = 2U, WD_FLASH_BUSY = 4U, WD_STALLED = 8U
};

void watchdog_start(Watchdog *wd, uint32_t now);
bool watchdog_service_due(Watchdog *wd, const WatchdogSample *sample);
uint8_t reset_flags(uint32_t csr);
#endif
