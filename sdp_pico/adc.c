#include "adc.h"
#include "pico/stdlib.h"
#include "hardware/adc.h"


void adc_init_battery(void)
{
    adc_init();
    adc_gpio_init(26);
    adc_select_input(0);
}

float adc_read_battery_voltage(void)
{
    uint16_t raw = adc_read();

    float adc_voltage = raw * (3.3f / 4095.0f);

    // Assumes two equal resistors in the voltage divider.
    float battery_voltage = adc_voltage * 2.0f;

    return battery_voltage;
}
