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

static void restart(void)
{
  FLASH->CR = FLASH_CR_LOCK;
  uint16_t initial = 0x64;
  ConfigResult loaded = configuration_load(&initial);
  operation_start(&op, initial, loaded, 1);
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

int main(void)
{
  memset(memory, 0xFF, sizeof(memory));
  memory[1024] = 0x64; /* Legacy B */
  restart();
  operation_request(&op, F_FORCE_PASSTHRU, 1, 3000);
  assert(!programs && !erases && op.mode == STATE_NORMAL);
  checkpoint(3010);
  assert(op.result == SAVE_PENDING && op.features == 0x64);
  operation_request(&op, 0, 0, 3011);
  assert(op.requested == F_FORCE_PASSTHRU && op.sequence == 1);
  assert(!maintenance_begin(&op, 3020, true, false)); /* diagnostic poll */
  assert(op.mode == STATE_MAINTENANCE && !erases);
  fail_erase = true;
  checkpoint(3030);
  assert(op.result == CONFIG_ERASE_ERROR && op.mode == STATE_NORMAL);
  assert(memory[1024] == 0x64);
  restart();
  assert(op.loaded == CONFIG_RECOVERED && op.mode == STATE_PASSTHROUGH);
  operation_request(&op, F_FORCE_PASSTHRU, 1, 3000);
  checkpoint(3010);
  assert(op.mode == STATE_MAINTENANCE && memory[1024] == UINT16_MAX);
  checkpoint(3020);
  assert(op.result == CONFIG_OK && op.mode == STATE_PASSTHROUGH);
  restart();
  assert(op.loaded == CONFIG_OK && op.mode == STATE_PASSTHROUGH);

  operation_request(&op, 0x64, 1, 3000);
  checkpoint(3010);
  op.traffic_seen = true;
  assert(!maintenance_begin(&op, 3020, true, true));
  assert(op.mode == STATE_PASSTHROUGH && op.result == SAVE_DENIED);
  restart();
  assert(op.loaded == CONFIG_RECOVERED && op.features == 0x64);
  operation_request(&op, 0x64, 1, 3000);
  checkpoint(3010);
  assert(op.result == CONFIG_OK && op.steps == 1);

  /* A bench window or health failure cannot become a later surprise write. */
  unsigned previous = programs;
  operation_request(&op, 0, 1, 3000);
  assert(!maintenance_begin(&op, 3000 + MAINTENANCE_REQUEST_MS, true, true));
  assert(op.result == SAVE_DENIED);
  operation_request(&op, 0, 1, 4000);
  assert(!maintenance_begin(&op, 4010, false, true));
  assert(!maintenance_begin(&op, 4020, true, true));
  assert(op.mode == STATE_NORMAL && programs == previous);
  operation_request(&op, 0, 1, 5000);
  permit = false;
  checkpoint(5010);
  assert(op.result == CONFIG_CONTEXT_ERROR && programs == previous);

  operation_request(&op, 0, 1, 5500);
  assert(maintenance_begin(&op, 5510, true, true));
  op.mode = STATE_FAULT;
  maintenance_finish(&op, CONFIG_OK);
  assert(!maintenance_begin(&op, 5520, true, true));
  assert(op.mode == STATE_FAULT && op.features == 0x64);
  restart();
  operation_request(&op, 0, 1, 3000);
  for (unsigned i = 0; i < MAINTENANCE_MAX_STEPS; ++i) {
    assert(maintenance_begin(&op, 3010 + 10 * i, true, true));
    maintenance_finish(&op, CONFIG_PENDING);
  }
  assert(op.result == CONFIG_VERIFY_ERROR && op.mode == STATE_NORMAL);
  puts("Maintenance: staged migration, rejection, interruption and mirror repair passed");
  return 0;
}
