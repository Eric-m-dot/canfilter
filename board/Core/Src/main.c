/* USER CODE BEGIN Header */
/**
  ******************************************************************************
  * @file           : main.c
  * @brief          : Main program body
  ******************************************************************************
  * @attention
  *
  * <h2><center>&copy; Copyright (c) 2021 STMicroelectronics.
  * All rights reserved.</center></h2>
  *
  * This software component is licensed by ST under BSD 3-Clause license,
  * the "License"; You may not use this file except in compliance with the
  * License. You may obtain a copy of the License at:
  *                        opensource.org/licenses/BSD-3-Clause
  *
  ******************************************************************************
  */
/* USER CODE END Header */
/* Includes ------------------------------------------------------------------*/
#ifdef GATEWAY_HOST_TEST
#include "gateway_mock.h"
#else
#include "main.h"

#include "config.h"
#include "critical.h"
#include "libc.h"

#include "early_init.h"
#include "startup_clock.h"

#include "stm32f1xx_it.c.h"
#include "gitversion.h"
#endif
#include "control.h"
#include "acc_startup.h"
#include "can_queue.h"
#include "diagnostics.h"
#include "isotp.h"
#include "watchdog.h"
#include "operating_state.h"
#include "maintenance.h"

#ifdef CANFILTER_ACC_REFERENCE
#ifndef GATEWAY_HOST_TEST
#error "ACC reference requires the simulated CAN gateway"
#endif
#define F_ACC_SPEED_LOCKOUT   (1 << 2)
#define F_LOW_SPEED_LEAD      (1 << 3)

#define DEFAULT_FEATURES (F_ACC_SPEED_LOCKOUT | F_MIRROR_ACC_MSG | F_SET_DISTANCE_REQ)
#else
#define DEFAULT_FEATURES STOCK_PROFILE
#endif
static volatile Operation operation;
#ifndef CANFILTER_ACC_REFERENCE
static AccStartup acc_startup;
#endif
static Watchdog watchdog;
static volatile uint32_t timer_heartbeat, last_timer_ms, rx_done[2], tx_done[2];
static uint8_t boot_flags, boot_count;

// 10 msg
#define MAX_ACC_CONTROL_TIMEOUT CONTROL_ACC_TIMEOUT_MS
// 10 msg
#define MAX_AEB_CONTROL_TIMEOUT 500

// mute for 5 seconds after any aeb msg
#define MAX_AEB_TIMEOUT         5000

#define CRASH_STATE_RESET       0
#define CRASH_STATE_PENDING     1
#define CRASH_STATE_PASSTHRU    2

#define CAN_FILTER_SIZE         8

// input
#define CAN_FILTER_INPUT_MAGIC      0x2A0U  // 672
#define CAN_FILTER_ISOTP_RX         0x2A1U  // 673
#define CAN_FILTER_ACC_CONTROL      0x2A2U  // 674
#define CAN_FILTER_PRE_COLLISION_2  0x2A3U  // 675

// output
#define CAN_FILTER_STATE            0x2A8U  // 680
#define CAN_FILTER_ISOTP_TX         0x2A9U  // 681
#define CAN_FILTER_ACC_CONTROL_COPY 0x2AAU  // 682

#ifndef GATEWAY_HOST_TEST
void __initialize_hardware_early(void) {
  early_initialization();
}
#endif

/* Private includes ----------------------------------------------------------*/
/* USER CODE BEGIN Includes */

/* USER CODE END Includes */

/* Private typedef -----------------------------------------------------------*/
/* USER CODE BEGIN PTD */

/* USER CODE END PTD */

/* Private define ------------------------------------------------------------*/
/* USER CODE BEGIN PD */
/* USER CODE END PD */

/* Private macro -------------------------------------------------------------*/
/* USER CODE BEGIN PM */

/* USER CODE END PM */

// global CAN stats
uint32_t can_rx_errs = 0;
uint32_t can_send_errs = 0;

uint32_t can_rx_cnt = 0;
uint32_t can_tx_cnt = 0;
uint32_t can_txd_cnt = 0;
uint32_t can_err_cnt = 0;
uint32_t can_overflow_cnt = 0;

/* Private variables ---------------------------------------------------------*/
CAN_HandleTypeDef hcan1;
CAN_HandleTypeDef hcan2;
TIM_HandleTypeDef htim6;

IWDG_HandleTypeDef hiwdg;

uint32_t acc_control_timeout = MAX_ACC_CONTROL_TIMEOUT;
uint32_t pre_collision_timeout = MAX_AEB_CONTROL_TIMEOUT;
uint32_t pre_collision_2_timeout = MAX_AEB_CONTROL_TIMEOUT;

uint32_t aeb_timeout = MAX_AEB_TIMEOUT;

uint8_t status_tick_count = 0;
bool debug_ring_ready = false;

uint8_t crash_state;

static IsoTp diagnostic_link;

extern uint32_t reserved_sram[4];
extern int _app_start[];

/* USER CODE BEGIN PV */
// ********************* Critical section helpers *********************

// debug uart
#define DEBUG_FIFO_SIZE 0x400U

typedef struct ring_buffer {
  volatile uint16_t w_ptr_tx;
  volatile uint16_t r_ptr_tx;
  uint8_t *elems_tx;
  uint32_t tx_fifo_size;
} ring_buffer;

