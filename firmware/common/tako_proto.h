// tako_proto.h — Tako inter-Pico bus frame (shared by reader + emulators)
//
// Single-wire UART, reader TX -> all emulator RX. One writer (the reader), so no
// contention. Frame is self-synchronising on the START byte and CRC-checked so an
// emulator can recover from a mid-stream power-up or a dropped byte.
//
//   [START=0xAA] [addr] [type] [len] [payload...len] [crc8]
//     addr : 0..N-1 = emulator index (unicast)   0xFF = broadcast
//     type : see enum below
//     crc8 : over addr,type,len,payload  (poly 0x07)
#pragma once
#include <stdint.h>

#define TAKO_START          0xAAu
#define TAKO_ADDR_BROADCAST 0xFFu
#define TAKO_MAX_PAYLOAD    16      // boot kbd = 8; small mouse reports fit here

enum {
    TAKO_MSG_KBD   = 0x01,   // payload = keyboard report bytes (boot: 8 bytes)
    TAKO_MSG_MOUSE = 0x02,   // payload = mouse/trackball report bytes (raw)
    TAKO_MSG_TICK  = 0x10,   // payload = [active_host_index] — "live" heartbeat + who's selected
};

static inline uint8_t tako_crc8(const uint8_t *d, uint32_t n) {
    uint8_t c = 0;
    while (n--) {
        c ^= *d++;
        for (int i = 0; i < 8; i++)
            c = (c & 0x80) ? (uint8_t)((c << 1) ^ 0x07) : (uint8_t)(c << 1);
    }
    return c;
}
