#include "control.h"

#include <string.h>

// Keep the usable capacity of the original 16-slot, one-empty-slot ring.
#define ACC_CAPACITY 15U
#define LOCKOUT_HOLD_MS 500U

typedef struct {
  uint32_t ms;
  bool valid;
} sample_time;

typedef struct {
  uint32_t ms;
  uint8_t data[7];
} acc_command;

static struct {
  sample_time speed, cruise, lockout, pcs, pcs2;
  uint16_t speed_centi_kph;
  uint8_t low_speed_lockout;
  bool cruise_active, hybrid;
  sample_time speed_lockout;
} vehicle;

static struct {
  acc_command queue[ACC_CAPACITY];
  unsigned head, count;
  sample_time direct, translated;
} commands;

uint8_t toyota_checksum(uint32_t id, const uint8_t *data, uint8_t length)
{
  uint32_t sum = (id >> 8) + (id & 0xFFU) + length;
  for (unsigned i = 0; i + 1U < length; ++i) sum += data[i];
  return (uint8_t)sum;
}

void control_expire_commands(void)
{
  commands.head = commands.count = 0;
  commands.direct.valid = commands.translated.valid = false;
}

void control_reset(void)
{
  control_expire_commands();
  memset(&vehicle, 0, sizeof(vehicle));
}

static bool fresh(sample_time *sample, uint32_t now, uint32_t limit)
{
  // Unsigned subtraction also works across a tick counter rollover.
  if (now - sample->ms >= limit) {
    sample->valid = false;
  }
  return sample->valid;
}

static bool inputs_fresh(uint32_t now)
{
  return fresh(&vehicle.speed, now, CONTROL_INPUT_TIMEOUT_MS) &&
         fresh(&vehicle.cruise, now, CONTROL_INPUT_TIMEOUT_MS) &&
         fresh(&vehicle.lockout, now, CONTROL_INPUT_TIMEOUT_MS) &&
         fresh(&vehicle.pcs, now, CONTROL_INPUT_TIMEOUT_MS) &&
         fresh(&vehicle.pcs2, now, CONTROL_INPUT_TIMEOUT_MS);
}

static void observe(sample_time *sample, uint32_t now, bool valid)
{
  // Don't let the first good frame after a gap revive a pending command.
  if (!valid || !fresh(sample, now, CONTROL_INPUT_TIMEOUT_MS)) {
    commands.count = 0;
    vehicle.speed_lockout.valid = false;
  }
  sample->ms = now;
  sample->valid = valid;
}

void control_observe_vehicle(uint32_t id, const uint8_t *data, uint32_t dlc, uint32_t now)
{
  switch (id) {
    case 0xB4U:
      observe(&vehicle.speed, now, dlc == 8U);
      if (vehicle.speed.valid) {
        vehicle.speed_centi_kph = (uint16_t)((data[5] << 8) | data[6]);
      }
      break;
    case 0x1D2U:
      observe(&vehicle.cruise, now, dlc == 8U);
      if (vehicle.cruise.valid) {
        vehicle.cruise_active = (data[0] & 0x20U) != 0U;
      }
      break;
    case 0x1D3U:
      observe(&vehicle.lockout, now, dlc == 8U);
      if (vehicle.lockout.valid) {
        vehicle.low_speed_lockout = (data[1] >> 5) & 3U;
      }
      break;
    case 0x245U:
      // Keep the legacy eight-byte hint. Only trust the short variant with
      // its own checksum. This latch can only inhibit the speed-lockout mask.
      if (dlc == 8U || (dlc == 5U && data[4] == toyota_checksum(id, data, 5U))) {
        vehicle.hybrid = true;
      }
      break;
    default:
      break;
  }
}

bool control_pre_collision_idle(uint32_t id, const uint8_t *data, uint32_t dlc, uint32_t now)
{
  // Only these complete factory frames are known idle. Changes that happen
  // to sum to the same checksum must also inhibit ACC modifications.
  static const uint8_t idle_pcs[] = {0, 0, 0, 0, 0, 0, 0x8C};
  static const uint8_t idle_pcs2[] = {0, 0, 1, 0, 0, 0, 0, 0x50};
  bool idle = false;
  if (id == 0x283U) {
    idle = dlc == sizeof(idle_pcs) && memcmp(data, idle_pcs, sizeof(idle_pcs)) == 0;
    observe(&vehicle.pcs, now, idle);
  } else if (id == 0x344U) {
    idle = dlc == sizeof(idle_pcs2) && memcmp(data, idle_pcs2, sizeof(idle_pcs2)) == 0;
    observe(&vehicle.pcs2, now, idle);
  }
  if (!idle) {
    control_expire_commands();
  }
  return idle;
}

