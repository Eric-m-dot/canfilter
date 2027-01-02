#include "can_queue.h"
#include "diagnostics.h"
#include "isotp.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static void test_queue(void)
{
  CanQueue q = {0};
  CANMessage frame = {.Size = 8};
  assert(!can_queue_pop(&q, &frame));
  for (unsigned pass = 0; pass < 3; ++pass) {
    for (unsigned i = 0; i < 255U; ++i) {
      assert(can_queue_available(&q) == 255U - i);
      frame.Id = i + 0x10000U;
      frame.extended = true;
      frame.remote = i % 2U != 0;
      frame.Data[0] = (uint8_t)i;
      assert(can_queue_push(&q, &frame));
    }
    assert(!can_queue_available(&q) && !can_queue_push(&q, &frame));
    for (unsigned i = 0; i < 255U; ++i) {
      assert(can_queue_pop(&q, &frame));
      assert(frame.Id == i + 0x10000U && frame.Size == 8 && frame.extended);
      assert(frame.remote == (i % 2U != 0) && frame.Data[0] == i);
    }
    assert(can_queue_empty(&q));
  }
  frame.Size = 9;
  assert(!can_queue_push(&q, &frame) && can_queue_empty(&q));
}

static size_t log_reader(uint8_t *out, size_t capacity)
{
  assert(capacity);
  out[0] = 'a';
  return 1;
}

static void test_diagnostics(void)
{
  const uint8_t rev[4] = {1,2,3,4};
  DiagnosticSnapshot s = {
    .operation = {.features=0x60, .requested=0xABCD, .mode=STATE_FAULT,
                  .loaded=CONFIG_RECOVERED, .sequence=7, .result=SAVE_DENIED},
    .revision=rev, .boot_flags=8, .boot_count=10, .blocked=1, .crash_state=2,
    .can1=1, .can2=2, .uptime_ms=258000, .acc=300, .aeb=5000, .pcs=0, .pcs2=500,
    .rx_errors=0x01020304U, .send_errors=5, .received=6, .transmitted=7,
    .completed=8, .errors=9, .overflows=10
  };
  const uint8_t expected_state[60] = {
    1,2,0x60,0, 1,2,3,4, 0xD0,0xEF,0x03,0, 0x2C,1,0,0,
    0x88,0x13,0,0, 0,0,0,0, 0xF4,1,0,0, 4,3,2,1,
    5,0,0,0, 6,0,0,0, 7,0,0,0, 8,0,0,0, 9,0,0,0, 10,0,0,0, 1,2,0,0
  };
  const uint8_t expected_health[12] = {
    6,8,10,STATE_FAULT,CONFIG_RECOVERED,SAVE_DENIED,7,1,0x60,0,0xCD,0xAB
  };
  const uint8_t expected_status[8] = {0x8A,4,5,9,10,1,2,0xBE};
  uint8_t signature[128] = {0};
  uint8_t out[128];
  diagnostic_status(&s, out, 5000, 500);
  assert(!memcmp(out, expected_status, sizeof(expected_status)));
  assert(diagnostic_reply(&s, 2, log_reader, signature, out, 60) == 60);
  assert(!memcmp(out, expected_state, sizeof(expected_state)));
  assert(diagnostic_reply(&s, 3, log_reader, signature, out, 12) == 12);
  assert(!memcmp(out, expected_health, sizeof(expected_health)));
  assert(diagnostic_reply(&s, 0, log_reader, signature, out, 1) == 1 && out[0] == 'a');
  assert(diagnostic_reply(&s, 0xFF, log_reader, signature, out, 1) == 1 && out[0] == 0xFF);
  memset(out, 0xCC, sizeof(out));
  assert(!diagnostic_reply(&s, 0, log_reader, signature, out, 0));
  assert(!diagnostic_reply(&s, 1, log_reader, signature, out, 127));
  assert(!diagnostic_reply(&s, 2, log_reader, signature, out, 59));
  assert(!diagnostic_reply(&s, 3, log_reader, signature, out, 11));
  for (size_t i = 0; i < sizeof(out); ++i) assert(out[i] == 0xCC);
}

static IsoTp link;
static unsigned sent, replied;
static uint8_t frames[40][8];
static bool reject;
static size_t reply_length, request_length;

static bool capture(const uint8_t frame[8])
{
  if (reject) return false;
  assert(sent < 40U);
  memcpy(frames[sent++], frame, 8);
  return true;
}

static size_t reply(const uint8_t *request, size_t length, uint8_t *out, size_t capacity)
{
  assert(length == request_length && capacity == ISOTP_CAPACITY);
  for (size_t i = 0; i < length; ++i) assert(request[i] == i);
  for (size_t i = 0; i < capacity; ++i) out[i] = (uint8_t)(255U - i);
  ++replied;
  return reply_length;
}

