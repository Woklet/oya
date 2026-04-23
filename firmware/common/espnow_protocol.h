#pragma once

#include <stdint.h>

#define OYA_MODULE_WIND  0x01
#define OYA_MODULE_RAIN  0x02
#define OYA_MODULE_ENV   0x03

typedef struct {
    uint8_t   module_type;
    uint8_t   firmware_version;
    uint16_t  battery_mv;
    uint16_t  solar_mv;
    uint32_t  sequence;
    uint32_t  uptime_sec;

    union {
        struct {
            float    wind_speed_ms;
            float    wind_dir_deg;
            float    wind_gust_ms;
            uint32_t pulse_count;
        } wind;

        struct {
            uint32_t tip_count;
            uint32_t tips_since_last;
        } rain;

        struct {
            float temperature_c;
            float humidity_pct;
            float pressure_hpa;
        } env;
    } data;
} __attribute__((packed)) oya_packet_t;
