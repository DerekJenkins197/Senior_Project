#include "FreeRTOS.h"
#include "task.h"
#include "queue.h"
#include "semphr.h"
#include <stdio.h>
#include "pico/stdlib.h"
#include "stepper.h"

#ifdef CYW43_WL_GPIO_LED_PIN
#include "pico/cyw43_arch.h"    // Pico W: LED is on the wireless chip, not a GPIO
#endif

typedef enum {
    CMD_RELATIVE,               // value = pulses, > 0 = CW, < 0 = CCW
    CMD_ABSOLUTE,               // value = target position in pulses
    CMD_ZERO,                   // current position becomes LOCKED_POSITION
} cmd_kind_t;

// One request for stepper_task. gen ties it to the command that made it, so a
// later command (which bumps cmd_gen) cuts it short between pulses.
typedef struct {
    cmd_kind_t kind;
    int32_t    value;
    uint32_t   gen;
} move_t;

static TaskHandle_t led_task_handle;
static QueueHandle_t move_queue;
static SemaphoreHandle_t cmd_mutex;         // commands come from the console task and the lwIP thread

static volatile uint32_t cmd_gen;           // bumped by every command
static volatile uint32_t step_period_ms = STEP_PERIOD_MS_DEFAULT;
static volatile bool led_ready;
static volatile bool moving;
static volatile bool moving_cw;
static volatile bool target_unlocked;       // last lock/unlock target, starts locked
static volatile int32_t position;           // pulses, CW positive, 0 = locked

/* The LED blinks in its own lower-priority task. On a Pico W each LED write
 * is a command to the wireless chip that can take a long time, so doing it in
 * stepper_task would stretch every step period.
 * It toggles every LED_HEARTBEAT_MS to show the code is running, and on
 * each step. On a Pico W it waits for stepper_led_ready() (the web task owns
 * cyw43_arch_init()).
 */
static void led_task(void *params)
{
    (void)params;
    bool led_on = false;        // what the LED should show
    bool shown = false;         // what the LED is actually showing

#ifndef CYW43_WL_GPIO_LED_PIN
    gpio_init(PICO_DEFAULT_LED_PIN);
    gpio_set_dir(PICO_DEFAULT_LED_PIN, GPIO_OUT);
    led_ready = true;
#endif

    TickType_t next_beat = xTaskGetTickCount() + pdMS_TO_TICKS(LED_HEARTBEAT_MS);

    while (1) {
        // Wake for a step, or every LED_POLL_MS to check the heartbeat
        if (ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(LED_POLL_MS)) != 0) {
            led_on = !led_on;
        }
        TickType_t now = xTaskGetTickCount();
        if ((int32_t)(now - next_beat) >= 0) {
            next_beat += pdMS_TO_TICKS(LED_HEARTBEAT_MS);
            led_on = !led_on;
        }

        if (led_ready && led_on != shown) {                 // only talk to the CYW43 on a change
            shown = led_on;
#ifdef CYW43_WL_GPIO_LED_PIN
            cyw43_arch_gpio_put(CYW43_WL_GPIO_LED_PIN, shown);
#else
            gpio_put(PICO_DEFAULT_LED_PIN, shown);
#endif
        }
    }
}

void stepper_led_ready(void)
{
    led_ready = true;
}

// SAA1042 CW/CCW: low = clockwise, high = counter-clockwise
static void set_direction(bool clockwise)
{
    gpio_put(STEPPER_DIR_PIN, !clockwise);
}

void stepper_init(void)
{
    // Clock and CW/CCW -> push-pull outputs, no pull-up/down
    gpio_init(STEPPER_CLOCK_PIN);
    gpio_init(STEPPER_DIR_PIN);
    gpio_set_dir(STEPPER_CLOCK_PIN, GPIO_OUT);
    gpio_set_dir(STEPPER_DIR_PIN, GPIO_OUT);
    gpio_disable_pulls(STEPPER_CLOCK_PIN);
    gpio_disable_pulls(STEPPER_DIR_PIN);
    // Default is 4 mA / slow slew; drive the SAA1042 inputs as hard as the STM32 did
    gpio_set_drive_strength(STEPPER_CLOCK_PIN, GPIO_DRIVE_STRENGTH_12MA);
    gpio_set_drive_strength(STEPPER_DIR_PIN, GPIO_DRIVE_STRENGTH_12MA);
    gpio_set_slew_rate(STEPPER_CLOCK_PIN, GPIO_SLEW_RATE_FAST);
    gpio_set_slew_rate(STEPPER_DIR_PIN, GPIO_SLEW_RATE_FAST);
    gpio_put(STEPPER_CLOCK_PIN, 0);                         // Clock starts low
    set_direction(true);

    move_queue = xQueueCreate(4, sizeof(move_t));
    configASSERT(move_queue != NULL);
    cmd_mutex = xSemaphoreCreateMutex();
    configASSERT(cmd_mutex != NULL);

    // LED shows each step
    xTaskCreate(led_task, "led", LED_TASK_STACK, NULL, LED_TASK_PRIORITY, &led_task_handle);
}

