#include "control.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static const uint8_t idle_pcs[] = {0, 0, 0, 0, 0, 0, 0x8C};
static const uint8_t idle_pcs2[] = {0, 0, 1, 0, 0, 0, 0, 0x50};
static const uint8_t stock[8] = {19, 0, 0x80, 0, 0, 0, 0, 0xE1};
static const control_options defaults = {true, false, true};

static void speed(uint16_t centi_kph, uint32_t now)
{
  uint8_t data[8] = {0};
  data[5] = (uint8_t)(centi_kph >> 8);
  data[6] = (uint8_t)centi_kph;
  data[7] = toyota_checksum(0xB4, data, 8);
  control_observe_vehicle(0xB4, data, 8, now);
}

static void inputs(uint32_t now, uint16_t centi_kph, bool active, bool initializing)
{
  uint8_t cruise[8] = {0};
  uint8_t lockout[8] = {0};
  cruise[0] = active ? 0x20 : 0;
  lockout[1] = initializing ? 0x60 : 0;
  cruise[7] = toyota_checksum(0x1D2, cruise, 8);
  lockout[7] = toyota_checksum(0x1D3, lockout, 8);
  speed(centi_kph, now);
  control_observe_vehicle(0x1D2, cruise, 8, now);
  control_observe_vehicle(0x1D3, lockout, 8, now);
  assert(control_pre_collision_idle(0x283, idle_pcs, 7, now));
  assert(control_pre_collision_idle(0x344, idle_pcs2, 8, now));
}

static void expect_original(uint32_t now, bool inhibited)
{
  uint8_t data[8];
  memcpy(data, stock, 8);
  assert(control_handle_acc(data, now, inhibited, &defaults) == CONTROL_FORWARD_ORIGINAL);
  assert(memcmp(data, stock, 8) == 0);
}

static void test_startup(void)
{
  const uint32_t times[] = {0, 200, 799, 800, 1800, 1801, 1999, 2000, UINT32_MAX, 1};
  control_reset();
  expect_original(100, false);
  for (unsigned i = 0; i < sizeof(times)/sizeof(times[0]); ++i) {
    inputs(times[i], 0, false, true);
    expect_original(times[i], false); // Even a type 2 frame stays intact.
  }
  inputs(300, 1, false, true);
  expect_original(300, false);
  inputs(500, 0, true, true);
  expect_original(500, false);
  // Removing the automatic startup sequence must not change the separate
  // explicit controller protocol or send a duplicate direct command.
  inputs(550, 0, false, true);
  const uint8_t command[8] = {0, 1, 0x40};
  uint8_t data[8];
  assert(control_queue_acc(command, 550) == CONTROL_QUEUED);
  memcpy(data, stock, 8);
  assert(control_handle_acc(data, 551, false, &defaults) == CONTROL_UPDATE_CHECKSUM);
  assert(!memcmp(data, command, 7));
  assert(control_observe_direct(stock, 552) == CONTROL_DIRECT_ACTIVE);
  assert(control_handle_acc(data, 553, false, &defaults) == CONTROL_DIRECT_ALREADY_SENT);
  control_expire_commands();
  expect_original(554, false);
  inputs(600, 0, false, false);
  memcpy(data, stock, 8);
  assert(control_handle_acc(data, 600, false, &defaults) == CONTROL_UPDATE_CHECKSUM);
}

static void check_hybrid_hint(uint32_t now, bool hybrid)
{
  uint8_t data[8] = {0, 0, 0xA0, 0x20};
  inputs(now, 1500, false, false);
  assert(control_handle_acc(data, now + 1U, false, &defaults) == CONTROL_UPDATE_CHECKSUM);
  assert(data[2] == (hybrid ? 0x61 : 0x41) && data[3] == (hybrid ? 0x20 : 0));
}

static void test_hybrid_hint(void)
{
  const uint8_t hint[8] = {1, 2, 3, 4, 0x56};
  const uint8_t bad[5] = {1, 2, 3, 4, 0x55};
  assert(toyota_checksum(0x245, hint, 5) == hint[4]);
  for (unsigned dlc = 0; dlc <= 8; ++dlc) {
    control_reset();
    control_observe_vehicle(0x245, hint, dlc, 1);
    check_hybrid_hint(2, dlc == 5 || dlc == 8);
  }
  control_reset();
  control_observe_vehicle(0x245, bad, 5, 1);
  check_hybrid_hint(2, false);
  control_observe_vehicle(0x245, hint, 5, 52);
  control_observe_vehicle(0x245, bad, 5, 53);
  check_hybrid_hint(54, true);
  control_reset();
  check_hybrid_hint(56, false);
}

