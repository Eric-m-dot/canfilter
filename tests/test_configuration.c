#include "configuration_mock.h"
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <stdio.h>
#include <string.h>

enum { CAPACITY = 1024, SETTINGS_A = 0x64, SETTINGS_B = 0x10 };
enum Failure {
  NONE, UNLOCK, PROGRAM, TORN_WRITE, READBACK, LOCK, LOCK_BIT,
  ERASE, ERASE_PAGE, PARTIAL_ERASE
};

uint32_t IMAGE_END, CONFIG_START;
FLASH_TypeDef flash_registers;
static uint32_t kib, start, reads, writes, unlocks, locks, erases, ipsr;
static uint16_t slots[CAPACITY];
static enum Failure failure;
static bool allow_write = true;

bool configuration_write_permitted(void)
{
  return allow_write;
}

static void setup(uint32_t size, unsigned occupied)
{
  assert(occupied <= CAPACITY);
  kib = size;
  start = FLASH_BASE + kib * 1024U - FLASH_PAGE_SIZE;
  IMAGE_END = FLASH_BASE + 0x9000U;
  CONFIG_START = 0x0803F800U;
  FLASH->CR = FLASH_CR_LOCK;
  reads = writes = unlocks = locks = erases = ipsr = 0U;
  failure = NONE;
  memset(slots, 0xFF, sizeof(slots));
  for (unsigned i = 0U; i < occupied; ++i) {
    slots[i] = SETTINGS_A;
  }
}

uint32_t LL_GetFlashSize(void)
{
  return kib;
}

uint32_t __get_IPSR(void)
{
  return ipsr;
}

static unsigned index_of(uint32_t address)
{
  assert(address >= start && address < start + sizeof(slots));
  assert((address & 1U) == 0U);
  return (address - start) / 2U;
}

uint16_t read_halfword(uint32_t address)
{
  ++reads;
  return slots[index_of(address)];
}

HAL_StatusTypeDef HAL_FLASH_Unlock(void)
{
  ++unlocks;
  assert(FLASH->CR == FLASH_CR_LOCK);
  FLASH->CR = 0U;
  return failure == UNLOCK ? HAL_ERROR : HAL_OK;
}

HAL_StatusTypeDef HAL_FLASH_Lock(void)
{
  ++locks;
  if (locks == 1U && (failure == LOCK || failure == LOCK_BIT)) {
    return failure == LOCK ? HAL_ERROR : HAL_OK;
  }
  FLASH->CR = FLASH_CR_LOCK;
  return HAL_OK;
}

HAL_StatusTypeDef HAL_FLASH_Program(uint32_t type, uint32_t address, uint64_t value)
{
  ++writes;
  assert(FLASH->CR == 0U && type == FLASH_TYPEPROGRAM_HALFWORD);
  unsigned index = index_of(address);
  assert(slots[index] == UINT16_MAX && value <= UINT16_MAX);
  if (failure == PROGRAM) {
    return HAL_ERROR;
  }
  if (failure == TORN_WRITE) {
    slots[index] = 0xFFFEU;
    return HAL_ERROR;
  }
  if (failure != READBACK) {
    slots[index] = (uint16_t)value;
  }
  return HAL_OK;
}

HAL_StatusTypeDef HAL_FLASHEx_Erase(FLASH_EraseInitTypeDef *request, uint32_t *error_page)
{
  ++erases;
  assert(FLASH->CR == 0U && request->TypeErase == FLASH_TYPEERASE_PAGES);
  assert(request->PageAddress == start && request->NbPages == 1U);
  if (failure == ERASE || failure == ERASE_PAGE) {
    *error_page = start;
    return failure == ERASE ? HAL_ERROR : HAL_OK;
  }
  *error_page = UINT32_MAX;
  memset(slots, 0xFF, sizeof(slots));
  if (failure == PARTIAL_ERASE) {
    slots[CAPACITY - 1] = SETTINGS_A;
  }
  return HAL_OK;
}

static void expect_load(ConfigResult status, uint16_t expected)
{
  uint16_t value = UINT16_MAX;
  assert(configuration_load(&value) == status);
  assert(value == expected);
}

