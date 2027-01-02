/* Drive the real receive, timer, forwarding and main-loop service paths. */
#define GATEWAY_HOST_TEST
#include "../board/Core/Src/main.c"
#include <stdio.h>

static unsigned writes;
static ConfigResult mock_result;
static bool in_rx;

bool configuration_valid(uint16_t value)
{
  return (value & ~CONFIG_FEATURE_MASK) == 0U;
}

ConfigResult configuration_save(uint16_t value)
{
  assert(!in_rx && depth == 0 && operation.mode == STATE_MAINTENANCE);
  assert(configuration_write_permitted());
  assert(value == operation.requested);
  ++writes;
  return mock_result;
}

static void receive(CAN_HandleTypeDef *bus, CAN_RxHeaderTypeDef frame, const uint8_t data[8])
{
  memcpy(input, data, 8);
  rx = frame;
  source = bus;
  in_rx = true;
  if (bus == &hcan1) HAL_CAN_RxFifo0MsgPendingCallback(bus);
  else HAL_CAN_RxFifo1MsgPendingCallback(bus);
  in_rx = false;
  assert(!source && !depth);
}

static void request(uint8_t value, uint8_t save)
{
  const uint8_t config[8] = {0xCE, 0xFA, 0xAD, 0xDE, 0x1F, save, 0, value};
  receive(&hcan1, (CAN_RxHeaderTypeDef){.StdId = CAN_FILTER_INPUT_MAGIC, .DLC = 8}, config);
}

static void checkpoint(void)
{
  ticks += 10;
  HAL_TIM_PeriodElapsedCallback(&htim6);
  service_gateway();
  assert(!depth);
}

static void test_maintenance(void)
{
  operation_start(&operation, DEFAULT_FEATURES, CONFIG_EMPTY, 1);
  request(0, 1);
  assert(operation.result == SAVE_DENIED);
  ticks = BENCH_SETTLE_MS;
  request(1, 1);
  assert(operation.result == CONFIG_INVALID);
  request(FILTER_PROFILE, 1);
  assert(operation.result == SAVE_PENDING && !writes && operation.mode == STATE_NORMAL);
  request(0, 0);
  assert(operation.requested == FILTER_PROFILE);
  checkpoint();
  assert(operation.mode == STATE_NORMAL && writes == 1 && operation.result == CONFIG_OK);
  assert(operation.features == FILTER_PROFILE);
  mock_result = CONFIG_PROGRAM_ERROR;
  request(0, 1);
  checkpoint();
  assert(operation.mode == STATE_NORMAL && operation.result == CONFIG_PROGRAM_ERROR);
  assert(operation.features == FILTER_PROFILE && writes == 2);
  request(0, 0);
  assert(operation.mode == STATE_NORMAL && operation.result == SAVE_TEMPORARY);
  request(F_FORCE_PASSTHRU, 0);
  assert(operation.mode == STATE_PASSTHROUGH && writes == 2);
  request(0, 1);
  hcan1.free = 2;
  checkpoint();
  assert(operation.result == SAVE_DENIED && writes == 2);
  hcan1.free = 3;
  request(0, 1);
  receive(&hcan2, (CAN_RxHeaderTypeDef){.StdId=0x343, .DLC=8}, (uint8_t[8]){0});
  checkpoint();
  assert(operation.result == SAVE_DENIED && writes == 2);
  request(0, 1);
  assert(operation.result == SAVE_DENIED);
  operation_start(&operation, 0, CONFIG_OK, 1);
  ticks = BENCH_END_MS;
  request(0, 1);
  assert(operation.result == SAVE_DENIED);
  operation_start(&operation, 0, CONFIG_CORRUPT, 1);
  assert(operation.mode == STATE_FAULT);
  for (uint8_t boots = 1; boots <= 19; ++boots) {
    operation_start(&operation, 0, CONFIG_OK, boots);
    assert(operation.mode == (boots >= 10 ? STATE_FAULT : STATE_NORMAL));
  }
  request(0, 0);
  assert(operation.mode == STATE_FAULT && operation.result == SAVE_DENIED);
  request(0, 1);
  checkpoint();
  assert(operation.mode == STATE_FAULT && writes == 2);
}

