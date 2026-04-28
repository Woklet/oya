#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/i2c_master.h"
#include "driver/gpio.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_log.h"

#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_http_server.h"
#include "nvs_flash.h"
#include <string.h>

#include "config.h"
#include "wifi_creds.h"

static const char *TAG = "sensor-rig";

#define AS5600_ADDR             0x36
#define AS5600_REG_STATUS       0x0B
#define AS5600_REG_RAW_ANGLE_H  0x0C
#define AS5600_REG_ANGLE_H      0x0E
#define AS5600_REG_AGC          0x1A
#define AS5600_REG_MAGNITUDE_H  0x1B

#define BME280_ADDR             0x76
#define BME280_REG_CHIP_ID      0xD0
#define BME280_REG_CTRL_HUM     0xF2
#define BME280_REG_CTRL_MEAS    0xF4
#define BME280_REG_CONFIG       0xF5
#define BME280_REG_DATA         0xF7
#define BME280_CHIP_ID          0x60

// Photoresistor wired as voltage divider on GPIO 6 for breadboard layout.
// On ESP32-S3, GPIO 6 = ADC1 channel 5.
// (Production wiring uses PIN_SOLAR_ADC = GPIO 2; this is a test-rig override.)
#define PHOTO_ADC_GPIO          6
#define PHOTO_ADC_CHAN          ADC_CHANNEL_5

static i2c_master_bus_handle_t   bus;
static i2c_master_dev_handle_t   as5600_dev, bme280_dev;
static adc_oneshot_unit_handle_t adc;

struct bme280_calib {
    uint16_t T1;
    int16_t  T2, T3;
    uint16_t P1;
    int16_t  P2, P3, P4, P5, P6, P7, P8, P9;
    uint8_t  H1;
    int16_t  H2;
    uint8_t  H3;
    int16_t  H4, H5;
    int8_t   H6;
    int32_t  t_fine;
};
static struct bme280_calib bme_cal;
static bool bme_ok = false;
static bool as5600_ok = false;

// Shared sensor state — updated by main loop, read by HTTP /api/data handler.
static SemaphoreHandle_t state_mutex;
static struct {
    float    wind_deg;
    bool     wind_md;
    uint16_t wind_mag;
    bool     wind_valid;
    float    temp_c, press_hpa, humid_pct;
    bool     bme_valid;
    int      light;
} g_state;

// ---- Generic I²C helpers --------------------------------------------

static esp_err_t reg_read(i2c_master_dev_handle_t dev, uint8_t reg, uint8_t *buf, size_t len)
{
    return i2c_master_transmit_receive(dev, &reg, 1, buf, len, 100);
}

static esp_err_t reg_write(i2c_master_dev_handle_t dev, uint8_t reg, uint8_t val)
{
    uint8_t b[2] = { reg, val };
    return i2c_master_transmit(dev, b, 2, 100);
}

static void i2c_init(void)
{
    i2c_master_bus_config_t bcfg = {
        .i2c_port          = I2C_BUS_PORT,
        .sda_io_num        = PIN_I2C_SDA,
        .scl_io_num        = PIN_I2C_SCL,
        .clk_source        = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
    };
    bcfg.flags.enable_internal_pullup = true;
    ESP_ERROR_CHECK(i2c_new_master_bus(&bcfg, &bus));

    i2c_device_config_t dcfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address  = AS5600_ADDR,
        .scl_speed_hz    = I2C_SPEED_HZ,
    };
    ESP_ERROR_CHECK(i2c_master_bus_add_device(bus, &dcfg, &as5600_dev));

    dcfg.device_address = BME280_ADDR;
    ESP_ERROR_CHECK(i2c_master_bus_add_device(bus, &dcfg, &bme280_dev));
}

static void i2c_scan_and_verify(void)
{
    ESP_LOGI(TAG, "I2C scan:");
    for (uint8_t addr = 0x08; addr < 0x78; addr++) {
        if (i2c_master_probe(bus, addr, 50) == ESP_OK) {
            const char *tag = "";
            if (addr == AS5600_ADDR) tag = "  <- AS5600";
            else if (addr == BME280_ADDR) tag = "  <- BME280";
            ESP_LOGI(TAG, "  device at 0x%02X%s", addr, tag);
        }
    }
    as5600_ok = (i2c_master_probe(bus, AS5600_ADDR, 200) == ESP_OK);
    bme_ok    = (i2c_master_probe(bus, BME280_ADDR, 200) == ESP_OK);
    ESP_LOGI(TAG, "AS5600 %s, BME280 %s",
             as5600_ok ? "present" : "MISSING",
             bme_ok    ? "present" : "MISSING");
}

