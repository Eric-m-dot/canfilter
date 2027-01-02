#include "flash_layout.h"

_Static_assert(FLASH_BASE == FLASH_LAYOUT_BASE && APP_START_ADDRESS == FLASH_LAYOUT_APP,
               "Inconsistent application base");
_Static_assert(FLASH_PAGE_SIZE == FLASH_LAYOUT_PAGE_BYTES, "Unexpected flash page size");

// The program window is empty until a successful size-based erase.
static uint32_t prog_addr;
static uint32_t prog_end;
static bool unlocked;
uint32_t can_rx = 0;
uint32_t can_tx = 0;
uint32_t can_txd = 0;
uint32_t can_err = 0;

CAN_HandleTypeDef hcan1;
typedef union {
  uint16_t w;
  struct BW {
    uint8_t msb;
    uint8_t lsb;
  }
  bw;
}
uint16_t_uint8_t;

typedef union _USB_Setup {
  uint32_t d8[2];
  struct _SetupPkt_Struc
  {
    uint8_t           bmRequestType;
    uint8_t           bRequest;
    uint16_t_uint8_t  wValue;
    uint16_t_uint8_t  wIndex;
    uint16_t_uint8_t  wLength;
  } b;
}
USB_Setup_TypeDef;

static bool flash_is_locked(void) {
  return (FLASH->CR & FLASH_CR_LOCK) != 0U;
}

static bool flash_lock(void) {
  unlocked = false;
  prog_end = 0U;
  if (HAL_FLASH_Lock() != HAL_OK || !flash_is_locked()) {
    (void)HAL_FLASH_Lock();
    return false;
  }
  return true;
}

static bool flash_unlock(void) {
  prog_end = 0U;
  prog_addr = APP_START_ADDRESS;
  if (flash_config_start(LL_GetFlashSize()) == 0U ||
      HAL_FLASH_Unlock() != HAL_OK || flash_is_locked()) {
    (void)flash_lock();
    return false;
  }
  unlocked = true;
  return true;
}

static bool flash_erase_size(uint16_t size) {
  uint32_t pages = flash_update_pages(LL_GetFlashSize(), size);
  if (!unlocked || flash_is_locked() || !pages || size < 16U + RSANUMBYTES) {
    (void)flash_lock();
    return false;
  }

  FLASH_EraseInitTypeDef erase = {
    .TypeErase = FLASH_TYPEERASE_PAGES,
    .PageAddress = APP_START_ADDRESS,
    .NbPages = pages
  };
  uint32_t page_error = 0U;
  if (HAL_FLASHEx_Erase(&erase, &page_error) != HAL_OK || page_error != UINT32_MAX) {
    (void)flash_lock();
    return false;
  }
  prog_addr = APP_START_ADDRESS;
  prog_end = APP_START_ADDRESS + size;
  return true;
}

int usb_cb_control_msg(USB_Setup_TypeDef *setup, uint8_t *resp) {
  int resp_len = 0;

  // flasher machine
  memset(resp, 0, 4);
  memcpy(resp+4, "\xde\xad\xd0\x0d", 4);
  resp[0] = 0xff;
  resp[2] = setup->b.bRequest;
  resp[3] = ~setup->b.bRequest;
  memcpy(resp + 8, &prog_addr, sizeof(prog_addr));
  resp_len = 0xc;

  switch (setup->b.bRequest) {
    // **** 0xb0: flasher echo
    case 0xb0:
      resp[1] = 0xff;
      break;

    // **** 0xb1: unlock flash
    case 0xb1:
      if (flash_unlock()) resp[1] = 0xff;
      break;

    // Sector erase remains unsupported. It cannot express our reserved pages.
    case 0xb2:
      (void)flash_lock();
      break;

    // **** 0xb3: erase size
    case 0xb3:
      if (flash_erase_size(setup->b.wValue.w)) resp[1] = 0xff;
      break;

    // **** 0xb4: lock flash
    case 0xb4:
      if (flash_lock()) resp[1] = 0xff;
      break;

    // **** 0xd1: enter bootloader mode
    case 0xd1:
      switch (setup->b.wValue.w) {
        case 0:
          // TODO: put this back when it's no longer a "devkit"
          enter_bootloader_mode = ENTER_BOOTLOADER_MAGIC;
          NVIC_SystemReset();
          break;
        case 1:
          enter_bootloader_mode = ENTER_SOFTLOADER_MAGIC;
          NVIC_SystemReset();
          break;
      }
      break;

    // **** 0xd8: reset ST
    case 0xd8:
      NVIC_SystemReset();
      break;
  }
  return resp_len;
}