static void test_checkpoint_spacing(void)
{
  operation_start(&operation, DEFAULT_FEATURES, CONFIG_OK, 1);
  ticks = BENCH_SETTLE_MS;
  watchdog_start(&watchdog, ticks);
  request(FILTER_PROFILE, 1);
  mock_result = CONFIG_PENDING;
  unsigned before = writes;
  checkpoint();
  assert(writes == before + 1 && operation.mode == STATE_MAINTENANCE);
  ticks += FLASH_START_BUDGET_MS + 1U;
  assert(!configuration_write_permitted());
  service_gateway(); /* No new TIM6 heartbeat yet. */
  assert(writes == before + 1 && operation.result == SAVE_PENDING);
  mock_result = CONFIG_OK;
  checkpoint();
  assert(writes == before + 2 && operation.mode == STATE_NORMAL && operation.features == FILTER_PROFILE);
  assert(operation.result == CONFIG_OK);
  request(F_FORCE_PASSTHRU, 0);
  assert(operation.mode == STATE_PASSTHROUGH);
}

static void test_frames(void)
{
  static const uint8_t data[8] = {0x12,0x34,0x56,0x78,0x9A,0xBC,0xDE,0xFF};
  uint32_t n = sent;
  receive(&hcan2, (CAN_RxHeaderTypeDef){.StdId=0x343, .DLC=8}, data);
  assert(sent == ++n && destination == &hcan1 && last_tx.StdId == 0x343 && !memcmp(output,data,8));
  receive(&hcan1, (CAN_RxHeaderTypeDef){.StdId=42}, data);
  assert(sent == ++n && destination == &hcan2 && last_tx.DLC == 0 && last_tx.StdId == 42);
  receive(&hcan1, (CAN_RxHeaderTypeDef){.IDE=CAN_ID_EXT,.ExtId=0x1FFFFFFF,.DLC=8}, data);
  assert(sent == ++n && last_tx.IDE == CAN_ID_EXT && last_tx.ExtId == 0x1FFFFFFF);
  receive(&hcan1, (CAN_RxHeaderTypeDef){.RTR=CAN_RTR_REMOTE,.StdId=0x343,.DLC=6}, data);
  assert(sent == ++n && last_tx.RTR == CAN_RTR_REMOTE && last_tx.DLC == 6);
  receive(&hcan1, (CAN_RxHeaderTypeDef){.DLC=9}, data);
  assert(sent == n && can_rx_errs == 1);
  operation_start(&operation, 0, CONFIG_OK, 1);
  receive(&hcan1, (CAN_RxHeaderTypeDef){.StdId=0x2A3,.DLC=8}, data);
  assert(sent == n);
  receive(&hcan2, (CAN_RxHeaderTypeDef){.StdId=0x344,.DLC=8}, data);
  assert(sent == ++n && last_tx.StdId == 0x344 && !memcmp(output,data,8) && aeb_timeout == 0);
  receive(&hcan2, (CAN_RxHeaderTypeDef){.StdId=0x283,.DLC=7}, data);
  assert(sent == ++n && last_tx.StdId == 0x283 && !memcmp(output,data,7));
}

