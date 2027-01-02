/* Synthetic FILTER profile tests. These are gateway callback orderings,
 * not physical CAN timings or evidence of controller compatibility. */
#include "gateway_fixture.h"
#include <stdio.h>

static const uint8_t stock[8] = {0,0,0x80,0,0x12,0,0,0xE0}; /* Type 2 */
static const uint8_t direct[8] = {0,0,0x40,0,0,0,0,0x8E};
static const uint8_t cancel[8] = {0,0,0x40,1,0,0,0,0x8F};
static const CAN_RxHeaderTypeDef acc = {.StdId=0x343, .DLC=8};
static unsigned count;
static uint32_t ids[2];
static uint8_t data[2][8];

static void capture(CAN_HandleTypeDef *bus, const CAN_TxHeaderTypeDef *tx,
                    const uint8_t *bytes)
{
  assert(bus == &hcan1 && count < 2 && tx->DLC == 8);
  assert(tx->IDE == CAN_ID_STD && tx->RTR == CAN_RTR_DATA);
  ids[count] = tx->StdId;
  memcpy(data[count++], bytes, 8);
}

/* Check original-first submission and mirror independently of the firmware
 * checksum implementation. The difference in the two ID sums is 0x66. */
static void radar(const uint8_t bytes[8], bool original, bool mirror)
{
  count = 0;
  on_tx = capture;
  fixture_receive(1, acc, bytes);
  on_tx = NULL;
  assert(count == (unsigned)original + (unsigned)mirror);
  if (original) assert(ids[0] == 0x343 && !memcmp(data[0], bytes, 8));
  if (mirror) {
    unsigned i = original ? 1U : 0U;
    assert(ids[i] == 0x2AA && !memcmp(data[i], bytes, 7));
    assert(data[i][7] == (uint8_t)(bytes[7] + 0x66U));
  }
}

static void vehicle(uint32_t id, const uint8_t bytes[8])
{
  uint32_t before = sent;
  fixture_receive(0, (CAN_RxHeaderTypeDef){.StdId=id, .DLC=8}, bytes);
  assert(sent == before && can_queue_empty(&can_queues[1]));
}

static const struct {
  unsigned bus;
  uint32_t id, dlc;
  uint8_t data[8];
} samples[] = {
  {0, 0xB4,  8, {0,0,0,0,0,0,0,0xBC}},
  {0, 0x1D2, 8, {0,0,0,0,0,0,0,0xDB}},
  {0, 0x1D3, 8, {0,0,0,0,0,0,0,0xDC}},
  {1, 0x283, 7, {0,0,0,0,0,0,0x8C}},
  {1, 0x344, 8, {0,0,1,0,0,0,0,0x50}},
};

static void inputs_except(uint32_t omit)
{
  for (unsigned i = 0; i < sizeof(samples)/sizeof(samples[0]); ++i) {
    if (samples[i].id == omit) continue;
    CAN_RxHeaderTypeDef rx_header = {.StdId=samples[i].id, .DLC=samples[i].dlc};
    fixture_receive(samples[i].bus, rx_header, samples[i].data);
  }
}

static void inputs(void)
{
  inputs_except(0);
}

static void listening(void)
{
  assert(can_queue_empty(&can_queues[0]) && can_queue_empty(&can_queues[1]));
  ticks = 0;
  acc_control_timeout = MAX_ACC_CONTROL_TIMEOUT;
  aeb_timeout = MAX_AEB_TIMEOUT;
  fixture_start(FILTER_PROFILE);
  assert(operation.mode == STATE_NORMAL && operation.features == 0x0060);
  inputs();
}

static void advance_ms(unsigned ms)
{
  for (unsigned i = 0; i < ms; ++i) {
    ++ticks;
    if (ticks % 10U == 0U) HAL_TIM_PeriodElapsedCallback(&htim6);
  }
}

