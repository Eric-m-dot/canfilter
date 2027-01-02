/* Exercise the bootstub/application clock sequence without touching hardware. */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define HAL_OK 0
#define TICK_INT_PRIORITY 15U
#define LL_FLASH_LATENCY_2 2U
#define LL_RCC_PLLSOURCE_PLL2_DIV_5 5U
#define LL_RCC_PLL_MUL_9 9U
#define LL_RCC_HSE_PREDIV2_DIV_5 5U
#define LL_RCC_PLL2_MUL_8 8U
#define LL_RCC_SYSCLK_DIV_1 1U
#define LL_RCC_APB1_DIV_2 2U
#define LL_RCC_APB2_DIV_1 1U
#define LL_RCC_SYS_CLKSOURCE_PLL 2U
#define LL_RCC_SYS_CLKSOURCE_STATUS_PLL 8U

typedef enum { NONE, FLASH, HSE, LSI, PLL2, PLL, SYSCLK, INIT, INIT_TICK } Fault;
static struct {
  Fault fault;
  bool irq, initialized, tick_initialized, frozen, on_pll;
  bool enabled[SYSCLK + 1];
  unsigned polls[SYSCLK + 1], updates, pll_configs;
  uint32_t pll_hz, ahb, apb1, apb2, tick, tick_reads;
} hw;
static uint32_t SystemCoreClock;

static void SystemCoreClockUpdate(void)
{
  ++hw.updates;
  SystemCoreClock = hw.on_pll ? hw.pll_hz : 8000000U;
}

static int HAL_Init(void)
{
  assert(hw.updates == 1 && !hw.irq);
  assert(SystemCoreClock == (hw.on_pll ? hw.pll_hz : 8000000U));
  hw.initialized = hw.fault != INIT;
  return hw.initialized ? HAL_OK : 1;
}

static void enable_interrupts(void)
{
  assert(hw.initialized);
  hw.irq = true;
}

static int HAL_InitTick(uint32_t priority)
{
  assert(hw.irq && hw.on_pll && hw.updates == 2);
  assert(priority == TICK_INT_PRIORITY && SystemCoreClock == 72000000U);
  hw.tick_initialized = hw.fault != INIT_TICK;
  return hw.tick_initialized ? HAL_OK : 1;
}

static uint32_t HAL_GetTick(void);

/* Model a one-poll delay on every successful hardware transition. */
static bool ready(Fault stage)
{
  assert(hw.irq && hw.enabled[stage]);
  ++hw.polls[stage];
  return hw.fault != stage && hw.polls[stage] > 1;
}

static void LL_FLASH_SetLatency(uint32_t latency)
{
  assert(hw.irq && latency == LL_FLASH_LATENCY_2);
  hw.enabled[FLASH] = true;
}

static uint32_t LL_FLASH_GetLatency(void) { return ready(FLASH) ? LL_FLASH_LATENCY_2 : 0U; }
static void LL_RCC_HSE_Enable(void) { hw.enabled[HSE] = true; }
static bool LL_RCC_HSE_IsReady(void) { return ready(HSE); }
static void LL_RCC_LSI_Enable(void) { hw.enabled[LSI] = true; }
static bool LL_RCC_LSI_IsReady(void) { return ready(LSI); }

static void LL_RCC_PLL_ConfigDomain_SYS(uint32_t source, uint32_t multiplier)
{
  assert(!hw.on_pll && source == LL_RCC_PLLSOURCE_PLL2_DIV_5 && multiplier == LL_RCC_PLL_MUL_9);
  ++hw.pll_configs;
}

static void LL_RCC_PLL_ConfigDomain_PLL2(uint32_t divider, uint32_t multiplier)
{
  assert(!hw.on_pll && divider == LL_RCC_HSE_PREDIV2_DIV_5 && multiplier == LL_RCC_PLL2_MUL_8);
  ++hw.pll_configs;
}

