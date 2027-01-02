/* Synthetic Phase 4 traffic through the firmware callbacks. Verify the stock
 * gateway contract only. This fixture has no Panda or physical CAN buses. */
#include "gateway_fixture.h"
#include <stdio.h>

static const uint8_t radar[8] = {0,0,0x80,0,0x12,0,0,0xE0}; /* Type 2 */
static const uint8_t radar_cancel[8] = {0,0,0x80,3,0x12,0,0,0xE3};
static const uint8_t direct[8] = {0,0,0x40,2,0,0,0,0x90};
static const uint8_t cancel[8] = {0,0,0x40,1,0,0,0,0x8F};

static void check_output(CAN_HandleTypeDef *bus, const CAN_TxHeaderTypeDef *tx,
                         const uint8_t *data)
{
  (void)bus;
  (void)data;
  /* These trials never supply either filter identification frame. */
  assert(tx->StdId != 0x2AA && tx->StdId != 0x2FF);
}

static void expect_forward(unsigned bus, uint32_t id, uint32_t dlc, const uint8_t data[8])
{
  uint32_t before = sent;
  fixture_receive(bus, (CAN_RxHeaderTypeDef){.StdId=id, .DLC=dlc}, data);
  assert(sent == before + 1U && destination == can_handles[1U - bus]);
  assert(last_tx.StdId == id && last_tx.IDE == CAN_ID_STD && last_tx.RTR == CAN_RTR_DATA);
  assert(last_tx.DLC == dlc && !memcmp(output, data, dlc));
}

static void expect_consumed(uint32_t id, const uint8_t data[8])
{
  uint32_t before = sent;
  fixture_receive(0, (CAN_RxHeaderTypeDef){.StdId=id, .DLC=8}, data);
  assert(sent == before && can_queue_empty(&can_queues[0]) && can_queue_empty(&can_queues[1]));
}

static void advance_ms(unsigned ms)
{
  for (unsigned i = 0; i < ms; ++i) {
    ++ticks;
    if (ticks % 10U == 0U) HAL_TIM_PeriodElapsedCallback(&htim6);
  }
}

static void fresh_inputs(void)
{
  /* A stale-input fallback must not hide a legacy stock rewrite. */
  expect_forward(0, 0xB4, 8, (uint8_t[8]){0,0,0,0,0,0,0,0xBC});
  expect_forward(0, 0x1D2, 8, (uint8_t[8]){0,0,0,0,0,0,0,0xDB});
  expect_forward(0, 0x1D3, 8, (uint8_t[8]){0,0,0,0,0,0,0,0xDC});
  expect_forward(1, 0x283, 7, (uint8_t[8]){0,0,0,0,0,0,0x8C});
  expect_forward(1, 0x344, 8, (uint8_t[8]){0,0,1,0,0,0,0,0x50});
}

static void test_legacy_settings(void)
{
  assert(DEFAULT_FEATURES == STOCK_PROFILE);
  ticks = BENCH_SETTLE_MS;
  /* Every valid old feature combination, including recovered records. */
  for (uint16_t saved = 0; saved <= 0x7CU; saved += 4U) {
    if (saved == FILTER_PROFILE) {
      fixture_start(saved);
      assert(operation.features == FILTER_PROFILE && operation.mode == STATE_NORMAL);
      continue;
    }
    const uint16_t active = STOCK_PROFILE;
    fixture_start(saved);
    assert(operation.features == active);
    operation_start(&operation, saved, CONFIG_RECOVERED, 1);
    assert(operation.features == active);
    assert(operation.mode == STATE_NORMAL);
    if (saved != active) {
      for (uint8_t persist = 0; persist <= 1; ++persist) {
        if (!persist && saved == F_FORCE_PASSTHRU) continue; /* Diagnostic only. */
        /* Exercise persistent denial while an ordinary save would be eligible. */
        assert(bench_window(&operation, ticks));
        expect_consumed(CAN_FILTER_INPUT_MAGIC,
                        (uint8_t[8]){0xCE,0xFA,0xAD,0xDE,0x1F,persist,0,(uint8_t)saved});
        assert(operation.result == SAVE_DENIED && operation.features == active);
      }
    }
    fresh_inputs();
    expect_forward(1, 0x343, 8, radar);
    expect_forward(1, 0x343, 8, radar_cancel);
  }
}

static void test_cancel_phase(unsigned phase, bool radar_first)
{
  fixture_start(0U);
  fresh_inputs();
  expect_consumed(0x343, direct);
  advance_ms(30);
  expect_consumed(0x343, cancel);
  /* Renew the external command at +30 ms. At exactly +30 ms check both
   * callback orders. No arrival may open a radar suppression window. */
  if (radar_first) {
    advance_ms(phase);
    expect_forward(1, 0x343, 8, radar);
    advance_ms(30U - phase);
    expect_consumed(0x343, direct);
  } else {
    advance_ms(30);
    expect_consumed(0x343, direct);
    advance_ms(phase - 30U);
    expect_forward(1, 0x343, 8, radar);
  }
  expect_forward(1, 0x343, 8, radar_cancel);
}

static void test_terminated_stream(void)
{
  fixture_start(0U);
  fresh_inputs();
  /* Stock cruise can send just a cancel, with no prior takeover. */
  expect_consumed(0x343, cancel);
  expect_forward(1, 0x343, 8, radar);
  expect_consumed(0x343, direct);
  expect_forward(1, 0x343, 8, radar);
  expect_consumed(0x343, cancel);
  advance_ms(1);
  expect_forward(1, 0x343, 8, radar);
  advance_ms(298);
  expect_forward(1, 0x343, 8, radar);
  advance_ms(1);
  expect_forward(1, 0x343, 8, radar);
  advance_ms(201);
  expect_forward(1, 0x343, 8, radar);
}

static void test_translation_and_pcs(void)
{
  fixture_start(0U);
  fresh_inputs();
  uint32_t errors = can_rx_errs;
  expect_consumed(0x2A2, (uint8_t[8]){0,0,0x40,2,0,0,0,0xEE});
  expect_forward(1, 0x343, 8, radar);
  expect_consumed(0x2A2, (uint8_t[8]){0,0,0x40,1,0,0,0,0xED});
  expect_forward(1, 0x343, 8, radar);
  assert(can_rx_errs == errors);
  expect_consumed(0x2A2, cancel); /* Checksum belongs to 0x343. */
  assert(can_rx_errs == errors + 1U);
  expect_forward(1, 0x343, 8, radar);

  expect_consumed(0x343, direct);
  expect_forward(1, 0x283, 7, (uint8_t[8]){1,0xFF,0,0,0,0,0x8C});
  expect_forward(1, 0x344, 8, (uint8_t[8]){1,0,0,0,0,0,0,0x50});
  expect_consumed(0x343, direct);
  expect_forward(1, 0x343, 8, radar);
  expect_forward(1, 0x343, 8, radar_cancel);
  advance_ms(5000);
  fresh_inputs();
  expect_consumed(0x343, direct);
  expect_forward(1, 0x343, 8, radar);
}

int main(void)
{
  on_tx = check_output;
  test_legacy_settings();
  for (unsigned phase = 1; phase <= 30; ++phase) test_cancel_phase(phase, true);
  for (unsigned phase = 30; phase < 60; ++phase) test_cancel_phase(phase, false);
  test_terminated_stream();
  test_translation_and_pcs();
  assert(!can_send_errs && !can_overflow_cnt);
  puts("Stock ACC: 60 callback orderings, cancellation, expiry, PCS and legacy settings passed");
  return 0;
}
