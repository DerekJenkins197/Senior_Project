#include "FreeRTOS.h"
#include "task.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include "pico/stdlib.h"
#include "pico/stdio_usb.h"
#include "stepper.h"
#include "web.h"
#include "rfid.h"

/* Debug console. Commands are typed on the Pico's USB serial port; output
 * also goes to a USB-UART adapter (PuTTY 115200 8N1, no flow control):
 *   GP4 (pin 6, UART1 TX) -> adapter RX
 *   GND (pin 8)           -> adapter GND
 */
#define CONSOLE_UART        uart1
#define CONSOLE_TX_PIN      4
#define CONSOLE_BAUD        115200

#define CONSOLE_TASK_PRIORITY   (tskIDLE_PRIORITY + 1)
#define CONSOLE_TASK_STACK      (configMINIMAL_STACK_SIZE * 2)
#define CONSOLE_POLL_MS         10
#define CONSOLE_LINE_MAX        32
#define MOVE_PULSES_MAX         100000

static void print_help(void)
{
    printf("\nwifi_motor: SAA1042 clock GP%d, CW/CCW GP%d, %d pulses per output rev (1:%d gearbox)\n",
           STEPPER_CLOCK_PIN, STEPPER_DIR_PIN, PULSES_PER_REV, GEAR_RATIO);
    printf("  Wi-Fi \"%s\" (password \"%s\"), web page at http://192.168.4.1\n", AP_SSID, AP_PASSWORD);
    printf("  RDM6300 on GP%d, valid tag \"%s\" unlocks while present\n", RFID_RX_PIN, RFID_VALID_TAG);
    printf("  l       toggle lock / unlock (%d deg)\n", LOCK_TURN_DEGREES);
    printf("  L / U   lock / unlock\n");
    printf("  z       call the current position locked\n");
    printf("  f [N]   N pulses CW  (default %d = 1 rev)\n", PULSES_PER_REV);
    printf("  b [N]   N pulses CCW (default %d = 1 rev)\n", PULSES_PER_REV);
    printf("  r / R   run CW / CCW until s\n");
    printf("  s       stop\n");
    printf("  p MS    step period in ms (%d-%d), smaller = faster\n", STEP_PERIOD_MS_MIN, STEP_PERIOD_MS_MAX);
    printf("  ?       this help + status\n");
    stepper_print_status();
    rfid_status_t r;
    rfid_get_status(&r);
    if (r.reads) {
        printf("rfid: last tag %s (%s), %lu ms ago, %lu reads%s\n", r.uid,
               r.authorized ? "authorized" : r.checksum_ok ? "not authorized" : "bad checksum",
               (unsigned long)r.age_ms, (unsigned long)r.reads, r.valid_present ? ", valid tag present" : "");
    } else {
        printf("rfid: no tag read yet\n");
    }
}

// Pulse count from the command's argument, or one revolution if there isn't one
static int32_t parse_pulses(const char *arg)
{
    char *end;
    long n = strtol(arg, &end, 10);
    if (end == arg) {
        return PULSES_PER_REV;
    }
    if (n < 1) {
        n = 1;
    } else if (n > MOVE_PULSES_MAX) {
        n = MOVE_PULSES_MAX;
    }
    return (int32_t)n;
}

static void run_command(char *line)
{
    while (isspace((unsigned char)*line)) {
        line++;
    }
    char cmd = *line;
    char *arg = cmd ? line + 1 : line;

    switch (cmd) {
    case '\0':
        break;
    case 'f':
        stepper_move(parse_pulses(arg));
        break;
    case 'b':
        stepper_move(-parse_pulses(arg));
        break;
    case 'r':
        stepper_move(STEPPER_CONTINUOUS);
        break;
    case 'R':
        stepper_move(-STEPPER_CONTINUOUS);
        break;
    case 's':
        stepper_stop();
        break;
    case 'l':
        stepper_toggle_lock();
        break;
    case 'L':
        stepper_lock();
        break;
    case 'U':
        stepper_unlock();
        break;
    case 'z':
        stepper_zero();
        break;
    case 'p': {
        char *end;
        long ms = strtol(arg, &end, 10);
        if (end == arg || ms < 0) {
            printf("usage: p MS\n");
        } else {
            stepper_set_period_ms((uint32_t)ms);
            stepper_print_status();
        }
        break;
    }
    case '?':
    case 'h':
        print_help();
        break;
    default:
        printf("unknown command '%c', type ? for help\n", cmd);
        break;
    }
}

// Reads a line at a time from USB serial and runs it; prints the help when a terminal connects
static void console_task(void *params)
{
    (void)params;
    char line[CONSOLE_LINE_MAX];
    int len = 0;
    bool was_connected = false;

    while (1) {
        bool connected = stdio_usb_connected();
        if (connected && !was_connected) {
            print_help();
        }
        was_connected = connected;

        int c;
        while ((c = getchar_timeout_us(0)) != PICO_ERROR_TIMEOUT) {
            if (c == '\r' || c == '\n') {
                if (len > 0) {
                    printf("\n");
                    line[len] = '\0';
                    len = 0;
                    run_command(line);
                }
            } else if ((c == '\b' || c == 0x7f) && len > 0) {
                len--;
                printf("\b \b");
            } else if (isprint(c) && len < CONSOLE_LINE_MAX - 1) {
                line[len++] = (char)c;
                putchar(c);                                 // echo, PuTTY doesn't by default
            }
        }
        vTaskDelay(pdMS_TO_TICKS(CONSOLE_POLL_MS));
    }
}

int main(void)
{
    // Not stdio_init_all(): UART0 belongs to the RFID reader (GP17)
    stdio_usb_init();
    stdio_uart_init_full(CONSOLE_UART, CONSOLE_BAUD, CONSOLE_TX_PIN, -1);   // TX only
    printf("\nwifi_motor starting, type ? for help\n");

    stepper_init();         // GP22 pulses the SAA1042 clock, GP21 sets direction
    rfid_init();            // GP17 = UART0 RX from the RDM6300 TX

    xTaskCreate(console_task, "console", CONSOLE_TASK_STACK, NULL,
                CONSOLE_TASK_PRIORITY, NULL);
    xTaskCreate(stepper_task, "stepper", STEPPER_TASK_STACK, NULL,
                STEPPER_TASK_PRIORITY, NULL);
    xTaskCreate(rfid_task, "rfid", RFID_TASK_STACK, NULL,
                RFID_TASK_PRIORITY, NULL);
#if RFID_SELFTEST
    xTaskCreate(rfid_test_task, "rfid_test", RFID_TASK_STACK, NULL,
                RFID_TASK_PRIORITY, NULL);
#endif
    xTaskCreate(web_task, "web", WEB_TASK_STACK, NULL,
                WEB_TASK_PRIORITY, NULL);

    vTaskStartScheduler();

    // Only reached if there wasn't enough heap to start the scheduler
    while (1) {
    }
    return -1;
}
