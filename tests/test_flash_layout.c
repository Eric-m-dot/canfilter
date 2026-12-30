/* Execute the bootstub's erase/program command handlers against a mocked HAL.
 * No bootstub code runs on a board and no memory-mapped writes occur. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "flash_layout.h"

#define FLASH_LAYOUT_HOST_TEST
#define FLASH_BASE 0x08000000U
#define FLASH_PAGE_SIZE 2048U
#define APP_START_ADDRESS 0x08004000U
#define RSANUMBYTES 128U
#define FLASH_CR_LOCK 0x80U
#define FLASH_TYPEERASE_PAGES 2U
#define FLASH_TYPEPROGRAM_WORD 2U
#define ENTER_BOOTLOADER_MAGIC 1U
#define ENTER_SOFTLOADER_MAGIC 2U
#define HAL_OK 0

typedef int CAN_HandleTypeDef;
typedef struct {
  uint32_t TypeErase, PageAddress, NbPages;
} FLASH_EraseInitTypeDef;
static uint32_t enter_bootloader_mode;
static void NVIC_SystemReset(void) { abort(); }
static struct { uint32_t CR; } regs = { FLASH_CR_LOCK };
#define FLASH (&regs)

static uint32_t kib, erases, writes, last_pages;
static enum { NONE, UNLOCK, ERASE, PAGE_ERROR, PROGRAM, LOCK } failure;

static uint32_t LL_GetFlashSize(void) { return kib; }
static int HAL_FLASH_Lock(void)
{
  if (failure == LOCK) {
    failure = NONE;
    return 1;
  }
  FLASH->CR = FLASH_CR_LOCK;
  return HAL_OK;
}

static int HAL_FLASH_Unlock(void)
{
  FLASH->CR = 0U;
  return failure == UNLOCK;
}

static int HAL_FLASHEx_Erase(FLASH_EraseInitTypeDef *request, uint32_t *error)
{
  assert(FLASH->CR == 0 && request->TypeErase == FLASH_TYPEERASE_PAGES);
  assert(request->PageAddress == APP_START_ADDRESS && request->NbPages > 0);
  assert(request->NbPages <= (flash_config_start(kib) - APP_START_ADDRESS) / FLASH_PAGE_SIZE);
  ++erases;
  last_pages = request->NbPages;
  *error = failure == PAGE_ERROR ? request->PageAddress : UINT32_MAX;
  return failure == ERASE;
}

static int HAL_FLASH_Program(uint32_t type, uint32_t address, uint64_t word)
{
  (void)word;
  assert(FLASH->CR == 0 && type == FLASH_TYPEPROGRAM_WORD);
  assert(address >= APP_START_ADDRESS && address <= flash_config_start(kib) - 4U);
  assert((address & 3U) == 0);
  ++writes;
  return failure == PROGRAM;
}

#include "flasher.h"

static bool command(uint8_t request, uint16_t value)
{
  uint8_t data[12] = {0}, reply[12];
  data[5] = request;
  data[6] = (uint8_t)value;
  data[7] = (uint8_t)(value >> 8);
  assert(spi_cb_rx(data, sizeof(data), reply) == 12);
  assert(reply[2] == request);
  return reply[1] == 0xff;
}

static void check_layout(uint32_t size, uint32_t limit)
{
  kib = size;
  assert(flash_config_start(kib) == limit);
  uint32_t capacity = limit - APP_START_ADDRESS;
  assert(flash_image_fits(kib, capacity - RSANUMBYTES, RSANUMBYTES));
  assert(!flash_image_fits(kib, capacity - RSANUMBYTES + 4U, RSANUMBYTES));
  assert(!flash_image_fits(kib, UINT32_MAX - 3U, RSANUMBYTES));
  assert(!flash_image_fits(kib, 8U, RSANUMBYTES));
  assert(!flash_image_fits(kib, 17U, RSANUMBYTES));
  assert(flash_block_fits(kib, limit, limit - 4U, 4U));
  assert(!flash_block_fits(kib, limit, limit - 4U, 8U));
  assert(!flash_block_fits(kib, limit, limit - 4U, UINT32_MAX - 3U));
  assert(!flash_block_fits(kib, limit, limit - 5U, 4U));
  assert(!flash_block_fits(kib, limit + 4U, limit, 4U));
  assert(!flash_block_fits(kib, limit, FLASH_BASE, 4U));
  for (uint32_t n = 0U; n <= UINT16_MAX; ++n) {
    uint32_t expected = n && n < 32768U && n % 4U == 0U ? (n + 2047U) / 2048U : 0U;
    assert(flash_update_pages(kib, n) == expected);
  }
}

static void check_loader(void)
{
  uint8_t data[20] = {2, 0, 16, 0}, reply[12];
  assert(command(0xb1, 0));
  assert(spi_cb_rx(data, 20, reply) == 1 && !writes && flash_is_locked());
  assert(command(0xb1, 0));
  assert(!command(0xb2, 1) && flash_is_locked());
  assert(!command(0xb3, 2048U));
  assert(command(0xb1, 0));
  assert(!command(0xb3, 32768U) && flash_is_locked());
  assert(command(0xb1, 0));
  assert(!command(0xb3, 4U) && flash_is_locked());
  assert(!erases && !writes);

  assert(command(0xb1, 0) && command(0xb3, 2052U));
  assert(last_pages == 2 && prog_end == APP_START_ADDRESS + 2052U);
  for (unsigned i = 0; i < 128; ++i) assert(spi_cb_rx(data, 20, reply) == 0);
  data[2] = 4;
  assert(spi_cb_rx(data, 8, reply) == 0);
  assert(prog_addr == prog_end && writes == 513U);
  assert(spi_cb_rx(data, 8, reply) == 1 && flash_is_locked() && writes == 513U);
  assert(command(0xb1, 0) && command(0xb3, 2048U));
  assert(spi_cb_rx(data, 7, reply) == 1 && flash_is_locked() && writes == 513U);

  failure = UNLOCK;
  assert(!command(0xb1, 0) && flash_is_locked());
  failure = ERASE;
  assert(command(0xb1, 0) && !command(0xb3, 2048U) && flash_is_locked());
  failure = PAGE_ERROR;
  assert(command(0xb1, 0) && !command(0xb3, 2048U) && flash_is_locked());
  failure = PROGRAM;
  assert(command(0xb1, 0) && command(0xb3, 2048U));
  assert(spi_cb_rx(data, 8, reply) == 1 && flash_is_locked() && !prog_end);
  failure = LOCK;
  assert(command(0xb1, 0) && command(0xb3, 2048U));
  assert(!command(0xb4, 0) && flash_is_locked() && !prog_end);
  assert(command(0xb1, 0) && command(0xb3, 2048U) && command(0xb4, 0));
  assert(!unlocked && flash_is_locked() && !prog_end);
}

int main(void)
{
  assert(!flash_config_start(0U) && !flash_config_start(65535U));
  assert(!flash_image_fits(0U, 1024U, RSANUMBYTES));
  assert(!flash_update_pages(0U, 2048U));
  assert(!command(0xb1, 0) && flash_is_locked());
  check_layout(256U, 0x0803F000U);
  check_layout(128U, 0x0801F000U);
  check_layout(64U, 0x0800F000U);
  check_loader();
  puts("Flash layout: boot bounds, reserved pages and CAN update limits passed");
  return 0;
}
