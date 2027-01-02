/* Offline gateway stress test. Ordering here is the order of submission to
 * the HAL, before mailbox arbitration. Only synthetic non-control IDs are used. */
#include "gateway_fixture.h"
#include <stdio.h>

enum { MAILBOXES = 3, WAITING = 255, TOTAL = MAILBOXES + WAITING };

/* Independent per-destination accounting. The firmware ring wraps at 256
 * while this model tracks all 258 accepted frames, including busy mailboxes. */
typedef struct {
  uint32_t arrivals, accepted, submitted, completed, dropped;
  uint32_t serial[TOTAL];
} Ledger;

static Ledger ledger[2];

static CAN_RxHeaderTypeDef synthetic_frame(unsigned bus, uint32_t serial, uint8_t data[8])
{
  CAN_RxHeaderTypeDef frame = {.DLC = 8};
  if (serial & 1U) {
    frame.IDE = CAN_ID_EXT;
    frame.ExtId = 0x1ABC000U + (serial & 0xFFFU);
  } else {
    frame.IDE = CAN_ID_STD;
    frame.StdId = 0x600U + (serial & 0x1FU);
  }
  for (unsigned i = 0; i < 4; ++i) {
    data[i] = (uint8_t)(serial >> (8U * i));
    data[i+4] = (uint8_t)(data[i] ^ (bus ? 0xA5U : 0x5AU));
  }
  return frame;
}

static void check_submission(CAN_HandleTypeDef *handle, const CAN_TxHeaderTypeDef *tx,
                             const uint8_t *data)
{
  unsigned bus = handle == &hcan1 ? 0U : 1U;
  Ledger *q = &ledger[bus];
  assert(handle == can_handles[bus] && q->submitted < q->accepted);
  uint8_t payload[8];
  CAN_RxHeaderTypeDef expected = synthetic_frame(bus, q->serial[q->submitted % TOTAL], payload);
  assert(tx->StdId == expected.StdId && tx->ExtId == expected.ExtId);
  assert(tx->IDE == expected.IDE && tx->DLC == 8 && tx->RTR == CAN_RTR_DATA);
  assert(!memcmp(data, payload, sizeof(payload)));
  ++q->submitted;
}

static void check_accounting(void)
{
  assert(depth == 0 && !source);
  for (unsigned bus = 0; bus < 2; ++bus) {
    const Ledger *q = &ledger[bus];
    uint32_t outstanding = q->accepted - q->completed;
    uint32_t busy = outstanding > MAILBOXES ? MAILBOXES : outstanding;
    assert(outstanding <= TOTAL);
    assert(can_handles[bus]->free == MAILBOXES - busy);
    assert(q->submitted == q->completed + busy);
    assert(can_queue_available(&can_queues[bus]) == WAITING - (outstanding - busy));
    assert(can_queue_empty(&can_queues[bus]) == (outstanding == busy));
    assert(rx_done[1U - bus] == q->arrivals && tx_done[bus] == q->completed);
    assert(q->arrivals == q->accepted + q->dropped);
  }
  assert(can_rx_cnt == ledger[0].arrivals + ledger[1].arrivals);
  assert(sent == ledger[0].submitted + ledger[1].submitted && sent == can_tx_cnt);
  assert(can_txd_cnt == ledger[0].completed + ledger[1].completed);
  assert(can_overflow_cnt == ledger[0].dropped + ledger[1].dropped);
  assert(can_send_errs == can_overflow_cnt && !can_rx_errs);
}

static void arrive(unsigned bus, unsigned count)
{
  Ledger *q = &ledger[bus];
  for (unsigned i = 0; i < count; ++i) {
    uint8_t data[8];
    uint32_t serial = ++q->arrivals;
    CAN_RxHeaderTypeDef frame = synthetic_frame(bus, serial, data);
    if (q->accepted - q->completed < TOTAL) {
      q->serial[q->accepted % TOTAL] = serial;
      ++q->accepted;
    } else {
      ++q->dropped;
    }
    fixture_receive(1U - bus, frame, data);
    check_accounting();
  }
}

