#include "bsp/board_touch.h"
#include "bsp/board.h"
#include "app_config.h"

#include <string.h>
#include "esp_log.h"
#include "esp_timer.h"

static const char *TAG = "bsp_touch";

/* ALIENTEK ATK-DNESP32S3-BOX capacitive touch controller:
 * CHSC5432 (CHSC5xxx family) at 7-bit I2C address 0x2E, 32-bit direct register addressing.
 */
#define I2C_ADDR_CHSC5432   0x2E
#define CHSC_REG_REPORT     0x2000002CU
#define CHSC_REG_CHIP_INFO  0x20000080U

typedef enum {
    TOUCH_MODE_NONE = 0,
    TOUCH_MODE_CHSC32_SPLIT,   /* 4-byte addr write + STOP + read */
    TOUCH_MODE_CHSC32_REPEATED /* 4-byte addr repeated-start read */
} touch_mode_t;

static i2c_master_dev_handle_t s_touch_dev = NULL;
static bool s_ready = false;
static touch_mode_t s_mode = TOUCH_MODE_NONE;
static uint8_t s_last_raw[8] = {0};
static int64_t s_last_log_ms = 0;

static esp_err_t chsc_read_reg32_split(uint32_t addr, uint8_t *buf, size_t len)
{
    uint8_t cmd[4] = {
        (uint8_t)((addr >> 24) & 0xFF),
        (uint8_t)((addr >> 16) & 0xFF),
        (uint8_t)((addr >>  8) & 0xFF),
        (uint8_t)(addr & 0xFF),
    };
    esp_err_t err = i2c_master_transmit(s_touch_dev, cmd, sizeof(cmd), 30);
    if (err != ESP_OK) return err;
    return i2c_master_receive(s_touch_dev, buf, len, 30);
}

static esp_err_t chsc_read_reg32_repeated(uint32_t addr, uint8_t *buf, size_t len)
{
    uint8_t cmd[4] = {
        (uint8_t)((addr >> 24) & 0xFF),
        (uint8_t)((addr >> 16) & 0xFF),
        (uint8_t)((addr >>  8) & 0xFF),
        (uint8_t)(addr & 0xFF),
    };
    return i2c_master_transmit_receive(s_touch_dev, cmd, sizeof(cmd), buf, len, 30);
}

static esp_err_t chsc_read_reg32(uint32_t addr, uint8_t *buf, size_t len)
{
    if (s_mode == TOUCH_MODE_CHSC32_SPLIT) {
        return chsc_read_reg32_split(addr, buf, len);
    }
    return chsc_read_reg32_repeated(addr, buf, len);
}

