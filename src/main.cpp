#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/pulse_cnt.h"
#include "driver/i2c_master.h"
#include "esp_log.h"

#include "config.h"

static const char *TAG = "oya-wind";

// AS5600 — 12-bit filtered angle output
#define AS5600_ADDR         0x36
#define AS5600_REG_ANGLE_H  0x0E  // High byte (bits [11:8]), Low byte follows

static pcnt_unit_handle_t   pcnt_unit;
static i2c_master_dev_handle_t as5600_dev;

// ---- Pulse counter (anemometer) --------------------------------------
// In production this moves to ULP for deep-sleep pulse counting.
// For bench testing, PCNT hardware peripheral is sufficient.

static void pulse_counter_init(void)
{
    pcnt_unit_config_t unit_cfg = {
        .high_limit = 32767,
        .low_limit  = -1,
    };
    pcnt_new_unit(&unit_cfg, &pcnt_unit);

    pcnt_chan_config_t chan_cfg = {
        .edge_gpio_num  = PIN_ANEMOMETER,
        .level_gpio_num = -1,
    };
    pcnt_channel_handle_t chan;
    pcnt_new_channel(pcnt_unit, &chan_cfg, &chan);
    pcnt_channel_set_edge_action(chan,
        PCNT_CHANNEL_EDGE_ACTION_INCREASE,
        PCNT_CHANNEL_EDGE_ACTION_HOLD);

    pcnt_unit_enable(pcnt_unit);
    pcnt_unit_clear_count(pcnt_unit);
    pcnt_unit_start(pcnt_unit);
}

// ---- AS5600 wind direction -------------------------------------------

static void i2c_init(void)
{
    i2c_master_bus_config_t bus_cfg = {
        .i2c_port           = I2C_BUS_PORT,
        .sda_io_num         = PIN_I2C_SDA,
        .scl_io_num         = PIN_I2C_SCL,
        .clk_source         = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt  = 7,
        .flags.enable_internal_pullup = true,
    };
    i2c_master_bus_handle_t bus;
    i2c_new_master_bus(&bus_cfg, &bus);

    i2c_device_config_t dev_cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address  = AS5600_ADDR,
        .scl_speed_hz    = I2C_SPEED_HZ,
    };
    i2c_master_bus_add_device(bus, &dev_cfg, &as5600_dev);
}

static float as5600_read_angle(void)
{
    uint8_t reg = AS5600_REG_ANGLE_H;
    uint8_t data[2];
    esp_err_t err = i2c_master_transmit_receive(as5600_dev, &reg, 1, data, 2, 100);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "AS5600 read failed: %s", esp_err_to_name(err));
        return -1.0f;
    }
    uint16_t raw = ((uint16_t)(data[0] & 0x0F) << 8) | data[1];
    return (raw / 4096.0f) * 360.0f;
}

// ---- Main ------------------------------------------------------------

extern "C" void app_main(void)
{
    ESP_LOGI(TAG, "Oya wind module — bench test");
    pulse_counter_init();
    i2c_init();

    int last_count = 0;

    while (true) {
        int count = 0;
        pcnt_unit_get_count(pcnt_unit, &count);
        int delta = count - last_count;
        last_count = count;

        float direction = as5600_read_angle();

        ESP_LOGI(TAG, "Pulses: %d (%+d/s)  Direction: %.1f°", count, delta, direction);

        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}
