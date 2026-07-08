// reader.c — Tako reader Pico (the brain)
//
// Responsibilities (see docs/firmware.md):
//   - USB HOST for the real keyboard + trackball (Pico-PIO-USB, via a hub)
//   - detect the switch hotkey and change the active host
//   - forward HID reports to the ACTIVE emulator over the 1-wire UART bus
//   - broadcast a periodic "live" tick while input is flowing (keep-awake)
//
// HDMI matrix (video) switching is deliberately NOT here — it's slow and driven
// by its own separate hotkey, decoupled from KM switching. (Future work.)
//
// Toolchain: pico-sdk + TinyUSB (host) + Pico-PIO-USB.
//   USB host runs on CORE1 (PIO-USB timing is tight); app logic on CORE0.
//   HID callbacks fire on core1 and hand reports to core0 via a multicore queue.
//
// Build: see firmware/CMakeLists.txt + reader/tusb_config.h (Pico-PIO-USB is
// fetched automatically). Needs PICO_SDK_PATH + arm-none-eabi toolchain.

#include <string.h>
#include "pico/stdlib.h"
#include "pico/multicore.h"
#include "pico/util/queue.h"
#include "hardware/clocks.h"
#include "hardware/uart.h"
#include "hardware/gpio.h"

#include "pio_usb.h"
#include "tusb.h"

#include "tako_proto.h"

// ---------------------------------------------------------------- config ----
#define N_HOSTS            4          // computers (3 in use + 1 spare)

#define PIN_USB_DP         0          // PIO-USB D+ on GP0 (D- = GP1)
#define PIO_USB_RHPORT     1          // native USB = rhport 0, PIO-USB = 1

#define BUS_UART           uart1      // reader -> all emulators
#define BUS_TX_PIN         8          // GP8
#define BUS_BAUD           1000000    // 1 Mbps; HID reports are tiny

#define LED_PIN            25         // onboard LED (status)
// (UART0 / GP12-GP13 left free — reserved for a future HDMI-matrix hotkey.)

// Keep-awake timing (see docs: activity-driven, sleeps when idle).
// TODO: make these runtime-configurable later.
#define LIVE_TIMEOUT_MS    300000     // 5 min of no input -> go idle (stop ticks)
#define TICK_PERIOD_MS     30000      // "live" tick cadence while live (30 s)

// Hotkey: a leader key (map it in QMK to something inert like F24), then a
// digit 1..N selects the host. Leader + digit are swallowed (not typed).
#define HK_LEADER          HID_KEY_F24
#define HK_TIMEOUT_MS      2000       // window to press the digit after the leader

// -------------------------------------------------------------- app state ----
typedef struct {
    uint8_t kind;                    // TAKO_MSG_KBD or TAKO_MSG_MOUSE
    uint8_t len;
    uint8_t data[TAKO_MAX_PAYLOAD];
} report_evt_t;

static queue_t   report_q;           // core1 (USB) -> core0 (app)
static int       active_host = 0;
static uint32_t  last_input_ms = 0;
static uint32_t  last_tick_ms  = 0;

// ----------------------------------------------------------------------- bus --
static void bus_send(uint8_t addr, uint8_t type, const uint8_t *payload, uint8_t len) {
    if (len > TAKO_MAX_PAYLOAD) len = TAKO_MAX_PAYLOAD;
    uint8_t f[4 + TAKO_MAX_PAYLOAD + 1];
    f[0] = TAKO_START;
    f[1] = addr;
    f[2] = type;
    f[3] = len;
    if (len) memcpy(&f[4], payload, len);
    f[4 + len] = tako_crc8(&f[1], 3u + len);   // over addr,type,len,payload
    uart_write_blocking(BUS_UART, f, 5u + len);
}

static void send_tick(void) {
    uint8_t active = (uint8_t)active_host;   // tick doubles as the "who's selected" announce
    bus_send(TAKO_ADDR_BROADCAST, TAKO_MSG_TICK, &active, 1);
}

static void switch_to_host(int k) {
    if (k < 0 || k >= N_HOSTS || k == active_host) return;

    // Release any held keys/buttons on the host we're leaving, so nothing sticks.
    static const uint8_t zero_kbd[8]   = {0};
    static const uint8_t zero_mouse[4] = {0};
    bus_send((uint8_t)active_host, TAKO_MSG_KBD,   zero_kbd,   sizeof zero_kbd);
    bus_send((uint8_t)active_host, TAKO_MSG_MOUSE, zero_mouse, sizeof zero_mouse);

    active_host = k;
    send_tick();   // tell emulators who's selected now — don't wait for the periodic tick
    // KM only. HDMI matrix routing is a separate, user-driven hotkey (future).
}

// --------------------------------------------------------- hotkey FSM (kbd) --
// Assumes boot keyboard reports: [mods][reserved][k0..k5]. We request boot
// protocol at mount (below), so this holds. Trade-off: boot = 6KRO, no NKRO.
enum { HK_IDLE, HK_AWAIT_DIGIT, HK_DRAIN };
static int     hk_state = HK_IDLE;
static uint32_t hk_deadline = 0;

static bool kbd_has(const uint8_t *r, uint8_t key) {
    for (int i = 2; i < 8; i++) if (r[i] == key) return true;
    return false;
}
static bool kbd_empty(const uint8_t *r) {           // no mods, no keys
    if (r[0]) return false;
    for (int i = 2; i < 8; i++) if (r[i]) return false;
    return true;
}
// returns 1..9 if a digit key is present, else 0
static int kbd_digit(const uint8_t *r) {
    for (int i = 2; i < 8; i++)
        if (r[i] >= HID_KEY_1 && r[i] <= HID_KEY_9) return r[i] - HID_KEY_1 + 1;
    return 0;
}