static void feed_acc_inputs(void)
{
  const uint8_t idle1[8] = {0,0,0,0,0,0,0x8C};
  const uint8_t idle2[8] = {0,0,1,0,0,0,0,0x50};
  receive(&hcan1, (CAN_RxHeaderTypeDef){.StdId=0xB4, .DLC=8}, (uint8_t[8]){0,0,0,0,0,0,0,0xBC});
  receive(&hcan1, (CAN_RxHeaderTypeDef){.StdId=0x1D2, .DLC=8}, (uint8_t[8]){0,0,0,0,0,0,0,0xDB});
  receive(&hcan1, (CAN_RxHeaderTypeDef){.StdId=0x1D3, .DLC=8}, (uint8_t[8]){0,0,0,0,0,0,0,0xDC});
  receive(&hcan2, (CAN_RxHeaderTypeDef){.StdId=0x283, .DLC=7}, idle1);
  receive(&hcan2, (CAN_RxHeaderTypeDef){.StdId=0x344, .DLC=8}, idle2);
}

static void prepare_acc_profile(uint16_t profile)
{
  control_reset();
  aeb_timeout = MAX_AEB_TIMEOUT;
  acc_control_timeout = MAX_ACC_CONTROL_TIMEOUT;
  operation_start(&operation, profile, CONFIG_OK, 1);
  feed_acc_inputs();
}

static void prepare_acc(void)
{
  prepare_acc_profile(DEFAULT_FEATURES);
}

#ifdef CANFILTER_ACC_REFERENCE
#define FORWARDING_TEST_PROFILE DEFAULT_FEATURES
#else
#define FORWARDING_TEST_PROFILE STOCK_PROFILE
#endif

static void test_acc_forwarding(void)
{
  uint8_t stock[8] = {0,0,0x80};
  stock[7] = toyota_checksum(0x343, stock, 8);
  const CAN_RxHeaderTypeDef frame = {.StdId=0x343, .DLC=8};
  prepare_acc_profile(FORWARDING_TEST_PROFILE);
  uint32_t before = sent;
  hcan1.free = 1;
  receive(&hcan2, frame, stock);
  assert(sent == before + 1 && last_tx.StdId == 0x343);
#ifdef CANFILTER_ACC_REFERENCE
  assert(output[2] == 0x41);
#else
  assert(!memcmp(output, stock, 8));
#endif
  assert(output[7] == toyota_checksum(0x343, output, 8));
  hcan1.free = 0;
  receive(&hcan2, frame, stock);
  assert(sent == before + 1);
  request(F_FORCE_PASSTHRU, 0);
#ifndef CANFILTER_ACC_REFERENCE
  assert(operation.result == SAVE_DENIED && operation.features == STOCK_PROFILE);
#endif
  hcan1.free = 3;
  process_can(0, false);
  assert(sent == before + 2 && memcmp(output, stock, 8) == 0);
  receive(&hcan2, frame, stock);
  assert(sent == before + 3 && memcmp(output, stock, 8) == 0);
  request(FORWARDING_TEST_PROFILE, 0);
  stock[7] ^= 1U;
  receive(&hcan2, frame, stock);
  assert(sent == before + 4 && memcmp(output, stock, 8) == 0);
}

