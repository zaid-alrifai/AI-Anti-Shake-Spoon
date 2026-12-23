#include <stdio.h>
#include <stdint.h>
#include <stdbool.h>
#include <math.h>
#include "pico/stdlib.h"
#include "pico/multicore.h"
#include "hardware/sync.h"
#include "pico/cyw43_arch.h"
#include "pico/flash.h"
#include "btstack.h"

#include "imu.h"
#include "servos.h"
#include "adc.h"
#include "spoon.h"

// Servos get no PWM signal until this long after power-on (lets the capacitor charge)
#define SERVO_STARTUP_DELAY_MS 5000

typedef enum {
    MODE_LOCAL_STABILIZE = 1,
    MODE_RP5_PREDICTED = 2,
    MODE_RECORD_HOLD = 3      // recording: both servos held at the centre
} ControlMode;

// --- Shared State Variables (Protected by Spinlock) ---
static spin_lock_t *app_lock;
static uint32_t spinlock_num;

static volatile ControlMode current_mode = MODE_LOCAL_STABILIZE;
static volatile float rp5_target_pitch = 0.0f;

static volatile float latest_spoon_pitch     = 0.0f;
static volatile float latest_spoon_roll      = 0.0f;
static volatile float latest_hand_pitch      = 0.0f;
static volatile float latest_hand_roll       = 0.0f;
static volatile float latest_battery_voltage = 0.0f;

// BTstack connection state & timers
static volatile hci_con_handle_t hs_con_handle = HCI_CON_HANDLE_INVALID;
static btstack_timer_source_t telemetry_timer;
#define TELEMETRY_PERIOD_MS 100   // 10 Hz
static uint32_t telemetry_next_ms;

// Core 1 stack: the SDK default is only 2 KB, too small for CYW43 + BTstack, so give it 16 KB
static uint32_t core1_stack[4096];

// --- Forward Declarations ---
static void bt_packet_handler(uint8_t packet_type, uint16_t channel, uint8_t *packet, uint16_t size);
static uint16_t att_read_callback(hci_con_handle_t connection_handle, uint16_t att_handle, uint16_t offset, uint8_t *buffer, uint16_t buffer_size);
static int att_write_callback(hci_con_handle_t connection_handle, uint16_t att_handle, uint16_t transaction_mode, uint16_t offset, uint8_t *buffer, uint16_t buffer_size);
static void telemetry_timer_handler(btstack_timer_source_t *ts);
static void send_telemetry(void);
static void hci_event_handler(uint8_t packet_type, uint16_t channel, uint8_t *packet, uint16_t size);
static btstack_packet_callback_registration_t hci_event_cb;

// ==========================================
// CORE 1: Bluetooth & BTstack Loop
// ==========================================
static void core1_bt_entry(void) {
    if (cyw43_arch_init()) {
        printf("Failed to initialize CYW43 architecture!\n");
        return;
    }

    l2cap_init();
    sm_init();

    att_server_init(profile_data, att_read_callback, att_write_callback);

    // Register ATT-level packet handler for reliable connection events
    att_server_register_packet_handler(bt_packet_handler);

    // HCI-level handler: sees every disconnect, even ones before the ATT link was up
    hci_event_cb.callback = &hci_event_handler;
    hci_add_event_handler(&hci_event_cb);

    // AD length = 1 (type byte) + 9 name chars = 0x0A
    uint8_t adv_data[] = { 0x02, 0x01, 0x06, 0x0A, 0x09, 'S', 'D', 'P', ' ', 'S', 'p', 'o', 'o', 'n' };
    gap_advertisements_set_data(sizeof(adv_data), adv_data);
    gap_advertisements_enable(1);

    hci_power_control(HCI_POWER_ON);

    // Set up 10 Hz BTstack timer for safe core-1 notifications
    telemetry_next_ms = btstack_run_loop_get_time_ms() + TELEMETRY_PERIOD_MS;
    btstack_run_loop_set_timer(&telemetry_timer, TELEMETRY_PERIOD_MS);
    btstack_run_loop_set_timer_handler(&telemetry_timer, telemetry_timer_handler);
    btstack_run_loop_add_timer(&telemetry_timer);

    btstack_run_loop_execute();
}

static void bt_packet_handler(uint8_t packet_type, uint16_t channel, uint8_t *packet, uint16_t size) {
    if (packet_type != HCI_EVENT_PACKET) return;

    uint8_t event = hci_event_packet_get_type(packet);
    switch (event) {
        case ATT_EVENT_CONNECTED:
            hs_con_handle = att_event_connected_get_handle(packet);
            // Ask the Pi for a 15-30 ms connection interval (units of 1.25 ms), no latency, 4 s timeout
            gap_request_connection_parameter_update(hs_con_handle, 12, 24, 0, 400);
            printf("Raspberry Pi 5 Connected via BLE!\n");
            break;
        case ATT_EVENT_CAN_SEND_NOW:
            if (hs_con_handle != HCI_CON_HANDLE_INVALID) send_telemetry();
            break;
        default:
            break;
    }
}

