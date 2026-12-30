#ifndef CANFILTER_FLASH_LAYOUT_H
#define CANFILTER_FLASH_LAYOUT_H

#include <stdbool.h>
#include <stdint.h>

#define FLASH_LAYOUT_BASE         0x08000000U
#define FLASH_LAYOUT_APP          0x08004000U
#define FLASH_LAYOUT_PAGE_BYTES   2048U
#define FLASH_LAYOUT_CONFIG_BYTES (2U * FLASH_LAYOUT_PAGE_BYTES)
#define FLASH_UPDATE_LIMIT        32768U  /* Existing CAN loader limit, exclusive */

/* The final two pages move with the reported density. Unknown devices must
 * fail before calculating an address or subtracting a region length. */
static inline uint32_t flash_config_start(uint32_t kib)
{
  if (kib != 64U && kib != 128U && kib != 256U) return 0U;
  return FLASH_LAYOUT_BASE + kib * 1024U - FLASH_LAYOUT_CONFIG_BYTES;
}

/* A bootable application has at least two vector words, an eight-byte
 * version record and the signature. The length field excludes the signature. */
static inline bool flash_image_fits(uint32_t kib, uint32_t length, uint32_t trailer)
{
  uint32_t limit = flash_config_start(kib);
  return limit > FLASH_LAYOUT_APP && length >= 16U && (length & 3U) == 0U &&
         length <= limit - FLASH_LAYOUT_APP &&
         trailer <= limit - FLASH_LAYOUT_APP - length;
}

static inline uint32_t flash_update_pages(uint32_t kib, uint32_t size)
{
  if (!size || size >= FLASH_UPDATE_LIMIT || (size & 3U) != 0U) return 0U;
  uint32_t pages = (size + FLASH_LAYOUT_PAGE_BYTES - 1U) / FLASH_LAYOUT_PAGE_BYTES;
  uint32_t limit = flash_config_start(kib);
  if (limit <= FLASH_LAYOUT_APP ||
      pages > (limit - FLASH_LAYOUT_APP) / FLASH_LAYOUT_PAGE_BYTES) return 0U;
  return pages;
}

static inline bool flash_block_fits(uint32_t kib, uint32_t end, uint32_t address,
                                    uint32_t bytes)
{
  return address >= FLASH_LAYOUT_APP && address < end && end <= flash_config_start(kib) &&
         bytes != 0U && ((address | bytes) & 3U) == 0U && bytes <= end - address;
}

#endif