static void test_occupancy(void)
{
  for (unsigned n = 0U; n <= CAPACITY; ++n) {
    setup(256U, n);
    assert(start == 0x0803F800U && sizeof(slots) == 2048U);
    assert(start + sizeof(slots) - 2U == 0x0803FFFEU);
    assert(start + sizeof(slots) == 0x08040000U);
    if (n == 0U) {
      expect_load(CONFIG_EMPTY, UINT16_MAX);
    } else {
      expect_load(CONFIG_OK, SETTINGS_A);
      assert(configuration_save(SETTINGS_A) == CONFIG_OK);
      assert(unlocks == 0U && writes == 0U);
    }
    if (n == CAPACITY) {
      assert(configuration_save(SETTINGS_B) == CONFIG_FULL);
      assert(writes == 0U && unlocks == 0U);
      expect_load(CONFIG_OK, SETTINGS_A);
    } else {
      assert(configuration_save(SETTINGS_B) == CONFIG_OK);
      assert(slots[n] == SETTINGS_B && writes == 1U);
      expect_load(CONFIG_OK, SETTINGS_B);
    }
    assert(erases == 0U && FLASH->CR == FLASH_CR_LOCK);
  }
}

static void test_layout(void)
{
  for (unsigned size = 64U; size <= 256U; size *= 2U) {
    setup(size, CAPACITY - 1U);
    IMAGE_END = start;
    assert(configuration_save(0U) == CONFIG_OK);
    expect_load(CONFIG_OK, 0U);
    IMAGE_END = start + 1U;
    reads = 0U;
    expect_load(CONFIG_LAYOUT_ERROR, UINT16_MAX);
    assert(configuration_save(SETTINGS_B) == CONFIG_LAYOUT_ERROR);
    assert(reads == 0U && writes == 1U);
  }
  setup(256U, 0U);
  CONFIG_START = start - FLASH_PAGE_SIZE;
  assert(configuration_save(SETTINGS_A) == CONFIG_LAYOUT_ERROR);
  kib = 0U;
  expect_load(CONFIG_LAYOUT_ERROR, UINT16_MAX);
  kib = UINT16_MAX;
  expect_load(CONFIG_LAYOUT_ERROR, UINT16_MAX);
  assert(reads == 0U && unlocks == 0U);
}

static void test_invalid(void)
{
  setup(256U, 0U);
  assert(configuration_load(NULL) == CONFIG_INVALID);
  for (unsigned bits = 0U; bits <= UINT16_MAX; ++bits) {
    uint16_t value = (uint16_t)bits;
    bool valid = (bits & 0xFF83U) == 0U;
    assert(configuration_valid(value) == valid);
    if (!valid) {
      assert(configuration_save(value) == CONFIG_INVALID);
    }
  }
  assert(reads == 0U && writes == 0U && unlocks == 0U);
  slots[0] = 0xFF00U;
  expect_load(CONFIG_CORRUPT, UINT16_MAX);
  assert(configuration_save(SETTINGS_A) == CONFIG_CORRUPT);
  slots[0] = SETTINGS_A;
  slots[2] = SETTINGS_B;
  expect_load(CONFIG_CORRUPT, UINT16_MAX);
  assert(configuration_save(SETTINGS_B) == CONFIG_CORRUPT);
  assert(unlocks == 0U);
}

static void test_save_failures(void)
{
  const struct { enum Failure fault; ConfigResult result; } cases[] = {
    {UNLOCK, CONFIG_UNLOCK_ERROR}, {PROGRAM, CONFIG_PROGRAM_ERROR},
    {READBACK, CONFIG_VERIFY_ERROR}, {LOCK, CONFIG_LOCK_ERROR},
    {LOCK_BIT, CONFIG_LOCK_ERROR}, {TORN_WRITE, CONFIG_PROGRAM_ERROR}
  };
  for (unsigned i = 0U; i < sizeof(cases) / sizeof(cases[0]); ++i) {
    setup(256U, 1U);
    failure = cases[i].fault;
    assert(configuration_save(SETTINGS_B) == cases[i].result);
    assert(unlocks == 1U && locks != 0U && FLASH->CR == FLASH_CR_LOCK);
    assert(slots[0] == SETTINGS_A && erases == 0U);
    if (failure == TORN_WRITE) {
      expect_load(CONFIG_RECOVERED, SETTINGS_A);
      failure = NONE;
      assert(configuration_save(SETTINGS_B) == CONFIG_OK);
      assert(slots[2] == SETTINGS_B);
      expect_load(CONFIG_OK, SETTINGS_B);
    } else if (failure == LOCK || failure == LOCK_BIT) {
      expect_load(CONFIG_OK, SETTINGS_B);
    } else {
      expect_load(CONFIG_OK, SETTINGS_A);
    }
  }
}

