/* Exercise the real settings journal and the operating state machine together. */
#include "configuration_mock.h"
#include "maintenance.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

uint32_t IMAGE_END = FLASH_BASE + 0x9000U, CONFIG_START = 0x0803F000U;
FLASH_TypeDef flash_registers;
static uint16_t memory[2048];
static Operation op;
static bool permit, fail_erase;
static unsigned programs, erases;

/* Retain legacy storage coverage even when old features cannot be active. */
#ifdef CANFILTER_ACC_REFERENCE
enum { NORMAL_MASK = 0x64U, ALTERNATE_MASK = F_FORCE_PASSTHRU };
#define ALTERNATE_MODE STATE_PASSTHROUGH
#else
enum { NORMAL_MASK = STOCK_PROFILE, ALTERNATE_MASK = FILTER_PROFILE };
#define ALTERNATE_MODE STATE_NORMAL
#endif

uint32_t LL_GetFlashSize(void) { return 256U; }
uint32_t __get_IPSR(void) { return 0; }
bool configuration_write_permitted(void)
{
  return permit && op.mode == STATE_MAINTENANCE && !op.traffic_seen;
}
static uint16_t *word(uint32_t address)
{
  assert(address >= CONFIG_START && address - CONFIG_START < sizeof(memory));
  return &memory[(address - CONFIG_START) / 2U];
}
uint16_t read_halfword(uint32_t address) { return *word(address); }
HAL_StatusTypeDef HAL_FLASH_Unlock(void)
{
  assert(configuration_write_permitted() && FLASH->CR == FLASH_CR_LOCK);
  FLASH->CR = 0;
  return HAL_OK;
}
HAL_StatusTypeDef HAL_FLASH_Lock(void)
{
  FLASH->CR = FLASH_CR_LOCK;
  return HAL_OK;
}
HAL_StatusTypeDef HAL_FLASH_Program(uint32_t type, uint32_t address, uint64_t value)
{
  assert(configuration_write_permitted() && type == FLASH_TYPEPROGRAM_HALFWORD);
  assert(FLASH->CR == 0 && *word(address) == UINT16_MAX);
  *word(address) = (uint16_t)value;
  ++programs;
  return HAL_OK;
}
HAL_StatusTypeDef HAL_FLASHEx_Erase(FLASH_EraseInitTypeDef *request, uint32_t *error)
{
  assert(configuration_write_permitted() && FLASH->CR == 0);
  ++erases;
  if (fail_erase) return HAL_ERROR;
  *error = UINT32_MAX;
  memset(word(request->PageAddress), 0xFF, FLASH_PAGE_SIZE);
  return HAL_OK;
}

static void restart(uint8_t boots)
{
  FLASH->CR = FLASH_CR_LOCK;
  uint16_t initial = NORMAL_MASK;
  ConfigResult loaded = configuration_load(&initial);
  operation_start(&op, initial, loaded, boots);
  permit = true;
  fail_erase = false;
}

static void checkpoint(uint32_t now)
{
  unsigned old_erases = erases, old_programs = programs;
  assert(maintenance_begin(&op, now, true, true));
  assert(op.mode == STATE_MAINTENANCE && op.result == SAVE_PENDING);
  ConfigResult result = configuration_save(op.requested);
  assert(FLASH->CR == FLASH_CR_LOCK);
  assert(erases == old_erases || programs == old_programs);
  maintenance_finish(&op, result);
}

static void check_fault_rejection(uint16_t saved)
{
  for (uint8_t persist = 0; persist <= 1; ++persist) {
    operation_request(&op, saved == NORMAL_MASK ? ALTERNATE_MASK : NORMAL_MASK, persist, 3100);
    assert(op.result == SAVE_DENIED && op.mode == STATE_FAULT);
    assert(!maintenance_begin(&op, 3110, true, true));
    assert(op.features == saved && !configuration_write_permitted());
  }
}

static void test_fatal_results(void)
{
  const ConfigResult errors[] = {CONFIG_LOCK_ERROR, CONFIG_LAYOUT_ERROR, CONFIG_CORRUPT};
  const uint16_t modes[] = {NORMAL_MASK, ALTERNATE_MASK};
  for (unsigned i = 0; i < sizeof(errors) / sizeof(errors[0]); ++i) {
    for (unsigned j = 0; j < sizeof(modes) / sizeof(modes[0]); ++j) {
      operation_start(&op, modes[j], CONFIG_OK, 1);
      operation_request(&op, modes[1U - j], 1, 3000);
      assert(maintenance_begin(&op, 3010, true, true));
      maintenance_finish(&op, errors[i]);
      assert(op.result == errors[i] && op.mode == STATE_FAULT);
      check_fault_rejection(modes[j]);
    }
  }
}