// Returns true if this report was consumed by the hotkey machinery (swallow).
static bool hotkey_consume(const uint8_t *r, uint8_t len, uint32_t now) {
    if (len < 8) return false;                      // not a boot report; forward as-is

    switch (hk_state) {
    case HK_IDLE:
        if (kbd_has(r, HK_LEADER)) {                // leader pressed -> arm
            hk_state = HK_AWAIT_DIGIT;
            hk_deadline = now + HK_TIMEOUT_MS;
            return true;                            // swallow the leader
        }
        return false;                               // normal typing -> forward

    case HK_AWAIT_DIGIT:
        if ((int32_t)(now - hk_deadline) >= 0) {    // timed out
            hk_state = HK_IDLE;
            return false;                           // forward this report normally
        }
        {
            int d = kbd_digit(r);
            if (d >= 1 && d <= N_HOSTS) {
                switch_to_host(d - 1);
                hk_state = HK_DRAIN;                 // swallow until the chord releases
            }
        }
        return true;                                // swallow while awaiting/after switch

    case HK_DRAIN:
        if (kbd_empty(r)) hk_state = HK_IDLE;        // all keys up -> resume
        return true;                                // swallow leftover leader/digit
    }
    return false;
}

// ----------------------------------------------------------- core0 app loop --
static void handle_report(const report_evt_t *ev, uint32_t now) {
    last_input_ms = now;                            // ANY input keeps us "live"

    if (ev->kind == TAKO_MSG_KBD) {
        if (hotkey_consume(ev->data, ev->len, now)) return;
        bus_send((uint8_t)active_host, TAKO_MSG_KBD, ev->data, ev->len);
    } else { // mouse / trackball — forwarded raw, no hotkey logic
        bus_send((uint8_t)active_host, TAKO_MSG_MOUSE, ev->data, ev->len);
    }
}

static void app_loop(void) {
    for (;;) {
        uint32_t now = to_ms_since_boot(get_absolute_time());

        report_evt_t ev;
        while (queue_try_remove(&report_q, &ev))
            handle_report(&ev, now);

        // "live" tick: broadcast while input is recent; stops when you go idle,
        // which lets every host fall to its own sleep/lock timer.
        bool live = (uint32_t)(now - last_input_ms) < LIVE_TIMEOUT_MS;
        if (live && (uint32_t)(now - last_tick_ms) >= TICK_PERIOD_MS) {
            send_tick();
            last_tick_ms = now;
        }
        gpio_put(LED_PIN, live);

        sleep_us(200);
    }
}

// ---------------------------------------------------- core1: USB host stack --
void core1_main(void) {
    pio_usb_configuration_t pio_cfg = PIO_USB_DEFAULT_CONFIG;
    pio_cfg.pin_dp = PIN_USB_DP;
    tuh_configure(PIO_USB_RHPORT, TUH_CFGID_RPI_PIO_USB_CONFIGURATION, &pio_cfg);
    tuh_init(PIO_USB_RHPORT);
    for (;;) tuh_task();
}

// TinyUSB host HID callbacks (run on core1) -----------------------------------
void tuh_hid_mount_cb(uint8_t dev, uint8_t inst,
                      uint8_t const *desc, uint16_t desc_len) {
    (void)desc; (void)desc_len;
    if (tuh_hid_interface_protocol(dev, inst) == HID_ITF_PROTOCOL_KEYBOARD)
        tuh_hid_set_protocol(dev, inst, HID_PROTOCOL_BOOT);   // reliable 8-byte reports
    tuh_hid_receive_report(dev, inst);                        // arm first report
}

void tuh_hid_umount_cb(uint8_t dev, uint8_t inst) { (void)dev; (void)inst; }

void tuh_hid_report_received_cb(uint8_t dev, uint8_t inst,
                                uint8_t const *report, uint16_t len) {
    report_evt_t ev;
    ev.kind = (tuh_hid_interface_protocol(dev, inst) == HID_ITF_PROTOCOL_KEYBOARD)
                  ? TAKO_MSG_KBD : TAKO_MSG_MOUSE;
    ev.len  = (len > TAKO_MAX_PAYLOAD) ? TAKO_MAX_PAYLOAD : (uint8_t)len;
    memcpy(ev.data, report, ev.len);
    queue_try_add(&report_q, &ev);                            // drop if full (never should be)
    tuh_hid_receive_report(dev, inst);                        // MUST re-arm or reports stop
}

// ----------------------------------------------------------------- main ------
int main(void) {
    set_sys_clock_khz(120000, true);                          // required by Pico-PIO-USB
    stdio_init_all();

    gpio_init(LED_PIN);
    gpio_set_dir(LED_PIN, GPIO_OUT);

    // Inter-Pico bus (TX only in v1).
    uart_init(BUS_UART, BUS_BAUD);
    gpio_set_function(BUS_TX_PIN, GPIO_FUNC_UART);
    uart_set_format(BUS_UART, 8, 1, UART_PARITY_NONE);
    uart_set_fifo_enabled(BUS_UART, true);

    queue_init(&report_q, sizeof(report_evt_t), 32);

    multicore_reset_core1();
    multicore_launch_core1(core1_main);                       // USB host on core1

    last_input_ms = to_ms_since_boot(get_absolute_time());
    send_tick();                                              // announce initial active host (0)
    app_loop();                                               // never returns
}
