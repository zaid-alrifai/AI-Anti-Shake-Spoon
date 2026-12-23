#include "imu.h"
#include <stdio.h>
#include <stdint.h>
#include <math.h>
#include "pico/stdlib.h"
#include "hardware/gpio.h"
#include "hardware/i2c.h"
#include "pico/binary_info.h"

#define ALPHA 0.96f

// Persistent filter states for each named sensor
static float spoon_imu_pitch = 0.0f;
static float spoon_imu_roll  = 0.0f;
static float hand_imu_pitch  = 0.0f;
static float hand_imu_roll   = 0.0f;

// Every I2C transfer has a timeout, so a stuck bus can never freeze the control loop
// A normal transfer at 400 kHz takes about 50 us (register write) and 340 us (14-byte read),
// so these limits only matter when a transfer fails
#define I2C_WRITE_TIMEOUT_US 150
#define I2C_READ_TIMEOUT_US  600
#define I2C_TIMEOUT_US       I2C_READ_TIMEOUT_US
#define I2C_FAILS_TO_RECOVER 25     // about 25 ms of failed reads (two IMUs per 2 ms loop)

static int consecutive_fails = 0;

// Frees a bus where an IMU is holding SDA low: clock SCL until SDA is released, then send a STOP
static void i2c_bus_recover(void) {
    i2c_deinit(i2c_default);
    gpio_set_function(PICO_DEFAULT_I2C_SDA_PIN, GPIO_FUNC_SIO);
    gpio_set_function(PICO_DEFAULT_I2C_SCL_PIN, GPIO_FUNC_SIO);
    gpio_set_dir(PICO_DEFAULT_I2C_SDA_PIN, GPIO_IN);
    gpio_set_dir(PICO_DEFAULT_I2C_SCL_PIN, GPIO_OUT);
    for (int i = 0; i < 9 && !gpio_get(PICO_DEFAULT_I2C_SDA_PIN); i++) {
        gpio_put(PICO_DEFAULT_I2C_SCL_PIN, 0); sleep_us(5);
        gpio_put(PICO_DEFAULT_I2C_SCL_PIN, 1); sleep_us(5);
    }
    // STOP: SDA low -> high while SCL is high
    gpio_set_dir(PICO_DEFAULT_I2C_SDA_PIN, GPIO_OUT);
    gpio_put(PICO_DEFAULT_I2C_SDA_PIN, 0); sleep_us(5);
    gpio_put(PICO_DEFAULT_I2C_SCL_PIN, 1); sleep_us(5);
    gpio_put(PICO_DEFAULT_I2C_SDA_PIN, 1); sleep_us(5);

    i2c_init(i2c_default, 400 * 1000);
    gpio_set_function(PICO_DEFAULT_I2C_SDA_PIN, GPIO_FUNC_I2C);
    gpio_set_function(PICO_DEFAULT_I2C_SCL_PIN, GPIO_FUNC_I2C);

    // Wake both IMUs again in case one of them was reset (no full reset, so no long delay)
    uint8_t wake[2] = {0x6B, 0x00};
    i2c_write_timeout_us(i2c_default, MPU_SPOON_ADDR, wake, 2, false, I2C_TIMEOUT_US);
    i2c_write_timeout_us(i2c_default, MPU_HAND_ADDR, wake, 2, false, I2C_TIMEOUT_US);
}

// Reads 14 bytes starting at 0x3B (accel, temp, gyro). Returns false if the I2C transfer failed.
static bool mpu6050_read_all(uint8_t addr, uint8_t *buffer) {
    uint8_t reg = 0x3B;
    bool ok = i2c_write_timeout_us(i2c_default, addr, &reg, 1, true, I2C_WRITE_TIMEOUT_US) == 1 &&
              i2c_read_timeout_us(i2c_default, addr, buffer, 14, false, I2C_READ_TIMEOUT_US) == 14;
    if (ok) {
        consecutive_fails = 0;
    } else if (++consecutive_fails >= I2C_FAILS_TO_RECOVER) {
        i2c_bus_recover();
        consecutive_fails = 0;
    }
    return ok;
}

static void mpu6050_reset_device(uint8_t addr) {
    uint8_t buf[2];
    buf[0] = 0x6B; buf[1] = 0x80;
    i2c_write_timeout_us(i2c_default, addr, buf, 2, false, I2C_TIMEOUT_US);
    sleep_ms(100);
    buf[0] = 0x6B; buf[1] = 0x00;
    i2c_write_timeout_us(i2c_default, addr, buf, 2, false, I2C_TIMEOUT_US);
    sleep_ms(10);
}