/* Exercise real selection before the steady-state safety tests. */
static void qualify(void)
{
  for (unsigned i = 0; i < 3U; ++i) {
    if (i) advance_ms(30);
    vehicle(0x343, direct);
    assert(acc_startup.selection == (i < 2U ? ACC_LISTENING : ACC_FILTER));
    radar(stock, i < 2U, true);
  }
}

static void start(void)
{
  listening();
  qualify();
  inputs();
}

static void expect_selection(AccSelection expected, bool late)
{
  uint8_t reply[DIAGNOSTIC_STATE_BYTES];
  assert(isotp_on_message((uint8_t[]){2}, 1, reply, sizeof(reply)) == sizeof(reply));
  assert(reply[2] == FILTER_PROFILE && reply[3] == 0U);
  assert(reply[58] == (uint8_t)expected && reply[59] == (uint8_t)late);
}

static void test_startup_selection(void)
{
  /* Initial software reset can coexist with the power flag. An ordinary
   * warm reset, watchdog or repeated boot must never permit acquisition. */
  const uint8_t flags[] = {0,1,4,8,16,32,2|8,2|16,2|32,2};
  for (unsigned i = 0; i < sizeof(flags); ++i) {
    listening();
    acc_startup_init(&acc_startup, flags[i], flags[i] == 2U ? 2U : 1U);
    expect_selection(ACC_STOCK_RESET, false);
    vehicle(0x343, cancel);
    expect_selection(ACC_STOCK_RESET, false);
    for (unsigned j = 0; j < 4; ++j) {
      advance_ms(30);
      vehicle(0x343, direct);
      radar(stock, true, false);
    }
    expect_selection(ACC_STOCK_RESET, true);
  }
  listening();
  acc_startup_init(&acc_startup, 7U, 1U);
  expect_selection(ACC_LISTENING, false);
  qualify();
  expect_selection(ACC_FILTER, false);

  /* Catch up on the RX path, even with a delayed TIM6 interrupt. A direct
   * command exactly at expiry is late, never an extension of the stream. */
  ticks += 300U;
  vehicle(0x343, direct);
  radar(stock, true, false);
  expect_selection(ACC_STOCK_LOSS, true);
  control_reset();
  inputs();
  vehicle(0x343, direct);
  expect_selection(ACC_STOCK_LOSS, true);
  assert(operation.features == FILTER_PROFILE && operation.mode == STATE_NORMAL);

  /* A frozen HAL clock cannot preserve a partial sequence or allow an
   * active controller to retain suppression without new observations. */
  listening();
  vehicle(0x343, direct);
  advance_ms(30);
  vehicle(0x343, direct);
  for (unsigned i = 0; i < 10U; ++i) HAL_TIM_PeriodElapsedCallback(&htim6);
  assert(!acc_startup.streak);
  advance_ms(30);
  vehicle(0x343, direct);
  expect_selection(ACC_LISTENING, false);
  radar(stock, true, true);
  start();
  for (unsigned i = 0; i < 30U; ++i) HAL_TIM_PeriodElapsedCallback(&htim6);
  expect_selection(ACC_STOCK_LOSS, false);
  radar(stock, true, false);

  /* A command stream remains eligible across the old startup boundary. */
  listening();
  ticks = 59939U;
  inputs();
  qualify();
  advance_ms(30);
  vehicle(0x343, direct);
  radar(stock, false, true);
  expect_selection(ACC_FILTER, false);
  advance_ms(300);
  expect_selection(ACC_STOCK_LOSS, false);
  radar(stock, true, false);

  /* No reset of the loss latch on uptime wrap. */
  ticks = UINT32_MAX;
  advance_ms(1);
  inputs();
  vehicle(0x343, direct);
  expect_selection(ACC_STOCK_LOSS, true);
  radar(stock, true, false);
}