esp_err_t board_touch_init(void)
{
    i2c_master_bus_handle_t bus = board_get_i2c_bus();
    if (!bus) return ESP_ERR_INVALID_STATE;

    if (i2c_master_probe(bus, I2C_ADDR_CHSC5432, 25) != ESP_OK) {
        ESP_LOGW(TAG, "Touch controller (0x2E) not found on I2C bus");
        s_ready = false;
        return ESP_ERR_NOT_FOUND;
    }

    /* CHSC5432 works reliably at 100kHz-400kHz; use 200kHz for extra signal margin */
    i2c_device_config_t cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = I2C_ADDR_CHSC5432,
        .scl_speed_hz = 200000,
    };
    ESP_ERROR_CHECK(i2c_master_bus_add_device(bus, &cfg, &s_touch_dev));

    uint8_t rpt[8] = {0};
    uint8_t info[8] = {0};

    if (chsc_read_reg32_split(CHSC_REG_REPORT, rpt, sizeof(rpt)) == ESP_OK) {
        s_mode = TOUCH_MODE_CHSC32_SPLIT;
        ESP_LOGI(TAG, "CHSC5432 (0x2E) split read 0x2000002C: %02X %02X %02X %02X %02X %02X %02X %02X",
                 rpt[0], rpt[1], rpt[2], rpt[3], rpt[4], rpt[5], rpt[6], rpt[7]);
        if (chsc_read_reg32_split(CHSC_REG_CHIP_INFO, info, sizeof(info)) == ESP_OK) {
            ESP_LOGI(TAG, "CHSC5432 chip info 0x20000080: %02X %02X %02X %02X %02X %02X %02X %02X",
                     info[0], info[1], info[2], info[3], info[4], info[5], info[6], info[7]);
        }
    } else if (chsc_read_reg32_repeated(CHSC_REG_REPORT, rpt, sizeof(rpt)) == ESP_OK) {
        s_mode = TOUCH_MODE_CHSC32_REPEATED;
        ESP_LOGI(TAG, "CHSC5432 (0x2E) repeated read 0x2000002C: %02X %02X %02X %02X %02X %02X %02X %02X",
                 rpt[0], rpt[1], rpt[2], rpt[3], rpt[4], rpt[5], rpt[6], rpt[7]);
    } else {
        ESP_LOGW(TAG, "CHSC5432 detected at 0x2E but 0x2000002C read failed");
        s_ready = false;
        return ESP_FAIL;
    }

    memcpy(s_last_raw, rpt, sizeof(s_last_raw));
    s_ready = true;
    ESP_LOGI(TAG, "Touch controller ready (CHSC5432 @ 0x2E, mode=%s)",
             s_mode == TOUCH_MODE_CHSC32_SPLIT ? "split32" : "rep32");
    return ESP_OK;
}

bool board_touch_is_ready(void)
{
    return s_ready;
}

bool board_touch_read(touch_point_t *out)
{
    if (!s_ready || !out) return false;
    memset(out, 0, sizeof(*out));

    uint8_t buf[8] = {0};
    if (chsc_read_reg32(CHSC_REG_REPORT, buf, sizeof(buf)) != ESP_OK) {
        return false;
    }

    uint8_t status = buf[0];
    uint8_t pts    = buf[1];
    uint8_t event  = (buf[6] >> 4) & 0x0F; /* 0x0=Down, 0x8=Contact, 0x4=Up */

    /* Log packet transitions (throttled) to verify coordinates and release behavior */
    if (memcmp(buf, s_last_raw, sizeof(buf)) != 0) {
        int64_t now_ms = esp_timer_get_time() / 1000;
        bool state_edge = (buf[0] != s_last_raw[0]) || (buf[1] != s_last_raw[1]) ||
                          (((buf[6] >> 4) & 0x0F) != ((s_last_raw[6] >> 4) & 0x0F));
        if (state_edge || (now_ms - s_last_log_ms) >= 200) {
            uint16_t dx = (uint16_t)(((uint16_t)(buf[5] & 0x0F) << 8) | buf[2]);
            uint16_t dy = (uint16_t)(((uint16_t)((buf[5] >> 4) & 0x0F) << 8) | buf[3]);
            ESP_LOGI(TAG, "raw: %02X %02X %02X %02X %02X %02X %02X %02X -> st=%02X pts=%u ev=%X x=%u y=%u",
                     buf[0], buf[1], buf[2], buf[3], buf[4], buf[5], buf[6], buf[7],
                     status, pts, event, dx, dy);
            s_last_log_ms = now_ms;
        }
        memcpy(s_last_raw, buf, sizeof(buf));
    }

    /* Normal active touch report: status==0xFF, pts>0, and event is Down(0x0) or Contact(0x8) */
    if (status != 0xFF || pts == 0 || pts > 5 || event == 0x04) {
        return false;
    }

    uint16_t rx = (uint16_t)(((uint16_t)(buf[5] & 0x0F) << 8) | buf[2]);
    uint16_t ry = (uint16_t)(((uint16_t)((buf[5] >> 4) & 0x0F) << 8) | buf[3]);

    if (rx >= LCD_WIDTH)  rx = LCD_WIDTH - 1;
    if (ry >= LCD_HEIGHT) ry = LCD_HEIGHT - 1;

    out->pressed = true;
    out->points  = pts;
    out->x       = rx;
    out->y       = ry;
    return true;
}