void imu_init(void) {
    i2c_init(i2c_default, 400 * 1000);
    gpio_set_function(PICO_DEFAULT_I2C_SDA_PIN, GPIO_FUNC_I2C);
    gpio_set_function(PICO_DEFAULT_I2C_SCL_PIN, GPIO_FUNC_I2C);
    gpio_pull_up(PICO_DEFAULT_I2C_SDA_PIN);
    gpio_pull_up(PICO_DEFAULT_I2C_SCL_PIN);
    bi_decl(bi_2pins_with_func(PICO_DEFAULT_I2C_SDA_PIN, PICO_DEFAULT_I2C_SCL_PIN, GPIO_FUNC_I2C));

    mpu6050_reset_device(MPU_SPOON_ADDR);
    mpu6050_reset_device(MPU_HAND_ADDR);
}

void imu_calibrate(uint8_t addr, IMUCalibration *calib) {
    uint8_t buffer[14];
    float gyro_sum_x = 0, gyro_sum_y = 0, gyro_sum_z = 0;
    int samples = 200;
    int good = 0;

    const char *sensor_name = (addr == MPU_SPOON_ADDR) ? "spoon_imu" : "hand_imu";
    printf("Calibrating Gyro for %s (0x%02X)... Keep still!\n", sensor_name, addr);

    for (int i = 0; i < samples; i++) {
        if (mpu6050_read_all(addr, buffer)) {
            int16_t gyro_x_raw = (buffer[8] << 8) | buffer[9];
            int16_t gyro_y_raw = (buffer[10] << 8) | buffer[11];
            int16_t gyro_z_raw = (buffer[12] << 8) | buffer[13];

            gyro_sum_x += gyro_x_raw / 131.0f;
            gyro_sum_y += gyro_y_raw / 131.0f;
            gyro_sum_z += gyro_z_raw / 131.0f;
            good++;
        }
        sleep_ms(3);
    }

    // Only average the samples that were actually read
    calib->gyro_error_x = good ? gyro_sum_x / good : 0.0f;
    calib->gyro_error_y = good ? gyro_sum_y / good : 0.0f;
    calib->gyro_error_z = good ? gyro_sum_z / good : 0.0f;

    printf("Gyro Calibration complete for %s (%d/%d good reads).\n", sensor_name, good, samples);
}

void imu_update_complementary(uint8_t addr, float *roll, float *pitch, const IMUCalibration *calib, float dt) {
    uint8_t buffer[14];

    // Select named sensor state storage based on address
    float *p_pitch = (addr == MPU_SPOON_ADDR) ? &spoon_imu_pitch : &hand_imu_pitch;
    float *p_roll  = (addr == MPU_SPOON_ADDR) ? &spoon_imu_roll  : &hand_imu_roll;

    // If the read fails, keep the last good angles instead of computing from an unfilled buffer
    if (!mpu6050_read_all(addr, buffer)) {
        *pitch = *p_pitch;
        *roll  = *p_roll;
        return;
    }

    int16_t accel_x = (buffer[0] << 8) | buffer[1];
    int16_t accel_y = (buffer[2] << 8) | buffer[3];
    int16_t accel_z = (buffer[4] << 8) | buffer[5];

    int16_t gyro_x_raw = (buffer[8] << 8) | buffer[9];
    int16_t gyro_y_raw = (buffer[10] << 8) | buffer[11];

    // Convert raw counts to deg/s first, then subtract bias
    float gyro_x = ((float)gyro_x_raw / 131.0f) - calib->gyro_error_x;
    float gyro_y = ((float)gyro_y_raw / 131.0f) - calib->gyro_error_y;

    // Accelerometer angle measurements
    float angle_from_accel_y = atan2f(
        (float)accel_y,
        sqrtf((float)accel_x * (float)accel_x + (float)accel_z * (float)accel_z)
    ) * (180.0f / 3.14159265f);

    float angle_from_accel_x = atan2f(
        -(float)accel_x,
        sqrtf((float)accel_y * (float)accel_y + (float)accel_z * (float)accel_z)
    ) * (180.0f / 3.14159265f);

    // Axis mapping that matches how the IMUs are mounted on the spoon:
    // gyro_x + accel_y -> pitch, gyro_y + -accel_x -> roll
    *p_pitch = ALPHA * (*p_pitch + gyro_x * dt) + (1.0f - ALPHA) * angle_from_accel_y;
    *p_roll  = ALPHA * (*p_roll  + gyro_y * dt) + (1.0f - ALPHA) * angle_from_accel_x;

    // Output pointers
    *pitch = *p_pitch;
    *roll  = *p_roll;
}