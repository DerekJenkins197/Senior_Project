#ifndef __STEPPER_H
#define __STEPPER_H

#include <stdbool.h>
#include <stdint.h>

/* SAA1042 stepper driver connections (Pico W)
 *   GP22 (pin 29) -> Pin 7  (Clock)   one pulse per step
 *   GP21 (pin 27) -> Pin 10 (CW/CCW)
 *   GND           -> Pin 9  (Set) and pins 4, 5, 12, 13 (Gnd, shared with the Pico)
 *   5 V           -> Pin 8  (Full/Half step, high = half step)
 *   5 V           -> Pins 2, 15 (V_M) and pin 11 (V_D)
 *   47k to GND    -> Pin 6  (Bias)
 * Motor coils: Black/Brown on pins 1/3, Orange/Yellow on pins 14/16
 */
#define STEPPER_CLOCK_PIN   22
#define STEPPER_DIR_PIN     21

/* 15 mm 4-wire geared stepper: 18 degrees per full step (20 steps/rev) at
 * the motor, then a 1:35 gearbox, so 1400 half-step pulses per output turn.
 * HALF_STEP must match the wiring of SAA1042 pin 8 (high = half step).
 */
#define STEPS_PER_REV       20
#define HALF_STEP           1
#define GEAR_RATIO          35
#define PULSES_PER_REV      (STEPS_PER_REV * (HALF_STEP + 1) * GEAR_RATIO)   // output shaft

#define STEP_PERIOD_MS_DEFAULT  5       // time between step pulses (5 ms = the fastest, 7 s per output rev)
#define STEP_PERIOD_MS_MIN      5
#define STEP_PERIOD_MS_MAX      2000
#define STEP_PULSE_WIDTH_MS     10      // high time of each step pulse, capped at half the period

/* Lock / unlock. The shaft position at power-up (or after stepper_zero()) is
 * "locked". Unlocking turns LOCK_TURN_DEGREES clockwise, locking turns back.
 */
#define LOCK_TURN_DEGREES       90
#define LOCKED_POSITION         0
#define UNLOCKED_POSITION       (LOCK_TURN_DEGREES * PULSES_PER_REV / 360)   // 350 pulses

#define STEPPER_CONTINUOUS  INT32_MAX   // stepper_move(+/-STEPPER_CONTINUOUS) runs until stepper_stop()

#define STEPPER_TASK_PRIORITY   (tskIDLE_PRIORITY + 2)
#define STEPPER_TASK_STACK      (configMINIMAL_STACK_SIZE * 2)
#define LED_TASK_PRIORITY       (tskIDLE_PRIORITY + 1)      // below the stepper
#define LED_TASK_STACK          (configMINIMAL_STACK_SIZE * 2)
#define LED_HEARTBEAT_MS        500     // LED toggle period: one blink per second
#define LED_POLL_MS             10

typedef struct {
    bool     locked;            // at LOCKED_POSITION and not moving
    bool     unlocked;          // at UNLOCKED_POSITION and not moving
    bool     moving;
    bool     moving_cw;
    bool     target_unlocked;   // where the last lock/unlock command was headed
    int32_t  position;          // pulses, CW positive
    uint32_t period_ms;
} stepper_status_t;

void stepper_init(void);
void stepper_task(void *params);
void stepper_led_ready(void);           // call once cyw43_arch_init() has succeeded (Pico W LED)

// All of these can be called from any task, including lwIP callbacks
void stepper_move(int32_t pulses);      // relative: > 0 = CW, < 0 = CCW
void stepper_stop(void);
void stepper_lock(void);                // go to LOCKED_POSITION
void stepper_unlock(void);              // go to UNLOCKED_POSITION
void stepper_toggle_lock(void);         // reverse the last lock/unlock target
void stepper_zero(void);                // call the current position locked (stops first)
void stepper_set_period_ms(uint32_t ms);
void stepper_get_status(stepper_status_t *s);
void stepper_print_status(void);

#endif /* __STEPPER_H */