static bool usb_cb_ep2_out(const uint8_t *data, uint32_t bytes) {
  if (!unlocked || flash_is_locked() ||
      !flash_block_fits(LL_GetFlashSize(), prog_end, prog_addr, bytes)) {
    (void)flash_lock();
    return false;
  }
  for (uint32_t i = 0U; i < bytes; i += 4U) {
    uint32_t word;
    memcpy(&word, data + i, sizeof(word));
    if (HAL_FLASH_Program(FLASH_TYPEPROGRAM_WORD, prog_addr, word) != HAL_OK) {
      (void)flash_lock();
      return false;
    }
    prog_addr += 4U;
  }
  return true;
}


int spi_cb_rx(uint8_t *data, int len, uint8_t *data_out) {
  if (len < 4) return 0;
  int resp_len = 0;
  switch (data[0]) {
    case 0:
      // control transfer
      if (len == 4 + (int)sizeof(USB_Setup_TypeDef)) {
        USB_Setup_TypeDef setup;
        memcpy(&setup, data + 4, sizeof(setup));
        resp_len = usb_cb_control_msg(&setup, data_out);
      }
      break;
    case 2:
      // ep 2, flash!
      if (data[3] != 0U || len - 4 != data[2]) {
        (void)flash_lock();
        data_out[0] = 1U;
        return 1;
      }
      if (!usb_cb_ep2_out(data + 4, data[2])) {
        data_out[0] = 1U;
        return 1;
      }
      break;
  }
  return resp_len;
}

#ifndef FLASH_LAYOUT_HOST_TEST
#define CAN_BL_INPUT 0x1
#define CAN_BL_OUTPUT 0x2

#define ISOTP_BUF_SIZE 0x110

uint8_t isotp_buf[ISOTP_BUF_SIZE];
uint8_t *isotp_buf_ptr = NULL;
int isotp_buf_remain = 0;

uint8_t isotp_buf_out[ISOTP_BUF_SIZE];
uint8_t *isotp_buf_out_ptr = NULL;
int isotp_buf_out_remain = 0;
int isotp_buf_out_idx = 0;

void bl_can_send(uint8_t *odat) {

  // wait for transmit mailbox0 to be empty
  while (!(CAN1->TSR & CAN_TSR_TME0));

  // send continue
  CAN1->sTxMailBox[0].TDLR = ((uint32_t*)odat)[0];
  CAN1->sTxMailBox[0].TDHR = ((uint32_t*)odat)[1];
  CAN1->sTxMailBox[0].TDTR = 8;
  CAN1->sTxMailBox[0].TIR = (CAN_BL_OUTPUT << 21) | 1;

  can_tx ++;
}

// tx mailbox empty
void CAN1_TX_IRQHandler(void) {
  ENTER_CRITICAL();
  // Clear the Transmission Complete flag (and TXOK0,ALST0,TERR0 bits)
  CAN1->TSR = CAN_TSR_RQCP0;
  can_txd ++;
  EXIT_CRITICAL();
}

