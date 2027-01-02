/* Quiet diagnostic passthrough, isolation and radar traffic under pressure. */
#include "gateway_fixture.h"
#include <stdio.h>

static const CAN_RxHeaderTypeDef radar = {.StdId=0x343, .DLC=8};
static const uint8_t stock[8] = {0, 0, 0x80, 0, 0, 0, 0, 0xCE};
static CAN_TxHeaderTypeDef submitted[4];
static uint8_t payload[4][8];
static unsigned count;

static void capture(CAN_HandleTypeDef *can, const CAN_TxHeaderTypeDef *header,
                    const uint8_t *data)
{
  assert(can == &hcan1 && count < 4);
  submitted[count] = *header;
  memcpy(payload[count++], data, header->DLC);
}

static void select_profile(uint16_t value, uint8_t persist)
{
  const uint8_t request[8] = {0xCE,0xFA,0xAD,0xDE,0x1F,persist,
                              (uint8_t)(value >> 8),(uint8_t)value};
  fixture_receive(0, (CAN_RxHeaderTypeDef){.StdId=CAN_FILTER_INPUT_MAGIC, .DLC=8}, request);
}

static void start_diagnostic(uint16_t profile)
{
  ticks = BENCH_SETTLE_MS;
  fixture_start(profile);
  select_profile(F_FORCE_PASSTHRU, 0);
  assert(operation.mode == STATE_PASSTHROUGH && operation.result == SAVE_TEMPORARY);
  assert(operation.features == F_FORCE_PASSTHRU && operation.sequence == 1);
  count = 0;
}

static void test_selection(void)
{
  const uint16_t profiles[] = {STOCK_PROFILE, FILTER_PROFILE};
  for (unsigned i = 0; i < 2; ++i) {
    uint16_t saved = profiles[i];
    fixture_start(saved);
    ticks = BENCH_SETTLE_MS - 1;
    select_profile(F_FORCE_PASSTHRU, 0);
    assert(operation.result == SAVE_DENIED && operation.features == saved);
    ++ticks;
    select_profile(F_FORCE_PASSTHRU, 1);
    assert(operation.result == SAVE_DENIED && operation.features == saved);
    for (uint8_t persist = 0; persist < 2; ++persist) {
      select_profile(0xB0U, persist); /* No stock-plus-marker diagnostic profile. */
      assert(operation.result == CONFIG_INVALID && operation.features == saved);
    }
    ticks = BENCH_END_MS;
    select_profile(F_FORCE_PASSTHRU, 0);
    assert(operation.result == SAVE_DENIED && operation.features == saved);
    ticks = BENCH_SETTLE_MS;
    fixture_receive(0, (CAN_RxHeaderTypeDef){.StdId=0x123, .DLC=8}, stock);
    assert(destination == &hcan2 && operation.traffic_seen);
    select_profile(F_FORCE_PASSTHRU, 0);
    assert(operation.result == SAVE_DENIED && operation.features == saved);

    start_diagnostic(saved);
    uint8_t reply[12];
    assert(isotp_on_message((uint8_t[]){3}, 1, reply, sizeof(reply)) == 12);
    assert(reply[0] == 6 && reply[3] == STATE_PASSTHROUGH && reply[5] == SAVE_TEMPORARY);
    assert(reply[8] == 0x10 && reply[9] == 0 && !operation.traffic_seen);
    assert(reply[10] == 0x10 && reply[11] == 0);
    fixture_receive(1, radar, stock);
    select_profile(saved, 0);
    assert(operation.result == SAVE_DENIED && operation.mode == STATE_PASSTHROUGH);
    fixture_start(saved);
    assert(operation.mode == STATE_NORMAL && operation.features == saved);
  }
}

