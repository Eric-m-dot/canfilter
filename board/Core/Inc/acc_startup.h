#ifndef CANFILTER_ACC_STARTUP_H
#define CANFILTER_ACC_STARTUP_H

#include <stdbool.h>
#include <stdint.h>

/* First acquisition has no uptime limit. The spacing between consecutive
 * observations is bounded independently of the controller-loss deadline. */
#define ACC_STARTUP_FRAMES 3U
#define ACC_STARTUP_MIN_GAP_MS 10U
#define ACC_STARTUP_MAX_GAP_MS 90U

/* Service 2 byte 58. Keep v5 code 3 (STOCK_TIMEOUT) reserved. */
typedef enum {
  ACC_DISABLED = 0, ACC_LISTENING = 1, ACC_FILTER = 2,
  ACC_STOCK_LOSS = 4, ACC_STOCK_RESET = 5
} AccSelection;

typedef struct {
  AccSelection selection;
  uint32_t last_direct_ms;
  uint16_t timer_ticks;
  uint8_t streak;
  bool late_direct;
} AccStartup;

/* Call once per boot. Neither traffic nor a profile change may clear a
 * loss/reset lock. CAN and TIM6 handlers are serialized. */
void acc_startup_init(AccStartup *s, uint8_t reset_flags, uint8_t boots);
void acc_startup_poll(AccStartup *s, uint32_t now, bool timer_tick);
void acc_startup_interrupt(AccStartup *s);
void acc_startup_command(AccStartup *s, uint32_t now, bool eligible);

#endif