static void test_aging_and_source_changes(void)
{
  uint8_t command[8] = {1};
  uint8_t data[8] = {0, 0, 0x9C, 2};
  control_reset();
  assert(control_queue_acc(command, 1000) == CONTROL_REJECTED);
  inputs(1000, 5000, true, false);
  assert(control_queue_acc(command, 1000) == CONTROL_QUEUED);
  command[0] = 2;
  assert(control_queue_acc(command, 1290) == CONTROL_QUEUED);
  assert(control_handle_acc(data, 1300, false, &defaults) == CONTROL_UPDATE_CHECKSUM);
  assert(data[0] == 2 && data[2] == 0x1C && data[3] == 2);
  expect_original(1301, false); // Empty translated queue never drops a stock frame.
  assert(control_queue_acc(command, 1302) == CONTROL_QUEUED);
  assert(control_observe_direct(stock, 1303) == CONTROL_DIRECT_ACTIVE);
  assert(control_queue_acc(command, 1304) == CONTROL_REJECTED);
  inputs(1400, 5000, true, false);
  assert(control_handle_acc(data, 1602, false, &defaults) == CONTROL_DIRECT_ALREADY_SENT);
  assert(control_handle_acc(data, 1603, false, &defaults) == CONTROL_FORWARD_ORIGINAL);
  assert(control_queue_acc(command, 1604) == CONTROL_QUEUED);
  control_expire_commands();
  assert(control_handle_acc(data, 1605, false, &defaults) == CONTROL_FORWARD_ORIGINAL);
  assert(control_queue_acc(command, 1606) == CONTROL_QUEUED);
  control_reset();
  expect_original(1607, false);
}

static void test_fifo(void)
{
  uint8_t data[8] = {0};
  uint8_t command[8] = {0};
  control_reset();
  inputs(3000, 5000, true, false);
  for (uint8_t i = 0; i < 16; ++i) {
    command[0] = i;
    assert(control_queue_acc(command, 3000U + i) ==
           (i < 15 ? CONTROL_QUEUED : CONTROL_EVICTED_OLDEST));
  }
  for (uint8_t i = 1; i <= 15; ++i) {
    assert(control_handle_acc(data, 3020U + i, false, &defaults) == CONTROL_UPDATE_CHECKSUM);
    assert(data[0] == i);
  }
  expect_original(3040, false);
}

static void test_input_gaps(void)
{
  uint8_t data[8] = {0};
  control_reset();
  inputs(0, 5000, true, false);
  assert(control_queue_acc(stock, 499) == CONTROL_QUEUED);
  expect_original(500, false);
  assert(control_queue_acc(stock, 501) == CONTROL_REJECTED);
  inputs(502, 5000, true, false);
  expect_original(503, false);
  assert(control_queue_acc(stock, 504) == CONTROL_QUEUED);
  control_observe_vehicle(0x1D2, data, 7, 505);
  expect_original(506, false);
  inputs(507, 5000, true, false);
  expect_original(508, false);
  assert(control_queue_acc(stock, 1000) == CONTROL_QUEUED);
  inputs(1007, 5000, true, false);
  expect_original(1008, false); // No radar frame arrived while the inputs were stale.
}

static void test_translated_cancel(void)
{
  uint8_t data[8];
  uint8_t cancel[8] = {0,0,0x40,1};
  const uint32_t start = UINT32_MAX - 100U;
  control_reset();
  inputs(start, 5000, true, false);
  for (unsigned i = 0; i < 15; ++i)
    assert(control_queue_acc(stock, start) == CONTROL_QUEUED);
  assert(control_queue_acc(cancel, start) == CONTROL_QUEUED);
  assert(control_observe_direct(stock, start + 1U) == CONTROL_CANCEL_PENDING);
  assert(control_queue_acc(stock, start + 2U) == CONTROL_REJECTED);

  // Without a mailbox acknowledgement, keep offering the same request.
  for (unsigned i = 0; i < 2; ++i) {
    memcpy(data, stock, 8);
    assert(control_handle_acc(data, start + 3U + i, false, &defaults) == CONTROL_TRANSLATE_CANCEL);
    assert(!memcmp(data, cancel, 7));
  }
  cancel[4] = 0x12;
  assert(control_queue_acc(cancel, start + 10U) == CONTROL_QUEUED);
  memcpy(data, stock, 8);
  assert(control_handle_acc(data, start + 309U, false, &defaults) == CONTROL_TRANSLATE_CANCEL);
  assert(!memcmp(data, cancel, 7));
  assert(control_queue_acc(stock, start + 309U) == CONTROL_REJECTED);
  memcpy(data, stock, 8);
  assert(control_handle_acc(data, start + 310U, false, &defaults) == CONTROL_UPDATE_CHECKSUM);
  assert(!(data[3] & 1U));

  // An already-delivered cancel, a gap, or changed PCS retires the request.
  assert(control_observe_direct(stock, 211) == CONTROL_DIRECT_ACTIVE);
  assert(control_queue_acc(cancel, 212) == CONTROL_QUEUED);
  assert(control_observe_direct(cancel, 213) == CONTROL_DIRECT_CANCELLED);
  assert(control_queue_acc(stock, 214) == CONTROL_QUEUED);
  assert(control_queue_acc(cancel, 215) == CONTROL_QUEUED);
  memcpy(data, cancel, 8);
  assert(control_handle_acc(data, 216, false, &defaults) == CONTROL_FORWARD_CANCEL);
  assert(!memcmp(data, cancel, 8));
  assert(control_queue_acc(cancel, 217) == CONTROL_QUEUED);
  assert(!control_pre_collision_idle(0x283, idle_pcs, 9, 218));
  expect_original(219, false);
  inputs(220, 5000, true, false);
  assert(control_queue_acc(cancel, 719) == CONTROL_QUEUED);
  expect_original(720, false);
  assert(control_queue_acc(cancel, 721) == CONTROL_CANCEL_REJECTED);
  inputs(722, 5000, true, false);
  memcpy(data, stock, 8);
  assert(control_handle_acc(data, 723, false, &defaults) == CONTROL_UPDATE_CHECKSUM);
  assert(!(data[3] & 1U));
}

