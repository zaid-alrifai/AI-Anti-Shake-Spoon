#ifndef SERVOS_H
#define SERVOS_H

#include <stdint.h>

void servos_pwm_init(void);
void roll_servo_pwm_duty_cycle(int dutyCycle);
void pitch_servo_pwm_duty_cycle(int dutyCycle);
void servo_set_angles(float roll_angle, float pitch_angle);

#endif