#include "servos.h"
#include "pico/stdlib.h"
#include "hardware/pwm.h"

static uint slice_num;

// Helper function to map -67.5 to 67.5 degrees to 1000 to 2000 microseconds
static int map_angle_to_duty_cycle(float angle) {
    // Clamp angle to safe physical boundaries
    if (angle < -67.5f) angle = -67.5f;
    if (angle >  67.5f) angle =  67.5f;

    // Linear mapping formula: maps [-67.5, 67.5] -> [1000, 2000]
    float duty = ((angle - (-67.5f)) / (67.5f - (-67.5f))) * (2000.0f - 1000.0f) + 1000.0f;
    
    return (int)duty;
}

void servos_pwm_init(void) {
    // Tell GPIO 0 and 1 they are allocated to the PWM
    gpio_set_function(0, GPIO_FUNC_PWM);
    gpio_set_function(1, GPIO_FUNC_PWM);

    // Find out which PWM slice is connected to GPIO 0 (it's slice 0) and GPIO 1 is on the same slice
    slice_num = pwm_gpio_to_slice_num(0);
    
    // Make the frequency of the PWM signal 50 Hz (20 ms period)
    pwm_set_clkdiv(slice_num, 125.0f);  // 125 MHz ÷ 125 = 1 MHz
    pwm_set_wrap(slice_num, 19999);     // counts 0 to 19999 = 20,000 ticks, 20 ms

    // Make the servos go to the center position (1.5 ms pulse width)
    pwm_set_chan_level(slice_num, PWM_CHAN_A, 1500); // GPIO 0
    pwm_set_chan_level(slice_num, PWM_CHAN_B, 1500); // GPIO 1

    pwm_set_enabled(slice_num, true);
}

void roll_servo_pwm_duty_cycle(int dutyCycle) {
    pwm_set_chan_level(slice_num, PWM_CHAN_A, dutyCycle);
}

void pitch_servo_pwm_duty_cycle(int dutyCycle) {
    pwm_set_chan_level(slice_num, PWM_CHAN_B, dutyCycle);
}

// New function: set both servos using angle values in degrees
void servo_set_angles(float roll_angle, float pitch_angle) {
    int roll_duty = map_angle_to_duty_cycle(roll_angle);
    int pitch_duty = map_angle_to_duty_cycle(pitch_angle);

    pwm_set_chan_level(slice_num, PWM_CHAN_A, roll_duty);
    pwm_set_chan_level(slice_num, PWM_CHAN_B, pitch_duty);
}