static void test_delayed_acquisition(void)
{
  /* Run actual TIM6 callbacks through the old cutoff and beyond a 16-bit
   * tick count. Waiting must neither accumulate ticks nor stop mirroring. */
  listening();
  advance_ms(60000U);
  vehicle(0x343, cancel);
  expect_selection(ACC_LISTENING, false);
  radar(stock, true, true);
  assert(!bench_window(&operation, ticks));
  advance_ms(640000U);
  assert(!acc_startup.timer_ticks && !acc_startup.streak);
  expect_selection(ACC_LISTENING, false);
  /* No activation with missing inputs even after a long wait. */
  for (unsigned i = 0; i < 3U; ++i) {
    vehicle(0x343, direct);
    radar(stock, true, true);
    advance_ms(30);
  }
  expect_selection(ACC_LISTENING, false);
  inputs();
  for (unsigned i = 0; i < 3U; ++i) {
    radar(direct, true, true);  /* Identical data arriving on the radar port. */
    advance_ms(30);
  }
  expect_selection(ACC_LISTENING, false);
  assert(!acc_startup.streak);
  qualify();
  expect_selection(ACC_FILTER, false);
  advance_ms(299);
  radar(stock, false, true);
  advance_ms(1);
  radar(stock, true, false);
  expect_selection(ACC_STOCK_LOSS, false);
  inputs();
  for (unsigned i = 0; i < 3U; ++i) {
    vehicle(0x343, direct);
    radar(stock, true, false);
    advance_ms(30);
  }
  expect_selection(ACC_STOCK_LOSS, true);

  /* A valid 30 ms sequence spanning the HAL clock wrap still qualifies. */
  listening();
  ticks = UINT32_MAX - 45U;
  inputs();
  qualify();
  expect_selection(ACC_FILTER, false);
}

static void test_startup_evidence(void)
{
  const unsigned gaps[] = {0, 9, 10, 30, 90, 91, 200};
  for (unsigned i = 0; i < sizeof(gaps)/sizeof(gaps[0]); ++i) {
    listening();
    for (unsigned n = 0; n < 3; ++n) {
      if (n) advance_ms(gaps[i]);
      vehicle(0x343, direct);
    }
    bool qualified = gaps[i] >= 10 && gaps[i] <= 90;
    expect_selection(qualified ? ACC_FILTER : ACC_LISTENING, false);
    radar(stock, !qualified, true);
  }

  /* An interruption cannot be sandwiched between two otherwise valid
   * commands to complete a sequence. Check both sides of the gateway. */
  for (unsigned i = 0; i < 7; ++i) {
    listening();
    vehicle(0x343, direct);
    advance_ms(30);
    vehicle(0x343, direct);
    advance_ms(10);
    switch (i) {
      case 0: vehicle(0x343, cancel); break;
      case 1: vehicle(0x343, (uint8_t[8]){0,0,0x40,0,0,0,0,0x8F}); break;
      case 2: fixture_receive(0, (CAN_RxHeaderTypeDef){.StdId=0x343, .DLC=7}, direct); break;
      case 3: radar((uint8_t[8]){0,0,0x80,1,0x12,0,0,0xE1}, true, true); break;
      case 4: radar((uint8_t[8]){0}, true, false); break;
      case 5: fixture_receive(0, (CAN_RxHeaderTypeDef){.StdId=0xB4, .DLC=8}, (uint8_t[8]){0}); break;
      case 6: fixture_receive(1, (CAN_RxHeaderTypeDef){.StdId=0x283, .DLC=7}, (uint8_t[8]){0}); break;
    }
    inputs();
    advance_ms(20);
    vehicle(0x343, direct);
    expect_selection(ACC_LISTENING, false);
    radar(stock, true, true);
  }
  listening();
  advance_ms(500);
  for (unsigned i = 0; i < 3; ++i) {
    advance_ms(30);
    vehicle(0x343, direct);
  }
  expect_selection(ACC_LISTENING, false);
  inputs();
  qualify();

  /* Even if the first frame after a gap replaces the only stale sample
   * before TIM6 runs, the prior two observations must be discarded. */
  for (unsigned i = 0; i < sizeof(samples)/sizeof(samples[0]); ++i) {
    listening();
    ticks = 440;
    inputs_except(samples[i].id);
    vehicle(0x343, direct);
    ticks = 470;
    vehicle(0x343, direct);
    ticks = 501;
    fixture_receive(samples[i].bus, (CAN_RxHeaderTypeDef){.StdId=samples[i].id, .DLC=samples[i].dlc},
                    samples[i].data);
    ticks = 530;
    vehicle(0x343, direct);
    expect_selection(ACC_LISTENING, false);
    radar(stock, true, true);
  }
}