#ifdef CANFILTER_ACC_REFERENCE
static void test_acc_cancel(void)
{
  const CAN_RxHeaderTypeDef acc = {.StdId=0x343, .DLC=8};
  const CAN_RxHeaderTypeDef translated = {.StdId=CAN_FILTER_ACC_CONTROL, .DLC=8};
  const uint8_t stock[8] = {0,0,0x40,0,1,0,0,0x8F};
  const uint8_t cut_in[8] = {0,0,0x40,2,0,0,0,0x90};
  const uint8_t cancel[8] = {0,0,0x80,3,0x12,0,0,0xE3};
  prepare_acc();

  /* Cut-in alone is a direct command. Malformed or unrelated cancels must
   * not clear it, and only the mirror should be sent before expiry. */
  receive(&hcan1, acc, cut_in);
  assert(acc_control_timeout == 0);
  receive(&hcan1, acc, (uint8_t[8]){0,0,0x80,1});
  receive(&hcan1, (CAN_RxHeaderTypeDef){.StdId=0x343, .DLC=7}, cancel);
  receive(&hcan1, (CAN_RxHeaderTypeDef){.ExtId=0x343, .IDE=CAN_ID_EXT, .DLC=8}, cancel);
  receive(&hcan1, (CAN_RxHeaderTypeDef){.StdId=0x343, .RTR=CAN_RTR_REMOTE, .DLC=8}, cancel);
  for (unsigned ms = 10; ms < CONTROL_ACC_TIMEOUT_MS; ms += 10) {
    ticks += 10;
    HAL_TIM_PeriodElapsedCallback(&htim6);
  }
  assert(acc_control_timeout == CONTROL_ACC_TIMEOUT_MS - 10U);
  uint32_t before = sent;
  ticks += 9;
  receive(&hcan2, acc, stock);
  assert(sent == before + 1 && last_tx.StdId == CAN_FILTER_ACC_CONTROL_COPY);
  assert(!memcmp(output, stock, 7) && output[7] == 0xF5);
  ++ticks;
  HAL_TIM_PeriodElapsedCallback(&htim6);
  assert(acc_control_timeout == MAX_ACC_CONTROL_TIMEOUT);
  receive(&hcan2, acc, stock);
  assert(sent == before + 3 && last_tx.StdId == 0x343 && !memcmp(output, stock, 8));

  /* Either direction of cancellation clears both kinds of pending command.
   * The vehicle already saw its own cancel. Radar cancels take priority. */
  for (unsigned radar = 0; radar < 2; ++radar) {
    for (unsigned queued = 0; queued < 2; ++queued) {
      if (queued) receive(&hcan1, translated, (uint8_t[8]){0,0,0x40,2,0,0,0,0xEE});
      else receive(&hcan1, acc, cut_in);
      assert(acc_control_timeout == 0);
      before = sent;
      if (radar) {
        receive(&hcan2, acc, cancel);
        before += 2; /* mirror and unmodified cancel */
        assert(destination == &hcan1 && last_tx.StdId == 0x343 && !memcmp(output, cancel, 8));
      } else {
        receive(&hcan1, acc, (uint8_t[8]){0,0,0x80,1,0,0,0,0xCF});
        assert(acc_control_timeout == MAX_ACC_CONTROL_TIMEOUT);
        receive(&hcan1, acc, cancel);
      }
      assert(sent == before && acc_control_timeout == MAX_ACC_CONTROL_TIMEOUT);
      receive(&hcan2, acc, stock);
      assert(sent == before + 2 && last_tx.StdId == 0x343 && !memcmp(output, stock, 8));
    }
  }

  /* No free mailbox. The original radar cancel must survive the backlog. */
  receive(&hcan1, acc, cut_in);
  hcan1.free = 0;
  before = sent;
  receive(&hcan2, acc, cancel);
  assert(sent == before && acc_control_timeout == MAX_ACC_CONTROL_TIMEOUT);
  hcan1.free = 3;
  process_can(0, false);
  assert(sent == before + 1 && last_tx.StdId == 0x343 && !memcmp(output, cancel, 8));
}

