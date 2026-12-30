#ifndef CANFILTER_CONFIGURATION_H
#define CANFILTER_CONFIGURATION_H

#include <stdbool.h>
#include <stdint.h>

/* Stable diagnostic values. Only bits 2 through 6 are defined by the legacy format. */
#define CONFIG_FEATURE_MASK 0x007CU

typedef enum ConfigResult {
  CONFIG_OK = 0,
  CONFIG_EMPTY = 1,
  CONFIG_FULL = 2,
  CONFIG_CORRUPT = 3,
  CONFIG_INVALID = 4,
  CONFIG_LAYOUT_ERROR = 5,
  CONFIG_UNLOCK_ERROR = 6,
  CONFIG_ERASE_ERROR = 7,
  CONFIG_PROGRAM_ERROR = 8,
  CONFIG_VERIFY_ERROR = 9,
  CONFIG_LOCK_ERROR = 10,
  CONFIG_RECOVERED = 11,
  CONFIG_CONTEXT_ERROR = 12
} ConfigResult;

bool configuration_valid(uint16_t value);

/* Only OK and RECOVERED return a value. RECOVERED skips an invalid tail. */
ConfigResult configuration_load(uint16_t *value);

/* Implemented by the gateway. Recheck after scanning, immediately before unlocking. */
bool configuration_write_permitted(void);
/* Maintenance only. A full page is retained intact, even on a failed save. */
ConfigResult configuration_save(uint16_t value);

#endif