#define UART_BUFFER(x, size_tx) \
  uint8_t elems_tx_##x[size_tx]; \
  ring_buffer ring_buffer_##x = {  \
    .w_ptr_tx = 0, \
    .r_ptr_tx = 0, \
    .elems_tx = ((uint8_t *)&(elems_tx_##x)), \
    .tx_fifo_size = (size_tx), \
  };

// ***************************** Function prototypes *****************************
void reset_crash_state()
{
  reserved_sram[1] = 0xDEADBE00;
  crash_state = CRASH_STATE_RESET;
}

// ******************************** UART buffers ********************************
UART_BUFFER(debug, DEBUG_FIFO_SIZE)

void clear_ring_buffer(ring_buffer *q) {
  ENTER_CRITICAL();
  q->w_ptr_tx = 0;
  q->r_ptr_tx = 0;
  EXIT_CRITICAL();
}

static void dbg_putc(ring_buffer *q, char elem) {
  if (!debug_ring_ready)
  {
    return;
  }

  ENTER_CRITICAL();
  q->elems_tx[q->w_ptr_tx] = elem;
  q->w_ptr_tx = (q->w_ptr_tx + 1U) % q->tx_fifo_size;
  if (q->w_ptr_tx == q->r_ptr_tx) {
    q->r_ptr_tx = (q->r_ptr_tx + 1U) % q->tx_fifo_size;
  }
  EXIT_CRITICAL();
  return;
}

void dbg_putch(const char a) {
  // do not lock the cpu
  //while (!dbg_putc(&ring_buffer_debug, a));
  dbg_putc(&ring_buffer_debug, a);
}

void dbg_puts(const char *a) {
  for (const char *in = a; *in; in++) {
    if (*in == '\n') dbg_putch('\r');
    dbg_putch(*in);
  }
}

void putui(uint32_t i) {
  uint32_t i_copy = i;
  char str[11];
  uint8_t idx = 10;
  str[idx] = '\0';
  idx--;
  do {
    str[idx] = (i_copy % 10U) + 0x30U;
    idx--;
    i_copy /= 10;
  } while (i_copy != 0U);
  dbg_puts(&str[idx + 1U]);
}

void dbg_ts_puts(const char *a) {
  putui(HAL_GetTick());
  dbg_puts(a);
}

void puth(unsigned int i) {
  const char c[] = "0123456789abcdef";
  for (int pos = 28; pos != -4; pos -= 4) {
    dbg_putch(c[(i >> (unsigned int)(pos)) & 0xFU]);
  }
}

void puth2(unsigned int i) {
  const char c[] = "0123456789abcdef";
  for (int pos = 4; pos != -4; pos -= 4) {
    dbg_putch(c[(i >> (unsigned int)(pos)) & 0xFU]);
  }
}

void hexdump(const void *a, int l) {
  if (a != NULL) {
    for (int i=0; i < l; i++) {
      if ((i != 0) && ((i & 0xf) == 0)) dbg_puts("\n");
      puth2(((const unsigned char*)a)[i]);
      dbg_puts(" ");
    }
  }
  dbg_puts("\n");
}

static CanQueue can_queues[2];

static bool can_push(CanQueue *queue, const CANMessage *frame)
{
  ENTER_CRITICAL();
  bool accepted = can_queue_push(queue, frame);
  if (!accepted) ++can_overflow_cnt;
  EXIT_CRITICAL();
#ifdef DEBUG
  if (!accepted) dbg_puts("can_push failed!\n");
#endif
  return accepted;
}

CAN_HandleTypeDef *can_handles[] = {&hcan1, &hcan2};

#define CANHANDLE_FROM_CAN_NUM(num) (can_handles[num])
#define CAN_NUM_FROM_CANHANDLE(h) ((h) == &hcan1)? 0 : 1

/* USER CODE END PV */

/* Private function prototypes -----------------------------------------------*/
#ifndef GATEWAY_HOST_TEST
static void MX_GPIO_Init(void);
static void MX_CAN1_Init(void);
static void MX_CAN2_Init(void);
static void MX_TIM6_Init(void);
#ifndef DEBUG
static void MX_IWDG_Init(void);
#endif
#endif
/* USER CODE BEGIN PFP */

/* USER CODE END PFP */

/* Private user code ---------------------------------------------------------*/
/* USER CODE BEGIN 0 */
void process_can(uint8_t can_number, bool tx_complete)
{
  uint32_t TxMailbox;
  CANMessage to_send;
  CAN_TxHeaderTypeDef TxHeader;
  TxHeader.TransmitGlobalTime = DISABLE;

  CAN_HandleTypeDef *handle = CANHANDLE_FROM_CAN_NUM(can_number);

  ENTER_CRITICAL();
  if (tx_complete)
  {
    can_txd_cnt ++;
    tx_done[can_number]++;
  }

  while (HAL_CAN_GetTxMailboxesFreeLevel(handle))
  {
    if (!can_queue_pop(&can_queues[can_number], &to_send))
      break;

    TxHeader.IDE = to_send.extended ? CAN_ID_EXT : CAN_ID_STD;
    TxHeader.RTR = to_send.remote ? CAN_RTR_REMOTE : CAN_RTR_DATA;
    TxHeader.StdId = to_send.extended ? 0U : to_send.Id;
    TxHeader.ExtId = to_send.extended ? to_send.Id : 0U;
    TxHeader.DLC = to_send.Size;

    if (HAL_CAN_AddTxMessage(handle, &TxHeader, to_send.Data, &TxMailbox) != HAL_OK)
    {
      /* Transmission request Error */
      Error_Handler();
    }

    can_tx_cnt ++;
  }
  EXIT_CRITICAL();
}

#ifndef CANFILTER_ACC_REFERENCE
static bool automatic_profile(void)
{
  return operation.mode == STATE_NORMAL && operation.features == FILTER_PROFILE;
}

static void poll_acc_startup(uint32_t now, bool timer_tick)
{
  const AccSelection previous = acc_startup.selection;
  acc_startup_poll(&acc_startup, now, timer_tick);
  /* Test the old samples before a replacement can conceal an input gap. */
  if (acc_startup.selection == ACC_LISTENING && acc_startup.streak &&
      !control_filter_ready(now)) acc_startup_interrupt(&acc_startup);
  if (previous == ACC_FILTER && acc_startup.selection != ACC_FILTER) {
    control_expire_commands();
    acc_control_timeout = MAX_ACC_CONTROL_TIMEOUT;
  }
}
#endif

static DiagnosticSnapshot diagnostic_snapshot(void)
{
  DiagnosticSnapshot snapshot = {
    .operation = operation, .revision = gitversion,
    .boot_flags = boot_flags, .boot_count = boot_count, .blocked = watchdog.blocked,
    .crash_state = operation.mode == STATE_NORMAL ? crash_state : CRASH_STATE_PASSTHRU,
    .can1 = (uint8_t)HAL_CAN_GetState(&hcan1), .can2 = (uint8_t)HAL_CAN_GetState(&hcan2),
    .uptime_ms = HAL_GetTick(), .acc = acc_control_timeout, .aeb = aeb_timeout,
    .pcs = pre_collision_timeout, .pcs2 = pre_collision_2_timeout,
    .rx_errors = can_rx_errs, .send_errors = can_send_errs, .received = can_rx_cnt,
    .transmitted = can_tx_cnt, .completed = can_txd_cnt, .errors = can_err_cnt,
    .overflows = can_overflow_cnt,
  };
#ifndef CANFILTER_ACC_REFERENCE
  if (automatic_profile()) {
    snapshot.acc_selection = (uint8_t)acc_startup.selection;
    snapshot.late_direct = acc_startup.late_direct;
  }
#endif
  return snapshot;
}

static size_t read_log(uint8_t *out, size_t capacity)
{
  ring_buffer *q = &ring_buffer_debug;
  size_t length = 0;
  ENTER_CRITICAL();
  while (q->w_ptr_tx != q->r_ptr_tx && length < capacity) {
    out[length++] = q->elems_tx[q->r_ptr_tx];
    q->r_ptr_tx = (q->r_ptr_tx + 1U) % q->tx_fifo_size;
  }
  EXIT_CRITICAL();
  return length;
}

static const uint8_t *application_signature(void)
{
  /* The signed image ends at a linker-defined address. Only use the length
     word if it points precisely to its fixed-size signature trailer. */
#ifdef GATEWAY_HOST_TEST
  size_t bytes = sizeof(_app_start);
#else
  extern const uint8_t _image_end;
  size_t bytes = (uintptr_t)&_image_end - (uintptr_t)_app_start;
#endif
  if (bytes < DIAGNOSTIC_SIGNATURE_BYTES + 16U ||
      (uint32_t)_app_start[0] != bytes - DIAGNOSTIC_SIGNATURE_BYTES) return NULL;
  return (const uint8_t *)_app_start + bytes - DIAGNOSTIC_SIGNATURE_BYTES;
}

static size_t isotp_on_message(const uint8_t *request, size_t length,
                               uint8_t *response, size_t capacity)
{
  if (!length) return 0;
  DiagnosticSnapshot snapshot = diagnostic_snapshot();
  const uint8_t *signature = request[0] == 1U ? application_signature() : NULL;
  return diagnostic_reply(&snapshot, request[0], read_log, signature, response, capacity);
}

static bool send_diagnostic(const uint8_t data[8])
{
  CANMessage tx = {.Id = CAN_FILTER_ISOTP_TX, .Size = 8};
  memcpy(tx.Data, data, sizeof(tx.Data));
  if (can_push(&can_queues[0], &tx)) return true;
  ++can_send_errs;
  return false;
}

void HAL_TIM_PeriodElapsedCallback(TIM_HandleTypeDef *htim)
{
  (void)htim;
  ENTER_CRITICAL();

  timer_heartbeat++;
  last_timer_ms = HAL_GetTick();
  if (last_timer_ms >= BENCH_END_MS)
  {
    operation.traffic_seen = true;  // Keep bench window closed across tick wrap.
  }

  // TIM6 runs at 100 Hz (10 ms).
#ifndef CANFILTER_ACC_REFERENCE
  poll_acc_startup(last_timer_ms, true);
#endif
  if (acc_control_timeout < MAX_ACC_CONTROL_TIMEOUT)
  {
    acc_control_timeout += 10U;
#ifndef CANFILTER_ACC_REFERENCE
    if (!control_filter_stream_fresh(last_timer_ms)) acc_control_timeout = MAX_ACC_CONTROL_TIMEOUT;
#endif
    if (acc_control_timeout >= MAX_ACC_CONTROL_TIMEOUT) control_expire_commands();
  }

  if (pre_collision_timeout < MAX_AEB_CONTROL_TIMEOUT)
  {
    pre_collision_timeout += 10U;
  }

  if (pre_collision_2_timeout < MAX_AEB_CONTROL_TIMEOUT)
  {
    pre_collision_2_timeout += 10U;
  }

  if (aeb_timeout < MAX_AEB_TIMEOUT)
  {
    aeb_timeout += 10U;
  }

  isotp_poll(&diagnostic_link, HAL_GetTick(), send_diagnostic);

  if (operation.mode == STATE_NORMAL && can_rx_cnt != 0U && operation.result != SAVE_PENDING) {
    if (status_tick_count < 20U) ++status_tick_count;
    if (status_tick_count == 20U && can_queue_available(&can_queues[0]) > 1U) {
      status_tick_count = 0;
      DiagnosticSnapshot snapshot = diagnostic_snapshot();
      CANMessage status = {.Id = CAN_FILTER_STATE, .Size = CAN_FILTER_SIZE};
      diagnostic_status(&snapshot, status.Data, MAX_AEB_TIMEOUT, MAX_AEB_CONTROL_TIMEOUT);
      if (!can_push(&can_queues[0], &status)) ++can_send_errs;
      process_can(0, false);
    }
  }

  EXIT_CRITICAL();
}

void HAL_CAN_TxMailbox0CompleteCallback(CAN_HandleTypeDef *hcan)
{
  process_can(CAN_NUM_FROM_CANHANDLE(hcan), true);
}

void HAL_CAN_TxMailbox1CompleteCallback(CAN_HandleTypeDef *hcan)
{
  process_can(CAN_NUM_FROM_CANHANDLE(hcan), true);
}

void HAL_CAN_TxMailbox2CompleteCallback(CAN_HandleTypeDef *hcan)
{
  process_can(CAN_NUM_FROM_CANHANDLE(hcan), true);
}

void HAL_CAN_TxMailbox0AbortCallback(CAN_HandleTypeDef *hcan)
{
  process_can(CAN_NUM_FROM_CANHANDLE(hcan), false);
}

void HAL_CAN_TxMailbox1AbortCallback(CAN_HandleTypeDef *hcan)
{
  process_can(CAN_NUM_FROM_CANHANDLE(hcan), false);
}

void HAL_CAN_TxMailbox2AbortCallback(CAN_HandleTypeDef *hcan)
{
  process_can(CAN_NUM_FROM_CANHANDLE(hcan), false);
}

void HAL_CAN_SleepCallback(CAN_HandleTypeDef *hcan)
{
  (void)hcan;
}

void HAL_CAN_WakeUpFromRxMsgCallback(CAN_HandleTypeDef *hcan)
{
  (void)hcan;
}

void HAL_CAN_ErrorCallback(CAN_HandleTypeDef *hcan)
{
  ENTER_CRITICAL();
  can_err_cnt ++;
  HAL_CAN_ResetError(hcan);
  EXIT_CRITICAL();
}

/* Sample atomically after servicing both queues. */
static WatchdogSample sample_health(void)
{
  WatchdogSample sample = {
    .now = HAL_GetTick(), .heartbeat = timer_heartbeat, .last_timer_ms = last_timer_ms,
    .can_ready = true,
    .flash_busy = (FLASH->SR & FLASH_SR_BSY) != 0U
  };
  for (unsigned bus = 0; bus < 2; ++bus) {
    CAN_HandleTypeDef *can = can_handles[bus];
    if (HAL_CAN_GetState(can) != HAL_CAN_STATE_LISTENING ||
        (can->Instance->ESR & CAN_ESR_BOFF) != 0U) {
      sample.can_ready = false;
    }
    sample.io[bus].completed = rx_done[bus];
    sample.io[bus].pending = HAL_CAN_GetRxFifoFillLevel(can, CAN_RX_FIFO0) ||
                             HAL_CAN_GetRxFifoFillLevel(can, CAN_RX_FIFO1);
    sample.io[bus + 2U].completed = tx_done[bus];
    sample.io[bus + 2U].pending = !can_queue_empty(&can_queues[bus]) ||
                                HAL_CAN_GetTxMailboxesFreeLevel(can) != 3U;
  }
  return sample;
}

static bool gateway_idle(const WatchdogSample *sample)
{
  return sample->can_ready && !sample->flash_busy &&
         !sample->io[0].pending && !sample->io[1].pending &&
         !sample->io[2].pending && !sample->io[3].pending &&
         !isotp_busy(&diagnostic_link) && can_err_cnt == 0 && can_rx_errs == 0;
}

bool configuration_write_permitted(void)
{
  ENTER_CRITICAL();
  WatchdogSample sample = sample_health();
  bool allowed = operation.mode == STATE_MAINTENANCE && bench_window(&operation, sample.now) &&
                 gateway_idle(&sample) && sample.now - watchdog.last_feed <= FLASH_START_BUDGET_MS;
#ifndef GATEWAY_HOST_TEST
  allowed = allowed && LL_RCC_HSI_IsReady();
#endif
  EXIT_CRITICAL();
  return allowed;
}

static void service_gateway(void)
{
  ENTER_CRITICAL();
  WatchdogSample sample = sample_health();
  bool healthy = watchdog_service_due(&watchdog, &sample);
  if (healthy) {
#ifndef DEBUG
    if (HAL_IWDG_Refresh(&hiwdg) != HAL_OK) Error_Handler();
#endif
    if (crash_state == CRASH_STATE_PENDING && sample.now >= 120000U &&
        (operation.mode == STATE_NORMAL || operation.mode == STATE_PASSTHROUGH)) {
      reset_crash_state();
    }
  }
  /* Each flash step needs a fresh healthy checkpoint, including after erase. */
  bool save = (healthy || watchdog.blocked) &&
              maintenance_begin(&operation, sample.now, healthy, gateway_idle(&sample));
  EXIT_CRITICAL();

  if (save) {
    ConfigResult result = configuration_save(operation.requested);
    ENTER_CRITICAL();
    maintenance_finish(&operation, result);
    control_reset();
    acc_control_timeout = MAX_ACC_CONTROL_TIMEOUT;
    EXIT_CRITICAL();
  }
}

/* A mirror is never a free-running beacon. It comes only from a verified
 * radar message. Primary traffic gets the first and the last mailbox. */
static void try_mirror_radar_acc(const uint8_t data[8])
{
  CanQueue *out = &can_queues[0];
  if (!can_queue_empty(out) || HAL_CAN_GetTxMailboxesFreeLevel(&hcan1) <= 1U) return;
  CANMessage copy = {.Id = CAN_FILTER_ACC_CONTROL_COPY, .Size = 8};
  memcpy(copy.Data, data, 7);
  copy.Data[7] = toyota_checksum(copy.Id, copy.Data, 8);
  if (can_push(out, &copy)) process_can(0, false);
  else ++can_send_errs;
}

void can_rx(uint8_t can_number, uint32_t fifo)
{
  CAN_HandleTypeDef* handle = CANHANDLE_FROM_CAN_NUM(can_number);
  CAN_RxHeaderTypeDef   RxHeader = {0};
  uint8_t               RxData[8];
  uint8_t fwd_can = (can_number == 0) ? 1 : 0;
  uint32_t free_level;

  while (true)
  {
    ENTER_CRITICAL();
    free_level = HAL_CAN_GetRxFifoFillLevel(handle, fifo);
    if (free_level > 0)
    {
      /* Get RX message */
      if (HAL_CAN_GetRxMessage(handle, fifo, &RxHeader, RxData) != HAL_OK)
      {
        /* Reception Error */
        can_rx_errs ++;
        Error_Handler();
      }

      can_rx_cnt ++;
      rx_done[can_number]++;
    }
    EXIT_CRITICAL();

    if (free_level <= 0)
    {
      // process_can
      break;
    }

    CANMessage to_fwd = {0};
    const bool standard_data = RxHeader.IDE == CAN_ID_STD && RxHeader.RTR == CAN_RTR_DATA;
    const bool radar_acc = standard_data && can_number == 1U && RxHeader.StdId == 0x343U;
#ifdef CANFILTER_ACC_REFERENCE
    const bool filtering = operation.mode == STATE_NORMAL;
#else
    /* Check inter-frame spacing and controller loss before processing this
     * observation, even if the 10 ms timer callback has been delayed. */
    const uint32_t received_ms = HAL_GetTick();
    poll_acc_startup(received_ms, false);
    const bool automatic = automatic_profile();
    const bool filtering = automatic && (acc_startup.selection == ACC_LISTENING ||
                                          acc_startup.selection == ACC_FILTER);
    if (automatic && standard_data && RxHeader.StdId == 0x343U && RxHeader.DLC != 8U)
      acc_startup_interrupt(&acc_startup);
#endif
    if (filtering && standard_data && can_number == 0U &&
        (RxHeader.StdId == 0x1D3U || RxHeader.StdId == 0xB4U ||
         RxHeader.StdId == 0x1D2U || RxHeader.StdId == 0x245U)) {
      // Reject a bad input for freshness even when it cannot be forwarded.
      const uint32_t now = HAL_GetTick();
      control_observe_vehicle(RxHeader.StdId, RxData, RxHeader.DLC, now);
#ifndef CANFILTER_ACC_REFERENCE
      if (acc_startup.selection == ACC_LISTENING && !control_filter_ready(now))
        acc_startup_interrupt(&acc_startup);
      if (acc_control_timeout < MAX_ACC_CONTROL_TIMEOUT && !control_filter_stream_fresh(now)) {
        acc_control_timeout = MAX_ACC_CONTROL_TIMEOUT;
      }
#endif
    }
    // Keep the hold across mode changes. The idle check tests the expected
    // length before touching the payload, including a DLC above eight.
    if (standard_data && can_number == 1 && (RxHeader.StdId == 0x344 || RxHeader.StdId == 0x283) &&
        !control_pre_collision_idle(RxHeader.StdId, RxData, RxHeader.DLC, HAL_GetTick())) {
#ifndef CANFILTER_ACC_REFERENCE
      acc_startup_interrupt(&acc_startup);
#endif
      aeb_timeout = 0;
      acc_control_timeout = MAX_ACC_CONTROL_TIMEOUT;
    }
    if (RxHeader.DLC > sizeof(RxData)) {
      if (filtering && radar_acc) {
        control_expire_commands();
        acc_control_timeout = MAX_ACC_CONTROL_TIMEOUT;
      }
      operation.traffic_seen = true;
      ++can_rx_errs;
      continue;
    }
    const bool diagnostic = standard_data && can_number == 0 &&
        RxHeader.StdId == CAN_FILTER_ISOTP_RX && RxHeader.DLC == 8U;
    if (standard_data && can_number == 0 && RxHeader.StdId == CAN_FILTER_INPUT_MAGIC &&
        RxHeader.DLC == CAN_FILTER_SIZE)
    {
      if (operation.mode == STATE_MAINTENANCE) continue;
      // magic
      if (memcmp(RxData, "\xce\xfa\xad\xde", 4) == 0)
      {
        // bootloader
        if (memcmp(RxData + 4, "\x1e\x0b\xb0\x02", 4) == 0)
        {
          reset_crash_state();
          enter_bootloader_mode = ENTER_BOOTLOADER_MAGIC;
          NVIC_SystemReset();
        }
        // softloader
        else if (memcmp(RxData + 4, "\x1e\x0b\xb0\x0a", 4) == 0)
        {
          reset_crash_state();
          enter_bootloader_mode = ENTER_SOFTLOADER_MAGIC;
          NVIC_SystemReset();
        }
        // reset
        else if (memcmp(RxData + 4, "\x1e\x0b\xb0\x01", 4) == 0)
        {
          reset_crash_state();
          NVIC_SystemReset();
        }
        // feature
        else if (RxData[4] == 0x1F)
        {
          const uint16_t prior = operation.features;
          operation_request(&operation, (uint16_t)((RxData[6] << 8) | RxData[7]),
                            RxData[5], HAL_GetTick());
          if (operation.features != prior) {
            control_reset();
            acc_control_timeout = MAX_ACC_CONTROL_TIMEOUT;
          }
        }
      }
      continue;
    }

    // Explicit diagnostics remain available in fault or passthrough.
    if (diagnostic) {
      isotp_input(&diagnostic_link, RxData, HAL_GetTick(), isotp_on_message, send_diagnostic);
      continue;
    }

    operation.traffic_seen = true;
    const bool valid_radar_acc = radar_acc && RxHeader.DLC == 8U &&
                                 RxData[7] == toyota_checksum(0x343U, RxData, 8U);
    bool mirror = false;
    if (standard_data && operation.mode == STATE_NORMAL)
    {
      if (can_number == 0)
      {
        if (RxHeader.StdId == CAN_FILTER_ACC_CONTROL)
        {
          // The translated protocol uses its own identifier for the input
          // checksum. Never turn an invalid request into a valid 0x343.
          if (RxHeader.DLC != 8U || RxData[7] != toyota_checksum(CAN_FILTER_ACC_CONTROL, RxData, 8U)) {
            ++can_rx_errs;
            continue;
          }
          // This address stays reserved even when translation is unavailable.
#ifdef CANFILTER_ACC_REFERENCE
          if (aeb_timeout >= MAX_AEB_TIMEOUT)
          {
            const control_queue_result result = control_queue_acc(RxData, HAL_GetTick());
            if (result == CONTROL_CANCEL_REJECTED) {
              acc_control_timeout = MAX_ACC_CONTROL_TIMEOUT;
              ++can_send_errs;
            } else if (result != CONTROL_REJECTED)
            {
              acc_control_timeout = 0;
              if (result == CONTROL_EVICTED_OLDEST)
                ++can_overflow_cnt;
            }
          }
#endif
          continue;
        }
        else if (RxHeader.StdId == 0x343 && RxHeader.DLC == 8)
        {
          // Already present on the vehicle bus. In stock mode it never
          // grants control or suppresses the next factory ACC frame.
#ifdef CANFILTER_ACC_REFERENCE
          if (filtering && aeb_timeout >= MAX_AEB_TIMEOUT && RxData[7] == toyota_checksum(0x343, RxData, 8))
          {
            const uint32_t now = HAL_GetTick();
            const control_direct_result result = control_observe_direct(RxData, now);
            if (result == CONTROL_DIRECT_CANCELLED) acc_control_timeout = MAX_ACC_CONTROL_TIMEOUT;
            else if (result == CONTROL_DIRECT_ACTIVE) acc_control_timeout = 0;
          }
#else
          if (automatic) {
            const bool valid = RxData[7] == toyota_checksum(0x343U, RxData, 8U);
            if (!valid || control_cancel_requested(RxData)) {
              acc_startup_interrupt(&acc_startup);
            } else {
              const bool ready = aeb_timeout >= MAX_AEB_TIMEOUT && control_filter_ready(received_ms);
              acc_startup_command(&acc_startup, received_ms, ready);
            }
            if (valid && acc_startup.selection == ACC_FILTER && aeb_timeout >= MAX_AEB_TIMEOUT) {
              const filter_observation stream = control_filter_observe_direct(RxData, received_ms);
              if (stream == FILTER_REFRESH) acc_control_timeout = 0;
              else if (stream == FILTER_IDLE) acc_control_timeout = MAX_ACC_CONTROL_TIMEOUT;
              // FILTER_CONTINUE preserves both deadlines on a direct cancel.
            }
          }
#endif
          continue;
        }
        // Keep telemetry for these inputs, but never substitute them for factory PCS.
        else if ((RxHeader.StdId == CAN_FILTER_PRE_COLLISION_2 || RxHeader.StdId == 0x344) &&
                 RxHeader.DLC == 8)
        {
          pre_collision_2_timeout = 0;
          continue;
        }
        else if (RxHeader.StdId == 0x283 && RxHeader.DLC == 7)
        {
          pre_collision_timeout = 0;
          continue;
        }
      }
#ifndef CANFILTER_ACC_REFERENCE
      else if (filtering && radar_acc)
      {
        mirror = valid_radar_acc;
        if (!valid_radar_acc || control_radar_priority(RxData))
          acc_startup_interrupt(&acc_startup);
        if (acc_startup.selection == ACC_FILTER && valid_radar_acc &&
            aeb_timeout >= MAX_AEB_TIMEOUT && control_radar_duplicate(RxData, received_ms)) {
          // The direct command already occupied CAN1. Preserve the valid
          // radar copy for identification without duplicating the command.
          process_can(0, false);
          try_mirror_radar_acc(RxData);
          continue;
        }
        control_expire_commands();
        acc_control_timeout = MAX_ACC_CONTROL_TIMEOUT;
      }
#else
      else
      // can 1
      {
        const uint16_t features = operation.features;
        const uint32_t now = HAL_GetTick();
        if (RxHeader.StdId == 0x343)
        {
          // Never turn a damaged radar frame into a valid rewritten request.
          if (!valid_radar_acc)
          {
            control_expire_commands();
            acc_control_timeout = MAX_ACC_CONTROL_TIMEOUT;
          }
          else
          {
            // The optional mirror must not take the last free mailbox.
            process_can(fwd_can, false);
            CanQueue *out = &can_queues[fwd_can];
            if (features & F_MIRROR_ACC_MSG) try_mirror_radar_acc(RxData);
            const control_options options = {
              .speed_lockout = (features & F_ACC_SPEED_LOCKOUT) != 0,
              .fake_lead = (features & F_LOW_SPEED_LEAD) != 0,
              .copy_distance = (features & F_SET_DISTANCE_REQ) || !(features & F_MIRROR_ACC_MSG)
            };
            // Never leave a rewritten command waiting in the software TX FIFO.
            uint8_t candidate[8];
            memcpy(candidate, RxData, sizeof(candidate));
            const control_action action = control_handle_acc(candidate, now,
                                                             aeb_timeout < MAX_AEB_TIMEOUT, &options);
            if (action == CONTROL_FORWARD_CANCEL)
              acc_control_timeout = MAX_ACC_CONTROL_TIMEOUT;
            if (action == CONTROL_DIRECT_ALREADY_SENT)
              continue;
            const bool translate_cancel = action == CONTROL_TRANSLATE_CANCEL;
            if ((action == CONTROL_UPDATE_CHECKSUM || translate_cancel) && can_queue_empty(out) &&
                HAL_CAN_GetTxMailboxesFreeLevel(can_handles[fwd_can]) > 0U)
            {
              to_fwd.Id = RxHeader.StdId;
              to_fwd.Size = 8;
              memcpy(to_fwd.Data, candidate, 7);
              to_fwd.Data[7] = toyota_checksum(0x343, candidate, 8);
              if (can_push(out, &to_fwd)) {
                process_can(fwd_can, false);
                if (translate_cancel) {
                  control_expire_commands();
                  acc_control_timeout = MAX_ACC_CONTROL_TIMEOUT;
                }
                continue;
              }
            }
            // Send the original on congestion. Count each missed cancellation
            // opportunity, and retry only on a fresh eligible radar frame.
            if (translate_cancel) ++can_send_errs;
          }
        }

        // 0x33e, 5Hz, 7fff00c0000000 on CH-R at boot

        // 0x365 DSU_CRUISE, 5Hz, LEAD_DISTANCE: RxData[4]

        // 0x366, 5Hz
        // BO_ 870 DS11D71: 7 DS1
        //  SG_ XREQALM : 7|1@0+ (1,0) [0|0] "" Vector__XXX
        //  SG_ XREQABK : 6|1@0+ (1,0) [0|0] "" Vector__XXX
        //  SG_ TGT_DIST : 5|14@0+ (0.01,0) [0|0] "m" Vector__XXX
        //  SG_ XREQPBA : 23|1@0+ (1,0) [0|0] "" Vector__XXX
        //  SG_ XREQFPB : 22|1@0+ (1,0) [0|0] "" Vector__XXX
        //  SG_ XREQPB : 21|1@0+ (1,0) [0|0] "" Vector__XXX
        //  SG_ XREQEXT : 20|1@0+ (1,0) [0|0] "" Vector__XXX
        //  SG_ XREQPSB : 19|1@0+ (1,0) [0|0] "" Vector__XXX
        //  SG_ TGT_VGAP : 18|11@0+ (0.025,-51.175) [0|0] "m/s" Vector__XXX
        //  SG_ PCSDISP : 39|4@0+ (1,0) [0|0] "" Vector__XXX
        //  SG_ XPCSRDY : 35|1@0+ (1,0) [0|0] "" Vector__XXX
        //  SG_ TGT_NUMB : 34|3@0+ (1,1) [0|0] "" Vector__XXX
        //  SG_ TGT_POSX : 47|8@0- (0.04,0) [0|0] "m" Vector__XXX

        // 0x411 ACC_HUD, 1Hz, FCW: RxData[0] & 0x10
        // BO_ 1041 DS12F02: 8 DS1
        //  SG_ PCSINDI : 7|2@0+ (1,0) [0|0] "" FCM
        //  SG_ PCSWM : 5|2@0+ (1,0) [0|0] "" FCM
        //  SG_ PCSFCT : 3|1@0+ (1,0) [0|0] "" FCM
        //  SG_ PCSTUCT : 2|1@0+ (1,0) [0|0] "" FCM
        //  SG_ DS1LCCK : 1|2@0+ (1,0) [0|0] "" FCM
        //  SG_ PBTUCT : 14|1@0+ (1,0) [0|0] "" FCM
        //  SG_ PCSEXIST : 13|1@0+ (1,0) [0|0] "" Vector__XXX
        //  SG_ PCSWDUCT : 11|1@0+ (1,0) [0|0] "" Vector__XXX
        //  SG_ PCSWD : 9|2@0+ (1,0) [0|0] "" Vector__XXX
        //  SG_ PCSDW : 39|3@0+ (1,0) [0|0] "" Vector__XXX
        //  SG_ PCSDSRF : 36|1@0+ (1,0) [0|0] "" Vector__XXX
        //  SG_ PCSTEMP : 35|1@0+ (1,0) [0|0] "" Vector__XXX
        //  SG_ PCSDUST : 34|1@0+ (1,0) [0|0] "" Vector__XXX
        //  SG_ PCSLCCK : 33|2@0+ (1,0) [0|0] "" Vector__XXX
        //  SG_ PCSPEDW : 47|3@0+ (1,0) [0|0] "" Vector__XXX
        //  SG_ PCSPVSN : 44|2@0+ (1,0) [0|0] "" Vector__XXX
        //  SG_ PCTEMP2 : 42|1@0+ (1,0) [0|0] "" Vector__XXX
        //  SG_ PCSDUST2 : 41|1@0+ (1,0) [0|0] "" Vector__XXX
        //  SG_ PCSOFFS : 40|1@0+ (1,0) [0|0] "" Vector__XXX
        //  SG_ PCSWDS : 55|2@0+ (1,0) [0|0] "" Vector__XXX
        //  SG_ FRDADJ : 53|3@0+ (1,0) [0|0] "" Vector__XXX

        // 0x4ff, 0.77Hz, 0:4ff 3f00000000000000
        // always 3f00000000000000, even on CH-R
        // BO_ 1279 FRD1N01: 8 FRD
        //  SG_ FRDNID : 7|8@0+ (1,0) [0|0] "" CGW
        //  SG_ FRDSNG : 15|1@0+ (1,0) [0|0] "" CGW
        //  SG_ FRDSPF : 23|16@0+ (1,0) [0|0] "" CGW
        //  SG_ FRDREV : 39|32@0+ (1,0) [0|0] "" CGW

      } // can 1
#endif

    }

    to_fwd.Size = (uint8_t)RxHeader.DLC;
    to_fwd.extended = RxHeader.IDE == CAN_ID_EXT;
    to_fwd.remote = RxHeader.RTR == CAN_RTR_REMOTE;
    to_fwd.Id = to_fwd.extended ? RxHeader.ExtId : RxHeader.StdId;
    if (!to_fwd.remote) memcpy(to_fwd.Data, RxData, to_fwd.Size);
    if (!can_push(&can_queues[fwd_can], &to_fwd)) {
      ++can_send_errs;
    } else if (mirror) {
      process_can(fwd_can, false);
      try_mirror_radar_acc(RxData);
    }
  } // while (true)

  process_can(fwd_can, false);
}

void HAL_CAN_RxFifo0MsgPendingCallback(CAN_HandleTypeDef *CanHandle)
{
  can_rx(CAN_NUM_FROM_CANHANDLE(CanHandle), CAN_RX_FIFO0);
}

void HAL_CAN_RxFifo1MsgPendingCallback(CAN_HandleTypeDef *CanHandle)
{
  can_rx(CAN_NUM_FROM_CANHANDLE(CanHandle), CAN_RX_FIFO1);
}

/* USER CODE END 0 */

/**
  * @brief  The application entry point.
  * @retval int
  */
#ifndef GATEWAY_HOST_TEST
int main(void)
{
  /* USER CODE BEGIN 1 */
  /* Application state after the bootstub handoff. */
  can_rx_errs = 0;
  can_send_errs = 0;
  can_rx_cnt = 0;
  can_tx_cnt = 0;
  can_txd_cnt = 0;
  can_err_cnt = 0;
  can_overflow_cnt = 0;

  control_reset();

  acc_control_timeout = MAX_ACC_CONTROL_TIMEOUT;
  pre_collision_timeout = MAX_AEB_CONTROL_TIMEOUT;
  pre_collision_2_timeout = MAX_AEB_CONTROL_TIMEOUT;

  aeb_timeout = MAX_AEB_TIMEOUT;

  status_tick_count = 0;

  debug_ring_ready = false;

  isotp_reset(&diagnostic_link);

  boot_flags = reset_flags(RCC->CSR);
  __HAL_RCC_CLEAR_RESET_FLAGS();
  boot_count = (uint8_t)reserved_sram[1];
  uint16_t initial = DEFAULT_FEATURES;
  ConfigResult loaded = configuration_load(&initial);
  operation_start(&operation, initial, loaded, boot_count);
  acc_startup_init(&acc_startup, boot_flags, boot_count);
  crash_state = operation.mode == STATE_FAULT ? CRASH_STATE_PASSTHRU : CRASH_STATE_PENDING;

  /* USER CODE END 1 */

  /* MCU Configuration--------------------------------------------------------*/

  /* Reset of all peripherals, Initializes the Flash interface and the Systick. */
  if (HAL_DeInit() != HAL_OK || !startup_clock()) Error_Handler();

  /* SysTick is live for HAL timeouts. Start the release watchdog before
     waiting for either CAN controller to acknowledge initialization. */
#ifndef DEBUG
  MX_IWDG_Init();
#endif
  MX_GPIO_Init();
  MX_CAN1_Init();
  MX_CAN2_Init();
  MX_TIM6_Init();

  /* USER CODE BEGIN 2 */

  /* Configure the CAN Filter */
  CAN_FilterTypeDef sFilterConfig1;
  sFilterConfig1.FilterBank = 0;
  sFilterConfig1.FilterMode = CAN_FILTERMODE_IDMASK;
  sFilterConfig1.FilterScale = CAN_FILTERSCALE_32BIT;
  sFilterConfig1.FilterIdHigh = 0x0000;
  sFilterConfig1.FilterIdLow = 0x0000;
  sFilterConfig1.FilterMaskIdHigh = 0x0000;
  sFilterConfig1.FilterMaskIdLow = 0x0000;
  sFilterConfig1.FilterFIFOAssignment = CAN_RX_FIFO0;
  sFilterConfig1.FilterActivation = ENABLE;
  sFilterConfig1.SlaveStartFilterBank = 14;

  if (HAL_CAN_ConfigFilter(&hcan1, &sFilterConfig1) != HAL_OK)
  {
    /* Filter configuration Error */
    Error_Handler();
  }

  /* Start the CAN peripheral */
  if (HAL_CAN_Start(&hcan1) != HAL_OK)
  {
    /* Start Error */
    Error_Handler();
  }

  clear_ring_buffer(&ring_buffer_debug);
  debug_ring_ready = true;

  dbg_puts("can filter starts!\n");

  /* Configure the CAN Filter */
  CAN_FilterTypeDef sFilterConfig2;
  sFilterConfig2.FilterBank = 14;
  sFilterConfig2.FilterMode = CAN_FILTERMODE_IDMASK;
  sFilterConfig2.FilterScale = CAN_FILTERSCALE_32BIT;
  sFilterConfig2.FilterIdHigh = 0x0000;
  sFilterConfig2.FilterIdLow = 0x0000;
  sFilterConfig2.FilterMaskIdHigh = 0x0000;
  sFilterConfig2.FilterMaskIdLow = 0x0000;
  sFilterConfig2.FilterFIFOAssignment = CAN_RX_FIFO1;
  sFilterConfig2.FilterActivation = ENABLE;
  sFilterConfig2.SlaveStartFilterBank = 14;

  if (HAL_CAN_ConfigFilter(&hcan2, &sFilterConfig2) != HAL_OK)
  {
    /* Filter configuration Error */
    Error_Handler();
  }

  /* Start the CAN peripheral */
  if (HAL_CAN_Start(&hcan2) != HAL_OK)
  {
    /* Start Error */
    Error_Handler();
  }

  /* All HAL waits above need SysTick. Defer gateway callbacks until both
     controllers, the timer and the watchdog accounting are ready. */
  disable_interrupts();
  const uint32_t notifications = CAN_IT_RX_FIFO0_MSG_PENDING | CAN_IT_RX_FIFO1_MSG_PENDING |
      CAN_IT_TX_MAILBOX_EMPTY | CAN_IT_ERROR | CAN_IT_LAST_ERROR_CODE |
      CAN_IT_RX_FIFO0_OVERRUN | CAN_IT_RX_FIFO1_OVERRUN |
      CAN_IT_BUSOFF | CAN_IT_ERROR_PASSIVE | CAN_IT_ERROR_WARNING;
  if (HAL_CAN_ActivateNotification(&hcan1, notifications) != HAL_OK ||
      HAL_CAN_ActivateNotification(&hcan2, notifications) != HAL_OK)
  {
    Error_Handler();
  }

  /* USER CODE END 2 */
  /* TIM base initialization forces an update to load the prescaler. That
   * event predates the first 10 ms interval and must not count as a tick. */
  __HAL_TIM_CLEAR_FLAG(&htim6, TIM_FLAG_UPDATE);
  if (HAL_TIM_Base_Start_IT(&htim6) != HAL_OK)
  {
    /* Notification Error */
    Error_Handler();
  }

  last_timer_ms = HAL_GetTick();
  watchdog_start(&watchdog, last_timer_ms);
  enable_interrupts();

  /* Infinite loop */
  /* USER CODE BEGIN WHILE */
  while (true)
  {
    /* USER CODE END WHILE */

    process_can(0, false);
    process_can(1, false);
    service_gateway();
    HAL_Delay(operation.mode == STATE_MAINTENANCE ? 1U : MAIN_LOOP_DELAY_MS);
    /* USER CODE BEGIN 3 */
  }
  /* USER CODE END 3 */
}

/**
  * @brief CAN1 Initialization Function
  * @param None
  * @retval None
  */
static void MX_CAN1_Init(void)
{

  /* USER CODE BEGIN CAN1_Init 0 */

  /* USER CODE END CAN1_Init 0 */

  /* USER CODE BEGIN CAN1_Init 1 */

  /* USER CODE END CAN1_Init 1 */
  hcan1.Instance = CAN1;
  hcan1.Init.Mode = CAN_MODE_NORMAL;
  hcan1.Init.SyncJumpWidth = CAN_SJW_1TQ;
  hcan1.Init.TimeTriggeredMode = ENABLE;
  hcan1.Init.AutoBusOff = ENABLE;
  hcan1.Init.AutoWakeUp = DISABLE;
  hcan1.Init.AutoRetransmission = ENABLE;
  hcan1.Init.ReceiveFifoLocked = DISABLE;
  /* Request order prevents a refilled low mailbox overtaking an older frame. */
  hcan1.Init.TransmitFifoPriority = ENABLE;

#if 0
  hcan1.Init.Prescaler = 4;
  hcan1.Init.TimeSeg1 = CAN_BS1_15TQ;
  hcan1.Init.TimeSeg2 = CAN_BS2_2TQ;
#else
  hcan1.Init.Prescaler = 9;
  hcan1.Init.TimeSeg1 = CAN_BS1_6TQ;
  hcan1.Init.TimeSeg2 = CAN_BS2_1TQ;
#endif

  if (HAL_CAN_Init(&hcan1) != HAL_OK)
  {
    Error_Handler();
  }
  /* USER CODE BEGIN CAN1_Init 2 */

  /* USER CODE END CAN1_Init 2 */

}

/**
  * @brief CAN2 Initialization Function
  * @param None
  * @retval None
  */
static void MX_CAN2_Init(void)
{

  /* USER CODE BEGIN CAN2_Init 0 */

  /* USER CODE END CAN2_Init 0 */

  /* USER CODE BEGIN CAN2_Init 1 */

  /* USER CODE END CAN2_Init 1 */
  hcan2.Instance = CAN2;
  hcan2.Init.Mode = CAN_MODE_NORMAL;
  hcan2.Init.SyncJumpWidth = CAN_SJW_1TQ;
  hcan2.Init.TimeTriggeredMode = ENABLE;
  hcan2.Init.AutoBusOff = ENABLE;
  hcan2.Init.AutoWakeUp = DISABLE;
  hcan2.Init.AutoRetransmission = ENABLE;
  hcan2.Init.ReceiveFifoLocked = DISABLE;
  hcan2.Init.TransmitFifoPriority = ENABLE;

#if 0
  hcan2.Init.Prescaler = 4;
  hcan2.Init.TimeSeg1 = CAN_BS1_15TQ;
  hcan2.Init.TimeSeg2 = CAN_BS2_2TQ;
#else
  hcan2.Init.Prescaler = 9;
  hcan2.Init.TimeSeg1 = CAN_BS1_6TQ;
  hcan2.Init.TimeSeg2 = CAN_BS2_1TQ;
#endif

  if (HAL_CAN_Init(&hcan2) != HAL_OK)
  {
    Error_Handler();
  }
  /* USER CODE BEGIN CAN2_Init 2 */

  /* USER CODE END CAN2_Init 2 */

}

/**
  * @brief IWDG Initialization Function
  * @param None
  * @retval None
  */
#ifndef DEBUG
static void MX_IWDG_Init(void)
{

  /* USER CODE BEGIN IWDG_Init 0 */

  /* USER CODE END IWDG_Init 0 */

  /* USER CODE BEGIN IWDG_Init 1 */

  /* USER CODE END IWDG_Init 1 */
  // Independent LSI, 30–60 kHz. 100 ms nominal, 66.67–133.33 ms theoretical.
  _Static_assert(WD_DIVISOR == 4U, "Update HAL prescaler and CubeMX together");
  hiwdg.Instance = IWDG;
  hiwdg.Init.Prescaler = IWDG_PRESCALER_4;
  hiwdg.Init.Reload = WD_RELOAD;
  if (HAL_IWDG_Init(&hiwdg) != HAL_OK)
  {
    Error_Handler();
  }
  /* USER CODE BEGIN IWDG_Init 2 */

  /* USER CODE END IWDG_Init 2 */

}
#endif

/**
  * @brief TIM6 Initialization Function
  * @param None
  * @retval None
  */
static void MX_TIM6_Init(void)
{

  /* USER CODE BEGIN TIM6_Init 0 */

  /* USER CODE END TIM6_Init 0 */

  TIM_MasterConfigTypeDef sMasterConfig = {0};

  /* USER CODE BEGIN TIM6_Init 1 */

  /* USER CODE END TIM6_Init 1 */
  htim6.Instance = TIM6;
  htim6.Init.Prescaler = 7199;
  htim6.Init.CounterMode = TIM_COUNTERMODE_UP;
  htim6.Init.Period = 99;
  htim6.Init.AutoReloadPreload = TIM_AUTORELOAD_PRELOAD_DISABLE;
  if (HAL_TIM_Base_Init(&htim6) != HAL_OK)
  {
    Error_Handler();
  }
  sMasterConfig.MasterOutputTrigger = TIM_TRGO_UPDATE;
  sMasterConfig.MasterSlaveMode = TIM_MASTERSLAVEMODE_DISABLE;
  if (HAL_TIMEx_MasterConfigSynchronization(&htim6, &sMasterConfig) != HAL_OK)
  {
    Error_Handler();
  }
  /* USER CODE BEGIN TIM6_Init 2 */

  /* USER CODE END TIM6_Init 2 */
}

/**
  * @brief GPIO Initialization Function
  * @param None
  * @retval None
  */
static void MX_GPIO_Init(void)
{

  /* GPIO Ports Clock Enable */
  LL_APB2_GRP1_EnableClock(LL_APB2_GRP1_PERIPH_GPIOD);
  LL_APB2_GRP1_EnableClock(LL_APB2_GRP1_PERIPH_GPIOA);
  LL_APB2_GRP1_EnableClock(LL_APB2_GRP1_PERIPH_GPIOB);

}

/* USER CODE BEGIN 4 */

/* USER CODE END 4 */

/**
  * @brief  This function is executed in case of error occurrence.
  * @retval None
  */
void Error_Handler(void)
{
  /* USER CODE BEGIN Error_Handler_Debug */
  /* User can add his own implementation to report the HAL error return state */
  __disable_irq();

  // reset
  NVIC_SystemReset();

/*
  while (true)
  {
  }
*/
  /* USER CODE END Error_Handler_Debug */
}

#ifdef  USE_FULL_ASSERT
/**
  * @brief  Reports the name of the source file and the source line number
  *         where the assert_param error has occurred.
  * @param  file: pointer to the source file name
  * @param  line: assert_param error line source number
  * @retval None
  */
void assert_failed(uint8_t *file, uint32_t line)
{
  /* USER CODE BEGIN 6 */
  /* User can add his own implementation to report the file name and line number,
     ex: printf("Wrong parameters value: file %s on line %d\r\n", file, line) */
  /* USER CODE END 6 */
}
#endif /* USE_FULL_ASSERT */

/************************ (C) COPYRIGHT STMicroelectronics *****END OF FILE****/

#endif /* GATEWAY_HOST_TEST */
