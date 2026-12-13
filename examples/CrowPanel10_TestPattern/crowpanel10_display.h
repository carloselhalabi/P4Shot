// =============================================================================
//  crowpanel10_display.h - starts the screen of the Elecrow CrowPanel Advanced
//  10.1" (ESP32-P4, 1024x600 EK79007 panel on 2-lane MIPI-DSI)
// =============================================================================
//  Only this example needs this file. P4Shot itself has no board pins: it only
//  needs the esp_lcd panel handle that a file like this one creates.
//  For another board, replace this file with your own screen bring-up (the
//  board vendor's example usually has one) and pass its panel handle to P4Shot.
//
//  Pins and timing come from Elecrow's Arduino examples for this board.
//  The EK79007 register values come from Espressif's esp_lcd_ek79007 component
//  (esp-iot-solution, Apache-2.0).
// =============================================================================
#pragma once
#include <Arduino.h>
#include <esp_ldo_regulator.h>
#include <esp_lcd_mipi_dsi.h>
#include <esp_lcd_panel_io.h>
#include <esp_lcd_panel_ops.h>

namespace crowpanel10 {

constexpr int WIDTH = 1024, HEIGHT = 600;
constexpr int PIN_LCD_RESET = 41;        // active low
constexpr int PIN_BACKLIGHT = 31;        // PWM, high = on
constexpr int LDO_DSI_CHANNEL = 3, LDO_DSI_MV = 2500;   // powers the DSI pins

inline esp_lcd_panel_handle_t panel = nullptr;

// Returns false (and prints why) if a step fails.
inline bool begin() {
  // 1. Power for the MIPI-DSI pins (internal regulator LDO3, 2.5 V)
  esp_ldo_channel_handle_t ldo = nullptr;
  esp_ldo_channel_config_t ldoCfg = {};
  ldoCfg.chan_id = LDO_DSI_CHANNEL;
  ldoCfg.voltage_mv = LDO_DSI_MV;
  if (esp_ldo_acquire_channel(&ldoCfg, &ldo) != ESP_OK) { Serial.println("display: LDO failed"); return false; }

  // 2. DSI bus: 2 lanes at 1000 Mbit/s
  esp_lcd_dsi_bus_handle_t bus = nullptr;
  esp_lcd_dsi_bus_config_t busCfg = {};
  busCfg.bus_id = 0;
  busCfg.num_data_lanes = 2;
  busCfg.phy_clk_src = MIPI_DSI_PHY_CLK_SRC_DEFAULT;
  busCfg.lane_bit_rate_mbps = 1000;
  if (esp_lcd_new_dsi_bus(&busCfg, &bus) != ESP_OK) { Serial.println("display: DSI bus failed"); return false; }

  // 3. Command channel, used to send the panel its setup registers
  esp_lcd_panel_io_handle_t io = nullptr;
  esp_lcd_dbi_io_config_t ioCfg = {};
  ioCfg.virtual_channel = 0;
  ioCfg.lcd_cmd_bits = 8;
  ioCfg.lcd_param_bits = 8;
  if (esp_lcd_new_panel_io_dbi(bus, &ioCfg, &io) != ESP_OK) { Serial.println("display: DBI failed"); return false; }

  // 4. Video channel (DPI): RGB565, one frame buffer in PSRAM
  esp_lcd_dpi_panel_config_t dpi = {};
  dpi.virtual_channel = 0;
  dpi.dpi_clk_src = MIPI_DSI_DPI_CLK_SRC_DEFAULT;
  dpi.dpi_clock_freq_mhz = 51;
  dpi.pixel_format = LCD_COLOR_PIXEL_FORMAT_RGB565;
  dpi.num_fbs = 1;
  dpi.video_timing.h_size = WIDTH;
  dpi.video_timing.v_size = HEIGHT;
  dpi.video_timing.hsync_pulse_width = 70;
  dpi.video_timing.hsync_back_porch = 160;
  dpi.video_timing.hsync_front_porch = 160;
  dpi.video_timing.vsync_pulse_width = 10;
  dpi.video_timing.vsync_back_porch = 23;
  dpi.video_timing.vsync_front_porch = 21;
  if (esp_lcd_new_panel_dpi(bus, &dpi, &panel) != ESP_OK) { Serial.println("display: DPI failed"); return false; }

  // 5. Reset the panel, send the EK79007 setup, sleep out, display on, start video
  pinMode(PIN_LCD_RESET, OUTPUT);
  digitalWrite(PIN_LCD_RESET, LOW);
  delay(10);
  digitalWrite(PIN_LCD_RESET, HIGH);
  delay(20);
  static const uint8_t setup[][2] = {
    {0xB2, 0x10},   // 2 DSI lanes
    {0x80, 0x8B}, {0x81, 0x78}, {0x82, 0x84}, {0x83, 0x88},
    {0x84, 0xA8}, {0x85, 0xE3}, {0x86, 0x88},
  };
  for (auto& r : setup) esp_lcd_panel_io_tx_param(io, r[0], &r[1], 1);
  esp_lcd_panel_io_tx_param(io, 0x11, nullptr, 0);   // sleep out
  delay(120);
  esp_lcd_panel_io_tx_param(io, 0x29, nullptr, 0);   // display on
  delay(20);
  if (esp_lcd_panel_init(panel) != ESP_OK) { Serial.println("display: video start failed"); return false; }

  // 6. Backlight on
  ledcAttach(PIN_BACKLIGHT, 30000, 10);
  ledcWrite(PIN_BACKLIGHT, 1023);
  return true;
}

}  // namespace crowpanel10
