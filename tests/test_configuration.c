#include "configuration_mock.h"
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <setjmp.h>
#include <stdio.h>
#include <string.h>

/* Independent on-flash format oracle. Never share the encoder with production. */
enum {
  WORDS = 1024, RECORD = 8, CAPACITY = WORDS / RECORD,
  A = 0, B = 1, OLD = 0x64, NEW = 0x10
};
typedef uint16_t Page[WORDS];

static uint16_t crc(const uint16_t *record)
{
  uint32_t c = 0xFFFFU;
  for (unsigned i = 0; i < 12; ++i) {
    const unsigned byte = (record[i / 2] >> (8U * (i % 2U))) & 0xFFU;
    c ^= byte << 8;
    for (unsigned b = 0; b < 8; ++b) {
      c = (c << 1) ^ ((c & 0x8000U) ? 0x1021U : 0U);
    }
  }
  return (uint16_t)c;
}

static void encode(uint16_t *r, uint32_t seq, uint16_t mask)
{
  r[0] = 0xC35A;
  r[1] = 0x0100;
  r[2] = (uint16_t)seq;
  r[3] = (uint16_t)(seq >> 16);
  r[4] = mask;
  r[5] = (uint16_t)~mask;
  r[6] = crc(r);
  r[7] = 0;
}

enum Failure {
  NONE, UNLOCK, LOCK, LOCK_BIT, PROGRAM, READBACK,
  ERASE, ERASE_PAGE, PARTIAL_ERASE, POWER_DURING, POWER_AFTER
};
static Page pages[2];
uint32_t IMAGE_END, CONFIG_START;
FLASH_TypeDef flash_registers;
static uint32_t kib, start, ipsr;
static unsigned reads, writes, unlocks, locks, erases[2], deny_after;
static enum Failure failure;
static unsigned fail_at;
static jmp_buf power_cut;

static unsigned mutations(void)
{
  return writes + erases[A] + erases[B];
}

bool configuration_write_permitted(void)
{
  return mutations() < deny_after;
}

/* Reset all volatile HAL state, preserving only addresses and flash contents. */
static void restart(void)
{
  FLASH->CR = FLASH_CR_LOCK;
  reads = writes = unlocks = locks = erases[A] = erases[B] = ipsr = 0;
  failure = NONE;
  fail_at = 1;
  deny_after = UINT32_MAX;
}

static void setup(uint32_t size, unsigned legacy_entries)
{
  assert(legacy_entries <= WORDS);
  kib = size;
  start = FLASH_BASE + kib * 1024U - 2U * FLASH_PAGE_SIZE;
  IMAGE_END = FLASH_BASE + 0x9000U;
  CONFIG_START = 0x0803F000U;
  restart();
  memset(pages, 0xFF, sizeof(pages));
  for (unsigned i = 0; i < legacy_entries; ++i) pages[B][i] = OLD;
}

uint32_t LL_GetFlashSize(void) { return kib; }
uint32_t __get_IPSR(void) { return ipsr; }

static uint16_t *slot(uint32_t address)
{
  assert(address >= start && address < start + sizeof(pages));
  assert((address & 1U) == 0);
  unsigned index = (address - start) / 2U;
  return &pages[index / WORDS][index % WORDS];
}

uint16_t read_halfword(uint32_t address)
{
  ++reads;
  return *slot(address);
}

HAL_StatusTypeDef HAL_FLASH_Unlock(void)
{
  ++unlocks;
  assert(FLASH->CR == FLASH_CR_LOCK);
  FLASH->CR = 0;
  return failure == UNLOCK ? HAL_ERROR : HAL_OK;
}

HAL_StatusTypeDef HAL_FLASH_Lock(void)
{
  ++locks;
  if (locks == 1 && (failure == LOCK || failure == LOCK_BIT)) {
    return failure == LOCK ? HAL_ERROR : HAL_OK;
  }
  FLASH->CR = FLASH_CR_LOCK;
  return HAL_OK;
}