static void test_translated_cancel(void)
{
  const CAN_RxHeaderTypeDef acc = {.StdId=0x343, .DLC=8};
  const CAN_RxHeaderTypeDef translated = {.StdId=CAN_FILTER_ACC_CONTROL, .DLC=8};
  const uint8_t stock[8] = {0,0,0x40,0,1,0,0,0x8F};
  const uint8_t older[8] = {0,0,0x40,2,0,0,0,0xEE};
  const uint8_t cancel[8] = {0,0,0x40,1,0,0,0,0xED};
  const uint8_t delivered[8] = {0,0,0x40,1,0,0,0,0x8F};
  prepare_acc();
  uint32_t errors = can_rx_errs;
  receive(&hcan1, translated, delivered); // Good 0x343 checksum, wrong for 0x2A2.
  receive(&hcan1, translated, (uint8_t[8]){0,0,0x40,2});
  receive(&hcan1, (CAN_RxHeaderTypeDef){.StdId=CAN_FILTER_ACC_CONTROL, .DLC=7}, cancel);
  assert(can_rx_errs == errors + 3 && acc_control_timeout == MAX_ACC_CONTROL_TIMEOUT);
  receive(&hcan2, acc, stock);
  assert(last_tx.StdId == 0x343 && !memcmp(output, stock, 8));

  receive(&hcan1, translated, older);
  receive(&hcan1, translated, cancel);
  ticks += 10;
  HAL_TIM_PeriodElapsedCallback(&htim6);
  receive(&hcan1, translated, older);
  receive(&hcan1, acc, stock);
  assert(acc_control_timeout == 10); // Neither non-cancel refreshed the deadline.
  uint32_t before = sent;
  errors = can_send_errs;
  hcan1.free = 0;
  receive(&hcan2, acc, stock);
  assert(sent == before && can_send_errs == errors + 1);
  hcan1.free = 3;
  process_can(0, false);
  assert(sent == before + 1 && last_tx.StdId == 0x343 && !memcmp(output, stock, 8));
  receive(&hcan2, acc, stock);
  assert(sent == before + 3 && last_tx.StdId == 0x343 && !memcmp(output, delivered, 8));
  assert(acc_control_timeout == MAX_ACC_CONTROL_TIMEOUT);
  receive(&hcan2, acc, stock);
  assert(sent == before + 5 && !memcmp(output, stock, 8));

  // A cancel with no eligible slot before expiry cannot reappear later.
  receive(&hcan1, translated, cancel);
  hcan1.free = 0;
  receive(&hcan2, acc, stock);
  hcan1.free = 3;
  process_can(0, false);
  ticks += CONTROL_ACC_TIMEOUT_MS;
  receive(&hcan2, acc, stock);
  assert(last_tx.StdId == 0x343 && !memcmp(output, stock, 8));

  // A stale-input cancellation retires direct suppression without creating
  // a command that could be revived by the next complete input set.
  ticks += CONTROL_INPUT_TIMEOUT_MS;
  receive(&hcan1, acc, stock);
  assert(acc_control_timeout == 0);
  errors = can_send_errs;
  receive(&hcan1, translated, cancel);
  assert(acc_control_timeout == MAX_ACC_CONTROL_TIMEOUT && can_send_errs == errors + 1);
  feed_acc_inputs();
  receive(&hcan2, acc, stock);
  assert(last_tx.StdId == 0x343 && !memcmp(output, stock, 8));
}

#endif

