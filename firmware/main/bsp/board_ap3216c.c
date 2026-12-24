#include "bsp/board_ap3216c.h"
#include "bsp/board.h"
#include "app_config.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"

static const char *TAG = "bsp_ap3216c";

#define AP3216C_REG_SYS_CFG 0x00
#define AP3216C_REG_IR_L    0x0A
#define AP3216C_REG_IR_H    0x0B
#define AP3216C_REG_ALS_L   0x0C
#define AP3216C_REG_ALS_H   0x0D
#define AP3216C_REG_PS_L    0x0E
#define AP3216C_REG_PS_H    0x0F

static i2c_master_dev_handle_t s_dev   = NULL;
static bool                    s_ready = false;

static esp_err_t ap_wr(uint8_t reg, uint8_t val)
{
    uint8_t b[2] = { reg, val };
    return i2c_master_transmit(s_dev, b, sizeof(b), 50);
}

static esp_err_t ap_rd(uint8_t reg, uint8_t *out)
{
    return i2c_master_transmit_receive(s_dev, &reg, 1, out, 1, 50);
}

esp_err_t board_ap3216c_init(void)
{
    i2c_master_bus_handle_t bus = board_get_i2c_bus();
    if (!bus) return ESP_ERR_INVALID_STATE;

    if (i2c_master_probe(bus, I2C_ADDR_AP3216C, 25) != ESP_OK) {
        ESP_LOGW(TAG, "AP3216C not found at 0x%02X", I2C_ADDR_AP3216C);
        s_ready = false;
        return ESP_ERR_NOT_FOUND;
    }

    i2c_device_config_t cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = I2C_ADDR_AP3216C,
        .scl_speed_hz = 100000, /* 100kHz for generous margin on shared bus */
    };
    ESP_ERROR_CHECK(i2c_master_bus_add_device(bus, &cfg, &s_dev));

    /* Software reset, wait >=10ms, then enable ALS + PS + IR continuous mode */
    esp_err_t err = ap_wr(AP3216C_REG_SYS_CFG, 0x04);
    if (err != ESP_OK) return err;
    vTaskDelay(pdMS_TO_TICKS(20));

    err = ap_wr(AP3216C_REG_SYS_CFG, 0x03);
    if (err != ESP_OK) return err;
    vTaskDelay(pdMS_TO_TICKS(150));

    s_ready = true;
    ESP_LOGI(TAG, "AP3216C initialized (ALS+PS+IR @ 0x%02X)", I2C_ADDR_AP3216C);
    return ESP_OK;
}

bool board_ap3216c_is_ready(void)
{
    return s_ready;
}

esp_err_t board_ap3216c_read(board_ap3216c_sample_t *out)
{
    if (!s_ready || !out) return ESP_ERR_INVALID_STATE;

    uint8_t r[6] = {0};
    for (int i = 0; i < 6; i++) {
        esp_err_t err = ap_rd((uint8_t)(AP3216C_REG_IR_L + i), &r[i]);
        if (err != ESP_OK) return err;
    }

    out->ir_overflow  = (r[0] & 0x80) != 0;
    out->ir           = (uint16_t)(((uint16_t)r[1] << 2) | (r[0] & 0x03));
    out->als          = (uint16_t)(((uint16_t)r[3] << 8) | r[2]);
    out->obj_detected = (r[4] & 0x80) != 0;
    out->ps           = (uint16_t)(((uint16_t)(r[5] & 0x3F) << 4) | (r[4] & 0x0F));
    return ESP_OK;
}
