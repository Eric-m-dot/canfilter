/* Host-only fault injection through the gateway's HAL callbacks. */
#include "gateway_fixture.h"
#include <setjmp.h>
#include <stdio.h>

static const CAN_RxHeaderTypeDef frame = {.StdId = 0x601, .DLC = 8};
static const uint8_t payload[8] = {1,2,3,4,5,6,7,8};

static void check_service(bool checkpoint, uint8_t blocked)
{
  uint32_t previous = watchdog.last_feed;
  uint32_t before = hiwdg.refreshes;
  service_gateway();
  assert(!depth && watchdog.blocked == blocked);
  assert(watchdog.last_feed == (checkpoint ? ticks : previous));
#ifndef DEBUG
  assert(hiwdg.refreshes == before + (checkpoint ? 1U : 0U));
#else
  assert(hiwdg.refreshes == before && !hiwdg.refreshes);
#endif
  uint8_t query = 3, reply[DIAGNOSTIC_HEALTH_BYTES];
  assert(isotp_on_message(&query, 1, reply, sizeof(reply)) == sizeof(reply));
  assert(reply[7] == blocked);
}

static void timer_tick(void)
{
  ticks += 10U;
  HAL_TIM_PeriodElapsedCallback(&htim6);
}

static void test_timing(void)
{
  /* Irregular main-loop polls across SysTick wrap. Multiple interrupts
   * between polls must permit only one reload. */
  const unsigned delays[] = {1, 8, 1, 4, 26, 3, 17, 5, 24, 1};
  unsigned elapsed = 0;
  for (unsigned i = 0; i < sizeof(delays)/sizeof(delays[0]); ++i) {
    unsigned previous = elapsed / 10U;
    for (unsigned j = 0; j < delays[i]; ++j) {
      ++ticks;
      if (++elapsed % 10U == 0) HAL_TIM_PeriodElapsedCallback(&htim6);
    }
    check_service(elapsed / 10U != previous, 0);
    check_service(false, 0);
  }

  /* TIM6 stops, then SysTick stops while TIM6 continues. */
  ticks += WD_PROGRESS_MS - 1U;
  check_service(false, 0);
  ++ticks;
  check_service(false, WD_NO_TIMER);
  HAL_TIM_PeriodElapsedCallback(&htim6);
  check_service(true, 0);
  HAL_TIM_PeriodElapsedCallback(&htim6);
  check_service(false, 0);
  ++ticks;
  check_service(true, 0);

  /* A heartbeat observed while CAN is down must age out even though
   * that heartbeat could not be used for a watchdog reload. */
  offline = &hcan2;
  timer_tick();
  check_service(false, WD_CAN_DOWN);
  ticks += WD_PROGRESS_MS - 1U;
  check_service(false, WD_CAN_DOWN);
  ++ticks;
  offline = NULL;
  check_service(false, WD_NO_TIMER);
  timer_tick();
  check_service(true, 0);

  /* TIM6 fires just before main stalls. The delayed first observation
   * of this interrupt must not grant a new 40 ms budget. */
  timer_tick();
  ticks += WD_PROGRESS_MS;
  check_service(false, WD_NO_TIMER);
  timer_tick();
  check_service(true, 0);
}

static void test_controller(unsigned bus)
{
  CAN_HandleTypeDef *can = can_handles[bus];
  uint32_t errors = can_err_cnt;
  can->Instance->ESR = CAN_ESR_BOFF;
  HAL_CAN_ErrorCallback(can);
  assert(can_err_cnt == errors + 1U && !depth);
  timer_tick();
  check_service(false, WD_CAN_DOWN);
  flash.SR = FLASH_SR_BSY;
  timer_tick();
  check_service(false, WD_CAN_DOWN | WD_FLASH_BUSY);
  can->Instance->ESR = 0;
  timer_tick();
  check_service(false, WD_FLASH_BUSY);
  flash.SR = 0;
  offline = can;
  timer_tick();
  check_service(false, WD_CAN_DOWN);
  offline = NULL;
  timer_tick();
  check_service(true, 0);

  uint8_t query = 2, reply[DIAGNOSTIC_STATE_BYTES];
  assert(isotp_on_message(&query, 1, reply, sizeof(reply)) == sizeof(reply));
  assert(reply[48] == errors + 1U && reply[56 + bus] == HAL_CAN_STATE_LISTENING);
}

static void test_rx_stall(unsigned bus)
{
  uint32_t received = rx_done[bus], before = sent;
  rx = frame;
  memcpy(input, payload, sizeof(input));
  source = can_handles[bus];  /* FIFO pending, interrupt withheld. */
  for (unsigned ms = 10; ms < WD_PROGRESS_MS; ms += 10) {
    timer_tick();
    check_service(true, 0);
  }
  timer_tick();
  check_service(false, WD_STALLED);
  assert(rx_done[bus] == received && sent == before);
  if (bus == 0) HAL_CAN_RxFifo0MsgPendingCallback(source);
  else HAL_CAN_RxFifo1MsgPendingCallback(source);
  assert(!source && rx_done[bus] == received + 1U);
  assert(sent == before + 1U && destination == can_handles[1U - bus]);
  assert(!memcmp(output, payload, sizeof(payload)));
  check_service(true, 0);
}