static void test_reset_persistence(void)
{
  /* Model the bootstub count, retaining only the mock flash across boots.
   * The first watchdog reset interrupts a save between the two copies. */
  memset(memory, 0xFF, sizeof(memory));
  restart(1);
  operation_request(&op, ALTERNATE_MASK, 1, 3000);
  checkpoint(3010);
  assert(op.result == SAVE_PENDING && op.mode == STATE_MAINTENANCE);
  restart(2);
  assert(op.loaded == CONFIG_RECOVERED && op.features == ALTERNATE_MASK);
  assert(op.result == SAVE_NONE && op.mode == ALTERNATE_MODE);
  operation_request(&op, ALTERNATE_MASK, 1, 3000);
  checkpoint(3010);
  assert(op.result == CONFIG_OK);

  unsigned writes = programs, cleared = erases;
  for (uint8_t boots = 3; boots <= CRASH_THRS_PASSTHRU; ++boots) {
    operation_request(&op, 0, 0, 3100);
    assert(op.mode == STATE_NORMAL && op.result == SAVE_TEMPORARY);
    restart(boots);
    assert(op.loaded == CONFIG_OK && op.features == ALTERNATE_MASK);
    assert(op.mode == (boots < CRASH_THRS_PASSTHRU ? ALTERNATE_MODE : STATE_FAULT));
    assert(op.result == SAVE_NONE && op.steps == 0);
  }
  check_fault_rejection(ALTERNATE_MASK);
  restart(1);  /* Cold boot clears the simulated crash count. */
  assert(op.loaded == CONFIG_OK && op.features == ALTERNATE_MASK);
  assert(op.mode == ALTERNATE_MODE && programs == writes && erases == cleared);
}

#ifndef CANFILTER_ACC_REFERENCE
static void test_diagnostic_persistence(void)
{
  memset(memory, 0xFF, sizeof(memory));
  memory[1024] = F_FORCE_PASSTHRU;  /* A previously persisted diagnostic setting */
  unsigned writes = programs, cleared = erases;
  restart(1);
  assert(op.loaded == CONFIG_OK && op.features == STOCK_PROFILE && op.mode == STATE_NORMAL);
  assert(!persistent_profile(F_FORCE_PASSTHRU));
  assert(persistent_profile(STOCK_PROFILE) && persistent_profile(FILTER_PROFILE));
  for (unsigned i = 0; i < 2; ++i) {
    uint16_t desired = i ? STOCK_PROFILE : FILTER_PROFILE;
    operation_request(&op, F_FORCE_PASSTHRU, 1, BENCH_SETTLE_MS);
    assert(op.result == SAVE_DENIED && !maintenance_begin(&op, 3010, true, true));
    operation_request(&op, F_FORCE_PASSTHRU, 0, 3100);
    assert(op.result == SAVE_TEMPORARY && op.mode == STATE_PASSTHROUGH);
    assert(programs == writes && erases == cleared);
    restart(1);
    assert(op.mode == STATE_NORMAL && op.features != desired && op.result == SAVE_NONE);
    operation_request(&op, F_FORCE_PASSTHRU, 0, 3100);
    operation_request(&op, desired, 1, 3200);
    for (unsigned t = 3210; op.result == SAVE_PENDING; t += 10) checkpoint(t);
    assert(op.result == CONFIG_OK && op.features == desired && op.mode == STATE_NORMAL);
    restart(1);
    assert(op.loaded == CONFIG_OK && op.features == desired && op.mode == STATE_NORMAL);
    writes = programs;
    cleared = erases;
  }
}

static void test_filter_profile(void)
{
  memset(memory, 0xFF, sizeof(memory));
  restart(1);
  assert(op.loaded == CONFIG_EMPTY && op.mode == STATE_NORMAL);
  operation_request(&op, FILTER_PROFILE, 0, BENCH_SETTLE_MS - 1U);
  assert(op.result == SAVE_DENIED);
  operation_request(&op, FILTER_PROFILE, 1, BENCH_SETTLE_MS);
  checkpoint(BENCH_SETTLE_MS + 10U);
  checkpoint(BENCH_SETTLE_MS + 20U);
  assert(op.result == CONFIG_OK && op.features == FILTER_PROFILE);
  restart(1);
  assert(op.loaded == CONFIG_OK && op.features == FILTER_PROFILE && op.mode == STATE_NORMAL);
  operation_request(&op, 0, 0, BENCH_END_MS);
  assert(op.result == SAVE_DENIED && op.features == FILTER_PROFILE);
  restart(1);
  operation_request(&op, 0, 0, BENCH_SETTLE_MS);
  assert(op.result == SAVE_TEMPORARY && op.features == 0U);
  op.traffic_seen = true;
  operation_request(&op, FILTER_PROFILE, 0, BENCH_SETTLE_MS + 1U);
  assert(op.result == SAVE_DENIED && op.features == 0U);
  restart(1);
  op.traffic_seen = true;
  operation_request(&op, F_FORCE_PASSTHRU, 0, BENCH_SETTLE_MS);
  assert(op.result == SAVE_DENIED && op.features == FILTER_PROFILE);
}
#endif

