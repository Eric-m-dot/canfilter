#include "diagnostics.h"
#include <string.h>

static void put16(uint8_t *out, uint16_t value)
{
  out[0] = (uint8_t)value;
  out[1] = (uint8_t)(value >> 8);
}

static void put32(uint8_t *out, uint32_t value)
{
  put16(out, (uint16_t)value);
  put16(out + 2, (uint16_t)(value >> 16));
}

void diagnostic_status(const DiagnosticSnapshot *s, uint8_t out[8],
                       uint32_t aeb_limit, uint32_t pcs_limit)
{
  /* The periodic frame uses big-endian seconds, unlike ISO-TP service 2. */
  uint32_t seconds = s->uptime_ms / 1000U;
  out[0] = (uint8_t)((s->crash_state << 6) | (s->can1 << 3) | s->can2);
  out[1] = (uint8_t)s->rx_errors;
  out[2] = (uint8_t)s->send_errors;
  out[3] = (uint8_t)s->errors;
  out[4] = (uint8_t)s->overflows;
  out[5] = (uint8_t)(seconds >> 8);
  out[6] = (uint8_t)seconds;
  out[7] = (uint8_t)((s->acc / 10U) & 0x1FU);
  if (s->aeb >= aeb_limit) out[7] |= 0x20U;
  if (s->pcs >= pcs_limit) out[7] |= 0x40U;
  if (s->pcs2 >= pcs_limit) out[7] |= 0x80U;
}

size_t diagnostic_reply(const DiagnosticSnapshot *s, uint8_t service,
                        DiagnosticReadLog read_log, const uint8_t *signature,
                        uint8_t *out, size_t capacity)
{
  if (!capacity) return 0;
  switch (service) {
    case 0: {
      size_t bytes = read_log(out, capacity);
      if (bytes) return bytes;
      /* A zero-length reply suppresses transmission. Reserve a single NUL
         for an empty text log so clients can distinguish it from a timeout. */
      out[0] = 0;
      return 1;
    }
    case 1:
      if (!signature || capacity < DIAGNOSTIC_SIGNATURE_BYTES) return 0;
      memcpy(out, signature, DIAGNOSTIC_SIGNATURE_BYTES);
      return DIAGNOSTIC_SIGNATURE_BYTES;
    case 2:
      if (capacity < DIAGNOSTIC_STATE_BYTES) return 0;
      out[0] = 1;
      out[1] = s->crash_state;
      put16(out + 2, s->operation.features);
      memcpy(out + 4, s->revision, 4);
      put32(out + 8, s->uptime_ms);
      put32(out + 12, s->acc);
      put32(out + 16, s->aeb);
      put32(out + 20, s->pcs);
      put32(out + 24, s->pcs2);
      put32(out + 28, s->rx_errors);
      put32(out + 32, s->send_errors);
      put32(out + 36, s->received);
      put32(out + 40, s->transmitted);
      put32(out + 44, s->completed);
      put32(out + 48, s->errors);
      put32(out + 52, s->overflows);
      out[56] = s->can1;
      out[57] = s->can2;
      out[58] = s->acc_selection;
      out[59] = s->late_direct ? 1U : 0U;
      return DIAGNOSTIC_STATE_BYTES;
    case 3:
      if (capacity < DIAGNOSTIC_HEALTH_BYTES) return 0;
      out[0] = DIAGNOSTIC_HEALTH_VERSION;
      out[1] = s->boot_flags;
      out[2] = s->boot_count;
      out[3] = (uint8_t)s->operation.mode;
      out[4] = (uint8_t)s->operation.loaded;
      out[5] = s->operation.result;
      out[6] = s->operation.sequence;
      out[7] = s->blocked;
      put16(out + 8, s->operation.features);
      put16(out + 10, s->operation.requested);
      return DIAGNOSTIC_HEALTH_BYTES;
    default:
      out[0] = 0xFF;
      return 1;
  }
}
