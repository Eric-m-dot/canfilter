#ifndef CANFILTER_STARTUP_CLOCK_H
#define CANFILTER_STARTUP_CLOCK_H

/* Shared by the bootstub and application. The poll limit also bounds
 * these waits if the tick never starts. */
#define STARTUP_TIMEOUT_MS 100U
#define STARTUP_POLL_LIMIT 2000000U
#define STARTUP_WAIT(condition) do {                                      \
    uint32_t started = HAL_GetTick();                                     \
    uint32_t remaining = STARTUP_POLL_LIMIT;                              \
    while (!(condition)) {                                                \
      if (--remaining == 0U || HAL_GetTick() - started >= STARTUP_TIMEOUT_MS) \
        return false;                                                     \
    }                                                                     \
  } while (0)

static bool startup_clock(void)
{
  /* Reset starts on HSI. The application normally inherits the bootstub's
   * PLL. Use the actual HCLK in both cases. Only SysTick is armed here. */
  SystemCoreClockUpdate();
  if (HAL_Init() != HAL_OK) return false;
  enable_interrupts();

  LL_FLASH_SetLatency(LL_FLASH_LATENCY_2);
  STARTUP_WAIT(LL_FLASH_GetLatency() == LL_FLASH_LATENCY_2);
  LL_RCC_HSE_Enable();
  STARTUP_WAIT(LL_RCC_HSE_IsReady());
  LL_RCC_LSI_Enable();
  STARTUP_WAIT(LL_RCC_LSI_IsReady());

  if (LL_RCC_GetSysClkSource() != LL_RCC_SYS_CLKSOURCE_STATUS_PLL) {
    LL_RCC_PLL_ConfigDomain_SYS(LL_RCC_PLLSOURCE_PLL2_DIV_5, LL_RCC_PLL_MUL_9);
    LL_RCC_PLL_ConfigDomain_PLL2(LL_RCC_HSE_PREDIV2_DIV_5, LL_RCC_PLL2_MUL_8);
    LL_RCC_PLL2_Enable();
    STARTUP_WAIT(LL_RCC_PLL2_IsReady());
    LL_RCC_PLL_Enable();
    STARTUP_WAIT(LL_RCC_PLL_IsReady());
    LL_RCC_SetAHBPrescaler(LL_RCC_SYSCLK_DIV_1);
    LL_RCC_SetAPB1Prescaler(LL_RCC_APB1_DIV_2);
    LL_RCC_SetAPB2Prescaler(LL_RCC_APB2_DIV_1);
    LL_RCC_SetSysClkSource(LL_RCC_SYS_CLKSOURCE_PLL);
    STARTUP_WAIT(LL_RCC_GetSysClkSource() == LL_RCC_SYS_CLKSOURCE_STATUS_PLL);
  }

  SystemCoreClockUpdate();
  if (SystemCoreClock != 72000000U ||
      LL_RCC_GetAPB1Prescaler() != LL_RCC_APB1_DIV_2 ||
      LL_RCC_GetAPB2Prescaler() != LL_RCC_APB2_DIV_1 ||
      HAL_InitTick(TICK_INT_PRIORITY) != HAL_OK) return false;
  /* Confirm that the timeout source is advancing before entering HAL waits. */
  uint32_t tick = HAL_GetTick();
  STARTUP_WAIT(HAL_GetTick() != tick);
  return true;
}

#undef STARTUP_WAIT
#endif