static void test_pcs_hold(void)
{
  const CAN_RxHeaderTypeDef acc = {.StdId=0x343, .DLC=8};
  const uint8_t stock[8] = {0,0,0x80,0,0,0,0,0xCE};
  const uint8_t changed[8] = {1,255,0,0,0,0,0x8C};
  prepare_acc();
  receive(&hcan2, (CAN_RxHeaderTypeDef){.StdId=0x283, .RTR=CAN_RTR_REMOTE, .DLC=7}, changed);
  receive(&hcan2, (CAN_RxHeaderTypeDef){.ExtId=0x283, .IDE=CAN_ID_EXT, .DLC=7}, changed);
  receive(&hcan1, (CAN_RxHeaderTypeDef){.StdId=0x283, .DLC=7}, changed);
  assert(aeb_timeout == MAX_AEB_TIMEOUT);
  for (unsigned pass = 0; pass < 2; ++pass) {
    for (unsigned invalid = 0; invalid < 2; ++invalid) {
      if (pass) {
        ticks = BENCH_SETTLE_MS;
        operation_start(&operation, FORWARDING_TEST_PROFILE, CONFIG_OK, 1);
        request(F_FORCE_PASSTHRU, 0);
        assert(operation.mode == STATE_PASSTHROUGH);
        aeb_timeout = MAX_AEB_TIMEOUT;
        feed_acc_inputs();
      } else {
        prepare_acc_profile(FORWARDING_TEST_PROFILE);
      }
      const uint32_t before = sent, errors = can_rx_errs;
      CAN_RxHeaderTypeDef pcs = {.StdId=invalid ? 0x344 : 0x283, .DLC=invalid ? 9 : 7};
      receive(&hcan2, pcs, changed);
      assert(aeb_timeout == 0 && can_rx_errs == errors + invalid);
      if (invalid) assert(sent == before);
      else assert(sent == before + 1 && last_tx.StdId == 0x283 && !memcmp(output, changed, 7));
      if (pass) {
        request(FORWARDING_TEST_PROFILE, 0);
#ifndef CANFILTER_ACC_REFERENCE
        assert(operation.mode == STATE_PASSTHROUGH && operation.result == SAVE_DENIED);
#endif
      }
      feed_acc_inputs();
      receive(&hcan2, acc, stock);
      assert(last_tx.StdId == 0x343 && !memcmp(output, stock, 8));
      for (unsigned i = 1; i < MAX_AEB_TIMEOUT / 10U; ++i) {
        ticks += 10;
        HAL_TIM_PeriodElapsedCallback(&htim6);
      }
      feed_acc_inputs();
      receive(&hcan2, acc, stock);
      assert(last_tx.StdId == 0x343 && !memcmp(output, stock, 8));
      ticks += 10;
      HAL_TIM_PeriodElapsedCallback(&htim6);
      receive(&hcan2, acc, stock);
      assert(last_tx.StdId == 0x343 && aeb_timeout == MAX_AEB_TIMEOUT);
#ifdef CANFILTER_ACC_REFERENCE
      assert(output[2] == 0x41);
#else
      assert(!memcmp(output, stock, 8));
#endif
    }
  }
}

static void test_fault_checkpoint(void)
{
  ticks = BENCH_SETTLE_MS;
  watchdog_start(&watchdog, ticks);
  can_rx_errs = can_err_cnt = 0;
  crash_state = CRASH_STATE_PENDING;
  reserved_sram[1] = 0xDEADBE09U;
  operation_start(&operation, DEFAULT_FEATURES, CONFIG_OK, 9);
  request(FILTER_PROFILE, 1);
  mock_result = CONFIG_LOCK_ERROR;
  checkpoint();
  assert(operation.mode == STATE_FAULT);
  ticks = 119990U;
  checkpoint();
  assert(reserved_sram[1] == 0xDEADBE09U);
  /* A healthy user-selected passthrough still clears the streak. */
  ticks = BENCH_SETTLE_MS;
  watchdog_start(&watchdog, ticks);
  operation_start(&operation, STOCK_PROFILE, CONFIG_OK, 9);
  request(F_FORCE_PASSTHRU, 0);
  assert(operation.mode == STATE_PASSTHROUGH);
  ticks = 119990U;
  checkpoint();
  assert(reserved_sram[1] == 0xDEADBE00U);
}

static void test_log_drain(void)
{
  const CAN_RxHeaderTypeDef request_frame = {.StdId=CAN_FILTER_ISOTP_RX, .DLC=8};
  const uint8_t query_log[8] = {1,0};
  debug_ring_ready = true;
  clear_ring_buffer(&ring_buffer_debug);
  dbg_puts("ok");
  uint32_t before = sent;
  receive(&hcan1, request_frame, query_log);
  process_can(0, false);
  assert(sent == ++before && last_tx.StdId == CAN_FILTER_ISOTP_TX);
  assert(output[0] == 2 && output[1] == 'o' && output[2] == 'k');
  receive(&hcan1, request_frame, query_log);
  process_can(0, false);
  assert(sent == ++before && last_tx.StdId == CAN_FILTER_ISOTP_TX);
  assert(output[0] == 1 && output[1] == 0);
}

