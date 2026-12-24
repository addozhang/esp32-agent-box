#include "bsp/board.h"
#include "app_config.h"

#include <stdio.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include "driver/gpio.h"

static const char *TAG = "bsp_board";

#define XL9555_BIT_KEY1 4 /* K1 on P0.4 (active low) */
#define XL9555_BIT_KEY2 3 /* K2 on P0.3 (active low) */

static i2c_master_bus_handle_t s_i2c_bus    = NULL;
static i2c_master_dev_handle_t s_xl_dev     = NULL;
static SemaphoreHandle_t       s_xl_lock    = NULL;
static board_audio_codec_t     s_codec_type = BOARD_AUDIO_CODEC_NS4168;
static bool                    s_backlight  = false;

static esp_err_t xl_write_reg(uint8_t reg, uint8_t val)
{
    uint8_t buf[2] = { reg, val };
    return i2c_master_transmit(s_xl_dev, buf, sizeof(buf), 50);
}

static esp_err_t xl_read_reg(uint8_t reg, uint8_t *out)
{
    return i2c_master_transmit_receive(s_xl_dev, &reg, 1, out, 1, 50);
}

static void xl_set_bit(uint8_t bit, bool level)
{
    if (!s_xl_dev || !s_xl_lock) return;
    xSemaphoreTake(s_xl_lock, portMAX_DELAY);
    uint8_t reg = (bit < 8) ? 0x02 : 0x03;
    uint8_t idx = (bit < 8) ? bit : (bit - 8);
    uint8_t val = 0;
    if (xl_read_reg(reg, &val) == ESP_OK) {
        if (level) val |= (uint8_t)(1U << idx);
        else       val &= (uint8_t)~(1U << idx);
        xl_write_reg(reg, val);
    }
    xSemaphoreGive(s_xl_lock);
}

static int xl_get_input_bit(uint8_t bit)
{
    if (!s_xl_dev || !s_xl_lock) return -1;
    xSemaphoreTake(s_xl_lock, portMAX_DELAY);
    uint8_t reg = (bit < 8) ? 0x00 : 0x01;
    uint8_t idx = (bit < 8) ? bit : (bit - 8);
    uint8_t val = 0;
    esp_err_t err = xl_read_reg(reg, &val);
    xSemaphoreGive(s_xl_lock);
    if (err != ESP_OK) return -1;
    return (val & (1U << idx)) ? 1 : 0;
}

static void scan_i2c_bus(void)
{
    ESP_LOGI(TAG, "Scanning I2C bus (SDA=%d, SCL=%d)...", PIN_I2C_SDA, PIN_I2C_SCL);
    int found = 0;
    for (uint8_t addr = 0x08; addr <= 0x77; addr++) {
        if (i2c_master_probe(s_i2c_bus, addr, 25) == ESP_OK) {
            const char *hint = "";
            if (addr == I2C_ADDR_XL9555)       hint = " (XL9555 IO Expander)";
            else if (addr == I2C_ADDR_QMI8658) hint = " (QMI8658A 6-axis IMU)";
            else if (addr == I2C_ADDR_ES8311)  hint = " (ES8311 Audio Codec)";
            ESP_LOGI(TAG, "  Found I2C device at 0x%02X%s", addr, hint);
            found++;
        }
    }
    ESP_LOGI(TAG, "I2C scan done: %d device(s) found.", found);
}

esp_err_t board_init(void)
{
    s_xl_lock = xSemaphoreCreateMutex();

    i2c_master_bus_config_t bus_cfg = {
        .i2c_port = I2C_NUM_0,
        .sda_io_num = PIN_I2C_SDA,
        .scl_io_num = PIN_I2C_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags = { .enable_internal_pullup = 1 },
    };
    ESP_ERROR_CHECK(i2c_new_master_bus(&bus_cfg, &s_i2c_bus));
    scan_i2c_bus();

    i2c_device_config_t xl_cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = I2C_ADDR_XL9555,
        .scl_speed_hz = I2C_BUS_FREQ_HZ,
    };
    ESP_ERROR_CHECK(i2c_master_bus_add_device(s_i2c_bus, &xl_cfg, &s_xl_dev));

    /* Probe audio hardware revision via P0_5 before configuring it as output */
    ESP_ERROR_CHECK(xl_write_reg(0x06, 0x3B));
    ESP_ERROR_CHECK(xl_write_reg(0x07, 0xFE));

    int spk_strap = xl_get_input_bit(XL9555_BIT_SPK_CTRL);
    bool es8311_ack = (i2c_master_probe(s_i2c_bus, I2C_ADDR_ES8311, 25) == ESP_OK);

    s_codec_type = (spk_strap == 1 || es8311_ack)
                       ? BOARD_AUDIO_CODEC_ES8311
                       : BOARD_AUDIO_CODEC_NS4168;
    ESP_LOGI(TAG, "Audio strap P0_5=%d, ES8311 I2C=%d => codec: %s",
             spk_strap, es8311_ack ? 1 : 0, board_get_audio_codec_name());

    /* Final XL9555 directions: P0_5 & P0_7 outputs; P0_3 (K2) & P0_4 (K1) inputs */
    ESP_ERROR_CHECK(xl_write_reg(0x06, 0x1B));
    ESP_ERROR_CHECK(xl_write_reg(0x07, 0xFE));

    /* K0 / BOOT button */
    gpio_config_t btn_io = {
        .pin_bit_mask = 1ULL << PIN_BOOT_BTN,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&btn_io));

    /* Builtin LED */
    gpio_config_t led_io = {
        .pin_bit_mask = 1ULL << PIN_BUILTIN_LED,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&led_io));
    board_set_led(false);

    return ESP_OK;
}

i2c_master_bus_handle_t board_get_i2c_bus(void)
{
    return s_i2c_bus;
}

board_audio_codec_t board_get_audio_codec_type(void)
{
    return s_codec_type;
}

const char *board_get_audio_codec_name(void)
{
    return (s_codec_type == BOARD_AUDIO_CODEC_ES8311) ? "es8311" : "ns4168";
}

void board_set_backlight(bool on)
{
    s_backlight = on;
    xl_set_bit(XL9555_BIT_LCD_BL, on);
}

bool board_get_backlight(void)
{
    return s_backlight;
}

void board_set_amp_enable(bool on)
{
    xl_set_bit(XL9555_BIT_SPK_CTRL, on);
}

void board_set_led(bool on)
{
    gpio_set_level(PIN_BUILTIN_LED, on ? 0 : 1);
}

bool board_key_k0_pressed(void)
{
    return gpio_get_level(PIN_BOOT_BTN) == 0;
}

bool board_key_k1_pressed(void)
{
    return xl_get_input_bit(XL9555_BIT_KEY1) == 0;
}

bool board_key_k2_pressed(void)
{
    return xl_get_input_bit(XL9555_BIT_KEY2) == 0;
}