// rx mailbox message pending
void CAN1_RX0_IRQHandler(void) {
  ENTER_CRITICAL();

  // fifo0 message pending
  while (CAN1->RF0R & CAN_RF0R_FMP0) {
    can_rx ++;

    if ((CAN1->sFIFOMailBox[0].RIR >> 21) == CAN_BL_INPUT) {
      uint8_t dat[8];
      for (int i = 0; i < 8; i++) {
        dat[i] = GET_BYTE(&CAN1->sFIFOMailBox[0], i);
      }
      uint8_t odat[8];
      uint8_t type = dat[0] & 0xF0;
      if (type == 0x30) {
        // continue
        while (isotp_buf_out_remain > 0) {
          odat[0] = 0x20 | isotp_buf_out_idx;
          memcpy(odat+1, isotp_buf_out_ptr, 7);
          isotp_buf_out_remain -= 7;
          isotp_buf_out_ptr += 7;
          isotp_buf_out_idx++;

          bl_can_send(odat);
        }
      } else if (type == 0x20) {
        if (isotp_buf_remain > 0) {
          memcpy(isotp_buf_ptr, dat+1, 7);
          isotp_buf_ptr += 7;
          isotp_buf_remain -= 7;
        }
        if (isotp_buf_remain <= 0 && isotp_buf_ptr != NULL) {
          int len = isotp_buf_ptr - isotp_buf + isotp_buf_remain;
          isotp_buf_ptr = NULL;

          // call the function
          memset(isotp_buf_out, 0, ISOTP_BUF_SIZE);
          isotp_buf_out_remain = spi_cb_rx(isotp_buf, len, isotp_buf_out);
          isotp_buf_out_ptr = isotp_buf_out;
          isotp_buf_out_idx = 0;

          // send initial
          if (isotp_buf_out_remain <= 7) {
            odat[0] = isotp_buf_out_remain;
            memcpy(odat+1, isotp_buf_out_ptr, isotp_buf_out_remain);
          } else {
            odat[0] = 0x10 | (isotp_buf_out_remain>>8);
            odat[1] = isotp_buf_out_remain & 0xFF;
            memcpy(odat+2, isotp_buf_out_ptr, 6);
            isotp_buf_out_remain -= 6;
            isotp_buf_out_ptr += 6;
            isotp_buf_out_idx++;
          }

          bl_can_send(odat);
        }
      } else if (type == 0x10) {
        int len = ((dat[0]&0xF)<<8) | dat[1];

        // setup buffer
        isotp_buf_ptr = NULL;
        isotp_buf_remain = 0;
        if (len > 7 && len < (ISOTP_BUF_SIZE-0x10)) {
          memcpy(isotp_buf, dat+2, 6);
          isotp_buf_ptr = isotp_buf + 6;
          isotp_buf_remain = len-6;
        }

        memset(odat, 0, 8);
        odat[0] = 0x30;
        bl_can_send(odat);
      }
      else
      {
          Error_Handler();
      }
    }

    // release receive fifo0 to receive next message
    CAN1->RF0R |= CAN_RF0R_RFOM0;
  }
  EXIT_CRITICAL();
}

void llcan_clear_send(CAN_TypeDef *CAN_obj) {
  SET_BIT(CAN_obj->TSR, CAN_TSR_ABRQ0);
  CLEAR_BIT(CAN_obj->MSR, CAN_MSR_ERRI);
  // cppcheck-suppress selfAssignment ; needed to clear the register
  CAN_obj->MSR = CAN_obj->MSR;
}

void CAN1_SCE_IRQHandler(void) {
  ENTER_CRITICAL();
  can_err ++;
  llcan_clear_send(CAN1);
  EXIT_CRITICAL();
}

static void MX_CAN1_Init(void)
{

  /* USER CODE BEGIN CAN1_Init 0 */

  /* USER CODE END CAN1_Init 0 */

  /* USER CODE BEGIN CAN1_Init 1 */

  /* USER CODE END CAN1_Init 1 */
  hcan1.Instance = CAN1;
  hcan1.Init.Prescaler = 4;
  hcan1.Init.Mode = CAN_MODE_NORMAL;
  hcan1.Init.SyncJumpWidth = CAN_SJW_1TQ;
  hcan1.Init.TimeSeg1 = CAN_BS1_15TQ;
  hcan1.Init.TimeSeg2 = CAN_BS2_2TQ;
  // TODO: verify this, panda enables this
  hcan1.Init.TimeTriggeredMode = DISABLE;
  hcan1.Init.AutoBusOff = DISABLE;
  hcan1.Init.AutoWakeUp = DISABLE;
  // TODO: as we're using minimal msg id, do we need auto retransmission?
  hcan1.Init.AutoRetransmission = DISABLE;
  hcan1.Init.ReceiveFifoLocked = DISABLE;
  hcan1.Init.TransmitFifoPriority = DISABLE;
  if (HAL_CAN_Init(&hcan1) != HAL_OK)
  {
    NVIC_SystemReset();
  }
  /* USER CODE BEGIN CAN1_Init 2 */

  /* USER CODE END CAN1_Init 2 */

}

void soft_flasher_start(void) {

  // Only SysTick is armed. The HAL needs it for CAN init/start timeouts.
  enable_interrupts();
  MX_CAN1_Init();

  enter_bootloader_mode = 0;

  // TODO: Init flash peripherals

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
    NVIC_SystemReset();
  }

  /* Start the CAN peripheral */
  if (HAL_CAN_Start(&hcan1) != HAL_OK)
  {
    /* Start Error */
    NVIC_SystemReset();
  }

  /* Activate CAN RX notification */
  disable_interrupts();
  if (HAL_CAN_ActivateNotification(&hcan1,
              CAN_IT_RX_FIFO0_MSG_PENDING | CAN_IT_TX_MAILBOX_EMPTY | CAN_IT_ERROR) != HAL_OK)
  {
    /* Notification Error */
    NVIC_SystemReset();
  }

  enable_interrupts();

  while (true)
  {
    HAL_Delay(1000);
  }
}
#endif /* FLASH_LAYOUT_HOST_TEST */