static void LL_RCC_PLL2_Enable(void) { hw.enabled[PLL2] = true; }
static bool LL_RCC_PLL2_IsReady(void) { return ready(PLL2); }
static void LL_RCC_PLL_Enable(void) { hw.enabled[PLL] = true; }
static bool LL_RCC_PLL_IsReady(void) { return ready(PLL); }
static void LL_RCC_SetAHBPrescaler(uint32_t n) { hw.ahb = n; }
static void LL_RCC_SetAPB1Prescaler(uint32_t n) { hw.apb1 = n; }
static void LL_RCC_SetAPB2Prescaler(uint32_t n) { hw.apb2 = n; }
static uint32_t LL_RCC_GetAPB1Prescaler(void) { return hw.apb1; }
static uint32_t LL_RCC_GetAPB2Prescaler(void) { return hw.apb2; }

static void LL_RCC_SetSysClkSource(uint32_t source)
{
  assert(!hw.on_pll && source == LL_RCC_SYS_CLKSOURCE_PLL);
  assert(hw.pll_configs == 2 && hw.ahb == LL_RCC_SYSCLK_DIV_1);
  hw.enabled[SYSCLK] = true;
}

static uint32_t LL_RCC_GetSysClkSource(void)
{
  if (hw.enabled[SYSCLK] && ready(SYSCLK)) hw.on_pll = true;
  return hw.on_pll ? LL_RCC_SYS_CLKSOURCE_STATUS_PLL : 0U;
}

#include "startup_clock.h"

static uint32_t HAL_GetTick(void)
{
  assert(hw.irq);
  ++hw.tick_reads;
  /* Fail the test instead of hanging if the fallback poll bound is lost. */
  assert(hw.tick_reads < 3U * STARTUP_POLL_LIMIT);
  if (!hw.frozen) ++hw.tick;
  return hw.tick;
}

static void reset_clock(bool inherited, Fault fault)
{
  SystemCoreClock = 0;
  memset(&hw, 0, sizeof(hw));
  hw.fault = fault;
  hw.on_pll = inherited;
  hw.pll_hz = 72000000U;
  if (inherited) {
    hw.ahb = LL_RCC_SYSCLK_DIV_1;
    hw.apb1 = LL_RCC_APB1_DIV_2;
    hw.apb2 = LL_RCC_APB2_DIV_1;
  }
}

int main(void)
{
  reset_clock(false, NONE);
  hw.tick = UINT32_MAX - 1U;
  assert(startup_clock() && hw.irq && hw.tick_initialized && hw.tick < STARTUP_TIMEOUT_MS);
  for (unsigned stage = FLASH; stage <= SYSCLK; ++stage) assert(hw.polls[stage] == 2);

  reset_clock(true, NONE);
  assert(startup_clock() && hw.irq && hw.tick_initialized);
  assert(!hw.pll_configs && !hw.enabled[PLL2] && !hw.enabled[PLL] && !hw.enabled[SYSCLK]);

  const Fault waits[] = {FLASH, HSE, LSI, PLL2, PLL, SYSCLK};
  for (unsigned i = 0; i < sizeof(waits) / sizeof(waits[0]); ++i) {
    reset_clock(false, waits[i]);
    hw.tick = UINT32_MAX - STARTUP_TIMEOUT_MS / 2U;
    assert(!startup_clock() && hw.irq && !hw.tick_initialized);
    assert(hw.polls[waits[i]] == STARTUP_TIMEOUT_MS && hw.tick < STARTUP_TIMEOUT_MS);
  }

  reset_clock(false, INIT);
  assert(!startup_clock() && !hw.irq && !hw.enabled[FLASH]);
  reset_clock(false, INIT_TICK);
  assert(!startup_clock() && hw.on_pll && !hw.tick_initialized);

  reset_clock(false, HSE);
  hw.frozen = true;
  assert(!startup_clock() && hw.polls[HSE] == STARTUP_POLL_LIMIT);
  reset_clock(true, NONE);
  hw.frozen = true;
  assert(!startup_clock() && hw.tick_initialized && hw.tick_reads >= STARTUP_POLL_LIMIT);

  reset_clock(false, NONE);
  hw.pll_hz = 64000000U;
  assert(!startup_clock() && !hw.tick_initialized);
  reset_clock(true, NONE);
  hw.apb1 = 1;
  assert(!startup_clock() && !hw.tick_initialized);
  reset_clock(true, NONE);
  hw.apb2 = 2;
  assert(!startup_clock() && !hw.tick_initialized);
  puts("Startup: HSI and PLL handoff, clocks, interrupts, deadlines and frozen ticks passed");
  return 0;
}