static void test_diagnostics(void)
{
  uint8_t result[256], query = 2;
  assert(isotp_on_message(&query,1,result,256) == 60);
  assert(!memcmp(result + 4, gitversion, sizeof(gitversion)));
  assert(result[56] == HAL_CAN_STATE_LISTENING && result[57] == HAL_CAN_STATE_LISTENING);
  query = 1;
  _app_start[0] = -1;
  assert(!isotp_on_message(&query,1,result,256));
  _app_start[0] = (int)(sizeof(_app_start) - DIAGNOSTIC_SIGNATURE_BYTES);
  memset((uint8_t *)_app_start + _app_start[0], 0x55, DIAGNOSTIC_SIGNATURE_BYTES);
  assert(isotp_on_message(&query,1,result,256) == DIAGNOSTIC_SIGNATURE_BYTES);
  assert(result[0] == 0x55 && result[DIAGNOSTIC_SIGNATURE_BYTES - 1U] == 0x55);
  ticks = BENCH_SETTLE_MS;
  operation_start(&operation, STOCK_PROFILE, CONFIG_OK, 2);
  request(F_FORCE_PASSTHRU, 0);
  boot_flags = reset_flags(1U << 29);
  boot_count = 2;
  const CAN_RxHeaderTypeDef frame = {.StdId=CAN_FILTER_ISOTP_RX,.DLC=8};
  receive(&hcan1, frame, (uint8_t[8]){1,3});
  process_can(0,false);
  assert(last_tx.StdId == CAN_FILTER_ISOTP_TX && output[0] == 0x10 && output[1] == 12);
  assert(output[2] == DIAGNOSTIC_HEALTH_VERSION && output[3] == 8 && output[4] == 2 && output[5] == STATE_PASSTHROUGH);
  receive(&hcan1, frame, (uint8_t[8]){0x30});
  process_can(0,false);
  assert(output[0] == 0x21 && output[3] == F_FORCE_PASSTHRU && !isotp_busy(&diagnostic_link));
  /* A truncated request used to keep gateway_idle false indefinitely. */
  receive(&hcan1, frame, (uint8_t[8]){0x10,8,3});
  process_can(0,false);
  assert(output[0] == 0x30 && isotp_busy(&diagnostic_link));
  ticks += ISOTP_TIMEOUT_MS;
  HAL_TIM_PeriodElapsedCallback(&htim6);
  assert(!isotp_busy(&diagnostic_link));
  uint32_t previous = sent;
  receive(&hcan1, frame, (uint8_t[8]){0x21});
  process_can(0,false);
  assert(sent == previous);
}

int main(void)
{
  CAN_TypeDef a = {0}, b = {0};
  hcan1 = (CAN_HandleTypeDef){&a,3};
  hcan2 = (CAN_HandleTypeDef){&b,3};
  watchdog_start(&watchdog,0);
  test_maintenance();
  test_checkpoint_spacing();
  test_frames();
  test_acc_forwarding();
#ifdef CANFILTER_ACC_REFERENCE
  test_acc_cancel();
  test_translated_cancel();
#endif
  test_pcs_hold();
  test_diagnostics();
  test_log_drain();
  test_fault_checkpoint();
#ifndef DEBUG
  assert(hiwdg.refreshes > 0);
#else
  assert(hiwdg.refreshes == 0);
#endif
  uint32_t before = hiwdg.refreshes;
  a.ESR = CAN_ESR_BOFF;
  checkpoint();
  assert(watchdog.blocked == WD_CAN_DOWN && before == hiwdg.refreshes);
  a.ESR = 0;
  flash.SR = FLASH_SR_BSY;
  checkpoint();
  assert(watchdog.blocked == WD_FLASH_BUSY && before == hiwdg.refreshes);
  puts("Gateway: maintenance, forwarding, diagnostics and watchdog callbacks passed");
  return 0;
}