// ---- AS5600 ----------------------------------------------------------

static bool as5600_read(float *deg, uint8_t *status, uint8_t *agc, uint16_t *mag)
{
    uint8_t s, a, m[2], ang[2];
    if (reg_read(as5600_dev, AS5600_REG_STATUS,      &s,  1) != ESP_OK) return false;
    if (reg_read(as5600_dev, AS5600_REG_AGC,         &a,  1) != ESP_OK) return false;
    if (reg_read(as5600_dev, AS5600_REG_MAGNITUDE_H,  m,  2) != ESP_OK) return false;
    if (reg_read(as5600_dev, AS5600_REG_ANGLE_H,    ang,  2) != ESP_OK) return false;
    *status = s;
    *agc    = a;
    *mag    = ((m[0]   & 0x0F) << 8) | m[1];
    uint16_t raw = ((ang[0] & 0x0F) << 8) | ang[1];
    *deg    = (raw / 4096.0f) * 360.0f;
    return true;
}

// ---- BME280 (Bosch reference compensation) ---------------------------

static int32_t bme280_compensate_T(int32_t adc_T, struct bme280_calib *c)
{
    int32_t v1 = ((((adc_T >> 3) - ((int32_t)c->T1 << 1))) * ((int32_t)c->T2)) >> 11;
    int32_t v2 = (((((adc_T >> 4) - ((int32_t)c->T1)) *
                    ((adc_T >> 4) - ((int32_t)c->T1))) >> 12) *
                  ((int32_t)c->T3)) >> 14;
    c->t_fine = v1 + v2;
    return (c->t_fine * 5 + 128) >> 8;       // 0.01 °C
}

static uint32_t bme280_compensate_P(int32_t adc_P, struct bme280_calib *c)
{
    int64_t v1 = ((int64_t)c->t_fine) - 128000;
    int64_t v2 = v1 * v1 * (int64_t)c->P6;
    v2 += ((v1 * (int64_t)c->P5) << 17);
    v2 += ((int64_t)c->P4) << 35;
    v1  = ((v1 * v1 * (int64_t)c->P3) >> 8) + ((v1 * (int64_t)c->P2) << 12);
    v1  = (((((int64_t)1) << 47) + v1)) * ((int64_t)c->P1) >> 33;
    if (v1 == 0) return 0;
    int64_t p = 1048576 - adc_P;
    p = (((p << 31) - v2) * 3125) / v1;
    v1 = (((int64_t)c->P9) * (p >> 13) * (p >> 13)) >> 25;
    v2 = (((int64_t)c->P8) * p) >> 19;
    p  = ((p + v1 + v2) >> 8) + (((int64_t)c->P7) << 4);
    return (uint32_t)p;                       // Pa * 256
}

static uint32_t bme280_compensate_H(int32_t adc_H, struct bme280_calib *c)
{
    int32_t v = c->t_fine - 76800;
    v = (((((adc_H << 14) - (((int32_t)c->H4) << 20) - (((int32_t)c->H5) * v)) +
           16384) >> 15) *
         (((((((v * ((int32_t)c->H6)) >> 10) *
              (((v * ((int32_t)c->H3)) >> 11) + 32768)) >> 10) +
            2097152) *
              ((int32_t)c->H2) +
           8192) >> 14));
    v -= (((((v >> 15) * (v >> 15)) >> 7) * ((int32_t)c->H1)) >> 4);
    if (v < 0) v = 0;
    if (v > 419430400) v = 419430400;
    return (uint32_t)(v >> 12);               // %RH * 1024
}