HAL_StatusTypeDef HAL_FLASH_Program(uint32_t type, uint32_t address, uint64_t value)
{
  assert(!ipsr && FLASH->CR == 0 && type == FLASH_TYPEPROGRAM_HALFWORD);
  uint16_t *word = slot(address);
  assert(*word == UINT16_MAX && value <= UINT16_MAX);
  ++writes;
  if (mutations() == fail_at) {
    if (failure == PROGRAM) return HAL_ERROR;
    if (failure == READBACK) return HAL_OK;  /* falsely successful write */
    if (failure == POWER_DURING) {
      /* Leave one of the programmed bits high in the interrupted halfword. */
      assert(value != UINT16_MAX);
      *word = (uint16_t)(value | (value + 1U));
      longjmp(power_cut, 1);
    }
  }
  *word = (uint16_t)value;
  if (failure == POWER_AFTER && mutations() == fail_at) longjmp(power_cut, 1);
  return HAL_OK;
}

HAL_StatusTypeDef HAL_FLASHEx_Erase(FLASH_EraseInitTypeDef *request, uint32_t *error_page)
{
  assert(!ipsr && FLASH->CR == 0 && request->TypeErase == FLASH_TYPEERASE_PAGES);
  assert(request->NbPages == 1 && request->PageAddress % FLASH_PAGE_SIZE == 0);
  uint16_t *target = slot(request->PageAddress);
  const unsigned page = target == pages[A] ? A : B;
  assert(target == pages[page]);
  ++erases[page];
  if (mutations() == fail_at && (failure == ERASE || failure == ERASE_PAGE)) {
    *error_page = request->PageAddress;
    return failure == ERASE ? HAL_ERROR : HAL_OK;
  }
  *error_page = UINT32_MAX;
  if (failure == POWER_DURING && mutations() == fail_at) {
    memset(target, 0xFF, sizeof(Page) / 2U);
    longjmp(power_cut, 1);
  }
  memset(target, 0xFF, sizeof(Page));
  if (mutations() == fail_at) {
    if (failure == POWER_AFTER) longjmp(power_cut, 1);
    if (failure == PARTIAL_ERASE) target[WORDS - 1] = 0xFFFE;
  }
  return HAL_OK;
}

static void expect_load(ConfigResult status, uint16_t expected)
{
  uint16_t value = UINT16_MAX;
  assert(configuration_load(&value) == status);
  assert(value == expected);
}

static ConfigResult step(uint16_t mask)
{
  const unsigned old_writes = writes;
  const unsigned old_erases = erases[A] + erases[B];
  ConfigResult result = configuration_save(mask);
  assert(FLASH->CR == FLASH_CR_LOCK);
  /* Each maintenance checkpoint allows one erase OR one record program. */
  assert(writes - old_writes <= RECORD);
  if (erases[A] + erases[B] != old_erases) {
    assert(erases[A] + erases[B] == old_erases + 1 && writes == old_writes);
  }
  return result;
}

static ConfigResult save(uint16_t mask)
{
  for (unsigned i = 0; i < 4; ++i) {
    ConfigResult result = step(mask);
    if (result != CONFIG_PENDING) return result;
  }
  assert(0 && "save did not finish in four maintenance checkpoints");
  return CONFIG_PENDING;
}

static void expect_copy(unsigned page, unsigned index, uint32_t seq, uint16_t value)
{
  uint16_t expected[RECORD];
  assert(page < 2 && index < CAPACITY);
  encode(expected, seq, value);
  assert(memcmp(&pages[page][index * RECORD], expected, sizeof(expected)) == 0);
}

