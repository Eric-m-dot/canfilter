#ifndef GATEWAY_MOCK_H
#define GATEWAY_MOCK_H

#include <assert.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

typedef struct { uint32_t ESR; } CAN_TypeDef;
typedef struct { CAN_TypeDef *Instance; unsigned free; } CAN_HandleTypeDef;
typedef struct { uint32_t StdId, ExtId, IDE, RTR, DLC, TransmitGlobalTime; } CAN_TxHeaderTypeDef;
typedef CAN_TxHeaderTypeDef CAN_RxHeaderTypeDef;
typedef int TIM_HandleTypeDef;
typedef struct { uint32_t refreshes; bool fail; } IWDG_HandleTypeDef;

enum {
  DISABLE = 0, CAN_ID_STD = 0, CAN_ID_EXT = 4, CAN_RTR_DATA = 0, CAN_RTR_REMOTE = 2,
  HAL_OK = 0, CAN_RX_FIFO0 = 0, CAN_RX_FIFO1 = 1, CAN_ESR_BOFF = 4,
  FLASH_SR_BSY = 1, HAL_CAN_STATE_LISTENING = 2, ENTER_BOOTLOADER_MAGIC = 1,
  ENTER_SOFTLOADER_MAGIC = 2
};
typedef int HAL_CAN_StateTypeDef;
static struct { unsigned SR; } flash;
#define FLASH (&flash)
static const uint8_t gitversion[4] = {1,2,3,4};
uint32_t reserved_sram[4], enter_bootloader_mode;
int _app_start[40];

static uint32_t ticks, sent;
static unsigned depth;
static CAN_RxHeaderTypeDef rx;
static CAN_TxHeaderTypeDef last_tx;
static uint8_t input[8], output[8];
static CAN_HandleTypeDef *destination, *source;
/* Faults and mailbox accounting are opt-in so the original callback tests
 * keep their immediate, always-available HAL model. */
static bool rx_error, tx_error, consume_mailboxes;
static CAN_HandleTypeDef *offline;
static void (*on_error)(void);
static void (*on_tx)(CAN_HandleTypeDef *, const CAN_TxHeaderTypeDef *, const uint8_t *);
static void Error_Handler(void) {
  if (on_error) on_error();
  abort();
}
static void NVIC_SystemReset(void) { abort(); }
#define ENTER_CRITICAL() (++depth)
#define EXIT_CRITICAL() do { assert(depth); --depth; } while (0)
static uint32_t HAL_GetTick(void) { return ticks; }
static uint32_t HAL_CAN_GetTxMailboxesFreeLevel(CAN_HandleTypeDef *h) { return h->free; }
static int HAL_CAN_GetState(CAN_HandleTypeDef *h) { return h == offline ? 0 : HAL_CAN_STATE_LISTENING; }
static void HAL_CAN_ResetError(CAN_HandleTypeDef *h) { (void)h; }
static uint32_t HAL_CAN_GetRxFifoFillLevel(CAN_HandleTypeDef *h, uint32_t fifo)
{
  (void)fifo;
  return h == source;
}
static int HAL_CAN_GetRxMessage(CAN_HandleTypeDef *h, uint32_t fifo,
                                CAN_RxHeaderTypeDef *header, uint8_t *data)
{
  (void)fifo;
  assert(source == h);
  if (rx_error) return 1;
  source = NULL;
  *header = rx;
  memcpy(data, input, 8);
  return HAL_OK;
}
static int HAL_CAN_AddTxMessage(CAN_HandleTypeDef *h, CAN_TxHeaderTypeDef *header,
                                uint8_t *data, uint32_t *mailbox)
{
  (void)mailbox;
  if (tx_error) return 1;
  if (consume_mailboxes) {
    assert(h->free > 0 && h->free <= 3);
    --h->free;
  }
  destination = h;
  last_tx = *header;
  ++sent;
  memcpy(output, data, 8);
  if (on_tx) on_tx(h, header, data);
  return HAL_OK;
}
#ifndef DEBUG
static int HAL_IWDG_Refresh(IWDG_HandleTypeDef *wd)
{
  if (wd->fail) return 1;
  ++wd->refreshes;
  return HAL_OK;
}
#endif
#endif
