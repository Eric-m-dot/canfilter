#include "configuration.h"
#include <stddef.h>

#ifdef CONFIGURATION_HOST_TEST
#include "configuration_mock.h"
#else
#include "main.h"

/* The linker counts the signing trailer in _image_end. */
extern const uint8_t _image_end, _config_start;
#define IMAGE_END ((uintptr_t)&_image_end)
#define CONFIG_START ((uintptr_t)&_config_start)

static uint16_t read_halfword(uint32_t address)
{
  return *(volatile const uint16_t *)(uintptr_t)address;
}
#endif

_Static_assert(FLASH_PAGE_SIZE == 2048U, "Expected STM32F105 flash pages");

typedef struct {
  uint32_t start;
  uint32_t end;
  uint32_t next;
  uint16_t latest;
} ConfigPage;

bool configuration_valid(uint16_t value)
{
  return (value & ~CONFIG_FEATURE_MASK) == 0U;
}

static ConfigResult scan_page(ConfigPage *page)
{
  const uint32_t kib = LL_GetFlashSize();
  if (kib != 64U && kib != 128U && kib != 256U) {
    return CONFIG_LAYOUT_ERROR;
  }
  page->end = FLASH_BASE + kib * 1024U;
  page->start = page->end - FLASH_PAGE_SIZE;
  if (IMAGE_END < FLASH_BASE || IMAGE_END > page->start || page->start > CONFIG_START) {
    return CONFIG_LAYOUT_ERROR;
  }

  page->next = page->start;
  page->latest = UINT16_MAX;
  ConfigResult status = CONFIG_EMPTY;
  for (uint32_t addr = page->start; addr < page->end; addr += sizeof(uint16_t)) {
    uint16_t word = read_halfword(addr);
    if (word == UINT16_MAX) {
      continue;
    }
    /* Legacy writes are contiguous. A hole could indicate a partial erase. */
    if (addr != page->next) {
      return CONFIG_CORRUPT;
    }
    page->next += sizeof(uint16_t);
    if (configuration_valid(word)) {
      page->latest = word;
      status = CONFIG_OK;
    } else {
      /* Never program an interrupted slot twice. The format has no CRC. */
      status = page->latest == UINT16_MAX ? CONFIG_CORRUPT : CONFIG_RECOVERED;
    }
  }
  return status;
}

ConfigResult configuration_load(uint16_t *value)
{
  if (value == NULL) {
    return CONFIG_INVALID;
  }
  ConfigPage page;
  ConfigResult status = scan_page(&page);
  if (status == CONFIG_OK || status == CONFIG_RECOVERED) {
    *value = page.latest;
  }
  return status;
}

static ConfigResult finish_write(ConfigResult status)
{
  /* The STM32F1 HAL returns HAL_OK without reading back the LOCK bit. */
  if (HAL_FLASH_Lock() != HAL_OK || (FLASH->CR & FLASH_CR_LOCK) == 0U) {
    (void)HAL_FLASH_Lock();
    return CONFIG_LOCK_ERROR;
  }
  return status;
}

ConfigResult configuration_save(uint16_t value)
{
  if (__get_IPSR() != 0U) {
    return CONFIG_CONTEXT_ERROR;
  }
  if (!configuration_valid(value)) {
    return CONFIG_INVALID;
  }
  ConfigPage page;
  ConfigResult status = scan_page(&page);
  if (status != CONFIG_OK && status != CONFIG_EMPTY && status != CONFIG_RECOVERED) {
    return status;
  }
  if (page.latest == value) {
    return CONFIG_OK;
  }
  /* Do not erase the only copy of a valid configuration. */
  if (page.next >= page.end) {
    return CONFIG_FULL;
  }
  if (!configuration_write_permitted()) {
    return CONFIG_CONTEXT_ERROR;
  }
  if (HAL_FLASH_Unlock() != HAL_OK) {
    return finish_write(CONFIG_UNLOCK_ERROR);
  }
  if (HAL_FLASH_Program(FLASH_TYPEPROGRAM_HALFWORD, page.next, value) != HAL_OK) {
    return finish_write(CONFIG_PROGRAM_ERROR);
  }
  return finish_write(read_halfword(page.next) == value ? CONFIG_OK : CONFIG_VERIFY_ERROR);
}
