#define BOOTSTUB

#define VERS_TAG 0x53524556
#define MIN_VERSION 2
#define CRASH_THRS_BOOTLOADER   20

// ********************* Includes *********************
#include "main.h"
#include "config.h"
#include "critical.h"
#include "libc.h"

#include "early_init.h"
#include "startup_clock.h"

#include "crypto/rsa.h"
#include "crypto/sha.h"

#include "crypto/cert.h"
#include "flasher.h"

#include "stm32f1xx_it.c.h"

void __initialize_hardware_early(void) {
  early_initialization();
}

void fail(void) {
  soft_flasher_start();
}

// know where to sig check
extern void *_app_start[];
extern uint32_t reserved_sram[4];

void Error_Handler(void)
{
  /* USER CODE BEGIN Error_Handler_Debug */
  /* User can add his own implementation to report the HAL error return state */
  __disable_irq();
  while (1)
  {
  }
  /* USER CODE END Error_Handler_Debug */
}

int main(void) {
  if (!startup_clock()) NVIC_SystemReset();
  // Keep interrupts masked through the application check and handoff.
  disable_interrupts();

  if (enter_bootloader_mode == ENTER_SOFTLOADER_MAGIC) {
    enter_bootloader_mode = 0;
    soft_flasher_start();
  }

  // Check the entire signed container before reading its payload or trailer.
  uint32_t len = (uint32_t)_app_start[0];
  if (!flash_image_fits(LL_GetFlashSize(), len, RSANUMBYTES)) goto fail;

  // compute SHA hash
  uint8_t digest[SHA_DIGEST_SIZE];
  SHA_hash(&_app_start[1], len - 4, digest);

  // verify version, last bytes in the signed area
  uint32_t vers[2] = {0};
  memcpy(&vers, ((void*)&_app_start[0]) + len - sizeof(vers), sizeof(vers));
  if (vers[0] != VERS_TAG || vers[1] < MIN_VERSION) {
    goto fail;
  }

  // allow debug if built from source
  if (RSA_verify(&debug_rsa_key, ((void*)&_app_start[0]) + len, RSANUMBYTES, digest, SHA_DIGEST_SIZE)) {
    goto good;
  }

// here is a failure
fail:
  fail();
  return 0;
good:
  // track app crashes
  if ((reserved_sram[1] & 0xFFFFFF00) != 0xDEADBE00) {
    // uninitialized, set to 1
    reserved_sram[1] = 0xDEADBE01;
  } else {
    // initialized, increase by 1
    uint8_t crashes = (reserved_sram[1] & 0xFF) + 1;
    reserved_sram[1] = 0xDEADBE00 | crashes;
    // app crashed too many times, do not load
    if (crashes >= CRASH_THRS_BOOTLOADER) {
      reserved_sram[1] = 0xDEADBE00;
      fail();
      return 0;
    }
  }

  // jump to flash
  ((void(*)(void)) _app_start[1])();
  return 0;
}