static void hci_event_handler(uint8_t packet_type, uint16_t channel, uint8_t *packet, uint16_t size) {
    if (packet_type != HCI_EVENT_PACKET) return;
    if (hci_event_packet_get_type(packet) != HCI_EVENT_DISCONNECTION_COMPLETE) return;
    if (hci_event_disconnection_complete_get_status(packet) != 0) return;   // disconnect didn't happen

    hs_con_handle = HCI_CON_HANDLE_INVALID;

    // Fail-safe: fall back to local stabilization so the servo doesn't hold a stale AI target
    uint32_t save = spin_lock_blocking(app_lock);
    current_mode = MODE_LOCAL_STABILIZE;
    rp5_target_pitch = 0.0f;
    spin_unlock(app_lock, save);

    // BTstack restarts advertising on its own after a disconnect; this just makes sure it stays enabled
    gap_advertisements_enable(1);
    printf("BLE Disconnected. Back to local mode, advertising again.\n");
}


// Sends the newest readings; called when BTstack reports that a packet can be sent
static void send_telemetry(void) {
    uint32_t save = spin_lock_blocking(app_lock);
    float batt    = latest_battery_voltage;
    float s_pitch = latest_spoon_pitch;
    float s_roll  = latest_spoon_roll;
    float h_pitch = latest_hand_pitch;
    float h_roll  = latest_hand_roll;
    spin_unlock(app_lock, save);

    // 5 floats * 4 bytes = 20 bytes total payload
    uint8_t notif_data[20];
    __builtin_memcpy(&notif_data[0],  &batt,    4);
    __builtin_memcpy(&notif_data[4],  &s_pitch, 4);
    __builtin_memcpy(&notif_data[8],  &s_roll,  4);
    __builtin_memcpy(&notif_data[12], &h_pitch, 4);
    __builtin_memcpy(&notif_data[16], &h_roll,  4);

    att_server_notify(hs_con_handle,
                      ATT_CHARACTERISTIC_12345678_1234_5678_1234_56789abcdef1_01_VALUE_HANDLE,
                      notif_data, sizeof(notif_data));
}

// 10 Hz tick on core 1: ask BTstack for a send slot instead of sending blindly
static void telemetry_timer_handler(btstack_timer_source_t *ts) {
    if (hs_con_handle != HCI_CON_HANDLE_INVALID) {
        att_server_request_can_send_now_event(hs_con_handle);
    }

    // Schedule from a fixed time base (+100 ms, +200 ms, ...) so delays don't add up
    telemetry_next_ms += TELEMETRY_PERIOD_MS;
    uint32_t now = btstack_run_loop_get_time_ms();
    if ((int32_t)(telemetry_next_ms - now) < 1) telemetry_next_ms = now + 1;   // fell behind: resync
    btstack_run_loop_set_timer(ts, telemetry_next_ms - now);
    btstack_run_loop_add_timer(ts);
}

static uint16_t att_read_callback(hci_con_handle_t connection_handle, uint16_t att_handle, uint16_t offset, uint8_t *buffer, uint16_t buffer_size) {
    if (att_handle == ATT_CHARACTERISTIC_12345678_1234_5678_1234_56789abcdef1_01_VALUE_HANDLE) {
        uint32_t save = spin_lock_blocking(app_lock);
        float batt    = latest_battery_voltage;
        float s_pitch = latest_spoon_pitch;
        float s_roll  = latest_spoon_roll;
        float h_pitch = latest_hand_pitch;
        float h_roll  = latest_hand_roll;
        spin_unlock(app_lock, save);

        uint8_t data[20];
        __builtin_memcpy(&data[0],  &batt,    4);
        __builtin_memcpy(&data[4],  &s_pitch, 4);
        __builtin_memcpy(&data[8],  &s_roll,  4);
        __builtin_memcpy(&data[12], &h_pitch, 4);
        __builtin_memcpy(&data[16], &h_roll,  4);

        return att_read_callback_handle_blob(data, sizeof(data), offset, buffer, buffer_size);
    }
    return 0;
}