static void test_sources(void)
{
  listening();
  radar(stock, true, true);
  assert(data[1][7] == 0x46);
  vehicle(0x343, (uint8_t[8]){0,0,0x40,0,0,0,0,0x8F}); /* Bad checksum */
  radar(stock, true, true);
  fixture_receive(0, (CAN_RxHeaderTypeDef){.StdId=0x343, .DLC=7}, direct);
  radar(stock, true, true);
  fixture_receive(0, (CAN_RxHeaderTypeDef){.ExtId=0x343, .IDE=CAN_ID_EXT, .DLC=8}, direct);
  radar(stock, true, true);
  fixture_receive(0, (CAN_RxHeaderTypeDef){.StdId=0x343, .RTR=CAN_RTR_REMOTE, .DLC=8}, direct);
  radar(stock, true, true);

  uint32_t errors = can_rx_errs;
  vehicle(0x2A2, (uint8_t[8]){0,0,0x40,0,0,0,0,0xEC});
  vehicle(0x2A2, (uint8_t[8]){0,0,0x40,1,0,0,0,0xED});
  assert(can_rx_errs == errors && acc_control_timeout == MAX_ACC_CONTROL_TIMEOUT);
  radar(stock, true, true);
  vehicle(0x2A2, direct); /* Correct for 0x343 only */
  assert(can_rx_errs == errors + 1U);
  qualify();
  vehicle(0x343, direct);
  radar(stock, false, true);
  radar((uint8_t[8]){0,0,0x80,0,0x12,0,0,0xE1}, true, false);
  radar(stock, true, true); /* Bad radar data retires the old observation. */
}

static void expect_radar_forward(CAN_RxHeaderTypeDef header, const uint8_t bytes[8])
{
  const uint32_t before = sent;
  fixture_receive(1, header, bytes);
  assert(sent == before + 1U && destination == &hcan1);
  assert(last_tx.IDE == header.IDE && last_tx.RTR == header.RTR && last_tx.DLC == header.DLC);
  if (header.IDE == CAN_ID_EXT) assert(last_tx.ExtId == header.ExtId);
  else assert(last_tx.StdId == header.StdId);
  if (header.RTR == CAN_RTR_DATA) assert(!memcmp(output, bytes, header.DLC));
  assert(can_queue_empty(&can_queues[0]) && can_queue_empty(&can_queues[1]));
}