static void test_interrupt_rejected(void)
{
  setup(256U, 1U);
  ipsr = 16U;
  assert(configuration_save(SETTINGS_B) == CONFIG_CONTEXT_ERROR);
  assert(reads == 0U && unlocks == 0U && writes == 0U && erases == 0U);
  ipsr = 0U;
  assert(configuration_save(SETTINGS_B) == CONFIG_OK);
}

/* Rebuild the HAL fixture from a raw flash snapshot. A reset itself has no
 * effect on programmed slots, regardless of whether power or IWDG caused it. */
static void restart_with_retained_flash(void)
{
  uint16_t image[CAPACITY];
  memcpy(image, slots, sizeof(image));
  setup(kib, 0U);
  memcpy(slots, image, sizeof(slots));
}

static void test_restart(void)
{
  setup(256U, CAPACITY - 2U);
  assert(configuration_save(SETTINGS_B) == CONFIG_OK);
  restart_with_retained_flash();
  expect_load(CONFIG_OK, SETTINGS_B);
  failure = TORN_WRITE;
  assert(configuration_save(SETTINGS_A) == CONFIG_PROGRAM_ERROR);
  restart_with_retained_flash();
  expect_load(CONFIG_RECOVERED, SETTINGS_B);
  assert(configuration_save(SETTINGS_A) == CONFIG_FULL);
  assert(writes == 0U && erases == 0U && unlocks == 0U);
}

/* Host-only model of erase/reprogram on a full single page. There is no
 * equivalent erase path in the application because it can lose all settings. */
static ConfigResult configuration_rollover_offline(uint16_t value)
{
  assert(configuration_save(value) == CONFIG_FULL);
  FLASH_EraseInitTypeDef request = {
    .TypeErase = FLASH_TYPEERASE_PAGES, .PageAddress = start, .NbPages = 1U
  };
  uint32_t error_page = 0U;
  ConfigResult status = CONFIG_UNLOCK_ERROR;
  if (HAL_FLASH_Unlock() == HAL_OK) {
    status = HAL_FLASHEx_Erase(&request, &error_page) == HAL_OK && error_page == UINT32_MAX
             ? CONFIG_OK : CONFIG_ERASE_ERROR;
  }
  if (HAL_FLASH_Lock() != HAL_OK || (FLASH->CR & FLASH_CR_LOCK) == 0U) {
    return CONFIG_LOCK_ERROR;
  }
  if (status != CONFIG_OK) {
    return status;
  }
  uint16_t last;
  if (configuration_load(&last) != CONFIG_EMPTY) {
    return CONFIG_VERIFY_ERROR;
  }
  return configuration_save(value);
}

static void test_offline_rollover(void)
{
  const struct { enum Failure fault; ConfigResult result; } cases[] = {
    {NONE, CONFIG_OK}, {UNLOCK, CONFIG_UNLOCK_ERROR}, {ERASE, CONFIG_ERASE_ERROR},
    {ERASE_PAGE, CONFIG_ERASE_ERROR}, {PARTIAL_ERASE, CONFIG_VERIFY_ERROR},
    {PROGRAM, CONFIG_PROGRAM_ERROR}
  };
  for (unsigned i = 0U; i < sizeof(cases) / sizeof(cases[0]); ++i) {
    setup(256U, CAPACITY);
    failure = cases[i].fault;
    assert(configuration_rollover_offline(SETTINGS_B) == cases[i].result);
    assert(FLASH->CR == FLASH_CR_LOCK);
    if (failure == NONE) {
      assert(erases == 1U && writes == 1U && slots[0] == SETTINGS_B);
      expect_load(CONFIG_OK, SETTINGS_B);
    } else if (failure == PROGRAM) {
      /* This loss of the sole copy is why the application refuses rollover. */
      expect_load(CONFIG_EMPTY, UINT16_MAX);
    } else {
      assert(writes == 0U);
    }
  }
}

int main(void)
{
  setup(256U, 1U);
  allow_write = false;
  assert(configuration_save(SETTINGS_B) == CONFIG_CONTEXT_ERROR);
  assert(!unlocks && !writes);
  allow_write = true;
  test_occupancy();
  test_layout();
  test_invalid();
  test_save_failures();
  test_interrupt_rejected();
  test_restart();
  test_offline_rollover();
  puts("Configuration: 1,025 occupancy levels, layout, feature masks, failures and offline rollover passed");
  return 0;
}