static void test_migration(void)
{
  for (unsigned n = 0; n <= WORDS; ++n) {
    setup(256, n);
    assert(start == 0x0803F000U && sizeof(Page) == 2048U);
    assert(start + sizeof(Page) == 0x0803F800U);
    assert(start + sizeof(pages) - 2U == 0x0803FFFEU);
    assert(start + sizeof(pages) == 0x08040000U);
    if (n) expect_load(CONFIG_OK, OLD);
    else expect_load(CONFIG_EMPTY, UINT16_MAX);
    Page before;
    memcpy(before, pages[B], sizeof(before));
    /* An explicit save also upgrades an unchanged legacy configuration. */
    const uint16_t requested = n % 2 ? OLD : NEW;
    assert(step(requested) == CONFIG_PENDING);
    assert(memcmp(before, pages[B], sizeof(before)) == 0);
    expect_copy(A, 0, 1, requested);
    expect_load(CONFIG_RECOVERED, requested);
    assert(save(requested) == CONFIG_OK);
    assert(erases[A] == 0 && erases[B] == (n ? 1U : 0U));
    expect_copy(B, 0, 1, requested);
    restart();
    expect_load(CONFIG_OK, requested);
    assert(step(requested) == CONFIG_OK && !unlocks && !mutations());
  }
}

static void test_layout(void)
{
  for (unsigned size = 64U; size <= 256U; size *= 2U) {
    setup(size, WORDS);
    IMAGE_END = start;
    assert(save(0) == CONFIG_OK);
    expect_load(CONFIG_OK, 0);
    IMAGE_END = start + 1U;
    restart();
    expect_load(CONFIG_LAYOUT_ERROR, UINT16_MAX);
    assert(step(NEW) == CONFIG_LAYOUT_ERROR && !reads && !unlocks);
  }
  setup(256, 0);
  CONFIG_START = start - FLASH_PAGE_SIZE;
  assert(step(OLD) == CONFIG_LAYOUT_ERROR);
  kib = 0;
  expect_load(CONFIG_LAYOUT_ERROR, UINT16_MAX);
  kib = UINT16_MAX;
  expect_load(CONFIG_LAYOUT_ERROR, UINT16_MAX);
  assert(!reads && !unlocks);
}

static void test_invalid(void)
{
  setup(256, 0);
  assert(configuration_load(NULL) == CONFIG_INVALID);
  for (unsigned bits = 0U; bits <= UINT16_MAX; ++bits) {
    uint16_t value = (uint16_t)bits;
    bool valid = (bits & 0xFF83U) == 0U;
    assert(configuration_valid(value) == valid);
    if (!valid) assert(step(value) == CONFIG_INVALID);
  }
  assert(!reads && !unlocks);
  pages[B][0] = 0xFF00U;
  expect_load(CONFIG_CORRUPT, UINT16_MAX);
  assert(step(OLD) == CONFIG_CORRUPT);
  pages[B][0] = OLD;
  pages[B][1] = 0xFF00U;
  expect_load(CONFIG_RECOVERED, OLD);
  pages[B][1] = UINT16_MAX;
  pages[B][2] = NEW;
  expect_load(CONFIG_CORRUPT, UINT16_MAX);
  assert(step(NEW) == CONFIG_CORRUPT);
  setup(256, 1);
  pages[A][0] = 0x1234U;  /* Unidentified contents in the newly reserved page. */
  expect_load(CONFIG_CORRUPT, UINT16_MAX);
  assert(step(NEW) == CONFIG_CORRUPT && !unlocks);

  /* Even recognizable incomplete records cannot authorize erasing a full
     page without a prior configuration anywhere. */
  setup(256, 0);
  for (unsigned i = 0; i < WORDS; i += RECORD) pages[A][i] = 0xC35A;
  expect_load(CONFIG_EMPTY, UINT16_MAX);
  assert(step(NEW) == CONFIG_FULL && !mutations());
}