static void test_tx_stall(unsigned bus)
{
  CAN_HandleTypeDef *stuck = can_handles[bus], *other = can_handles[1U - bus];
  uint32_t completed = tx_done[bus];
  consume_mailboxes = true;
  for (unsigned i = 0; i < 3; ++i) fixture_receive(1U - bus, frame, payload);
  assert(stuck->free == 0);
  for (unsigned ms = 10; ms <= WD_PROGRESS_MS; ms += 10) {
    /* Neither successful traffic on the other bus nor an abort on this
     * one should count as a successful transmission on the stalled bus. */
    fixture_receive(bus, frame, payload);
    ++other->free;
    HAL_CAN_TxMailbox0CompleteCallback(other);
    if (ms == 20U) {
      ++stuck->free;
      HAL_CAN_TxMailbox0AbortCallback(stuck);
    }
    timer_tick();
    check_service(ms < WD_PROGRESS_MS, ms < WD_PROGRESS_MS ? 0 : WD_STALLED);
  }
  assert(tx_done[bus] == completed && stuck->free == 1);
  ++stuck->free;
  HAL_CAN_TxMailbox1CompleteCallback(stuck);
  check_service(true, 0);  /* Progress while the third mailbox is still busy. */
  ++stuck->free;
  HAL_CAN_TxMailbox2CompleteCallback(stuck);
  assert(tx_done[bus] == completed + 2U);
  check_service(false, 0);
  consume_mailboxes = false;
}

static void test_repeated_resets(void)
{
  /* Model the independent clock while only TIM6 runs. The test supplies
   * the next boot's count and flags in place of the bootstub and RCC. */
  const unsigned hz[] = {WD_LSI_MIN_HZ, WD_LSI_NOMINAL_HZ, WD_LSI_MAX_HZ};
  const unsigned expiry_ms[] = {134U, 100U, 67U};
  for (uint8_t count = 2; count <= CRASH_THRS_PASSTHRU; ++count) {
    unsigned rate = count % 3U;
    uint32_t before = hiwdg.refreshes;
    for (unsigned ms = 1; ms <= expiry_ms[rate]; ++ms) {
      ++ticks;
      if (ms % 10U == 0) HAL_TIM_PeriodElapsedCallback(&htim6);
      assert(hiwdg.refreshes == before);
      bool expired = ms * hz[rate] >= 1000U * WD_DIVISOR * (WD_RELOAD + 1U);
      assert(expired == (ms == expiry_ms[rate]));
    }
    ticks = timer_heartbeat = can_rx_cnt = 0;
    watchdog_start(&watchdog, ticks);
    boot_count = count;
    boot_flags = reset_flags(1U << 29);  /* IWDGRSTF */
    operation_start(&operation, DEFAULT_FEATURES, CONFIG_OK, boot_count);
    crash_state = operation.mode == STATE_FAULT ? CRASH_STATE_PASSTHRU : CRASH_STATE_PENDING;
    timer_tick();
    check_service(true, 0);
    uint8_t query = 3, reply[DIAGNOSTIC_HEALTH_BYTES];
    assert(isotp_on_message(&query, 1, reply, sizeof(reply)) == sizeof(reply));
    assert(reply[1] == 8U && reply[2] == count);
    assert(reply[3] == (count < CRASH_THRS_PASSTHRU ? STATE_NORMAL : STATE_FAULT));
  }
  operation_request(&operation, 0, 1, BENCH_SETTLE_MS);
  assert(operation.result == SAVE_DENIED && operation.mode == STATE_FAULT);
  uint32_t before = sent;
  fixture_receive(0, frame, payload);
  assert(sent == before + 1U && destination == &hcan2 && !memcmp(output, payload, 8));
}

static jmp_buf fatal;
static void trap_error(void) { longjmp(fatal, 1); }

static void test_fatal_errors(void)
{
  /* Error_Handler never returns. Escape each fault and clear the mock's
   * interrupted critical section before injecting the next one. */
  on_error = trap_error;
  uint32_t errors = can_rx_errs, before = sent, feeds = hiwdg.refreshes;
  rx_error = true;
  if (setjmp(fatal) == 0) {
    fixture_receive(0, frame, payload);
    assert(0);
  }
  assert(can_rx_errs == errors + 1U && sent == before);
  source = NULL;
  depth = 0;
  rx_error = false;
  tx_error = true;
  if (setjmp(fatal) == 0) {
    fixture_receive(1, frame, payload);
    assert(0);
  }
  assert(sent == before && !source);
  depth = 0;
  tx_error = false;
  hiwdg.fail = true;
  timer_tick();
#ifdef DEBUG
  on_error = NULL;
  service_gateway();
#else
  if (setjmp(fatal) == 0) {
    service_gateway();
    assert(0);
  }
#endif
  assert(hiwdg.refreshes == feeds);
}

int main(void)
{
  ticks = UINT32_MAX - 49U;
  fixture_start(STOCK_PROFILE);
  operation_request(&operation, F_FORCE_PASSTHRU, 0, BENCH_SETTLE_MS);
  assert(operation.mode == STATE_PASSTHROUGH);
  test_timing();
  for (unsigned bus = 0; bus < 2; ++bus) {
    test_controller(bus);
    test_rx_stall(bus);
    test_tx_stall(bus);
  }
  test_repeated_resets();
  test_fatal_errors();
  puts("Faults: timer, flash, CAN stalls, HAL failures and simulated watchdog resets passed");
  return 0;
}
