#ifndef __RFID_H
#define __RFID_H

#include <stdbool.h>
#include <stdint.h>

/* RDM6300 125 kHz RFID reader, UART output only (9600 8N1).
 *   Module TX  -> 2k series resistor -> GP17 (pin 22, UART0 RX), as routed on the EBB board
 *   Module GND -> GND, module +5V -> VBUS/+5V
 * The module's TX swings to 5 V and RP2040 GPIOs are 3.3 V only, hence the
 * series resistor (as on the STM32).
 *
 * Each read is 14 bytes: 0x02, 10 ASCII hex data chars, 2 ASCII hex
 * checksum chars (XOR of the 5 data bytes), 0x03.
 */
#define RFID_UART           uart0
#define RFID_RX_PIN         17
#define RFID_BAUD           9600

/* Self-test: sends fake RDM6300 frames out of UART0 TX, alternating a valid
 * and an invalid tag every RFID_TEST_PERIOD_MS, so the whole receive path can
 * be checked without a card.
 *   0 = off, normal operation
 *   1 = internal loopback: UART0 TX is wired to RX inside the chip, no
 *       wiring needed (GP17 is ignored while this is on)
 *   2 = external: frames go out on GP16 (pin 21). Disconnect the reader's TX
 *       and jumper GP16 -> GP17 to also test the GP17 pin and wire
 * Override at configure time with: cmake -DRFID_SELFTEST=1
 */
#ifndef RFID_SELFTEST
#define RFID_SELFTEST       0
#endif
#define RFID_TEST_TX_PIN    16      // UART0 TX option next to GP17
#define RFID_TEST_PERIOD_MS 2000

/* The 10 data chars a valid tag must send, exactly (upper case, as the
 * reader sends it). "BEAD101000" is the EM410x card BE AD 10 10 00.
 * Every read is printed on the console. Override at configure time
 * with: cmake -DRFID_VALID_TAG=BEAD101000
 */
#ifndef RFID_VALID_TAG
#define RFID_VALID_TAG      "BEAD101000"
#endif

#define RFID_BUFFER_SIZE    16

/* The reader resends the frame every ~100 ms while the card is held on the
 * antenna. The valid tag unlocks; the shaft locks again once no valid frame
 * has come in for this long, or as soon as a different tag is read.
 */
#define RFID_GONE_MS        500

/* 1 = print every UART byte received, and the GP17 line level every 2 s, on
 * the console. Override at configure time with: cmake -DRFID_DEBUG_STREAM=1
 */
#ifndef RFID_DEBUG_STREAM
#define RFID_DEBUG_STREAM   0
#endif
#define RFID_LINE_CHECK_MS  2000
#define RFID_RX_BUFFER      256     // bytes the UART interrupt can queue for the task

#define RFID_TASK_PRIORITY  (tskIDLE_PRIORITY + 1)
#define RFID_TASK_STACK     (configMINIMAL_STACK_SIZE * 2)

#define RFID_UID_LEN        10      // ASCII hex chars of tag data in an RDM6300 frame

typedef struct {
    char     uid[RFID_UID_LEN + 1]; // last tag read, "" if none yet
    bool     checksum_ok;           // of that read
    bool     authorized;            // that read was the valid tag with a good checksum
    bool     valid_present;         // the valid tag is on the antenna right now (shaft unlocked by RFID)
    uint32_t reads;                 // frames received since boot
    uint32_t age_ms;                // time since the last read
} rfid_status_t;

void rfid_init(void);
void rfid_get_status(rfid_status_t *s);     // safe from any task
void rfid_task(void *params);
void rfid_test_task(void *params);  // only built with RFID_SELFTEST

#endif /* __RFID_H */