static void accept(const uint8_t frame[8], uint32_t now)
{
  isotp_input(&link, frame, now, reply, capture);
}

static void test_roundtrip(void)
{
  /* Exercise every request and response length including sequence wrap. */
  for (unsigned len = 1; len <= ISOTP_CAPACITY; ++len) {
    assert(!isotp_busy(&link));
    sent = replied = 0;
    request_length = reply_length = len;
    if (len <= 7U) {
      accept((uint8_t[8]){(uint8_t)len,0,1,2,3,4,5,6}, 10);
      assert(sent == 1 && replied == 1 && frames[0][0] == len);
      for (unsigned i = 0; i < len; ++i) assert(frames[0][i + 1] == 255U - i);
      continue;
    }
    accept((uint8_t[8]){(uint8_t)(0x10U | (len >> 8)),(uint8_t)len,0,1,2,3,4,5}, 10);
    assert(sent == 1 && frames[0][0] == 0x30 && !replied);
    for (unsigned pos = 6, n = 1; pos < len; pos += 7, ++n) {
      uint8_t frame[8] = {(uint8_t)(0x20U | (n & 15U))};
      for (unsigned i = 0; i < 7; ++i) frame[i + 1] = (uint8_t)(pos + i);
      accept(frame, 11);
    }
    assert(sent == 2 && replied == 1 && isotp_busy(&link));
    assert(frames[1][0] == (0x10U | (len >> 8)) && frames[1][1] == (uint8_t)len);
    for (unsigned i = 0; i < 6; ++i) assert(frames[1][i + 2] == 255U - i);
    accept((uint8_t[8]){0x30}, 12);
    assert(!isotp_busy(&link) && sent == 2U + (len - 6U + 6U) / 7U);
    for (unsigned n = 1, pos = 6; pos < len; pos += 7, ++n) {
      assert(frames[1 + n][0] == (0x20U | (n & 15U)));
      for (unsigned i = 0; i < 7; ++i)
        assert(frames[1 + n][i + 1] == (pos + i < len ? 255U - (pos + i) : 0U));
    }
  }
}

static void test_interrupted_transfers(void)
{
  sent = replied = 0;
  const uint8_t first[8] = {0x10,8,0,1,2,3,4,5};
  const uint8_t single[8] = {1,0};
  request_length = 1;
  reply_length = 22;
  accept((uint8_t[8]){0}, 0);
  accept((uint8_t[8]){8}, 0);
  accept((uint8_t[8]){0x10,7}, 0);
  accept((uint8_t[8]){0x11,1}, 0);
  assert(!sent && !replied && !isotp_busy(&link));
  accept(first, 1);
  accept((uint8_t[8]){0x22,6,7}, 2);
  assert(!isotp_busy(&link) && !replied);
  accept(first, UINT32_MAX - 100U);
  isotp_poll(&link, 898, capture);
  assert(isotp_busy(&link));
  accept((uint8_t[8]){0x21,6,7}, 899);
  assert(!isotp_busy(&link) && !replied);

  sent = 0;
  accept(single, 900);
  accept((uint8_t[8]){0x31}, 901);
  assert(sent == 1 && isotp_busy(&link));
  isotp_poll(&link, 1900, capture);
  assert(!isotp_busy(&link));
  accept(single, 2000);
  accept((uint8_t[8]){0x32}, 2001);
  assert(!isotp_busy(&link));
  accept(single, 2002);
  accept((uint8_t[8]){0x30,0,0x80}, 2003);
  assert(!isotp_busy(&link));

  reject = true;
  accept(first, 2004);
  assert(!isotp_busy(&link));
  accept(single, 2005);
  assert(!isotp_busy(&link));
  reject = false;
  accept(single, 2006);
  reject = true;
  accept((uint8_t[8]){0x30}, 2007);
  assert(!isotp_busy(&link));
  reject = false;
  sent = 0;
  reply_length = 257;
  accept(single, 2008);
  assert(!isotp_busy(&link) && !sent);

  reply_length = 22;
  accept(single, 2010);
  accept((uint8_t[8]){0x30,1,20}, 2011);
  assert(sent == 2 && isotp_busy(&link));
  accept((uint8_t[8]){0x30,0,20}, 2012);
  isotp_poll(&link, 2030, capture);
  assert(sent == 2);
  isotp_poll(&link, 2031, capture);
  assert(sent == 3);
  isotp_poll(&link, 2051, capture);
  assert(sent == 4 && !isotp_busy(&link));
}

int main(void)
{
  test_queue();
  test_diagnostics();
  test_roundtrip();
  test_interrupted_transfers();
  puts("Transport: FIFO wrap, diagnostic formats, 256 ISO-TP lengths and interruption recovery passed");
  return 0;
}
