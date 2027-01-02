/* Offline gateway worker for replay.py. Both ends use the same host's byte
 * order and fixed 24-byte records (=QIBBBB8s), never the HAL struct layout. */
#include "gateway_fixture.h"
#include <stdio.h>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

enum { RECORD_SIZE = 24, LOOP_US = MAIN_LOOP_DELAY_MS * 1000U, TIM6_US = 10000U };
static uint32_t start_ms;
static uint64_t now_us;

static void record_tx(CAN_HandleTypeDef *can, const CAN_TxHeaderTypeDef *header,
                      const uint8_t *data)
{
  uint8_t record[RECORD_SIZE] = {0};
  bool extended = header->IDE == CAN_ID_EXT;
  uint32_t id = extended ? header->ExtId : header->StdId;
  memcpy(record, &now_us, sizeof(now_us));
  memcpy(record + 8, &id, sizeof(id));
  record[12] = can == &hcan2;
  record[13] = extended;
  record[14] = header->RTR == CAN_RTR_REMOTE;
  assert(header->DLC <= 8);
  record[15] = (uint8_t)header->DLC;
  if (!record[14]) memcpy(record + 16, data, header->DLC);
  if (fwrite(record, 1, sizeof(record), stdout) != sizeof(record)) exit(EXIT_FAILURE);
}

/* Assume immediate successful transmission. The saturation and fault tests
 * separately control mailbox availability, completion order and stalls. */
static void complete_tx(void)
{
  for (unsigned bus = 0; bus < 2; ++bus) {
    CAN_HandleTypeDef *can = can_handles[bus];
    while (can->free < 3U) {
      ++can->free;
      HAL_CAN_TxMailbox0CompleteCallback(can);
    }
  }
}

static void set_time(uint64_t us)
{
  now_us = us;
  ticks = start_ms + (uint32_t)(us / 1000U);
}

static void advance(uint64_t target)
{
  static uint64_t timer = TIM6_US, loop = LOOP_US;
  while (timer <= target || loop <= target) {
    /* Ties run TIM6, then main, then input in recorded order. */
    if (timer <= loop) {
      set_time(timer);
      timer += TIM6_US;
      HAL_TIM_PeriodElapsedCallback(&htim6);
    } else {
      set_time(loop);
      loop += LOOP_US;
      process_can(0, false);
      process_can(1, false);
      service_gateway();
      assert(!watchdog.blocked);
    }
    complete_tx();
  }
  set_time(target);
}

static bool replay(const uint8_t record[RECORD_SIZE])
{
  uint64_t time;
  uint32_t id;
  memcpy(&time, record, sizeof(time));
  memcpy(&id, record + 8, sizeof(id));
  uint8_t bus = record[12], extended = record[13], remote = record[14], dlc = record[15];
  if (time < now_us || time / 1000U > UINT32_MAX || bus > 1 || extended > 1 ||
      remote > 1 || dlc > 8 || id > (extended ? 0x1FFFFFFFU : 0x7FFU)) return false;
  /* Exclude local configuration and reset commands from capture replay. */
  if (bus == 0 && !extended && !remote && id == CAN_FILTER_INPUT_MAGIC &&
      dlc == CAN_FILTER_SIZE) return false;

  advance(time);
  CAN_RxHeaderTypeDef frame = {
    .IDE = extended ? CAN_ID_EXT : CAN_ID_STD, .RTR = remote ? CAN_RTR_REMOTE : CAN_RTR_DATA,
    .StdId = extended ? 0U : id, .ExtId = extended ? id : 0U, .DLC = dlc
  };
  fixture_receive(bus, frame, record + 16);
  complete_tx();
  return true;
}

int main(int argc, char **argv)
{
  if (argc != 4) return EXIT_FAILURE;
  uint16_t features;
  bool passthrough = !strcmp(argv[1], "passthrough");
  if (!strcmp(argv[1], "normal") || !strcmp(argv[1], "filter")) {
#ifdef CANFILTER_ACC_REFERENCE
    features = DEFAULT_FEATURES;
#else
    features = FILTER_PROFILE;
#endif
  } else if (!strcmp(argv[1], "stock") || passthrough) features = STOCK_PROFILE;
  else return EXIT_FAILURE;
  start_ms = (uint32_t)strtoul(argv[2], NULL, 10);
  uint32_t tail_ms = (uint32_t)strtoul(argv[3], NULL, 10);
#ifdef _WIN32
  if (_setmode(_fileno(stdin), _O_BINARY) < 0 ||
      _setmode(_fileno(stdout), _O_BINARY) < 0) return EXIT_FAILURE;
#endif
  set_time(0);
  fixture_start(features);
  if (passthrough) {
    /* Simulate the quiet, temporary setup before the first replay event. */
    operation_request(&operation, F_FORCE_PASSTHRU, 0, BENCH_SETTLE_MS);
    assert(operation.mode == STATE_PASSTHROUGH && operation.result == SAVE_TEMPORARY);
  }
  consume_mailboxes = true;
  on_tx = record_tx;

  uint8_t record[RECORD_SIZE];
  size_t size;
  while ((size = fread(record, 1, sizeof(record), stdin)) != 0) {
    if (size != sizeof(record) || !replay(record)) {
      fputs("Invalid replay record\n", stderr);
      return EXIT_FAILURE;
    }
  }
  advance(now_us + (uint64_t)tail_ms * 1000U);
  if (!can_queue_empty(&can_queues[0]) || !can_queue_empty(&can_queues[1])) {
    fputs("Frames still queued at end of capture. Allow another main loop with --tail-ms 5.\n", stderr);
    return EXIT_FAILURE;
  }
  if (can_overflow_cnt || can_send_errs || can_rx_errs || can_tx_cnt != can_txd_cnt) {
    fputs("Gateway reported overflow, CAN errors or incomplete transmission\n", stderr);
    return EXIT_FAILURE;
  }
  return ferror(stdin) || fflush(stdout) != 0 ? EXIT_FAILURE : EXIT_SUCCESS;
}
