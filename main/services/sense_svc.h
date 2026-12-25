/*
 * Motion sensing with WiFi (CSI = Channel State Information).
 *
 * The board pings the router about 50 times per second. For every reply the WiFi chip reports how
 * strongly each of the 64 subcarriers arrived. In a still room this pattern stays the same; a moving
 * person changes the reflections, so the pattern changes too. The "score" is how much the pattern
 * varied during the last second, in percent.
 *
 * It detects movement between and around the board and the access point. It cannot tell where or
 * who somebody is, and a person who sits perfectly still looks like an empty room.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

typedef enum {
    SENSE_OFF,              // not started, or no WiFi
    SENSE_WARMUP,           // waiting for enough packets
    SENSE_CAL_WAIT,         // calibration: time to leave the room
    SENSE_CAL_MEASURE,      // calibration: measuring the still room
    SENSE_CLEAR,
    SENSE_MOTION,
} sense_state_t;

typedef struct {
    sense_state_t state;
    float score;            // variation of the signal in percent
    float threshold;        // motion when the score stays above this
    bool calibrated;        // false = threshold is only a default guess
    bool cal_failed;        // the last calibration did not get enough packets
    int cal_left_s;         // seconds left in the current calibration step
    int packets_per_s;      // useful packets received (about 50 is normal)
    int8_t rssi;            // of the last packet, dBm
    uint32_t motions;       // motion events since sense_svc_start()
    int64_t last_motion_us; // esp_timer time of the last motion, 0 = none yet
} sense_status_t;

/**
 * @brief Start measuring (WiFi must be connected). Safe to call again after a reconnect.
 */
esp_err_t sense_svc_start(void);

void sense_svc_stop(void);

/**
 * @brief Learn what the still room looks like: wait 10 s, then measure for 10 s.
 *        The result is saved in NVS for the current access point.
 */
void sense_svc_calibrate(void);

void sense_svc_get_status(sense_status_t *out);
