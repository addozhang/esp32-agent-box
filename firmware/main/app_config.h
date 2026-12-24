#pragma once

#include <stdint.h>

/* ==================== Firmware Metadata ==================== */
#define APP_NAME            "AgentBox"
#define APP_VERSION         "0.1.0"
#define APP_AP_SSID         "AgentBox-Setup"
#define APP_AP_PASS         "12345678"

/* ==================== Bridge Discovery & WS Defaults ==================== */
#define BRIDGE_DISCOVER_PORT 8788
#define BRIDGE_DEFAULT_PORT  8787

/* ==================== Board Pins (ATK-DNESP32S3-BOX) ==================== */
/* I2C Bus */
#define PIN_I2C_SDA         48
#define PIN_I2C_SCL         45
#define I2C_BUS_FREQ_HZ     400000
#define I2C_ADDR_XL9555     0x20
#define I2C_ADDR_AP3216C    0x1E
#define I2C_ADDR_QMI8658    0x6A
#define I2C_ADDR_ES8311     0x18

/* XL9555 Bit Assignments */
#define XL9555_BIT_SPK_CTRL 5   /* Audio amp / codec detect (high = ES8311, low = NS4168) */
#define XL9555_BIT_LCD_BL   7   /* LCD Backlight enable */

/* Buttons & LED */
#define PIN_BOOT_BTN        0
#define PIN_BUILTIN_LED     4

/* LCD ST7789 (8-bit 8080 parallel) */
#define PIN_LCD_CS          1
#define PIN_LCD_DC          2
#define PIN_LCD_RD          41
#define PIN_LCD_WR          42
#define PIN_LCD_D0          40
#define PIN_LCD_D1          39
#define PIN_LCD_D2          38
#define PIN_LCD_D3          12
#define PIN_LCD_D4          11
#define PIN_LCD_D5          10
#define PIN_LCD_D6          9
#define PIN_LCD_D7          46

#define LCD_WIDTH           240
#define LCD_HEIGHT          320
#define LCD_STRIP_H         20

/* Audio I2S */
#define PIN_I2S_WS          13
#define PIN_I2S_BCLK        21
#define PIN_I2S_DOUT        14
#define PIN_I2S_DIN         47

/* Unified Audio Format (24kHz 16-bit Mono) */
#define AUDIO_SAMPLE_RATE   24000
#define AUDIO_FRAME_MS      20
#define AUDIO_FRAME_SAMPLES (AUDIO_SAMPLE_RATE * AUDIO_FRAME_MS / 1000) /* 480 samples */
#define AUDIO_FRAME_BYTES   (AUDIO_FRAME_SAMPLES * sizeof(int16_t))     /* 960 bytes */