static esp_err_t bme280_init(void)
{
    uint8_t id;
    if (reg_read(bme280_dev, BME280_REG_CHIP_ID, &id, 1) != ESP_OK) return ESP_FAIL;
    ESP_LOGI(TAG, "BME280 chip ID: 0x%02X (expect 0x60)", id);
    if (id != BME280_CHIP_ID) return ESP_FAIL;

    uint8_t calib[26];
    if (reg_read(bme280_dev, 0x88, calib, 26) != ESP_OK) return ESP_FAIL;
    bme_cal.T1 = (calib[1]  << 8) | calib[0];
    bme_cal.T2 = (calib[3]  << 8) | calib[2];
    bme_cal.T3 = (calib[5]  << 8) | calib[4];
    bme_cal.P1 = (calib[7]  << 8) | calib[6];
    bme_cal.P2 = (calib[9]  << 8) | calib[8];
    bme_cal.P3 = (calib[11] << 8) | calib[10];
    bme_cal.P4 = (calib[13] << 8) | calib[12];
    bme_cal.P5 = (calib[15] << 8) | calib[14];
    bme_cal.P6 = (calib[17] << 8) | calib[16];
    bme_cal.P7 = (calib[19] << 8) | calib[18];
    bme_cal.P8 = (calib[21] << 8) | calib[20];
    bme_cal.P9 = (calib[23] << 8) | calib[22];
    bme_cal.H1 = calib[25];

    uint8_t hcalib[7];
    if (reg_read(bme280_dev, 0xE1, hcalib, 7) != ESP_OK) return ESP_FAIL;
    bme_cal.H2 = (hcalib[1] << 8) | hcalib[0];
    bme_cal.H3 = hcalib[2];
    bme_cal.H4 = ((int16_t)hcalib[3] << 4) | (hcalib[4] & 0x0F);
    bme_cal.H5 = ((int16_t)hcalib[5] << 4) | (hcalib[4] >> 4);
    bme_cal.H6 = (int8_t)hcalib[6];

    reg_write(bme280_dev, BME280_REG_CTRL_HUM, 0x01);   // hum oversample x1
    reg_write(bme280_dev, BME280_REG_CONFIG,   0x00);   // no IIR, no SPI
    return ESP_OK;
}

static bool bme280_read(float *t_c, float *p_hpa, float *h_pct)
{
    // Forced mode: temp x1 (bits 7:5=001), press x1 (bits 4:2=001), forced (bits 1:0=01)
    if (reg_write(bme280_dev, BME280_REG_CTRL_MEAS, (1<<5) | (1<<2) | 0x01) != ESP_OK) return false;
    vTaskDelay(pdMS_TO_TICKS(20));

    uint8_t d[8];
    if (reg_read(bme280_dev, BME280_REG_DATA, d, 8) != ESP_OK) return false;
    int32_t adc_P = (int32_t)((d[0] << 12) | (d[1] << 4) | (d[2] >> 4));
    int32_t adc_T = (int32_t)((d[3] << 12) | (d[4] << 4) | (d[5] >> 4));
    int32_t adc_H = (int32_t)((d[6] <<  8) |  d[7]);

    int32_t  T = bme280_compensate_T(adc_T, &bme_cal);
    uint32_t P = bme280_compensate_P(adc_P, &bme_cal);
    uint32_t H = bme280_compensate_H(adc_H, &bme_cal);
    *t_c   = T / 100.0f;
    *p_hpa = (P / 256.0f) / 100.0f;
    *h_pct = H / 1024.0f;
    return true;
}

// ---- ADC for photoresistor ------------------------------------------

static void adc_init(void)
{
    adc_oneshot_unit_init_cfg_t init_cfg = { .unit_id = ADC_UNIT_1 };
    ESP_ERROR_CHECK(adc_oneshot_new_unit(&init_cfg, &adc));

    adc_oneshot_chan_cfg_t chan_cfg = {
        .atten    = ADC_ATTEN_DB_12,           // ~0–3.3V usable range
        .bitwidth = ADC_BITWIDTH_DEFAULT,
    };
    ESP_ERROR_CHECK(adc_oneshot_config_channel(adc, PHOTO_ADC_CHAN, &chan_cfg));

    // No external 10k — use the chip's ~45kΩ internal pull-up as the
    // divider partner so the photoresistor-to-GND wiring works alone.
    gpio_set_pull_mode((gpio_num_t)PHOTO_ADC_GPIO, GPIO_PULLUP_ONLY);
}

static int adc_read_photo(void)
{
    int raw = -1;
    adc_oneshot_read(adc, PHOTO_ADC_CHAN, &raw);
    return raw;
}