int main(void)
{
  memset(memory, 0xFF, sizeof(memory));
  memory[1024] = 0x64; /* Legacy B */
  restart(1);
  assert(op.features == NORMAL_MASK && !programs && !erases);
#ifndef CANFILTER_ACC_REFERENCE
  operation_request(&op, 0x64, 1, 3000);
  assert(op.result == SAVE_DENIED && !maintenance_begin(&op, 3010, true, true));
  assert(!programs && !erases && memory[1024] == 0x64);
  restart(1);
#endif
  operation_request(&op, ALTERNATE_MASK, 1, 3000);
  assert(!programs && !erases && op.mode == STATE_NORMAL);
  checkpoint(3010);
  assert(op.result == SAVE_PENDING && op.features == NORMAL_MASK);
  operation_request(&op, 0, 0, 3011);
  assert(op.requested == ALTERNATE_MASK && op.sequence == 1);
  assert(!maintenance_begin(&op, 3020, true, false)); /* diagnostic poll */
  assert(op.mode == STATE_MAINTENANCE && !erases);
  fail_erase = true;
  checkpoint(3030);
  assert(op.result == CONFIG_ERASE_ERROR && op.mode == STATE_NORMAL);
  assert(memory[1024] == 0x64);
  restart(1);
  assert(op.loaded == CONFIG_RECOVERED && op.mode == ALTERNATE_MODE && op.features == ALTERNATE_MASK);
  operation_request(&op, ALTERNATE_MASK, 1, 3000);
  checkpoint(3010);
  assert(op.mode == STATE_MAINTENANCE && memory[1024] == UINT16_MAX);
  checkpoint(3020);
  assert(op.result == CONFIG_OK && op.mode == ALTERNATE_MODE && op.features == ALTERNATE_MASK);
  restart(1);
  assert(op.loaded == CONFIG_OK && op.mode == ALTERNATE_MODE && op.features == ALTERNATE_MASK);

  operation_request(&op, NORMAL_MASK, 1, 3000);
  checkpoint(3010);
  op.traffic_seen = true;
  assert(!maintenance_begin(&op, 3020, true, true));
  assert(op.mode == ALTERNATE_MODE && op.features == ALTERNATE_MASK && op.result == SAVE_DENIED);
  restart(1);
  assert(op.loaded == CONFIG_RECOVERED && op.features == NORMAL_MASK);
  operation_request(&op, NORMAL_MASK, 1, 3000);
  checkpoint(3010);
  assert(op.result == CONFIG_OK && op.steps == 1);

  /* A bench window or health failure cannot become a later surprise write. */
  unsigned previous = programs;
  operation_request(&op, ALTERNATE_MASK, 1, 3000);
  assert(!maintenance_begin(&op, 3000 + MAINTENANCE_REQUEST_MS, true, true));
  assert(op.result == SAVE_DENIED);
  operation_request(&op, ALTERNATE_MASK, 1, 4000);
  assert(!maintenance_begin(&op, 4010, false, true));
  assert(!maintenance_begin(&op, 4020, true, true));
  assert(op.mode == STATE_NORMAL && programs == previous);
  /* Request a real change. Re-saving normal would take the no-write path. */
  operation_request(&op, ALTERNATE_MASK, 1, 5000);
  permit = false;
  checkpoint(5010);
  assert(op.result == CONFIG_CONTEXT_ERROR && programs == previous);

  operation_request(&op, ALTERNATE_MASK, 1, 5500);
  assert(maintenance_begin(&op, 5510, true, true));
  op.mode = STATE_FAULT;
  maintenance_finish(&op, CONFIG_OK);
  assert(!maintenance_begin(&op, 5520, true, true));
  assert(op.mode == STATE_FAULT && op.features == NORMAL_MASK);
  restart(1);
  operation_request(&op, ALTERNATE_MASK, 1, 3000);
  for (unsigned i = 0; i < MAINTENANCE_MAX_STEPS; ++i) {
    assert(maintenance_begin(&op, 3010 + 10 * i, true, true));
    maintenance_finish(&op, CONFIG_PENDING);
  }
  assert(op.result == CONFIG_VERIFY_ERROR && op.mode == STATE_NORMAL);
  test_fatal_results();
  test_reset_persistence();
#ifndef CANFILTER_ACC_REFERENCE
  test_filter_profile();
  test_diagnostic_persistence();
#endif
  puts("Maintenance: migration, rejection, fatal errors, mirror repair and reset persistence passed");
  return 0;
}