static void test_initial_record_recognition(void)
{
  /* The first append cannot skip a slot or write beyond an erased header.
     Reject sparse data even when all of page B is erased. */
  for (unsigned i = 1; i < RECORD; ++i) {
    setup(256, 0);
    pages[A][i] = 0x1234U;
    expect_load(CONFIG_CORRUPT, UINT16_MAX);
    assert(step(NEW) == CONFIG_CORRUPT && !unlocks);
  }
  setup(256, 0);
  pages[A][RECORD] = 0xC35AU;
  expect_load(CONFIG_CORRUPT, UINT16_MAX);
  setup(256, 1);
  pages[A][0] = 0xC35BU;  /* Partial magic followed by programmed data. */
  pages[A][1] = 0x0100U;
  expect_load(CONFIG_CORRUPT, UINT16_MAX);
  setup(256, 0);
  encode(pages[A], 2U, NEW);
  pages[A][7] = UINT16_MAX;  /* A first append cannot start at generation 2. */
  expect_load(CONFIG_CORRUPT, UINT16_MAX);
  encode(pages[A], 1U, NEW);
  pages[A][6] ^= 1U;
  pages[A][7] = 1U;  /* A partial commit requires a verified CRC. */
  expect_load(CONFIG_CORRUPT, UINT16_MAX);

  /* Repeated interruptions can leave different prefixes. An inverse of
     0xffff is intentionally skipped when the requested feature mask is 0. */
  setup(256, 0);
  pages[A][0] = 0xC35BU;
  pages[A][RECORD] = 0xC35AU;
  encode(&pages[A][2 * RECORD], 1U, 0U);
  pages[A][3 * RECORD - 1] = 1U;
  expect_load(CONFIG_EMPTY, UINT16_MAX);
  assert(save(NEW) == CONFIG_OK);
  expect_load(CONFIG_OK, NEW);
  assert(!erases[A]);
}

static void test_corruption_and_wrap(void)
{
  uint16_t record[RECORD];
  encode(record, 1, OLD);
  assert(record[6] == 0x231CU);  /* CRC-16/CCITT-FALSE fixture */
  for (unsigned bit = 0; bit < 16 * RECORD; ++bit) {
    setup(256, 0);
    memcpy(pages[A], record, sizeof(record));
    memcpy(pages[B], record, sizeof(record));
    pages[A][bit / 16] ^= (uint16_t)(1U << (bit % 16));
    expect_load(CONFIG_RECOVERED, OLD);

    /* Lose A and keep only a damaged B journal. B occupies the legacy
       page, but its commit marker must never be loaded as a legacy 0. */
    memcpy(pages[B], pages[A], sizeof(record));
    memset(pages[A], 0xFF, sizeof(Page));
    expect_load(CONFIG_CORRUPT, UINT16_MAX);
    assert(step(NEW) == CONFIG_CORRUPT && !unlocks);
  }

  /* A matching CRC alone cannot validate an unknown version, reserved
     feature word or an inconsistent copy at the same sequence number. */
  setup(256, 0);
  encode(pages[A], 1, NEW);
  pages[A][1] = 0x0200;
  pages[A][6] = crc(pages[A]);
  expect_load(CONFIG_CORRUPT, UINT16_MAX);
  assert(step(OLD) == CONFIG_CORRUPT && !unlocks);
  encode(pages[A], 1, 1U);
  expect_load(CONFIG_CORRUPT, UINT16_MAX);
  encode(pages[A], 1, OLD);
  encode(pages[B], 1, NEW);
  expect_load(CONFIG_CORRUPT, UINT16_MAX);
  assert(step(NEW) == CONFIG_CORRUPT && !unlocks);
  encode(pages[B], 0x80000001U, NEW);
  expect_load(CONFIG_CORRUPT, UINT16_MAX);
  assert(step(NEW) == CONFIG_CORRUPT && !unlocks);

  encode(pages[A], UINT32_MAX, OLD);
  encode(pages[B], UINT32_MAX, OLD);
  assert(step(NEW) == CONFIG_PENDING);
  expect_copy(A, 1, 0, NEW);
  expect_load(CONFIG_RECOVERED, NEW);
  restart();
  assert(step(NEW) == CONFIG_OK);
  expect_copy(B, 1, 0, NEW);
  expect_load(CONFIG_OK, NEW);

  /* When both newest records are damaged, fall back to a prior valid generation. */
  pages[A][RECORD + 6] ^= 1U;
  pages[B][RECORD + 7] ^= 1U;
  expect_load(CONFIG_RECOVERED, OLD);

  /* Another request after an interrupted mirror must update the stale
     peer first, leaving the sole copy of the latest settings untouched. */
  setup(256, 0);
  assert(save(OLD) == CONFIG_OK);
  assert(step(NEW) == CONFIG_PENDING);
  restart();
  expect_load(CONFIG_RECOVERED, NEW);
  assert(step(0) == CONFIG_PENDING);
  expect_copy(A, 1, 2, NEW);
  expect_copy(B, 1, 3, 0);
  expect_load(CONFIG_RECOVERED, 0);
  assert(step(0) == CONFIG_OK);
  expect_copy(A, 2, 3, 0);
  expect_load(CONFIG_OK, 0);

  /* A wrap within a record can leave some halfwords at their erased
     value. Verify the encoder never burns through them unnecessarily. */
  setup(256, 0);
  encode(pages[A], UINT32_MAX - 1, OLD);
  encode(pages[B], UINT32_MAX - 1, OLD);
  assert(save(0) == CONFIG_OK);
  expect_copy(A, 1, UINT32_MAX, 0);
  expect_copy(B, 1, UINT32_MAX, 0);
  assert(writes == 2U * (RECORD - 3U));
}

