#include "configuration.h"
#include "flash_layout.h"
#include <stddef.h>

#ifdef CONFIGURATION_HOST_TEST
#include "configuration_mock.h"
#else
#include "main.h"

extern const uint8_t _image_end, _config_start;
#define IMAGE_END ((uintptr_t)&_image_end)
#define CONFIG_START ((uintptr_t)&_config_start)

static uint16_t read_halfword(uint32_t address)
{
  return *(volatile const uint16_t *)(uintptr_t)address;
}
#endif

/* Explicit halfwords avoid alignment and structure packing dependencies. */
enum { MAGIC, VERSION, SEQ_LO, SEQ_HI, VALUE, INVERSE, CRC_FIELD, COMMIT, WORDS };
#define RECORD_MAGIC 0xC35AU
#define RECORD_VERSION 0x0100U
#define RECORD_COMMIT 0x0000U
#define HALF_RANGE 0x80000000U
typedef uint16_t Record[WORDS];
#define SLOTS (FLASH_PAGE_SIZE / sizeof(Record))

_Static_assert(FLASH_PAGE_SIZE == FLASH_LAYOUT_PAGE_BYTES, "Unexpected page size");
_Static_assert(SLOTS == 128U && sizeof(Record) == 16U, "Journal layout changed");

typedef struct {
  uint32_t start;
  uint32_t sequence;
  unsigned used;             /* High-water mark, including torn records. */
  uint16_t value;
  bool valid;
  bool damaged_tail;
  bool journal_shape;        /* A damaged header must not expose payload as legacy settings. */
  bool reclaim;              /* Non-journal data, holes or incomplete erase. */
  bool incomplete;           /* Only recognizable uncommitted records. */
} Page;

typedef struct {
  Page page[2];
  unsigned latest;
  uint16_t value;
  bool journal;
  bool mirrored;
} Store;

bool configuration_valid(uint16_t value)
{
  return (value & ~CONFIG_FEATURE_MASK) == 0U;
}

/* CRC-16/CCITT-FALSE over the first 12 bytes in flash order. */
static uint16_t record_crc(const Record record)
{
  uint16_t crc = 0xFFFFU;
  for (unsigned i = 0; i < CRC_FIELD; ++i) {
    for (unsigned shift = 0; shift <= 8; shift += 8) {
      crc ^= (uint16_t)((record[i] >> shift) << 8);
      for (unsigned bit = 0; bit < 8; ++bit) {
        crc = (uint16_t)((crc << 1) ^ ((crc & 0x8000U) ? 0x1021U : 0U));
      }
    }
  }
  return crc;
}

static bool read_record(uint32_t address, Record record)
{
  bool occupied = false;
  for (unsigned i = 0; i < WORDS; ++i) {
    record[i] = read_halfword(address + 2U * i);
    occupied |= record[i] != UINT16_MAX;
  }
  return occupied;
}

static void make_record(Record r, uint32_t sequence, uint16_t value)
{
  r[MAGIC] = RECORD_MAGIC;
  r[VERSION] = RECORD_VERSION;
  r[SEQ_LO] = (uint16_t)sequence;
  r[SEQ_HI] = (uint16_t)(sequence >> 16);
  r[VALUE] = value;
  r[INVERSE] = (uint16_t)~value;
  r[CRC_FIELD] = record_crc(r);
  r[COMMIT] = RECORD_COMMIT;
}

/* Before any record commits, each retry writes generation 1 in the next
   slot. Only the last write can be partial. All later words must be erased. */
static bool interrupted_initial_record(const Record r)
{
  if (r[COMMIT] == RECORD_COMMIT) return false;
  Record expected;
  make_record(expected, 1U, r[VALUE] & CONFIG_FEATURE_MASK);
  for (unsigned i = 0; i < COMMIT; ++i) {
    if (r[i] == expected[i]) continue;
    /* A torn write can leave extra bits set but cannot clear extra bits. */
    if ((r[i] & expected[i]) != expected[i]) return false;
    for (unsigned j = i + 1U; j < WORDS; ++j) {
      if (r[j] != UINT16_MAX) return false;
    }
    return true;
  }
  return true;  /* Only the final commit word was interrupted. */
}