static void remove_oldest(void)
{
  commands.head = (commands.head + 1U) % ACC_CAPACITY;
  --commands.count;
}

static void remove_expired(uint32_t now)
{
  while (commands.count && now - commands.queue[commands.head].ms >= CONTROL_ACC_TIMEOUT_MS) {
    remove_oldest();
  }
}

static bool cancel_requested(const uint8_t data[8])
{
  return (data[3] & 0x01U) != 0U; // ACC_CONTROL.CANCEL_REQ, distinct from cut-in.
}

bool control_observe_direct(const uint8_t data[8], uint32_t now)
{
  // A cancel was already delivered on the vehicle bus. Release both command
  // sources immediately, without opening another duplicate-suppression window.
  control_expire_commands();
  if (cancel_requested(data)) return false;
  commands.direct.ms = now;
  commands.direct.valid = true;
  return true;
}

control_queue_result control_queue_acc(const uint8_t data[8], uint32_t now)
{
  if (fresh(&commands.direct, now, CONTROL_ACC_TIMEOUT_MS) || !inputs_fresh(now)) {
    return CONTROL_REJECTED;
  }
  remove_expired(now);
  control_queue_result result = CONTROL_QUEUED;
  if (commands.count == ACC_CAPACITY) {
    remove_oldest();
    result = CONTROL_EVICTED_OLDEST;
  }
  acc_command *item = &commands.queue[(commands.head + commands.count) % ACC_CAPACITY];
  memcpy(item->data, data, sizeof(item->data));
  item->ms = now;
  ++commands.count;
  commands.translated.ms = now;
  commands.translated.valid = true;
  return result;
}

static void apply_speed_lockout(uint8_t data[8], bool enabled, uint32_t now)
{
  if (!enabled || vehicle.hybrid) {
    vehicle.speed_lockout.valid = false;
    return;
  }
  if (vehicle.speed_centi_kph < (vehicle.cruise_active ? 2100U : 2600U)) {
    vehicle.speed_lockout.ms = now;
    vehicle.speed_lockout.valid = true;
  }
  if (fresh(&vehicle.speed_lockout, now, LOCKOUT_HOLD_MS) && vehicle.speed_centi_kph < 4150U) {
    data[2] &= 0xDFU;
    data[3] &= 0xDFU;
  }
}

control_action control_handle_acc(uint8_t data[8], uint32_t now, bool inhibited,
                                  const control_options *options)
{
  // A validated factory cancellation takes priority over either controller.
  if (cancel_requested(data)) {
    control_expire_commands();
    return CONTROL_FORWARD_CANCEL;
  }
  if (inhibited) {
    control_expire_commands();
    return CONTROL_FORWARD_ORIGINAL;
  }
  if (fresh(&commands.direct, now, CONTROL_ACC_TIMEOUT_MS)) {
    return CONTROL_DIRECT_ALREADY_SENT;
  }
  if (!inputs_fresh(now)) {
    commands.count = 0;
    return CONTROL_FORWARD_ORIGINAL;
  }
  const unsigned stock_type = data[2] >> 6;
  remove_expired(now);
  if (fresh(&commands.translated, now, CONTROL_ACC_TIMEOUT_MS)) {
    if (!commands.count) {
      return CONTROL_FORWARD_ORIGINAL;
    }
    const uint8_t radar_status = data[2];
    const uint8_t cut_in = data[3] & 0x02U;
    memcpy(data, commands.queue[commands.head].data, sizeof(commands.queue[0].data));
    remove_oldest();
    data[2] |= radar_status & 0x0CU; // malfunction and dirty radar
    data[3] |= cut_in;
    if (options->copy_distance) {
      data[2] = (data[2] & 0xEFU) | (radar_status & 0x10U);
    }
    apply_speed_lockout(data, options->speed_lockout && stock_type != 1U, now);
    return CONTROL_UPDATE_CHECKSUM;
  }

  // The initialization payload belongs to the radar. Gateway uptime is
  // independent of the vehicle's ignition and radar startup sequence.
  if (vehicle.low_speed_lockout == 3U || stock_type != 2U) {
    return CONTROL_FORWARD_ORIGINAL;
  }
  data[2] = (data[2] & 0x3FU) | 0x41U;
  if (options->fake_lead) {
    if (vehicle.speed_centi_kph < 4150U && !(data[2] & 0x20U)) {
      data[2] |= 0x20U;
      data[3] &= 0xDFU;
    }
  } else {
    apply_speed_lockout(data, options->speed_lockout, now);
  }
  return CONTROL_UPDATE_CHECKSUM;
}
