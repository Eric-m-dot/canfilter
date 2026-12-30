#ifndef CANFILTER_CONTROL_H
#define CANFILTER_CONTROL_H

#include <stdbool.h>
#include <stdint.h>

#define CONTROL_ACC_TIMEOUT_MS 300U
#define CONTROL_INPUT_TIMEOUT_MS 500U

typedef struct {
  bool speed_lockout;
  bool fake_lead;
  bool copy_distance;
} control_options;

typedef enum {
  CONTROL_REJECTED,
  CONTROL_QUEUED,
  CONTROL_EVICTED_OLDEST
} control_queue_result;

typedef enum {
  CONTROL_FORWARD_ORIGINAL,
  CONTROL_FORWARD_CANCEL,
  CONTROL_UPDATE_CHECKSUM,
  CONTROL_DIRECT_ALREADY_SENT
} control_action;

// Classic Toyota frame length includes the final checksum byte.
uint8_t toyota_checksum(uint32_t id, const uint8_t *data, uint8_t length);

// One gateway. The CAN and timer callbacks must serialize access to this state.
void control_reset(void);
void control_expire_commands(void);
void control_observe_vehicle(uint32_t id, const uint8_t *data, uint32_t dlc, uint32_t now);
bool control_pre_collision_idle(uint32_t id, const uint8_t *data, uint32_t dlc, uint32_t now);
control_queue_result control_queue_acc(const uint8_t data[8], uint32_t now);
// Validated vehicle-side ACC. True only if a direct command is now active.
bool control_observe_direct(const uint8_t data[8], uint32_t now);

// Only changes the first seven bytes. The caller owns the Toyota checksum.
control_action control_handle_acc(uint8_t data[8], uint32_t now, bool inhibited,
                                  const control_options *options);

#endif