static void test_identity(void)
{
  start_diagnostic(STOCK_PROFILE);
  on_tx = capture;
  /* Ordinary status and a free-running identification beacon are both absent. */
  for (unsigned i = 0; i < 50; ++i) {
    ticks += 10;
    HAL_TIM_PeriodElapsedCallback(&htim6);
  }
  assert(count == 0);
  fixture_receive(1, radar, stock);
  assert(count == 1 && submitted[0].StdId == 0x343);
  assert(submitted[0].DLC == 8);
  assert(!memcmp(payload[0], stock, 8));
  count = 0;
  uint8_t invalid[8];
  memcpy(invalid, stock, 8);
  invalid[7] ^= 1;
  fixture_receive(1, radar, invalid);
  assert(count == 1 && !memcmp(payload[0], invalid, 8));
  fixture_receive(1, (CAN_RxHeaderTypeDef){.StdId=0x343, .DLC=7}, stock);
  fixture_receive(1, (CAN_RxHeaderTypeDef){.ExtId=0x343, .DLC=8, .IDE=CAN_ID_EXT}, stock);
  fixture_receive(1, (CAN_RxHeaderTypeDef){.StdId=0x343, .DLC=8, .RTR=CAN_RTR_REMOTE}, stock);
  assert(count == 4 && submitted[1].DLC == 7 && submitted[2].IDE == CAN_ID_EXT);
  assert(submitted[2].ExtId == 0x343 && submitted[3].RTR == CAN_RTR_REMOTE);
  on_tx = NULL;
  unsigned before = sent;
  fixture_receive(0, radar, stock);
  assert(sent == before + 1 && destination == &hcan2 && last_tx.StdId == 0x343);
  assert(!memcmp(output, stock, 8));
}

static void test_quiet_modes(void)
{
  const uint16_t legacy[] = {0x10, 0x30, 0x74};
  for (unsigned i = 0; i < sizeof(legacy)/sizeof(legacy[0]); ++i) {
    fixture_start(legacy[i]);
    assert(operation.mode == STATE_NORMAL && operation.features == STOCK_PROFILE);
    unsigned before = sent;
    fixture_receive(1, radar, stock);
    assert(sent == before + 1 && last_tx.StdId == 0x343 && !memcmp(output, stock, 8));
  }
  fixture_start(DEFAULT_FEATURES);
  operation_start(&operation, 0x00B0U, CONFIG_OK, 1);
  assert(operation.mode == STATE_FAULT);  /* never boot from the volatile mask */
  select_profile(0x00B0U, 0);
  assert(operation.result == CONFIG_INVALID);
  unsigned before = sent;
  fixture_receive(1, radar, stock);
  assert(sent == before + 1 && last_tx.StdId == 0x343);
  fixture_start(DEFAULT_FEATURES);
  select_profile(FILTER_PROFILE, 1);
  assert(maintenance_begin(&operation, ticks, true, true));
  select_profile(0x00B0U, 0);
  assert(operation.mode == STATE_MAINTENANCE);
  before = sent;
  fixture_receive(1, radar, stock);
  assert(sent == before + 1 && last_tx.StdId == 0x343);
}

static void test_pressure(void)
{
  consume_mailboxes = true;
  on_tx = capture;
  for (unsigned free_slots = 0; free_slots <= 3; ++free_slots) {
    start_diagnostic(STOCK_PROFILE);
    hcan1.free = free_slots;
    fixture_receive(1, radar, stock);
    if (!free_slots) {
      assert(count == 0 && !can_queue_empty(&can_queues[0]));
      hcan1.free = 3;
      process_can(0, false);
    }
    assert(count == 1);
    assert(submitted[0].StdId == 0x343 && !memcmp(payload[0], stock, 8));
    assert(can_queue_empty(&can_queues[0]));
  }
  assert(!can_send_errs && !can_overflow_cnt);
  start_diagnostic(STOCK_PROFILE);
  hcan1.free = 0;
  CANMessage other = {.Id=0x456, .Size=8};
  while (can_queue_available(&can_queues[0])) assert(can_push(&can_queues[0], &other));
  fixture_receive(1, radar, stock);
  assert(!count && can_send_errs == 1 && can_overflow_cnt == 1);
  while (can_queue_pop(&can_queues[0], &other)) assert(other.Id == 0x456);
}

int main(void)
{
  test_selection();
  test_identity();
  test_quiet_modes();
  test_pressure();
  puts("Diagnostic passthrough: temporary only, quiet forwarding, legacy masks and mailbox pressure passed");
  return 0;
}
