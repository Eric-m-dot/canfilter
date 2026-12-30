#include "can_queue.h"

_Static_assert(CAN_QUEUE_SLOTS == UINT8_MAX + 1U, "Byte indices must wrap at queue size");

bool can_queue_empty(const CanQueue *queue)
{
  return queue->read == queue->write;
}

unsigned can_queue_available(const CanQueue *queue)
{
  return (uint8_t)(queue->read - queue->write - 1U);
}

bool can_queue_push(CanQueue *queue, const CANMessage *frame)
{
  uint8_t write = queue->write;
  uint8_t next = (uint8_t)(write + 1U);
  if (next == queue->read || frame->Size > sizeof(frame->Data)) {
    return false;
  }
  queue->items[write] = *frame;
  queue->write = next;
  return true;
}

bool can_queue_pop(CanQueue *queue, CANMessage *frame)
{
  if (can_queue_empty(queue)) return false;
  uint8_t read = queue->read;
  *frame = queue->items[read];
  queue->read = (uint8_t)(read + 1U);
  return true;
}
