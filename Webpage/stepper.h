#ifndef __STEPPER_H
#define __STEPPER_H

#include <stdbool.h>
#include <stdint.h>

#define STEPPER_CLOCK_PIN   22
#define STEPPER_DIR_PIN     21

/* 18 deg/full step = 20 steps/rev.
 * Half-step mode (40 steps/rev) -> 10 steps for 90 deg.
 * Full-step mode (20 steps/rev) ->  5 steps for 90 deg.
 */
#define STEPS_PER_REV        20
#define HALF_STEP            1       // 1 if SAA1042 Pin 8 is HIGH, 0 if LOW
#define GEAR_RATIO           35
#define STEPPER_TRIGGER_CW   1
#define STEPPER_90_DEG_STEPS ((STEPS_PER_REV * (HALF_STEP ? 2 : 1) * GEAR_RATIO) / 4)

#define STEPS_PER_OUTPUT_REV (STEPS_PER_REV * (HALF_STEP ? 2 : 1) * GEAR_RATIO)
#define STEPPER_JOG_DEG      5       // one press of a jog button on the web page

#define STEP_PERIOD_MS       5       // 200 Hz half-step (~1.75 s for 90 deg)
#define STEP_PULSE_WIDTH_MS  1       // 1 ms high pulse (SAA1042 only needs >= 10 us)

void stepper_init(void);
void stepper_set_direction(uint8_t clockwise);
void stepper_unlock(void);          // move to +90 deg from the origin
void stepper_lock(void);            // return to the origin
bool stepper_zero(void);            // current position becomes the origin; false if unlocked or moving
bool stepper_jog(int dir);          // +1 = 5 deg CW, -1 = 5 deg CCW; false if unlocked or moving
int  stepper_angle_deg(void);       // degrees from the origin, positive = CW
bool stepper_is_moving(void);       // true while current_pos != target_pos
bool stepper_is_unlocked(void);     // true after stepper_unlock() until stepper_lock()
void stepper_poll(void);            // call often from the main loop

#endif /* __STEPPER_H */