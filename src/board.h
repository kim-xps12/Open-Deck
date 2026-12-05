#pragma once
// Two boards:
//   Waveshare ESP32-S3-Touch-LCD-7: 800x480 RGB panel (ST7262), GT911 touch,
//     CH422G IO expander (backlight, resets, USB/CAN select). board.cpp
//   M5Stack Tab5 (BOARD_TAB5): ESP32-P4, 5" 1280x720 MIPI-DSI panel (ILI9881C / ST7121 /
//     ST7123, found by M5GFX), GT911 / ST7123 touch, WiFi through the ESP32-C6. board_tab5.cpp
#include <Arduino.h>

#if BOARD_TAB5
#define SCREEN_W 1280
#define SCREEN_H 720
// The interface is laid out for 800 x 480. On the Tab5 every length is drawn 1.5 times
// larger (480 x 1.5 = 720); the extra width goes to the parts that follow SCREEN_W.
#define UI_SCALE_NUM 3
#define UI_SCALE_DEN 2
#define BOARD_PIX_ASPECT 1.0f   // square pixels
#define BOARD_HAS_DIMMING 1     // backlight brightness can be set (PWM)
#define LOOP_WATCH 1            // restart when the main loop stops (loop_watch.cpp)
#else
#define SCREEN_W 800
#define SCREEN_H 480
#define UI_SCALE_NUM 1
#define UI_SCALE_DEN 1
#define BOARD_PIX_ASPECT 0.9286f   // pixel height / width of the 7" panel
#define BOARD_HAS_DIMMING 0
#define LOOP_WATCH 0
#endif

// S(n): a length of the 800 x 480 layout in screen pixels of this board
#define S(n) ((int)((n) * UI_SCALE_NUM / UI_SCALE_DEN))
#define UI_SCALE_F ((float)UI_SCALE_NUM / UI_SCALE_DEN)

void board_init();               // expander, panel, touch, LVGL display + input
void board_backlight(bool on);   // on / off
bool board_backlight_on();
void board_brightness(uint8_t percent);   // only with BOARD_HAS_DIMMING (10-100)
void board_sd_select(bool on);   // SD card chip select (IO expander)
void board_resync();             // call after flash writes: re-aligns the picture
void board_set_pclk(uint32_t hz);
void board_perf(uint32_t& renderUs, uint32_t& waitUs);   // timing of the last screen refresh
uint32_t board_resync_count();
void board_fake_touch(int x, int y, uint32_t ms);   // simulated finger press (serial "tap")
const uint16_t* board_screen_pixels();   // RGB565 picture on screen (call from the UI task)
void board_sync_info(int32_t& baseline, int32_t& minD, int32_t& maxD);   // timing (CPU cycles) since last call   // how often a shifted picture was corrected (diagnostics)
const char* board_name();        // for the serial log and the About box
void board_diag(char* out, size_t n);   // display transfer counters (Tab5), for the loop watch

// What the main loop is doing (loop_watch.cpp: a stopped loop is restarted and reported)
enum LoopStage : uint8_t { LS_START, LS_LVGL, LS_FLUSH_WAIT, LS_SERIAL, LS_UI, LS_DEMO, LS_LOG, LS_OTA, LS_IDLE,
                           LS_TOUCH, LS_POWER };
extern volatile uint8_t  g_loopStage;
extern volatile uint32_t g_loopBeat;

// Power supply (Tab5: NP-F550 battery, measured by the INA226; on USB power the charger
// IP2326 keeps it at 70-80 %, see board_tab5.cpp). Call from the UI task, every few seconds.
struct BoardPower {
  bool    battery;    // a battery is connected
  bool    charging;   // current flows into the battery
  bool    external;   // powered from USB (charging, battery full, or no battery)
  int8_t  percent;    // 0-100, -1 = unknown
  int16_t mv;         // battery voltage (whole pack)
  int16_t ma;         // + charging, - discharging
};
bool board_power(BoardPower& p);   // false: this board has no battery
