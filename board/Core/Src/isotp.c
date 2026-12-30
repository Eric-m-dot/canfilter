#include "isotp.h"
#include <string.h>

void isotp_reset(IsoTp *link)
{
  link->state = ISOTP_IDLE;
}

bool isotp_busy(const IsoTp *link)
{
  return link->state != ISOTP_IDLE;
}

static void expire(IsoTp *link, uint32_t now)
{
  if (isotp_busy(link) && now - link->progress_ms >= ISOTP_TIMEOUT_MS) {
    isotp_reset(link);
  }
}

static void start_response(IsoTp *link, uint32_t now, IsoTpReply reply, IsoTpSend send)
{
  uint8_t frame[8] = {0};
  isotp_reset(link);
  size_t length = reply(link->request, link->length, link->response, sizeof(link->response));
  if (!length || length > sizeof(link->response)) return;
  if (length <= 7U) {
    frame[0] = (uint8_t)length;
    memcpy(frame + 1, link->response, length);
    (void)send(frame);
    return;
  }

  frame[0] = (uint8_t)(0x10U | (length >> 8));
  frame[1] = (uint8_t)length;
  memcpy(frame + 2, link->response, 6);
  if (!send(frame)) return;
  link->length = (uint16_t)length;
  link->offset = 6;
  link->sequence = 1;
  link->progress_ms = now;
  link->state = ISOTP_WAIT_FC;
}

void isotp_poll(IsoTp *link, uint32_t now, IsoTpSend send)
{
  expire(link, now);
  while (link->state == ISOTP_SENDING) {
    if (link->offset > 6U && now - link->progress_ms < link->separation_ms) return;
    uint8_t frame[8] = {0};
    frame[0] = (uint8_t)(0x20U | link->sequence);
    uint16_t chunk = (uint16_t)(link->length - link->offset);
    if (chunk > 7U) chunk = 7U;
    memcpy(frame + 1, link->response + link->offset, chunk);
    if (!send(frame)) {
      isotp_reset(link);
      return;
    }
    link->progress_ms = now;
    link->offset += chunk;
    link->sequence = (link->sequence + 1U) & 0x0FU;
    if (link->offset == link->length) {
      isotp_reset(link);
    } else if (link->block_left && --link->block_left == 0U) {
      link->state = ISOTP_WAIT_FC;
    }
  }
}

void isotp_input(IsoTp *link, const uint8_t frame[8], uint32_t now,
                 IsoTpReply reply, IsoTpSend send)
{
  expire(link, now);
  uint8_t low = frame[0] & 0x0FU;
  switch (frame[0] >> 4) {
    case 0: /* Single frame starts a new transaction. */
      isotp_reset(link);
      if (!low || low > 7U) return;
      link->length = low;
      memcpy(link->request, frame + 1, low);
      start_response(link, now, reply, send);
      return;

    case 1: {
      isotp_reset(link);
      uint16_t length = (uint16_t)((low << 8) | frame[1]);
      if (length < 8U || length > sizeof(link->request)) return;
      const uint8_t clear_to_send[8] = {0x30, 0, 0, 0xAA, 0xAA, 0xAA, 0xAA, 0xAA};
      if (!send(clear_to_send)) return;
      link->length = length;
      link->offset = 6;
      link->sequence = 1;
      link->progress_ms = now;
      memcpy(link->request, frame + 2, 6);
      link->state = ISOTP_RECEIVING;
      return;
    }

    case 2: {
      if (link->state != ISOTP_RECEIVING || low != link->sequence) break;
      uint16_t chunk = (uint16_t)(link->length - link->offset);
      if (chunk > 7U) chunk = 7U;
      memcpy(link->request + link->offset, frame + 1, chunk);
      link->offset += chunk;
      link->sequence = (link->sequence + 1U) & 0x0FU;
      link->progress_ms = now;
      if (link->offset == link->length) start_response(link, now, reply, send);
      return;
    }

    case 3:
      if (link->state != ISOTP_WAIT_FC) break;
      if (low == 1U) return; /* WAIT does not extend the progress deadline. */
      if (low != 0U) break;
      if (frame[2] <= 0x7FU) {
        link->separation_ms = frame[2];
      } else if (frame[2] >= 0xF1U && frame[2] <= 0xF9U) {
        link->separation_ms = 1; /* Round sub-millisecond requests upwards. */
      } else {
        break;
      }
      link->block_left = frame[1];
      link->state = ISOTP_SENDING;
      isotp_poll(link, now, send);
      return;
  }
  isotp_reset(link);
}