static void test_radar_routing(void)
{
  start();
  vehicle(0x343, direct);
  radar(stock, false, true);

  /* Hold time fixed to isolate routing from expiry. Sweep every standard ID,
   * including track and local service IDs. Keep both PCS messages idle here. */
  for (uint32_t id = 0; id <= 0x7FFU; ++id) {
    if (id == 0x343U) continue;
    if (id == 0x283U) {
      expect_radar_forward((CAN_RxHeaderTypeDef){.StdId=id, .DLC=7}, samples[3].data);
    } else if (id == 0x344U) {
      expect_radar_forward((CAN_RxHeaderTypeDef){.StdId=id, .DLC=8}, samples[4].data);
    } else {
      const uint8_t bytes[8] = {(uint8_t)id, (uint8_t)(id >> 8), 0x80, 1, 2, 3, 4, 0xFF};
      expect_radar_forward((CAN_RxHeaderTypeDef){.StdId=id, .DLC=8}, bytes);
    }
  }
  /* A service request arriving from the radar must remain ordinary traffic. */
  expect_radar_forward((CAN_RxHeaderTypeDef){.StdId=0x2A1, .DLC=8}, (uint8_t[8]){1,3});
  for (uint32_t dlc = 0; dlc <= 8U; ++dlc) {
    expect_radar_forward((CAN_RxHeaderTypeDef){.ExtId=0x343, .IDE=CAN_ID_EXT, .DLC=dlc}, stock);
    expect_radar_forward((CAN_RxHeaderTypeDef){.StdId=0x343, .RTR=CAN_RTR_REMOTE, .DLC=dlc}, stock);
    expect_radar_forward((CAN_RxHeaderTypeDef){.StdId=0x210, .DLC=dlc}, stock);
  }
  expect_radar_forward((CAN_RxHeaderTypeDef){.ExtId=0x1FFFFFFF, .IDE=CAN_ID_EXT, .DLC=8}, stock);
  assert(acc_control_timeout == 0U && aeb_timeout == MAX_AEB_TIMEOUT);
  radar(stock, false, true);
  /* A short standard ACC frame passes through and retires the observation. */
  expect_radar_forward((CAN_RxHeaderTypeDef){.StdId=0x343, .DLC=7}, stock);
  radar(stock, true, true);
}

static void test_factory_priority(void)
{
  const uint8_t alerts[][8] = {
    {0,0,0x80,1,0x12,0,0,0xE1}, /* Cancel */
    {0,0,0x84,0,0x12,0,0,0xE4}, /* Malfunction */
    {0,0,0x88,0,0x12,0,0,0xE8}, /* Dirty radar */
    {0,0,0x80,2,0x12,0,0,0xE2}, /* Cut-in */
  };
  start();
  for (unsigned i = 0; i < sizeof(alerts)/sizeof(alerts[0]); ++i) {
    for (unsigned after_cancel = 0; after_cancel <= 1; ++after_cancel) {
      vehicle(0x343, direct);
      if (after_cancel) vehicle(0x343, cancel);
      radar(stock, false, true);
      radar(alerts[i], true, true);
      assert(acc_control_timeout == MAX_ACC_CONTROL_TIMEOUT);
      vehicle(0x343, cancel);
      radar(stock, true, true);
    }
  }
}

static void test_acc_type_and_long_press(void)
{
  /* Exercise the wire fields independently of vehicle trim. ALLOW_LONG_PRESS
   * 0 and 3 are preservation cases, not assertions about button behavior. */
  const uint8_t type1_press1[8] = {0,0,0x41,0,0,0,0,0x8F};
  for (unsigned lockout = 1; lockout <= 2; ++lockout) {
    const uint8_t bits = (uint8_t)(lockout << 5);
    const uint8_t pcm[8] = {0,bits,0,0,0,0,0,(uint8_t)(0xDCU + bits)};
    for (unsigned type = 1; type <= 2; ++type) {
      for (unsigned press = 0; press <= 3; ++press) {
        listening();
        fixture_receive(0, (CAN_RxHeaderTypeDef){.StdId=0x1D3, .DLC=8}, pcm);
        assert(destination == &hcan2 && last_tx.StdId == 0x1D3 && !memcmp(output, pcm, 8));

        /* Keep DISTANCE and MINI_CAR set between the two fields. The fixed
         * checksum contribution is 0x03 + 0x43 + 8 + 0x12 = 0x60. */
        const uint8_t flags = (uint8_t)((type << 6) | 0x30U | press);
        const uint8_t ordinary[8] = {0,0,flags,0,0x12,0,0,(uint8_t)(0x60U + flags)};
        const uint8_t fault[8] = {0,0,(uint8_t)(flags | 4U),0,0x12,0,0,(uint8_t)(0x64U + flags)};
        radar(ordinary, true, true);
        for (unsigned n = 0; n < 3; ++n) {
          advance_ms(30);
          vehicle(0x343, type1_press1);
        }
        radar(ordinary, false, true); /* Mirror must retain the radar's fields. */
        radar(fault, true, true);
        assert(acc_control_timeout == MAX_ACC_CONTROL_TIMEOUT);
        vehicle(0x343, cancel);
        radar(ordinary, true, true);
        assert(operation.mode == STATE_NORMAL && operation.features == FILTER_PROFILE);
      }
    }
  }
}

