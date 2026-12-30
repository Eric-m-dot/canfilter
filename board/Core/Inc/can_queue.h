#ifndef CANFILTER_CAN_QUEUE_H
#define CANFILTER_CAN_QUEUE_H

#include <stdbool.h>
#include <stdint.h>

typedef struct {
  uint32_t Id;
  bool extended;
  bool remote;
  uint8_t Size;
  uint8_t Data[8];
} CANMessage;

/* Single empty slot distinguishes full from empty. Callers serialize access
 * across interrupt/foreground contexts. Only the HAL adapter masks IRQs. */
#define CAN_QUEUE_SLOTS 256U
typedef struct {
  volatile uint8_t read, write;
  CANMessage items[CAN_QUEUE_SLOTS];
} CanQueue;

bool can_queue_push(CanQueue *queue, const CANMessage *frame);
bool can_queue_pop(CanQueue *queue, CANMessage *frame);
bool can_queue_empty(const CanQueue *queue);
unsigned can_queue_available(const CanQueue *queue);

#endif