// ---- Sensor state update --------------------------------------------

static void update_sensor_state(void)
{
    float wd = 0, t = 0, p = 0, h = 0;
    bool wv = false, bv = false, md = false;
    uint16_t mag = 0;

    if (as5600_ok) {
        uint8_t status, agc;
        if (as5600_read(&wd, &status, &agc, &mag)) {
            md = status & (1 << 5);
            wv = true;
        }
    }
    if (bme_ok) {
        bv = bme280_read(&t, &p, &h);
    }
    int photo = adc_read_photo();

    xSemaphoreTake(state_mutex, portMAX_DELAY);
    g_state.wind_deg   = wd;
    g_state.wind_md    = md;
    g_state.wind_mag   = mag;
    g_state.wind_valid = wv;
    g_state.temp_c     = t;
    g_state.press_hpa  = p;
    g_state.humid_pct  = h;
    g_state.bme_valid  = bv;
    g_state.light      = photo;
    xSemaphoreGive(state_mutex);
}

// ---- Web dashboard --------------------------------------------------

static const char dashboard_html[] = R"HTML(<!doctype html>
<html><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>Oya — Sensor Rig</title><style>
*{box-sizing:border-box}body{font-family:-apple-system,Segoe UI,sans-serif;margin:1.5em;background:#0d1117;color:#c9d1d9}
h1{color:#58a6ff;font-weight:500;margin:0 0 1em}
.grid{display:grid;grid-template-columns:repeat(auto-fit,minmax(180px,1fr));gap:.75em;max-width:780px}
.card{background:#161b22;padding:1em;border-radius:8px;border:1px solid #30363d}
.label{color:#8b949e;font-size:.8em;text-transform:uppercase;letter-spacing:.05em}
.value{font-size:1.9em;font-weight:600;margin-top:.25em;color:#e6edf3}
.unit{color:#8b949e;font-size:.55em;font-weight:400;margin-left:.15em}
.meta{color:#6e7681;font-size:.85em;margin-top:1.5em}
.bad{color:#f85149}
</style></head><body>
<h1>Oya — Sensor Rig</h1>
<div class="grid">
  <div class="card"><div class="label">Wind direction</div><div class="value" id="wind">—</div></div>
  <div class="card"><div class="label">Magnet</div><div class="value" id="mag">—</div></div>
  <div class="card"><div class="label">Temperature</div><div class="value" id="temp">—</div></div>
  <div class="card"><div class="label">Humidity</div><div class="value" id="humid">—</div></div>
  <div class="card"><div class="label">Pressure</div><div class="value" id="press">—</div></div>
  <div class="card"><div class="label">Light (raw ADC)</div><div class="value" id="light">—</div></div>
</div>
<div class="meta" id="meta">Loading…</div>
<script>
async function tick(){
  try{
    const d=await(await fetch('/api/data')).json();
    const el=(id,v)=>document.getElementById(id).innerHTML=v;
    if(d.wind.valid){el('wind',d.wind.deg.toFixed(1)+'<span class=unit>°</span>');
      el('mag',(d.wind.md?'Detected':'None')+'<span class=unit>(MAG='+d.wind.mag+')</span>')}
    else{el('wind','<span class=bad>err</span>');el('mag','<span class=bad>err</span>')}
    if(d.bme.valid){el('temp',d.bme.temp_c.toFixed(2)+'<span class=unit>°C</span>');
      el('press',d.bme.press_hpa.toFixed(1)+'<span class=unit>hPa</span>');
      el('humid',d.bme.humid_pct.toFixed(1)+'<span class=unit>%</span>')}
    else{el('temp','<span class=bad>err</span>');el('press','<span class=bad>err</span>');el('humid','<span class=bad>err</span>')}
    el('light',d.light);
    document.getElementById('meta').textContent='Updated '+new Date().toLocaleTimeString();
  }catch(e){document.getElementById('meta').textContent='Error: '+e.message}
}
tick();setInterval(tick,2000);
</script></body></html>)HTML";

static esp_err_t root_handler(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    return httpd_resp_send(req, dashboard_html, HTTPD_RESP_USE_STRLEN);
}

static esp_err_t api_data_handler(httpd_req_t *req)
{
    char buf[512];
    xSemaphoreTake(state_mutex, portMAX_DELAY);
    int n = snprintf(buf, sizeof(buf),
        "{\"wind\":{\"deg\":%.1f,\"md\":%s,\"mag\":%u,\"valid\":%s},"
        "\"bme\":{\"temp_c\":%.2f,\"press_hpa\":%.2f,\"humid_pct\":%.1f,\"valid\":%s},"
        "\"light\":%d}",
        g_state.wind_deg, g_state.wind_md ? "true" : "false", g_state.wind_mag,
        g_state.wind_valid ? "true" : "false",
        g_state.temp_c, g_state.press_hpa, g_state.humid_pct,
        g_state.bme_valid ? "true" : "false",
        g_state.light);
    xSemaphoreGive(state_mutex);
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_send(req, buf, n);
}

static void start_http_server(void)
{
    httpd_handle_t server = NULL;
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.max_uri_handlers = 4;
    if (httpd_start(&server, &config) != ESP_OK) {
        ESP_LOGE(TAG, "HTTP server failed to start");
        return;
    }
    httpd_uri_t root = { .uri = "/",         .method = HTTP_GET, .handler = root_handler,     .user_ctx = NULL };
    httpd_uri_t api  = { .uri = "/api/data", .method = HTTP_GET, .handler = api_data_handler, .user_ctx = NULL };
    httpd_register_uri_handler(server, &root);
    httpd_register_uri_handler(server, &api);
}

// ---- WiFi -----------------------------------------------------------

static void wifi_event_handler(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        esp_wifi_connect();
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        ESP_LOGW(TAG, "WiFi disconnected, retrying...");
        esp_wifi_connect();
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *event = (ip_event_got_ip_t *)data;
        ESP_LOGI(TAG, "Connected — dashboard: http://" IPSTR "/", IP2STR(&event->ip_info.ip));
    }
}

static void wifi_init(void)
{
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_sta();

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));

    ESP_ERROR_CHECK(esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_event_handler, NULL, NULL));
    ESP_ERROR_CHECK(esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP, wifi_event_handler, NULL, NULL));

    wifi_config_t wifi_config = {};
    strncpy((char*)wifi_config.sta.ssid,     WIFI_SSID, sizeof(wifi_config.sta.ssid));
    strncpy((char*)wifi_config.sta.password, WIFI_PASS, sizeof(wifi_config.sta.password));

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wifi_config));
    ESP_ERROR_CHECK(esp_wifi_start());
}