static void test_pre_collision_priority(void)
{
  const uint8_t changed_pcs[] = {1, 255, 0, 0, 0, 0, 0x8C};
  const uint8_t changed_pcs2[] = {0, 1, 0, 0, 0, 0, 0, 0x50};
  control_reset();
  inputs(1000, 5000, true, false);
  assert(control_queue_acc(stock, 1100) == CONTROL_QUEUED);
  assert(!control_pre_collision_idle(0x283, changed_pcs, 7, 1101));
  expect_original(1102, false);
  assert(!control_pre_collision_idle(0x344, changed_pcs2, 8, 1103));
  assert(!control_pre_collision_idle(0x344, idle_pcs2, 7, 1104));
  assert(control_queue_acc(stock, 1105) == CONTROL_REJECTED);
  inputs(1106, 5000, true, false);
  expect_original(1107, true);
  assert(control_observe_direct(stock, 1108) == CONTROL_DIRECT_ACTIVE);
  expect_original(1109, true);
  uint8_t data[8] = {0};
  assert(control_handle_acc(data, 1110, false, &defaults) == CONTROL_FORWARD_ORIGINAL);
}

static void test_lead_and_wrap(void)
{
  control_options options = defaults;
  uint8_t data[8];
  control_reset();
  inputs(10, 3000, false, false);
  memcpy(data, stock, 8);
  assert(control_handle_acc(data, 11, false, &defaults) == CONTROL_UPDATE_CHECKSUM);
  assert(!(data[2] & 0x20)); // No synthesized lead above the lockout threshold.
  options.fake_lead = true;
  speed(4150, 12);
  memcpy(data, stock, 8);
  assert(control_handle_acc(data, 12, false, &options) == CONTROL_UPDATE_CHECKSUM);
  assert(!(data[2] & 0x20));
  speed(4149, 13);
  memcpy(data, stock, 8);
  assert(control_handle_acc(data, 13, false, &options) == CONTROL_UPDATE_CHECKSUM);
  assert(data[2] & 0x20);

  control_reset();
  inputs(UINT32_MAX - 100U, 2099, true, false);
  data[2] = 0xA0;
  assert(control_handle_acc(data, UINT32_MAX - 100U, false, &defaults) == CONTROL_UPDATE_CHECKSUM);
  assert(!(data[2] & 0x20));
  inputs(10, 2100, true, false);
  data[2] = 0xA0;
  assert(control_handle_acc(data, 398, false, &defaults) == CONTROL_UPDATE_CHECKSUM);
  assert(!(data[2] & 0x20));
  data[2] = 0xA0;
  assert(control_handle_acc(data, 399, false, &defaults) == CONTROL_UPDATE_CHECKSUM);
  assert(data[2] & 0x20);

  control_reset();
  inputs(UINT32_MAX - 100U, 5000, true, false);
  assert(control_queue_acc(stock, UINT32_MAX - 100U) == CONTROL_QUEUED);
  data[2] = 0;
  assert(control_handle_acc(data, 199, false, &defaults) == CONTROL_FORWARD_ORIGINAL);
}

int main(void)
{
  test_startup();
  test_hybrid_hint();
  test_aging_and_source_changes();
  test_fifo();
  test_input_gaps();
  test_translated_cancel();
  test_pre_collision_priority();
  test_lead_and_wrap();
  puts("Control tests passed");
  return 0;
}