static void test_wear(void)
{
  setup(256, 0);
  for (unsigned i = 0; i < 3U * CAPACITY + 1U; ++i) {
    uint16_t mask = i % 2 ? OLD : NEW;
    assert(save(mask) == CONFIG_OK);
    expect_load(CONFIG_OK, mask);
    for (unsigned page = A; page <= B; ++page) {
      assert(erases[page] == i / CAPACITY);
      expect_copy(page, i % CAPACITY, i + 1, mask);
    }
    unsigned unlocked = unlocks;
    assert(step(mask) == CONFIG_OK && unlocks == unlocked);
  }
}

static void test_context(void)
{
  setup(256, 1);
  ipsr = 16;
  assert(step(NEW) == CONFIG_CONTEXT_ERROR && !reads && !unlocks);
  /* Permission must still be checked before each halfword, including commit. */
  for (unsigned n = 0; n < RECORD; ++n) {
    setup(256, 1);
    deny_after = n;
    assert(step(NEW) == CONFIG_CONTEXT_ERROR);
    assert(writes == n && !erases[A] && !erases[B]);
    if (!n) assert(!unlocks);
    restart();
    expect_load(n ? CONFIG_RECOVERED : CONFIG_OK, OLD);
    assert(save(NEW) == CONFIG_OK);
    expect_load(CONFIG_OK, NEW);
  }
  setup(256, WORDS);
  assert(step(NEW) == CONFIG_PENDING);
  deny_after = mutations();
  assert(step(NEW) == CONFIG_CONTEXT_ERROR && !erases[B]);
  expect_load(CONFIG_RECOVERED, NEW);
}

/* A full journal on both pages forces two independent erase steps. */
static void setup_full(void)
{
  setup(256, 0);
  for (unsigned i = 0; i < CAPACITY; ++i) {
    encode(&pages[A][i * RECORD], i + 1, OLD);
    encode(&pages[B][i * RECORD], i + 1, OLD);
  }
}

