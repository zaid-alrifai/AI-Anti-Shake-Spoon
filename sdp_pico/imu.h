#ifndef IMU_H
#define IMU_H

#include <stdint.h>

#define MPU_SPOON_ADDR 0x68
#define MPU_HAND_ADDR  0x69

typedef struct {
    float gyro_error_x;
    float gyro_error_y;
    float gyro_error_z;
} IMUCalibration;

void imu_init(void);
void imu_calibrate(uint8_t addr, IMUCalibration *calib);
void imu_update_complementary(uint8_t addr, float *roll, float *pitch, const IMUCalibration *calib, float dt);

#endif