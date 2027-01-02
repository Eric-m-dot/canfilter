#ifndef CANFILTER_DIAGNOSTICS_H
#define CANFILTER_DIAGNOSTICS_H

#include "operating_state.h"
#include <stddef.h>

#define DIAGNOSTIC_STATE_BYTES 60U
#define DIAGNOSTIC_HEALTH_BYTES 12U
#define DIAGNOSTIC_SIGNATURE_BYTES 128U

/* Version 6 keeps the v5 layout and no longer times out before acquisition. */
#ifdef CANFILTER_ACC_REFERENCE
#define DIAGNOSTIC_HEALTH_VERSION 1U
#else
#define DIAGNOSTIC_HEALTH_VERSION 6U
#endif

/* Capture the HAL values once, then encode the same snapshot for both formats. */
typedef struct {
  Operation operation;
  const uint8_t *revision;
  uint8_t boot_flags, boot_count, blocked, crash_state;
  uint8_t can1, can2;
  uint8_t acc_selection;
  bool late_direct;
  uint32_t uptime_ms;
  uint32_t acc, aeb, pcs, pcs2;
  uint32_t rx_errors, send_errors, received, transmitted, completed, errors, overflows;
} DiagnosticSnapshot;

typedef size_t (*DiagnosticReadLog)(uint8_t *out, size_t capacity);

void diagnostic_status(const DiagnosticSnapshot *state, uint8_t out[8],
                       uint32_t aeb_limit, uint32_t pcs_limit);

size_t diagnostic_reply(const DiagnosticSnapshot *state, uint8_t service,
                        DiagnosticReadLog read_log, const uint8_t *signature,
                        uint8_t *out, size_t capacity);

#endif