static ConfigResult scan_journal(Page *page)
{
  page->incomplete = true;
  for (unsigned slot = 0; slot < SLOTS; ++slot) {
    Record r;
    if (!read_record(page->start + (uint32_t)(slot * sizeof(Record)), r)) continue;
    if (slot != page->used) {
      page->reclaim = true;
      page->incomplete = false;
    }
    page->used = slot + 1U;
    if (r[MAGIC] == RECORD_MAGIC ||
        (r[VERSION] == RECORD_VERSION && (r[VALUE] ^ r[INVERSE]) == UINT16_MAX)) {
      page->journal_shape = true;
    }
    if (page->incomplete && !interrupted_initial_record(r)) {
      page->incomplete = false;
    }
    if (r[MAGIC] != RECORD_MAGIC || r[COMMIT] != RECORD_COMMIT || r[CRC_FIELD] != record_crc(r)) {
      page->damaged_tail = true;
      continue;
    }
    /* Never silently downgrade a committed, CRC-valid future record. */
    if (r[VERSION] != RECORD_VERSION) return CONFIG_CORRUPT;
    if (!configuration_valid(r[VALUE]) || (r[VALUE] ^ r[INVERSE]) != UINT16_MAX) {
      page->damaged_tail = true;
      continue;
    }
    uint32_t sequence = (uint32_t)r[SEQ_LO] | ((uint32_t)r[SEQ_HI] << 16);
    if (page->valid) {
      uint32_t delta = sequence - page->sequence;
      if (delta == HALF_RANGE || (delta == 0U && page->value != r[VALUE])) {
        return CONFIG_CORRUPT;
      }
      if (delta >= HALF_RANGE) {
        page->reclaim = true;
        continue;
      }
    }
    page->valid = true;
    page->sequence = sequence;
    page->value = r[VALUE];
    page->damaged_tail = false;
  }
  if (page->used && !page->valid && !page->incomplete) page->reclaim = true;
  return CONFIG_OK;
}

/* Before migration the upper page alone holds consecutive Phase 1 masks. */
static ConfigResult load_legacy(Store *store)
{
  const Page *lower = &store->page[0];
  if (lower->used && !lower->incomplete) return CONFIG_CORRUPT;
  const Page *upper = &store->page[1];
  if (!upper->used) return CONFIG_EMPTY;
  if (upper->journal_shape) return CONFIG_CORRUPT;
  ConfigResult status = CONFIG_CORRUPT;
  bool gap = false;
  for (uint32_t offset = 0; offset < FLASH_PAGE_SIZE; offset += 2U) {
    uint16_t word = read_halfword(upper->start + offset);
    if (word == UINT16_MAX) {
      gap = true;
    } else if (gap || word == RECORD_MAGIC) {
      return CONFIG_CORRUPT;
    } else if (configuration_valid(word)) {
      store->value = word;
      status = lower->used ? CONFIG_RECOVERED : CONFIG_OK;
    } else if (status == CONFIG_OK) {
      status = CONFIG_RECOVERED;
    }
  }
  return status;
}

static ConfigResult load_store(Store *store)
{
  uint32_t start = flash_config_start(LL_GetFlashSize());
  /* _image_end includes the version and signature appended after linking. */
  if (start == 0U || IMAGE_END < FLASH_BASE || IMAGE_END > start || start > CONFIG_START) {
    return CONFIG_LAYOUT_ERROR;
  }
  for (unsigned i = 0; i < 2; ++i) {
    store->page[i].start = start + i * FLASH_PAGE_SIZE;
    ConfigResult status = scan_journal(&store->page[i]);
    if (status != CONFIG_OK) return status;
  }
  const Page *a = &store->page[0], *b = &store->page[1];
  if (!a->valid && !b->valid) return load_legacy(store);

  store->journal = true;
  store->latest = a->valid ? 0U : 1U;
  if (a->valid && b->valid) {
    /* Unsigned serial arithmetic handles 0xffffffff -> 0. */
    uint32_t delta = b->sequence - a->sequence;
    if (delta == HALF_RANGE || (delta == 0U && a->value != b->value)) return CONFIG_CORRUPT;
    store->mirrored = delta == 0U;
    if (delta < HALF_RANGE) store->latest = 1U;
  }
  store->value = store->page[store->latest].value;
  return store->mirrored && !a->damaged_tail && !b->damaged_tail ? CONFIG_OK : CONFIG_RECOVERED;
}

