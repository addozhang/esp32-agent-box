#include "bsp/board_imu.h"
#include "bsp/board.h"
#include "app_config.h"

#include "esp_log.h"

static const char *TAG = "bsp_imu";

#define QMI_REG_WHO_AM_I 0x00
#define QMI_REG_CTRL1    0x02
#define QMI_REG_CTRL2    0x03
#define QMI_REG_CTRL3    0x04
#define QMI_REG_CTRL7    0x08
#define QMI_REG_AX_L     0x35

static i2c_master_dev_handle_t s_imu_dev = NULL;
static bool s_ready = false;

static esp_err_t imu_wr(uint8_t reg, uint8_t val)
{
    uint8_t b[2] = { reg, val };
    return i2c_master_transmit(s_imu_dev, b, 2, 50);
}

static esp_err_t imu_rd(uint8_t reg, uint8_t *buf, size_t len)
{
    return i2c_master_transmit_receive(s_imu_dev, &reg, 1, buf, len, 50);
}

esp_err_t board_imu_init(void)
{
    i2c_master_bus_handle_t bus = board_get_i2c_bus();
    if (!bus) return ESP_ERR_INVALID_STATE;

    if (i2c_master_probe(bus, I2C_ADDR_QMI8658, 25) != ESP_OK) {
        ESP_LOGW(TAG, "QMI8658A not found on I2C bus (optional)");
        s_ready = false;
        return ESP_ERR_NOT_FOUND;
    }

    i2c_device_config_t cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = I2C_ADDR_QMI8658,
        .scl_speed_hz = I2C_BUS_FREQ_HZ,
    };
    ESP_ERROR_CHECK(i2c_master_bus_add_device(bus, &cfg, &s_imu_dev));

    uint8_t who = 0;
    if (imu_rd(QMI_REG_WHO_AM_I, &who, 1) != ESP_OK || who != 0x05) {
        ESP_LOGW(TAG, "Unexpected QMI8658 WHO_AM_I=0x%02X", who);
        return ESP_FAIL;
    }

    ESP_ERROR_CHECK(imu_wr(QMI_REG_CTRL1, 0x60));
    ESP_ERROR_CHECK(imu_wr(QMI_REG_CTRL2, (0x02 << 4) | 0x03));
    ESP_ERROR_CHECK(imu_wr(QMI_REG_CTRL3, (0x05 << 4) | 0x03));
    ESP_ERROR_CHECK(imu_wr(QMI_REG_CTRL7, 0x03));

    s_ready = true;
    ESP_LOGI(TAG, "QMI8658A initialized (WHO_AM_I=0x%02X)", who);
    return ESP_OK;
}

bool board_imu_is_ready(void)
{
    return s_ready;
}

esp_err_t board_imu_read(board_imu_sample_t *out)
{
    if (!s_ready || !out) return ESP_ERR_INVALID_STATE;
    uint8_t raw[12];
    esp_err_t err = imu_rd(QMI_REG_AX_L, raw, sizeof(raw));
    if (err != ESP_OK) return err;

    int16_t ax = (int16_t)((raw[1] << 8) | raw[0]);
    int16_t ay = (int16_t)((raw[3] << 8) | raw[2]);
    int16_t az = (int16_t)((raw[5] << 8) | raw[4]);
    int16_t gx = (int16_t)((raw[7] << 8) | raw[6]);
    int16_t gy = (int16_t)((raw[9] << 8) | raw[8]);
    int16_t gz = (int16_t)((raw[11] << 8) | raw[10]);

    out->ax_g   = ax / 4096.0f;
    out->ay_g   = ay / 4096.0f;
    out->az_g   = az / 4096.0f;
    out->gx_dps = gx / 64.0f;
    out->gy_dps = gy / 64.0f;
    out->gz_dps = gz / 64.0f;
    return ESP_OK;
}