// Replaces whatever is running or queued with a new command
static void send_cmd(cmd_kind_t kind, int32_t value)
{
    xSemaphoreTake(cmd_mutex, portMAX_DELAY);
    move_t m = { .kind = kind, .value = value, .gen = ++cmd_gen };
    xQueueReset(move_queue);
    xQueueSend(move_queue, &m, 0);
    xSemaphoreGive(cmd_mutex);
}

void stepper_move(int32_t pulses)
{
    send_cmd(CMD_RELATIVE, pulses);
}

// Stops after the current pulse and drops anything queued
void stepper_stop(void)
{
    xSemaphoreTake(cmd_mutex, portMAX_DELAY);
    cmd_gen++;
    xQueueReset(move_queue);
    xSemaphoreGive(cmd_mutex);
}

void stepper_lock(void)
{
    target_unlocked = false;
    send_cmd(CMD_ABSOLUTE, LOCKED_POSITION);
}

void stepper_unlock(void)
{
    target_unlocked = true;
    send_cmd(CMD_ABSOLUTE, UNLOCKED_POSITION);
}

void stepper_toggle_lock(void)
{
    if (target_unlocked) {
        stepper_lock();
    } else {
        stepper_unlock();
    }
}

void stepper_zero(void)
{
    target_unlocked = false;
    send_cmd(CMD_ZERO, 0);
}

void stepper_set_period_ms(uint32_t ms)
{
    if (ms < STEP_PERIOD_MS_MIN) {
        ms = STEP_PERIOD_MS_MIN;
    } else if (ms > STEP_PERIOD_MS_MAX) {
        ms = STEP_PERIOD_MS_MAX;
    }
    step_period_ms = ms;
}

void stepper_get_status(stepper_status_t *s)
{
    // A command still in the queue counts as moving, so a status read right after one shows it
    s->moving = moving || uxQueueMessagesWaiting(move_queue) > 0;
    s->moving_cw = moving_cw;
    s->position = position;
    s->target_unlocked = target_unlocked;
    s->period_ms = step_period_ms;
    s->locked = !s->moving && s->position == LOCKED_POSITION;
    s->unlocked = !s->moving && s->position == UNLOCKED_POSITION;
}

void stepper_print_status(void)
{
    stepper_status_t s;
    stepper_get_status(&s);
    printf("status: %s, %s%s, position %ld pulses (%ld deg), period %lu ms, %d pulses/rev\n",
           s.locked ? "LOCKED" : s.unlocked ? "UNLOCKED" : s.moving ? (s.target_unlocked ? "unlocking" : "locking") : "between",
           s.moving ? "moving " : "idle", s.moving ? (s.moving_cw ? "CW" : "CCW") : "",
           (long)s.position, (long)(s.position * 360 / PULSES_PER_REV),
           (unsigned long)s.period_ms, PULSES_PER_REV);
}

/* Pulses the clock until the move is done or replaced:
 * high for STEP_PULSE_WIDTH_MS, every step_period_ms.
 */
static void run_move(int32_t pulses, uint32_t gen)
{
    if (pulses == 0) {
        return;
    }
    bool cw = pulses > 0;
    bool continuous = pulses == STEPPER_CONTINUOUS || pulses == -STEPPER_CONTINUOUS;
    uint32_t total = continuous ? 0 : (uint32_t)(cw ? pulses : -pulses);
    uint32_t done = 0;

    // Set direction while the clock is low, before the first rising edge
    set_direction(cw);
    busy_wait_us(100);
    moving_cw = cw;
    moving = true;

    TickType_t last_wake = xTaskGetTickCount();
    while (gen == cmd_gen && (continuous || done < total)) {
        uint32_t period = step_period_ms;
        uint32_t width = STEP_PULSE_WIDTH_MS < period / 2 ? STEP_PULSE_WIDTH_MS : period / 2;

        gpio_put(STEPPER_CLOCK_PIN, 1);                     // Clock pin high
        xTaskNotifyGive(led_task_handle);                   // toggle LED each step
        vTaskDelay(pdMS_TO_TICKS(width));
        gpio_put(STEPPER_CLOCK_PIN, 0);                     // Clock pin low
        position += cw ? 1 : -1;
        done++;
        vTaskDelayUntil(&last_wake, pdMS_TO_TICKS(period));
    }

    moving = false;
    printf("move %s: %lu pulses %s (%lu deg), position %ld\n",
           gen == cmd_gen ? "done" : "stopped", (unsigned long)done, cw ? "CW" : "CCW",
           (unsigned long)(done * 360 / PULSES_PER_REV), (long)position);
}

// Runs commands from the console and the web page, one at a time
void stepper_task(void *params)
{
    (void)params;
    move_t m;

    while (1) {
        if (xQueueReceive(move_queue, &m, portMAX_DELAY) != pdTRUE) {
            continue;
        }
        switch (m.kind) {
        case CMD_RELATIVE:
            run_move(m.value, m.gen);
            break;
        case CMD_ABSOLUTE:
            // Worked out here, between pulses, so position can't change underneath it
            run_move(m.value - position, m.gen);
            if (m.gen == cmd_gen && position == m.value) {
                printf("%s\n", m.value == UNLOCKED_POSITION ? "UNLOCKED" : "LOCKED");
            }
            break;
        case CMD_ZERO:
            position = LOCKED_POSITION;
            printf("position zeroed: this is now the locked position\n");
            break;
        }
    }
}
