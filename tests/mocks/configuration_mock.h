#ifndef CANFILTER_CONFIGURATION_MOCK_H
#define CANFILTER_CONFIGURATION_MOCK_H

#include "configuration.h"

#define FLASH_BASE 0x08000000U
#define FLASH_PAGE_SIZE 2048U
#define FLASH_CR_LOCK 0x80U
#define FLASH_TYPEPROGRAM_HALFWORD 1U
#define FLASH_TYPEERASE_PAGES 2U

extern uint32_t IMAGE_END, CONFIG_START;
typedef struct { uint32_t CR; } FLASH_TypeDef;
extern FLASH_TypeDef flash_registers;
#define FLASH (&flash_registers)

typedef enum { HAL_OK, HAL_ERROR } HAL_StatusTypeDef;
typedef struct {
  uint32_t TypeErase;
  uint32_t PageAddress;
  uint32_t NbPages;
} FLASH_EraseInitTypeDef;

uint32_t LL_GetFlashSize(void);
uint32_t __get_IPSR(void);
uint16_t read_halfword(uint32_t address);
HAL_StatusTypeDef HAL_FLASH_Unlock(void);
HAL_StatusTypeDef HAL_FLASH_Lock(void);
HAL_StatusTypeDef HAL_FLASH_Program(uint32_t type, uint32_t address, uint64_t value);
HAL_StatusTypeDef HAL_FLASHEx_Erase(FLASH_EraseInitTypeDef *request, uint32_t *error_page);

#endif