static void test_cancel_phase(unsigned phase, bool radar_first)
{
  start();
  vehicle(0x343, direct);
  radar(stock, false, true);
  advance_ms(30);
  vehicle(0x343, cancel);
  assert(acc_control_timeout == 30U);
  /* A new direct command arrives 30 ms after cancel. At exactly +30 ms
   * check each callback order. No ordinary factory command enters CAN1. */
  if (radar_first) {
    advance_ms(phase);
    radar(stock, false, true);
    advance_ms(30U - phase);
    vehicle(0x343, direct);
  } else {
    advance_ms(30);
    vehicle(0x343, direct);
    advance_ms(phase - 30U);
  }
  radar(stock, false, true);
}

static void test_cancel_without_refresh(void)
{
  listening();
  // Even a series of valid stock cancels cannot begin filtering.
  for (unsigned i = 0; i < 3; ++i) {
    vehicle(0x343, cancel);
    assert(acc_control_timeout == MAX_ACC_CONTROL_TIMEOUT);
    radar(stock, true, true);
    advance_ms(30);
  }
  qualify();
  advance_ms(30);
  vehicle(0x343, cancel);
  assert(diagnostic_snapshot().acc == 30U);
  radar(stock, false, true);
  advance_ms(269);
  assert(acc_control_timeout == 290U);
  radar(stock, false, true);
  advance_ms(1);
  radar(stock, true, false);
  assert(diagnostic_snapshot().acc == MAX_ACC_CONTROL_TIMEOUT);
}

static void test_repeated_cancels(void)
{
  start();
  vehicle(0x343, direct);
  for (unsigned ms = 30; ms <= 330; ms += 30) {
    advance_ms(30);
    vehicle(0x343, cancel);
    assert(acc_control_timeout == (ms < 300 ? ms : 300U));
    radar(stock, ms >= 300, ms < 300);
  }
  vehicle(0x343, direct);
  assert(acc_control_timeout == MAX_ACC_CONTROL_TIMEOUT && acc_startup.late_direct);
  radar(stock, true, false);

  // Expiry also holds without TIM6, including across uint32 rollover.
  start();
  ticks = UINT32_MAX - 80U;
  acc_startup.last_direct_ms = ticks; /* Model a continuous stream up to wrap. */
  inputs();
  vehicle(0x343, direct);
  ticks += 299U;
  vehicle(0x343, cancel);
  radar(stock, false, true);
  ++ticks;
  vehicle(0x343, cancel);
  assert(acc_control_timeout == MAX_ACC_CONTROL_TIMEOUT);
  radar(stock, true, false);

  // With a 10 ms timer phase offset the callback can expire first.
  start();
  advance_ms(9);
  vehicle(0x343, direct);
  advance_ms(290);
  vehicle(0x343, cancel);
  radar(stock, false, true);
  advance_ms(1);
  radar(stock, true, false);
  assert(acc_control_timeout == MAX_ACC_CONTROL_TIMEOUT);
}

static void test_continuing_stream(void)
{
  start();
  // Several seconds of periodic commands with bursts of direct cancels.
  // Skip one command in each cycle and stagger command and radar callbacks.
  for (unsigned n = 0; n < 120; ++n) {
    if (n % 5 == 0) inputs();
    if (n % 12 != 7) vehicle(0x343, n % 12 == 5 || n % 12 == 6 ? cancel : direct);
    unsigned phase = n % 30;
    advance_ms(phase);
    radar(stock, false, true);
    advance_ms(30U - phase);
  }
  control_reset();
  inputs();
  vehicle(0x343, cancel);
  radar(stock, true, true);
}

