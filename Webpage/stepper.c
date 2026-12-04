#include "pico/stdlib.h"
#include "stepper.h"

static int32_t  s_current_pos;
static int32_t  s_target_pos;
static bool     s_clk_high;
static uint32_t s_next_rise;
static uint32_t s_fall_at;

static uint32_t now_ms(void) { return to_ms_since_boot(get_absolute_time()); }

void stepper_init(void)
{
    gpio_init(STEPPER_CLOCK_PIN);
    gpio_init(STEPPER_DIR_PIN);
    gpio_set_dir(STEPPER_CLOCK_PIN, GPIO_OUT);
    gpio_set_dir(STEPPER_DIR_PIN, GPIO_OUT);
    gpio_disable_pulls(STEPPER_CLOCK_PIN);
    gpio_disable_pulls(STEPPER_DIR_PIN);
    gpio_set_drive_strength(STEPPER_CLOCK_PIN, GPIO_DRIVE_STRENGTH_12MA);
    gpio_set_drive_strength(STEPPER_DIR_PIN, GPIO_DRIVE_STRENGTH_12MA);
    gpio_set_slew_rate(STEPPER_CLOCK_PIN, GPIO_SLEW_RATE_FAST);
    gpio_set_slew_rate(STEPPER_DIR_PIN, GPIO_SLEW_RATE_FAST);
    gpio_put(STEPPER_CLOCK_PIN, 0);
    stepper_set_direction(STEPPER_TRIGGER_CW);

    s_current_pos = 0;
    s_target_pos  = 0;
    s_clk_high    = false;
}

// SAA1042 CW/CCW: low = clockwise, high = counter-clockwise
void stepper_set_direction(uint8_t clockwise)
{
    gpio_put(STEPPER_DIR_PIN, !clockwise);
}

void stepper_unlock(void)
{
    if (s_target_pos != STEPPER_90_DEG_STEPS) {
        bool was_idle = (s_current_pos == s_target_pos);
        s_target_pos = STEPPER_90_DEG_STEPS;
        if (was_idle && !s_clk_high) {
            s_next_rise = now_ms();
        }
    }
}

void stepper_lock(void)
{
    if (s_target_pos != 0) {
        bool was_idle = (s_current_pos == s_target_pos);
        s_target_pos = 0;
        if (was_idle && !s_clk_high) {
            s_next_rise = now_ms();
        }
    }
}

bool stepper_is_moving(void)
{
    return (s_current_pos != s_target_pos) || s_clk_high;
}

void stepper_poll(void)
{
    uint32_t now = now_ms();

    if (s_clk_high && (int32_t)(now - s_fall_at) >= 0) {
        gpio_put(STEPPER_CLOCK_PIN, 0);
        s_clk_high = false;
    }

    if (s_current_pos != s_target_pos && !s_clk_high && (int32_t)(now - s_next_rise) >= 0) {
        bool move_cw = (s_target_pos > s_current_pos);
        stepper_set_direction(move_cw ? STEPPER_TRIGGER_CW : !STEPPER_TRIGGER_CW);
        busy_wait_us(5);    // brief setup time for SAA1042 DIR before CLK rising edge

        gpio_put(STEPPER_CLOCK_PIN, 1);
        s_clk_high = true;
        s_fall_at = now + STEP_PULSE_WIDTH_MS;
        s_current_pos += move_cw ? 1 : -1;

        s_next_rise += STEP_PERIOD_MS;
        if ((int32_t)(now - s_next_rise) > 0) {     // avoid burst after flash writes
            s_next_rise = now + STEP_PERIOD_MS;
        }
    }
}