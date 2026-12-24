#include "bsp/board_lcd.h"
#include "bsp/board.h"
#include "app_config.h"

#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "driver/gpio.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_vendor.h"
#include "esp_lcd_panel_ops.h"
#include "esp_heap_caps.h"
#include "esp_log.h"

static const char *TAG = "bsp_lcd";

static esp_lcd_panel_handle_t s_panel = NULL;
static SemaphoreHandle_t      s_dma_sem = NULL;
static uint16_t              *s_fb = NULL;
static uint16_t               s_strip[LCD_WIDTH * LCD_STRIP_H] __attribute__((aligned(64)));
static volatile bool          s_rotate_180 = false;

static bool IRAM_ATTR on_color_done(esp_lcd_panel_io_handle_t io,
                                    esp_lcd_panel_io_event_data_t *edata,
                                    void *ctx)
{
    BaseType_t hpw = pdFALSE;
    xSemaphoreGiveFromISR(s_dma_sem, &hpw);
    return hpw == pdTRUE;
}

esp_err_t board_lcd_init(void)
{
    gpio_config_t rd_io = {
        .pin_bit_mask = 1ULL << PIN_LCD_RD,
        .mode = GPIO_MODE_INPUT_OUTPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&rd_io));
    gpio_set_level(PIN_LCD_RD, 1);

    esp_lcd_i80_bus_handle_t i80_bus = NULL;
    esp_lcd_i80_bus_config_t bus_cfg = {
        .dc_gpio_num = PIN_LCD_DC,
        .wr_gpio_num = PIN_LCD_WR,
        .clk_src = LCD_CLK_SRC_DEFAULT,
        .data_gpio_nums = {
            PIN_LCD_D0, PIN_LCD_D1, PIN_LCD_D2, PIN_LCD_D3,
            PIN_LCD_D4, PIN_LCD_D5, PIN_LCD_D6, PIN_LCD_D7,
        },
        .bus_width = 8,
        .max_transfer_bytes = LCD_WIDTH * LCD_STRIP_H * sizeof(uint16_t),
        .sram_trans_align = 4,
    };
    ESP_ERROR_CHECK(esp_lcd_new_i80_bus(&bus_cfg, &i80_bus));

    s_dma_sem = xSemaphoreCreateBinary();
    xSemaphoreGive(s_dma_sem);

    esp_lcd_panel_io_handle_t io_handle = NULL;
    esp_lcd_panel_io_i80_config_t io_cfg = {
        .cs_gpio_num = PIN_LCD_CS,
        .pclk_hz = 16 * 1000 * 1000, /* 16MHz for crisp animations */
        .trans_queue_depth = 2,
        .on_color_trans_done = on_color_done,
        .user_ctx = NULL,
        .lcd_cmd_bits = 8,
        .lcd_param_bits = 8,
        .dc_levels = {
            .dc_idle_level = 0,
            .dc_cmd_level = 0,
            .dc_dummy_level = 0,
            .dc_data_level = 1,
        },
        .flags = { .swap_color_bytes = 1 },
    };
    ESP_ERROR_CHECK(esp_lcd_new_panel_io_i80(i80_bus, &io_cfg, &io_handle));

    esp_lcd_panel_dev_config_t panel_cfg = {
        .reset_gpio_num = -1,
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = 16,
    };
    ESP_ERROR_CHECK(esp_lcd_new_panel_st7789(io_handle, &panel_cfg, &s_panel));

    ESP_ERROR_CHECK(esp_lcd_panel_reset(s_panel));
    ESP_ERROR_CHECK(esp_lcd_panel_init(s_panel));
    ESP_ERROR_CHECK(esp_lcd_panel_invert_color(s_panel, true));
    ESP_ERROR_CHECK(esp_lcd_panel_disp_on_off(s_panel, true));

    s_fb = heap_caps_aligned_alloc(64, LCD_WIDTH * LCD_HEIGHT * sizeof(uint16_t), MALLOC_CAP_SPIRAM);
    if (!s_fb) {
        ESP_LOGE(TAG, "Failed to allocate PSRAM framebuffer");
        return ESP_ERR_NO_MEM;
    }
    memset(s_fb, 0, LCD_WIDTH * LCD_HEIGHT * sizeof(uint16_t));
    board_lcd_flush();

    board_set_backlight(true);
    ESP_LOGI(TAG, "ST7789 8080 LCD initialized (%dx%d)", LCD_WIDTH, LCD_HEIGHT);
    return ESP_OK;
}

uint16_t *board_lcd_get_fb(void)
{
    return s_fb;
}

void board_lcd_set_rotate_180(bool rotate_180)
{
    s_rotate_180 = rotate_180;
}

bool board_lcd_get_rotate_180(void)
{
    return s_rotate_180;
}

void board_lcd_flush_band(int y_start, int y_end)
{
    if (!s_fb || !s_panel) return;
    if (y_start < 0) y_start = 0;
    if (y_end > LCD_HEIGHT) y_end = LCD_HEIGHT;
    if (y_start >= y_end) return;

    if (!s_rotate_180) {
        for (int y0 = y_start; y0 < y_end; y0 += LCD_STRIP_H) {
            int h = (y0 + LCD_STRIP_H <= y_end) ? LCD_STRIP_H : (y_end - y0);
            xSemaphoreTake(s_dma_sem, portMAX_DELAY);
            memcpy(s_strip, s_fb + (size_t)y0 * LCD_WIDTH, (size_t)h * LCD_WIDTH * sizeof(uint16_t));
            /* x_end / y_end are EXCLUSIVE in esp_lcd */
            esp_lcd_panel_draw_bitmap(s_panel, 0, y0, LCD_WIDTH, y0 + h, s_strip);
        }
    } else {
        int py_start = LCD_HEIGHT - y_end;
        int py_end   = LCD_HEIGHT - y_start;
        for (int py0 = py_start; py0 < py_end; py0 += LCD_STRIP_H) {
            int h = (py0 + LCD_STRIP_H <= py_end) ? LCD_STRIP_H : (py_end - py0);
            xSemaphoreTake(s_dma_sem, portMAX_DELAY);
            const uint16_t *src = s_fb + (size_t)(LCD_HEIGHT - py0) * LCD_WIDTH - 1;
            uint16_t *dst = s_strip;
            size_t count = (size_t)h * LCD_WIDTH;
            for (size_t i = 0; i < count; i++) {
                *dst++ = *src--;
            }
            /* x_end / y_end are EXCLUSIVE in esp_lcd */
            esp_lcd_panel_draw_bitmap(s_panel, 0, py0, LCD_WIDTH, py0 + h, s_strip);
        }
    }
}

void board_lcd_flush(void)
{
    board_lcd_flush_band(0, LCD_HEIGHT);
}
