#ifndef CANFILTER_ISOTP_H
#define CANFILTER_ISOTP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Single half-duplex diagnostic link using classic CAN, normal addressing.
 * The gateway supplies serialized eight-byte frames and a monotonic ms tick. */
#define ISOTP_CAPACITY 256U
#define ISOTP_TIMEOUT_MS 1000U

typedef struct {
  enum { ISOTP_IDLE, ISOTP_RECEIVING, ISOTP_WAIT_FC, ISOTP_SENDING } state;
  uint32_t progress_ms;
  uint16_t length, offset;
  uint8_t sequence, block_left, separation_ms;
  uint8_t request[ISOTP_CAPACITY], response[ISOTP_CAPACITY];
} IsoTp;

typedef bool (*IsoTpSend)(const uint8_t frame[8]);
typedef size_t (*IsoTpReply)(const uint8_t *request, size_t length,
                             uint8_t *response, size_t capacity);

void isotp_reset(IsoTp *link);
bool isotp_busy(const IsoTp *link);
void isotp_input(IsoTp *link, const uint8_t frame[8], uint32_t now,
                 IsoTpReply reply, IsoTpSend send);
void isotp_poll(IsoTp *link, uint32_t now, IsoTpSend send);

#endif
