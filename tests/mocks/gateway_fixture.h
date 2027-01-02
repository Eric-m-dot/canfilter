#ifndef GATEWAY_FIXTURE_H
#define GATEWAY_FIXTURE_H

/* Each test executable starts with fresh firmware globals. Never link a
 * physical device or the bootstub into host replay. */
#define GATEWAY_HOST_TEST
#include "../../board/Core/Src/main.c"

bool configuration_valid(uint16_t value)
{
  return (value & ~CONFIG_FEATURE_MASK) == 0U;
}

ConfigResult configuration_save(uint16_t value)
{
  (void)value;
  return CONFIG_CONTEXT_ERROR;  /* No persistent writes in the host fixture. */
}

static void fixture_start(uint16_t features)
{
  static CAN_TypeDef controllers[2];
  hcan1 = (CAN_HandleTypeDef){&controllers[0], 3};
  hcan2 = (CAN_HandleTypeDef){&controllers[1], 3};
  control_reset();
  isotp_reset(&diagnostic_link);
  boot_count = 1;
  operation_start(&operation, features, CONFIG_OK, boot_count);
#ifndef CANFILTER_ACC_REFERENCE
  boot_flags = 2U;
  acc_startup_init(&acc_startup, boot_flags, boot_count);
  poll_acc_startup(ticks, false);
#endif
  crash_state = CRASH_STATE_PENDING;
  last_timer_ms = ticks;
  watchdog_start(&watchdog, ticks);
}

static void fixture_receive(unsigned bus, CAN_RxHeaderTypeDef frame, const uint8_t data[8])
{
  assert(bus < 2U && !source && !depth);
  rx = frame;
  memcpy(input, data, sizeof(input));
  source = can_handles[bus];
  if (bus == 0) HAL_CAN_RxFifo0MsgPendingCallback(source);
  else HAL_CAN_RxFifo1MsgPendingCallback(source);
  assert(!source && !depth);
}
#endif
