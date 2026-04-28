#pragma once

#include "driver/gpio.h"

// Verify these against your board's pinout before wiring anything up.

// ---- Anemometer (hall effect) ----------------------------------------
#define PIN_ANEMOMETER      GPIO_NUM_4

// ---- Wind direction (AS5600 via I2C) ---------------------------------
#define PIN_I2C_SDA         GPIO_NUM_15
#define PIN_I2C_SCL         GPIO_NUM_16
#define I2C_BUS_PORT        I2C_NUM_0
#define I2C_SPEED_HZ        100000

// ---- Battery / solar ADC (voltage divider) ---------------------------
#define PIN_BATT_ADC        GPIO_NUM_1
#define PIN_SOLAR_ADC       GPIO_NUM_2
