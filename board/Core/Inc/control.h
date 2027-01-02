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
  CONTROL_CANCEL_REJECTED,
  CONTROL_QUEUED,
  CONTROL_EVICTED_OLDEST
} control_queue_result;

typedef enum {
  CONTROL_DIRECT_CANCELLED,
  CONTROL_DIRECT_ACTIVE,
  CONTROL_CANCEL_PENDING
} control_direct_result;

typedef enum {
  FILTER_IDLE,
  FILTER_CONTINUE,
  FILTER_REFRESH
} filter_observation;

typedef enum {
  CONTROL_FORWARD_ORIGINAL,
  CONTROL_FORWARD_CANCEL,
  CONTROL_UPDATE_CHECKSUM,
  CONTROL_TRANSLATE_CANCEL,
  CONTROL_DIRECT_ALREADY_SENT
} control_action;

// Classic Toyota frame length includes the final checksum byte.
uint8_t toyota_checksum(uint32_t id, const uint8_t *data, uint8_t length);

// One gateway. The CAN and timer callbacks must serialize access to this state.
void control_reset(void);
void control_expire_commands(void);
void control_observe_vehicle(uint32_t id, const uint8_t *data, uint32_t dlc, uint32_t now);
bool control_pre_collision_idle(uint32_t id, const uint8_t *data, uint32_t dlc, uint32_t now);
// Direct-only FILTER. Caller verifies frame direction, format, DLC and checksum.
// Only FILTER_REFRESH restarts the independent timer in the gateway.
bool control_filter_ready(uint32_t now);
bool control_cancel_requested(const uint8_t *data);
bool control_radar_priority(const uint8_t data[8]);
bool control_filter_stream_fresh(uint32_t now);
filter_observation control_filter_observe_direct(const uint8_t data[8], uint32_t now);
bool control_radar_duplicate(const uint8_t data[8], uint32_t now);

// Historical host comparison only. Caller validates the translated frame first.
control_queue_result control_queue_acc(const uint8_t data[8], uint32_t now);
// A direct non-cancel cannot replace or refresh a pending translated cancel.
control_direct_result control_observe_direct(const uint8_t data[8], uint32_t now);

// Only changes the first seven bytes. The caller owns the Toyota checksum.
// CONTROL_TRANSLATE_CANCEL remains pending until the caller expires commands
// after immediate mailbox submission, or normal expiry/inhibition intervenes.
control_action control_handle_acc(uint8_t data[8], uint32_t now, bool inhibited,
                                  const control_options *options);

#endif