static int att_write_callback(hci_con_handle_t connection_handle, uint16_t att_handle, uint16_t transaction_mode, uint16_t offset, uint8_t *buffer, uint16_t buffer_size) {
    if (att_handle == ATT_CHARACTERISTIC_12345678_1234_5678_1234_56789abcdef2_01_VALUE_HANDLE) {
        if (buffer_size >= 5) {
            uint8_t new_mode = buffer[0];
            float new_target;
            __builtin_memcpy(&new_target, &buffer[1], 4);

            // Input validation: validate mode and check finite float (reject NaN/Inf)
            if (new_mode >= MODE_LOCAL_STABILIZE && new_mode <= MODE_RECORD_HOLD && isfinite(new_target)) {
                uint32_t save = spin_lock_blocking(app_lock);
                current_mode = (ControlMode)new_mode;
                rp5_target_pitch = new_target;
                spin_unlock(app_lock, save);
            }
        }
    }
    return 0;
}


// ==========================================
// CORE 0: Real-Time Control & Servo Scheduler
// ==========================================
int main(void) {
    stdio_init_all();
    sleep_ms(500);
    printf("Initializing Anti-Tremor Spoon (Pico W)...\n");

    spinlock_num = spin_lock_claim_unused(true);
    app_lock = spin_lock_init(spinlock_num);

    imu_init();
    adc_init_battery();

    IMUCalibration spoon_calib, hand_calib;
    imu_calibrate(MPU_SPOON_ADDR, &spoon_calib);
    imu_calibrate(MPU_HAND_ADDR, &hand_calib);

    // Startup delay: servo pins stay unconfigured (no PWM signal) until
    // SERVO_STARTUP_DELAY_MS after power-on. Time spent in init/calibration counts toward it.
    sleep_until(from_us_since_boot((uint64_t)SERVO_STARTUP_DELAY_MS * 1000));
    servos_pwm_init();

    // Let core 1 (BTstack) pause core 0 safely while it writes its key storage to flash
    flash_safe_execute_core_init();
    multicore_launch_core1_with_stack(core1_bt_entry, core1_stack, sizeof(core1_stack));

    absolute_time_t next_wakeup = get_absolute_time();
    // Control loop runs at 500 Hz (2 ms per tick)
    const uint32_t dt_us = 2000;
    float dt = 0.002f;

    float spoon_roll = 0.0f, spoon_pitch = 0.0f;
    float hand_roll = 0.0f, hand_pitch = 0.0f;

    int servo_counter = 0;
    int adc_counter = 0;

    while (true) {
        // --- 1. IMU Complementary Filter Updates (500 Hz) ---
        imu_update_complementary(MPU_SPOON_ADDR, &spoon_roll, &spoon_pitch, &spoon_calib, dt);
        imu_update_complementary(MPU_HAND_ADDR, &hand_roll, &hand_pitch, &hand_calib, dt);

        // Update all shared sensor readings safely under spinlock
        uint32_t save = spin_lock_blocking(app_lock);
        latest_spoon_pitch     = spoon_pitch;
        latest_spoon_roll      = spoon_roll;
        latest_hand_pitch      = hand_pitch;
        latest_hand_roll       = hand_roll;
        spin_unlock(app_lock, save);

        // --- 2. Servo Control Scheduler (50 Hz) ---
        servo_counter++;
        if (servo_counter >= 10) {   // 10 ticks x 2 ms = 20 ms
            servo_counter = 0;

            save = spin_lock_blocking(app_lock);
            ControlMode mode = current_mode;
            float ai_target_pitch = rp5_target_pitch;
            spin_unlock(app_lock, save);

            float target_roll = 0.0f;
            float target_pitch = 0.0f;

            if (mode == MODE_LOCAL_STABILIZE) {
                // Feedforward anti-tremor stabilization using the Hand IMU
                target_pitch = -hand_pitch;
                target_roll  = -hand_roll;
            }
            else if (mode == MODE_RP5_PREDICTED) {
                // Pitch follows the Pi 5 AI prediction; roll stays on local feedforward
                target_pitch = ai_target_pitch;
                target_roll  = -hand_roll;
            }

            // MODE_RECORD_HOLD: target_pitch and target_roll stay 0 (centre)

            servo_set_angles(target_roll, target_pitch);
        }

        // --- 3. Battery Voltage ADC Sampling (10 Hz) ---
        adc_counter++;
        if (adc_counter >= 50) {     // 50 ticks x 2 ms = 100 ms
            adc_counter = 0;
            float batt = adc_read_battery_voltage();

            save = spin_lock_blocking(app_lock);
            latest_battery_voltage = batt;
            spin_unlock(app_lock, save);
        }

        next_wakeup = delayed_by_us(next_wakeup, dt_us);
        sleep_until(next_wakeup);
    }

    return 0;
}