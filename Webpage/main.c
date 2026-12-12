// Raspberry Pi Pico W: Wi-Fi access point + DHCP server + web server + RFID-controlled stepper.
//
// Connect to the SSID below, then browse to http://192.168.4.1/
// On the page you can change the 5 accepted RFID codes, see the last 20 reads,
// jog the motor 5 deg either way, and set its current position as the origin.
// A valid tag turns the stepper +90 deg and starts a cooldown timer.
// When the cooldown expires: if a valid tag is still present, the cooldown resets;
// otherwise, the stepper returns -90 deg to the locked position.

#include <stdio.h>
#include <string.h>
#include "pico/stdlib.h"
#include "pico/cyw43_arch.h"
#include "lwip/netif.h"
#include "lwip/ip4_addr.h"
#include "dhcp_server.h"
#include "web.h"
#include "storage.h"
#include "rfid.h"
#include "stepper.h"

#define AP_SSID      "PicoW_AP"
#define AP_PASSWORD  "picopico123"   // must be at least 8 characters

/* Configurable cooldown duration in milliseconds:
 *   120000 = 2 minutes (final behavior)
 *    30000 = 30 seconds (for demo)
 */
uint32_t g_cooldown_ms = 10000;

typedef enum {
    LOCK_STATE_LOCKED = 0,
    LOCK_STATE_UNLOCKING,
    LOCK_STATE_COOLDOWN
} lock_state_t;

static lock_state_t s_lock_state = LOCK_STATE_LOCKED;
static uint32_t     s_cooldown_start_ms = 0;

static void lock_poll(void)
{
    uint32_t now = to_ms_since_boot(get_absolute_time());
    bool tag_here = rfid_valid_tag_present();

    switch (s_lock_state) {
        case LOCK_STATE_LOCKED:
            if (tag_here) {
                printf("LOCK: valid tag detected -> unlocking (+90 deg)\n");
                stepper_unlock();
                s_lock_state = LOCK_STATE_UNLOCKING;
            }
            break;

        case LOCK_STATE_UNLOCKING:
            if (!stepper_is_moving()) {
                s_cooldown_start_ms = now;
                s_lock_state = LOCK_STATE_COOLDOWN;
                printf("LOCK: unlocked -> cooldown started (%lu ms)\n",
                       (unsigned long)g_cooldown_ms);
            }
            break;

        case LOCK_STATE_COOLDOWN:
            if ((uint32_t)(now - s_cooldown_start_ms) >= g_cooldown_ms) {
                if (tag_here) {
                    s_cooldown_start_ms = now;
                    printf("LOCK: cooldown expired, valid tag still present -> resetting cooldown\n");
                } else {
                    printf("LOCK: cooldown expired, no valid tag -> locking (-90 deg)\n");
                    stepper_lock();
                    s_lock_state = LOCK_STATE_LOCKED;
                }
            }
            break;
    }
}

int main(void) {
    stdio_init_all();       // USB serial only (see CMakeLists.txt); UART0 is left for the RFID reader

    store_init();           // load codes + log from flash (needs nothing else running)
    stepper_init();         // GP22 pulses the SAA1042 clock, GP21 sets direction
    rfid_init();            // GP17 = UART0 RX from the RFID module's TX

    // This initializes the CYW43 wireless chip.
    if (cyw43_arch_init()) {
        printf("cyw43 init failed\n");
        return 1;
    }
    // Enables the AP mode of the CYW43 chip.
    cyw43_arch_enable_ap_mode(AP_SSID, AP_PASSWORD, CYW43_AUTH_WPA2_AES_PSK);

    // Static address for the AP interface
    ip4_addr_t ip, mask, gw;
    IP4_ADDR(&ip,   192, 168, 4, 1);
    IP4_ADDR(&mask, 255, 255, 255, 0);
    IP4_ADDR(&gw,   192, 168, 4, 1);

    // lwIP runs in the background, so anything touching it (or data shared with
    // its callbacks) is wrapped in lwip_begin/lwip_end.
    cyw43_arch_lwip_begin();
    struct netif *ap = &cyw43_state.netif[CYW43_ITF_AP];
    netif_set_addr(ap, &ip, &mask, &gw);
    dhcp_server_start(ap);
    bool ok = web_server_start();
    cyw43_arch_lwip_end();

    printf("AP \"%s\" up, http %s at 192.168.4.1\n", AP_SSID, ok ? "ready" : "FAILED");

    web_led_set(true);

    while (true) {
        rfid_poll();        // UART bytes -> frames -> accept/reject + log
        cyw43_arch_lwip_begin();    // the web server also moves the motor
        lock_poll();        // 90-deg unlock, cooldown timer, and re-lock logic
        stepper_poll();     // step pulses
        cyw43_arch_lwip_end();
        store_poll();       // writes codes/log to flash shortly after they change
        dhcp_server_poll(); // prints DHCP OFFER/ACK/NAK lines
        sleep_ms(1);
    }
}