static void test_expiry(void)
{
  start();
  vehicle(0x343, direct);
  advance_ms(299);
  vehicle(0x2A2, (uint8_t[8]){0,0,0x40,1,0,0,0,0xED}); /* Cannot cancel direct. */
  vehicle(0x2A2, (uint8_t[8]){0,0,0x40,0,0,0,0,0xEC}); /* Cannot refresh it. */
  radar(stock, false, true);
  vehicle(0x343, (uint8_t[8]){0,0,0x40,0,0,0,0,0x8F}); /* Neither can bad input. */
  advance_ms(1);
  radar(stock, true, false);

  /* Cross tick wrap without a timer callback. Exercise timestamp expiry
   * separately from the 30th timer tick. */
  start();
  ticks = UINT32_MAX - 100U;
  acc_startup.last_direct_ms = ticks; /* Model a continuous stream up to wrap. */
  inputs();
  vehicle(0x343, direct);
  ticks += 299U;
  radar(stock, false, true);
  ++ticks;
  radar(stock, true, false);

  for (unsigned i = 0; i < sizeof(samples)/sizeof(samples[0]); ++i) {
    start();
    advance_ms(250);
    vehicle(0x343, direct); /* Isolate input expiry from controller loss. */
    advance_ms(249);
    inputs_except(samples[i].id);
    vehicle(0x343, direct);
    vehicle(0x343, cancel);
    radar(stock, false, true);
    advance_ms(1);
    assert(acc_control_timeout == MAX_ACC_CONTROL_TIMEOUT);
    radar(stock, true, true);
    vehicle(0x343, direct); /* One stale input at receipt. */
    inputs();
    radar(stock, true, true);

    /* The missing input resumes before the next radar frame. The old
     * direct command must still be retired even without radar in the gap. */
    advance_ms(250);
    vehicle(0x343, direct); /* Isolate input expiry from controller loss. */
    advance_ms(249);
    inputs_except(samples[i].id);
    vehicle(0x343, direct);
    advance_ms(1);
    inputs();
    radar(stock, true, true);
  }
  vehicle(0x343, direct);
  fixture_receive(0, (CAN_RxHeaderTypeDef){.StdId=0xB4, .DLC=7}, (uint8_t[8]){0});
  inputs();
  radar(stock, true, true); /* Refresh alone cannot revive a command. */
}

static void test_invalid_inputs(void)
{
  /* A good sample after a corrupt or oversized one cannot re-arm filtering. */
  for (unsigned i = 0; i < 3; ++i) {
    for (unsigned length = 7; length <= 9; ++length) {
      start();
      vehicle(0x343, direct);
      radar(stock, false, true);
      CAN_RxHeaderTypeDef header = {.StdId=samples[i].id, .DLC=length};
      fixture_receive(0, header, (uint8_t[8]){0});
      assert(acc_control_timeout == MAX_ACC_CONTROL_TIMEOUT);
      assert(!control_filter_ready(ticks));
      vehicle(0x343, direct);
      inputs();
      radar(stock, true, true);
      vehicle(0x343, direct);
      radar(stock, false, true);
      fixture_receive(0, header, (uint8_t[8]){0});
      inputs();
      radar(stock, true, true);
    }
  }
  vehicle(0x343, direct);
  fixture_receive(1, (CAN_RxHeaderTypeDef){.StdId=0x343, .DLC=9}, stock);
  radar(stock, true, true);
}