static void test_failures(void)
{
  const struct { enum Failure fault; ConfigResult result; } cases[] = {
    {UNLOCK, CONFIG_UNLOCK_ERROR}, {LOCK, CONFIG_LOCK_ERROR},
    {LOCK_BIT, CONFIG_LOCK_ERROR}, {ERASE, CONFIG_ERASE_ERROR},
    {ERASE_PAGE, CONFIG_ERASE_ERROR}, {PARTIAL_ERASE, CONFIG_VERIFY_ERROR}
  };
  for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
    setup_full();
    failure = cases[i].fault;
    assert(step(NEW) == cases[i].result);
    assert(unlocks == 1 && locks != 0 && !writes && !erases[B]);
    expect_copy(B, CAPACITY - 1, CAPACITY, OLD);
  }
  for (unsigned n = 1; n <= 2U * RECORD; ++n) {
    for (unsigned readback = 0; readback < 2; ++readback) {
      setup(256, 0);
      encode(pages[A], 1, OLD);
      encode(pages[B], 1, OLD);
      failure = readback ? READBACK : PROGRAM;
      fail_at = n;
      assert(save(NEW) == (readback ? CONFIG_VERIFY_ERROR : CONFIG_PROGRAM_ERROR));
      assert(writes == n && locks == unlocks && !erases[A] && !erases[B]);
      restart();
      uint16_t value;
      ConfigResult status = configuration_load(&value);
      assert(status == CONFIG_OK || status == CONFIG_RECOVERED);
      assert(value == (n > RECORD ? NEW : OLD));
      assert(save(NEW) == CONFIG_OK);
      expect_load(CONFIG_OK, NEW);
    }
  }
}

enum Scenario { INITIAL, LEGACY, APPEND, ROLLOVER };

/* A power cut unwinds directly from inside a HAL operation, deliberately
   bypassing verification, relocking and all normal C return paths. */
static void cut_and_recover(enum Scenario scenario, unsigned event, enum Failure when)
{
  if (scenario == ROLLOVER) {
    setup_full();
  } else {
    setup(256, scenario == LEGACY ? WORDS : 0);
    if (scenario == APPEND) {
      encode(pages[A], 1, OLD);
      encode(pages[B], 1, OLD);
    }
  }
  failure = when;
  fail_at = event;
  if (setjmp(power_cut) == 0) {
    (void)save(NEW);
    assert(0 && "did not reach the requested cut point");
  }
  assert(mutations() == event);
  restart();

  const unsigned commit = RECORD + (scenario == ROLLOVER ? 1U : 0U);
  const bool committed = event > commit || (event == commit && when == POWER_AFTER);
  if (scenario == INITIAL && !committed) {
    expect_load(CONFIG_EMPTY, UINT16_MAX);
  } else {
    uint16_t value;
    ConfigResult result = configuration_load(&value);
    assert(result == CONFIG_OK || result == CONFIG_RECOVERED);
    assert(value == (committed ? NEW : OLD));
  }

  /* A normal retry must repair any missing peer and avoid reprogramming
     any previously used halfword. */
  assert(save(NEW) == CONFIG_OK);
  restart();
  expect_load(CONFIG_OK, NEW);
  for (unsigned page = A; page <= B; ++page) {
    Page backup;
    memcpy(backup, pages[page], sizeof(backup));
    memset(pages[page], 0xFF, sizeof(Page));
    expect_load(CONFIG_RECOVERED, NEW);
    memcpy(pages[page], backup, sizeof(backup));
  }
}

static void test_power_cuts(void)
{
  const struct { enum Scenario scenario; unsigned operations; } cases[] = {
    {INITIAL, 2U * RECORD}, {LEGACY, 2U * RECORD + 1U},
    {APPEND, 2U * RECORD}, {ROLLOVER, 2U * RECORD + 2U}
  };
  unsigned trials = 0;
  for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
    for (unsigned n = 1; n <= cases[i].operations; ++n) {
      cut_and_recover(cases[i].scenario, n, POWER_DURING);
      cut_and_recover(cases[i].scenario, n, POWER_AFTER);
      trials += 2;
    }
  }
  printf("Power loss: %u cuts across initial saves, migration, append and rollover passed\n", trials);
}

int main(void)
{
  test_migration();
  test_layout();
  test_invalid();
  test_initial_record_recognition();
  test_corruption_and_wrap();
  test_wear();
  test_context();
  test_failures();
  test_power_cuts();
  puts("Configuration: 1,025 legacy occupancies, masks, integrity, recovery, wear and HAL failures passed");
  return 0;
}