ConfigResult configuration_load(uint16_t *value)
{
  if (value == NULL) return CONFIG_INVALID;
  Store store = {0};
  ConfigResult status = load_store(&store);
  if (status == CONFIG_OK || status == CONFIG_RECOVERED) *value = store.value;
  return status;
}

static ConfigResult finish_write(ConfigResult status)
{
  /* The F1 HAL doesn't check the hardware lock bit after setting it. */
  if (HAL_FLASH_Lock() != HAL_OK || (FLASH->CR & FLASH_CR_LOCK) == 0U) {
    (void)HAL_FLASH_Lock();
    return CONFIG_LOCK_ERROR;
  }
  return status;
}

static ConfigResult erase_page(uint32_t address)
{
  FLASH_EraseInitTypeDef request = {
    .TypeErase = FLASH_TYPEERASE_PAGES, .PageAddress = address, .NbPages = 1U
  };
  uint32_t error = 0;
  if (!configuration_write_permitted()) return CONFIG_CONTEXT_ERROR;
  if (HAL_FLASHEx_Erase(&request, &error) != HAL_OK || error != UINT32_MAX) {
    return CONFIG_ERASE_ERROR;
  }
  for (uint32_t offset = 0; offset < FLASH_PAGE_SIZE; offset += 2U) {
    if (read_halfword(address + offset) != UINT16_MAX) return CONFIG_VERIFY_ERROR;
  }
  /* Leave programming to a separate healthy main-loop checkpoint. */
  return CONFIG_PENDING;
}

static ConfigResult append_record(const Page *page, uint32_t sequence, uint16_t value)
{
  if (page->used >= SLOTS) return CONFIG_FULL;
  uint32_t address = page->start + (uint32_t)(page->used * sizeof(Record));
  Record r;
  make_record(r, sequence, value);
  /* Check each halfword before programming it. Never write the commit word
     until every preceding field has been read back successfully. */
  for (unsigned i = 0; i < WORDS; ++i) {
    uint32_t dest = address + 2U * i;
    if (read_halfword(dest) != UINT16_MAX) return CONFIG_VERIFY_ERROR;
    if (r[i] == UINT16_MAX) continue;
    if (!configuration_write_permitted()) return CONFIG_CONTEXT_ERROR;
    if (HAL_FLASH_Program(FLASH_TYPEPROGRAM_HALFWORD, dest, r[i]) != HAL_OK) {
      return CONFIG_PROGRAM_ERROR;
    }
    if (read_halfword(dest) != r[i]) return CONFIG_VERIFY_ERROR;
  }
  Record check;
  if (!read_record(address, check)) return CONFIG_VERIFY_ERROR;
  for (unsigned i = 0; i < WORDS; ++i) {
    if (r[i] != check[i]) return CONFIG_VERIFY_ERROR;
  }
  return CONFIG_OK;
}

ConfigResult configuration_save(uint16_t value)
{
  if (__get_IPSR() != 0U) return CONFIG_CONTEXT_ERROR;
  if (!configuration_valid(value)) return CONFIG_INVALID;
  Store store = {0};
  ConfigResult status = load_store(&store);
  if (status != CONFIG_OK && status != CONFIG_EMPTY && status != CONFIG_RECOVERED) {
    return status;
  }
  if (store.mirrored && store.value == value) return CONFIG_OK;

  /* Legacy migration always starts on A. After that, only touch the page
     opposite the newest verified record. A reset needs no volatile cursor. */
  unsigned target = store.journal ? 1U - store.latest : 0U;
  const Page *page = &store.page[target];
  bool repairing = store.journal && store.value == value;
  uint32_t sequence = store.journal ? store.page[store.latest].sequence : 0U;
  if (!repairing) ++sequence;

  bool erase = page->reclaim || page->used == SLOTS;
  if (erase && !store.journal && status == CONFIG_EMPTY) return CONFIG_FULL;
  if (!configuration_write_permitted()) return CONFIG_CONTEXT_ERROR;
  if (HAL_FLASH_Unlock() != HAL_OK) return finish_write(CONFIG_UNLOCK_ERROR);

  status = erase ? erase_page(page->start) : append_record(page, sequence, value);
  if (status == CONFIG_OK && !repairing) status = CONFIG_PENDING;
  return finish_write(status);
}