// ---- Main ------------------------------------------------------------

extern "C" void app_main(void)
{
    ESP_LOGI(TAG, "Oya sensor-rig — AS5600 + BME280 + photoresistor + dashboard");
    ESP_LOGI(TAG, "I2C SDA=GPIO%d SCL=GPIO%d  Photo ADC GPIO%d",
             PIN_I2C_SDA, PIN_I2C_SCL, PHOTO_ADC_GPIO);

    state_mutex = xSemaphoreCreateMutex();

    // NVS is needed for WiFi to store calibration data.
    esp_err_t nvs = nvs_flash_init();
    if (nvs == ESP_ERR_NVS_NO_FREE_PAGES || nvs == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        nvs_flash_init();
    }

    i2c_init();
    adc_init();
    i2c_scan_and_verify();

    if (bme_ok) {
        if (bme280_init() != ESP_OK) {
            ESP_LOGW(TAG, "BME280 init failed despite probe success");
            bme_ok = false;
        }
    }

    wifi_init();
    start_http_server();

    while (true) {
        update_sensor_state();

        char line[200];
        int  off = 0;
        if (g_state.wind_valid) {
            off += snprintf(line + off, sizeof(line) - off,
                "Wind=%6.1f° MD=%d MAG=%4u  ", g_state.wind_deg, g_state.wind_md, g_state.wind_mag);
        }
        if (g_state.bme_valid) {
            off += snprintf(line + off, sizeof(line) - off,
                "T=%5.2f°C P=%7.2fhPa H=%5.1f%%  ", g_state.temp_c, g_state.press_hpa, g_state.humid_pct);
        }
        snprintf(line + off, sizeof(line) - off, "Light=%4d", g_state.light);
        ESP_LOGI(TAG, "%s", line);

        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}