static void test_pre_collision(uint32_t id, uint32_t dlc, const uint8_t changed[8])
{
  start();
  vehicle(0x343, direct);
  vehicle(0x343, cancel);
  radar(stock, false, true);
  expect_radar_forward((CAN_RxHeaderTypeDef){.StdId=id, .DLC=dlc}, changed);
  assert(aeb_timeout == 0 && acc_control_timeout == MAX_ACC_CONTROL_TIMEOUT);
  inputs();
  radar(stock, true, true);
  /* A healthy direct stream cannot shorten the PCS hold, and the hold
   * itself must not be mistaken for loss of the controller. */
  for (unsigned i = 0; i < 49; ++i) {
    advance_ms(100);
    inputs();
    vehicle(0x343, direct);
    radar(stock, true, true);
  }
  advance_ms(99);
  inputs();
  vehicle(0x343, direct);
  radar(stock, true, true);
  advance_ms(1);
  radar(stock, true, true);
  vehicle(0x343, direct);
  radar(stock, false, true);
}

static void test_pressure(void)
{
  for (unsigned free_slots = 0; free_slots <= 3; ++free_slots) {
    start();
    radar((uint8_t[8]){0,0,0x80,1,0x12,0,0,0xE1}, true, true);
    consume_mailboxes = true;
    hcan1.free = free_slots;
    radar(stock, free_slots > 0, free_slots == 3);
    consume_mailboxes = false;
    if (!free_slots) {
      assert(!can_queue_empty(&can_queues[0]));
      hcan1.free = 3;
      uint32_t before = sent;
      process_can(0, false);
      assert(sent == before + 1U && last_tx.StdId == 0x343 && !memcmp(output, stock, 8));
    }
    assert(can_queue_empty(&can_queues[0]));
    vehicle(0x343, direct);
    hcan1.free = free_slots;
    radar(stock, false, free_slots > 1);
    assert(can_queue_empty(&can_queues[0]));
  }

  /* A later direct observation must never remove a queued factory cancel.
   * This also demonstrates why a clean handoff cannot be inferred from RX. */
  start();
  vehicle(0x343, direct);
  vehicle(0x343, cancel);
  hcan1.free = 0;
  const uint8_t factory_cancel[8] = {0,0,0x80,1,0x12,0,0,0xE1};
  radar(factory_cancel, false, false);
  assert(!can_queue_empty(&can_queues[0]));
  vehicle(0x343, direct);
  hcan1.free = 3;
  unsigned before = sent;
  process_can(0, false);
  assert(sent == before + 1U && last_tx.StdId == 0x343 && !memcmp(output, factory_cancel, 8));
  assert(can_queue_empty(&can_queues[0]));
}

int main(void)
{
  test_startup_selection();
  test_delayed_acquisition();
  test_startup_evidence();
  test_sources();
  test_radar_routing();
  test_factory_priority();
  test_acc_type_and_long_press();
  for (unsigned i = 1; i <= 30; ++i) test_cancel_phase(i, true);
  for (unsigned i = 30; i < 60; ++i) test_cancel_phase(i, false);
  test_cancel_without_refresh();
  test_repeated_cancels();
  test_continuing_stream();
  test_expiry();
  test_invalid_inputs();
  /* Both non-idle patterns retain the idle checksum. */
  test_pre_collision(0x283, 7, (uint8_t[8]){1,0xFF,0,0,0,0,0x8C});
  test_pre_collision(0x344, 8, (uint8_t[8]){1,0,0,0,0,0,0,0x50});
  test_pressure();
  assert(!can_send_errs && !can_overflow_cnt);
  puts("FILTER: delayed acquisition, side checks, clock wrap, expiry and reset locks passed");
  puts("FILTER: all 2047 non-ACC standard radar IDs forwarded unchanged, both PCS holds passed");
  puts("FILTER: 16 ACC_TYPE / ALLOW_LONG_PRESS / lockout combinations passed");
  puts("FILTER: 60 cancel orderings, direct-only control, factory priority, expiry, PCS and pressure passed");
  return 0;
}
