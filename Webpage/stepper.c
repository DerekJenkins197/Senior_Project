#include "pico/stdlib.h"
#include "stepper.h"

static int32_t  s_current_pos;
static int32_t  s_target_pos;
static bool     s_clk_high;
static uint32_t s_next_rise;
static uint32_t s_fall_at;
static int32_t  s_jog_count;        // net jog presses away from the origin
static bool     s_unlocked;         // true between stepper_unlock() and stepper_lock()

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
    s_jog_count   = 0;
    s_unlocked    = false;
}

// SAA1042 CW/CCW: low = clockwise, high = counter-clockwise
void stepper_set_direction(uint8_t clockwise)
{
    gpio_put(STEPPER_DIR_PIN, !clockwise);
}

// a / b rounded to the nearest integer (b > 0)
static int32_t div_round(int32_t a, int32_t b)
{
    return (a >= 0 ? a + b / 2 : a - b / 2) / b;
}

static void move_to(int32_t target)
{
    if (s_target_pos != target) {
        bool was_idle = (s_current_pos == s_target_pos);
        s_target_pos = target;
        if (was_idle && !s_clk_high) {
            s_next_rise = now_ms();
        }
    }
}

void stepper_unlock(void)
{
    s_unlocked = true;
    s_jog_count = 0;
    move_to(STEPPER_90_DEG_STEPS);
}

void stepper_lock(void)
{
    s_unlocked = false;
    s_jog_count = 0;
    move_to(0);
}

bool stepper_zero(void)
{
    if (s_unlocked || stepper_is_moving()) return false;
    s_current_pos = 0;
    s_target_pos  = 0;
    s_jog_count   = 0;
    return true;
}

bool stepper_jog(int dir)
{
    if (s_unlocked || stepper_is_moving()) return false;
    s_jog_count += (dir > 0) ? 1 : -1;
    // 5 deg is not a whole number of steps, so convert the total angle (no accumulated error)
    move_to(div_round(s_jog_count * STEPPER_JOG_DEG * STEPS_PER_OUTPUT_REV, 360));
    return true;
}

int stepper_angle_deg(void)
{
    return (int)div_round(s_current_pos * 360, STEPS_PER_OUTPUT_REV);
}

bool stepper_is_unlocked(void)
{
    return s_unlocked;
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