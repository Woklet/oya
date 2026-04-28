#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/i2c_master.h"
#include "driver/gpio.h"
#include "esp_log.h"

#include "config.h"

static const char *TAG = "as5600-test";

#define AS5600_ADDR             0x36
#define AS5600_REG_STATUS       0x0B
#define AS5600_REG_RAW_ANGLE_H  0x0C
#define AS5600_REG_ANGLE_H      0x0E
#define AS5600_REG_AGC          0x1A
#define AS5600_REG_MAGNITUDE_H  0x1B

static i2c_master_bus_handle_t  bus;
static i2c_master_dev_handle_t  as5600_dev;

static void i2c_init(void)
{
    i2c_master_bus_config_t bus_cfg = {
        .i2c_port          = I2C_BUS_PORT,
        .sda_io_num        = PIN_I2C_SDA,
        .scl_io_num        = PIN_I2C_SCL,
        .clk_source        = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
    };
    bus_cfg.flags.enable_internal_pullup = true;
    ESP_ERROR_CHECK(i2c_new_master_bus(&bus_cfg, &bus));

    i2c_device_config_t dev_cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address  = AS5600_ADDR,
        .scl_speed_hz    = I2C_SPEED_HZ,
    };
    ESP_ERROR_CHECK(i2c_master_bus_add_device(bus, &dev_cfg, &as5600_dev));
}

static void i2c_scan(void)
{
    ESP_LOGI(TAG, "I2C scan on SDA=GPIO%d SCL=GPIO%d:", PIN_I2C_SDA, PIN_I2C_SCL);
    int found = 0;
    for (uint8_t addr = 0x08; addr < 0x78; addr++) {
        if (i2c_master_probe(bus, addr, 50) == ESP_OK) {
            ESP_LOGI(TAG, "  device at 0x%02X%s", addr,
                     addr == AS5600_ADDR ? "  <- AS5600" : "");
            found++;
        }
    }
    if (!found) ESP_LOGW(TAG, "  no devices responding — check wiring + pull-ups");

    // Targeted probes at addresses the AS5600 family might use, with
    // explicit error codes so we can tell "no ACK" apart from "bus error".
    static const uint8_t targets[] = { 0x36, 0x40 };
    for (size_t i = 0; i < sizeof(targets); i++) {
        esp_err_t e = i2c_master_probe(bus, targets[i], 200);
        ESP_LOGI(TAG, "  targeted probe 0x%02X -> %s", targets[i], esp_err_to_name(e));
    }
}

static esp_err_t reg_read(uint8_t reg, uint8_t *buf, size_t len)
{
    return i2c_master_transmit_receive(as5600_dev, &reg, 1, buf, len, 100);
}

static void gpio_continuity_test(void)
{
    gpio_config_t cfg = {
        .pin_bit_mask = (1ULL << PIN_I2C_SDA) | (1ULL << PIN_I2C_SCL),
        .mode         = GPIO_MODE_OUTPUT,
        .pull_up_en   = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type    = GPIO_INTR_DISABLE,
    };
    gpio_config(&cfg);

    for (int i = 0; i < 3; i++) {
        ESP_LOGI(TAG, ">>> SDA(GPIO%d) and SCL(GPIO%d) driven LOW — measure should read ~0V on AS5600",
                 PIN_I2C_SDA, PIN_I2C_SCL);
        gpio_set_level((gpio_num_t)PIN_I2C_SDA, 0);
        gpio_set_level((gpio_num_t)PIN_I2C_SCL, 0);
        vTaskDelay(pdMS_TO_TICKS(3000));

        ESP_LOGI(TAG, ">>> SDA and SCL driven HIGH — measure should read ~3.3V on AS5600");
        gpio_set_level((gpio_num_t)PIN_I2C_SDA, 1);
        gpio_set_level((gpio_num_t)PIN_I2C_SCL, 1);
        vTaskDelay(pdMS_TO_TICKS(3000));
    }

    cfg.mode = GPIO_MODE_INPUT;
    gpio_config(&cfg);
}

extern "C" void app_main(void)
{
    ESP_LOGI(TAG, "AS5600 diagnostic — SDA=GPIO%d SCL=GPIO%d ADDR=0x%02X",
             PIN_I2C_SDA, PIN_I2C_SCL, AS5600_ADDR);

    gpio_continuity_test();

    i2c_init();
    i2c_scan();

    while (true) {
        uint8_t status, agc;
        uint8_t raw_angle[2], angle[2], magnitude[2];

        esp_err_t e1 = reg_read(AS5600_REG_STATUS,      &status,    1);
        esp_err_t e2 = reg_read(AS5600_REG_AGC,         &agc,       1);
        esp_err_t e3 = reg_read(AS5600_REG_MAGNITUDE_H, magnitude,  2);
        esp_err_t e4 = reg_read(AS5600_REG_RAW_ANGLE_H, raw_angle,  2);
        esp_err_t e5 = reg_read(AS5600_REG_ANGLE_H,     angle,      2);

        if (e1 || e2 || e3 || e4 || e5) {
            ESP_LOGW(TAG, "read error  status=%s agc=%s mag=%s raw=%s ang=%s",
                     esp_err_to_name(e1), esp_err_to_name(e2),
                     esp_err_to_name(e3), esp_err_to_name(e4),
                     esp_err_to_name(e5));
        } else {
            bool md = status & (1 << 5);
            bool ml = status & (1 << 4);
            bool mh = status & (1 << 3);
            uint16_t raw  = ((raw_angle[0] & 0x0F) << 8) | raw_angle[1];
            uint16_t filt = ((angle[0]     & 0x0F) << 8) | angle[1];
            uint16_t mag  = ((magnitude[0] & 0x0F) << 8) | magnitude[1];
            float deg = (filt / 4096.0f) * 360.0f;

            ESP_LOGI(TAG,
                "MD=%d ML=%d MH=%d  AGC=%3u  MAG=%4u  RAW=%4u  ANG=%4u  %.1f°",
                md, ml, mh, agc, mag, raw, filt, deg);
        }

        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}