static void complete(unsigned bus, unsigned budget)
{
  Ledger *q = &ledger[bus];
  CAN_HandleTypeDef *handle = can_handles[bus];
  for (unsigned i = 0; i < budget && q->completed < q->accepted; ++i) {
    assert(handle->free < MAILBOXES);
    ++handle->free;
    ++q->completed;
    switch ((q->completed - 1U) % MAILBOXES) {
      case 0: HAL_CAN_TxMailbox0CompleteCallback(handle); break;
      case 1: HAL_CAN_TxMailbox1CompleteCallback(handle); break;
      case 2: HAL_CAN_TxMailbox2CompleteCallback(handle); break;
    }
    check_accounting();
  }
}

static void test_boundaries(void)
{
  /* Even when the periodic status frame is due, the last queue slot is
   * reserved for gateway traffic. The opposite bus must keep draining. */
  assert(operation.mode == STATE_NORMAL);
  arrive(0, TOTAL - 1U);
  status_tick_count = 19;
  HAL_TIM_PeriodElapsedCallback(&htim6);
  assert(status_tick_count == 20);  /* Still due, deferred under load. */
  check_accounting();
  arrive(0, 1);
  assert(can_overflow_cnt == 0);
  arrive(0, 1);
  assert(can_overflow_cnt == 1);
  arrive(1, TOTAL);
  complete(1, TOTAL);
  assert(ledger[0].completed == 0 && ledger[1].completed == TOTAL);
  complete(0, 1);
  arrive(0, 2);  /* Reuse exactly one released slot, drop the following frame. */
  assert(can_overflow_cnt == 2);
  complete(0, TOTAL);
  assert(can_txd_cnt + can_overflow_cnt == can_rx_cnt);
}

static void test_mixed_load(void)
{
  /* Suppress unsolicited status so the oracle only tracks pass-through data.
   * Alternate overload and recovery in each direction with staggered bursts.
   * This deterministic callback schedule does not model physical wire speed. */
  operation_start(&operation, STOCK_PROFILE, CONFIG_OK, 1);
  operation_request(&operation, F_FORCE_PASSTHRU, 0, BENCH_SETTLE_MS);
  assert(operation.mode == STATE_PASSTHROUGH);
  for (unsigned step = 0; step < 12000U; ++step) {
    for (unsigned turn = 0; turn < 2; ++turn) {
      unsigned bus = (step + turn) & 1U;
      unsigned phase = (step + 16U * bus) % 64U;
      unsigned incoming = phase < 32U ? 24U : 8U;
      unsigned budget = 32U - incoming;
      if (step % 3U == 0) complete(bus, budget);
      arrive(bus, incoming);
      if (step % 3U != 0) complete(bus, budget);
    }
    ticks += 10U;
    HAL_TIM_PeriodElapsedCallback(&htim6);
    service_gateway();
    assert(!watchdog.blocked);
    check_accounting();
  }
  for (unsigned bus = 0; bus < 2; ++bus) {
    assert(ledger[bus].dropped > 1000 && ledger[bus].accepted > 100000);
    complete(bus, TOTAL);
    arrive(bus, 1);
    complete(bus, 1);
    assert(can_handles[bus]->free == MAILBOXES && can_queue_empty(&can_queues[bus]));
  }
  assert(can_txd_cnt + can_overflow_cnt == can_rx_cnt);
}

int main(void)
{
  fixture_start(DEFAULT_FEATURES);
  consume_mailboxes = true;
  on_tx = check_submission;
  test_boundaries();
  test_mixed_load();
  printf("Saturation: %lu synthetic arrivals, %lu completed, %lu expected drops, both queues drained\n",
         (unsigned long)can_rx_cnt, (unsigned long)can_txd_cnt, (unsigned long)can_overflow_cnt);
  return 0;
}
