#include "board.h"
#if !BOARD_TAB5   // Waveshare ESP32-S3-Touch-LCD-7 (Tab5: board_tab5.cpp)
#include <Wire.h>
#include <lvgl.h>
#include <esp_lcd_panel_rgb.h>
#include <esp_lcd_panel_ops.h>
#include <esp_heap_caps.h>
#include <esp_cpu.h>

// ---------------------------------------------------------------------
//  Pins (from the Waveshare schematic / demo code)
// ---------------------------------------------------------------------
#define PIN_I2C_SDA 8
#define PIN_I2C_SCL 9
#define PIN_TP_INT  4

// CH422G: 0x24 = mode register, 0x38 = output register of EXIO0-7
#define CH422_MODE  0x24
#define CH422_OUT   0x38
#define EXIO_TP_RST  (1 << 1)
#define EXIO_LCD_BL  (1 << 2)
#define EXIO_LCD_RST (1 << 3)
#define EXIO_SD_CS   (1 << 4)
#define EXIO_USB_SEL (1 << 5)   // low = USB port active, high = CAN

static esp_lcd_panel_handle_t panel = nullptr;
static uint8_t exio = 0;
static uint8_t gtAddr = 0x5D;

static void exioWrite() {
  Wire.beginTransmission(CH422_OUT);
  Wire.write(exio);
  Wire.endTransmission();
}

void board_backlight(bool on) {
  if (on) exio |= EXIO_LCD_BL;
  else    exio &= ~EXIO_LCD_BL;
  exioWrite();
}

bool board_backlight_on() { return exio & EXIO_LCD_BL; }

// SD card chip select is on the IO expander: held low while the card is used
void board_sd_select(bool on) {
  if (on) exio &= ~EXIO_SD_CS;
  else    exio |= EXIO_SD_CS;
  exioWrite();
}

// ---------------------------------------------------------------------
//  GT911 touch
// ---------------------------------------------------------------------
static bool gtRead(uint16_t reg, uint8_t* buf, uint8_t n) {
  Wire.beginTransmission(gtAddr);
  Wire.write(reg >> 8);
  Wire.write(reg & 0xFF);
  if (Wire.endTransmission(false) != 0) return false;
  if (Wire.requestFrom(gtAddr, n) != n) return false;
  for (uint8_t i = 0; i < n; i++) buf[i] = Wire.read();
  return true;
}

static void gtWrite8(uint16_t reg, uint8_t v) {
  Wire.beginTransmission(gtAddr);
  Wire.write(reg >> 8);
  Wire.write(reg & 0xFF);
  Wire.write(v);
  Wire.endTransmission();
}

static void touchInit() {
  // INT low during reset -> GT911 uses address 0x5D
  pinMode(PIN_TP_INT, OUTPUT);
  digitalWrite(PIN_TP_INT, LOW);
  exio &= ~EXIO_TP_RST;
  exioWrite();
  delay(20);
  exio |= EXIO_TP_RST;
  exioWrite();
  delay(60);
  pinMode(PIN_TP_INT, INPUT);
  delay(50);
  const uint8_t addrs[2] = { 0x5D, 0x14 };
  for (uint8_t a : addrs) {
    Wire.beginTransmission(a);
    if (Wire.endTransmission() == 0) { gtAddr = a; break; }
  }
  Serial.printf("Touch GT911 at 0x%02X\n", gtAddr);
}

static int16_t  fakeX = 0, fakeY = 0;
static uint32_t fakeUntil = 0;

static void touchRead(lv_indev_t*, lv_indev_data_t* data) {
  static int16_t x = 0, y = 0;
  static bool down = false;
  uint8_t st;
  if (gtRead(0x814E, &st, 1) && (st & 0x80)) {
    uint8_t n = st & 0x0F;
    if (n > 0 && n <= 5) {
      uint8_t p[4];
      if (gtRead(0x8150, p, 4)) {
        x = p[0] | (p[1] << 8);
        y = p[2] | (p[3] << 8);
        if (x >= SCREEN_W) x = SCREEN_W - 1;
        if (y >= SCREEN_H) y = SCREEN_H - 1;
        down = true;
      }
    } else {
      down = false;
    }
    gtWrite8(0x814E, 0);
  }
  data->point.x = x;
  data->point.y = y;
  data->state = down ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
  if (fakeUntil && (int32_t)(millis() - fakeUntil) < 0) {   // simulated touch (serial "tap")
    data->point.x = fakeX;
    data->point.y = fakeY;
    data->state = LV_INDEV_STATE_PRESSED;
  } else if (fakeUntil) {
    fakeUntil = 0;
    data->point.x = fakeX;
    data->point.y = fakeY;
    data->state = LV_INDEV_STATE_RELEASED;
  }
}

// a simulated finger press (testing and documentation over USB)
void board_fake_touch(int x, int y, uint32_t ms) {
  fakeX = x;
  fakeY = y;
  fakeUntil = millis() + ms;
  if (!fakeUntil) fakeUntil = 1;
}

// ---------------------------------------------------------------------
//  RGB panel
// ---------------------------------------------------------------------
// ---------------------------------------------------------------------
//  Shifted picture: why it happens and how it is fixed
//
//  The panel is fed from two small "bounce buffers" in internal RAM; an interrupt refills
//  them block by block (BOUNCE_LINES lines) from the frame buffer in PSRAM. In the Arduino
//  build of ESP-IDF that interrupt is not IRAM-safe, so when it runs late (flash write,
//  WiFi, busy PSRAM) a refill is skipped. From then on the copy position is one block
//  behind the panel and the picture stays shifted - and every further miss adds a block.
//
//  Detection: the driver reports when it has copied the last block of a frame
//  (on_bounce_frame_finish). In sync, the time from that event to the next VSYNC is
//  constant. After a missed refill it changes by about one block time. Then we ask the
//  driver to restart the transfer at the next frame start, which re-aligns it.
// ---------------------------------------------------------------------
// USE_BOUNCE 0: the DMA reads the frame buffer from PSRAM by itself (no CPU work).
//   Measured: with bounce buffers the refill interrupt ate about half of the CPU core that
//   draws the interface. Without them the transfer is re-aligned at every frame start,
//   which costs nothing and keeps the picture from shifting.
// USE_BOUNCE 1: bounce buffers + shift detection (see above). Measured: without bounce
//   buffers the panel DMA underruns whenever the CPU writes to PSRAM (a redraw), giving a
//   broken frame every few seconds. So bounce buffers stay on, but their refill interrupt
//   runs on core 0 (the panel is created there), away from the UI on core 1.
#define USE_BOUNCE   1
#define BOUNCE_LINES 10     // 2 x 16 KB internal RAM
#define DRAW_LINES   16     // LVGL draw buffers (2 x 25 KB internal RAM)
#define PCLK_HZ      (14 * 1000 * 1000)

static SemaphoreHandle_t vsyncSem;
static volatile uint8_t  resyncFrames = 0;
static volatile uint32_t tFinish = 0;
static volatile int32_t  baseline = -1;
static volatile uint8_t  settle = 8;
static volatile uint8_t  offFrames = 0;
static volatile uint32_t resyncCount = 0;
static volatile int32_t  lastD = 0, minD = INT32_MAX, maxD = INT32_MIN;
static int32_t           learnWin[8];
static uint8_t           learnN = 0;
static uint16_t          framesSinceFix = 0xFFFF;
static uint8_t           quickFixes = 0;
// half a block in CPU cycles (240 MHz): lines * (800 + porches) / pclk / 2
static const int32_t SHIFT_THRESHOLD = (int32_t)(240e6 * BOUNCE_LINES * (SCREEN_W + 20) / (double)PCLK_HZ / 2);

void board_resync() { resyncFrames = 1; }
uint32_t board_resync_count() { return resyncCount; }
void board_sync_info(int32_t& base, int32_t& mn, int32_t& mx) {
  base = baseline; mn = minD; mx = maxD;
  minD = INT32_MAX; maxD = INT32_MIN;
}

// Frame buffer switch: done right after the last line of a frame was copied out, so the
// whole next frame comes from the new buffer (no tearing on moving objects).
static uint8_t* volatile pendingFb = nullptr;
static SemaphoreHandle_t swapSem;

static bool IRAM_ATTR onBounceFinish(esp_lcd_panel_handle_t p, const esp_lcd_rgb_panel_event_data_t*, void*) {
  tFinish = esp_cpu_get_cycle_count();
  if (pendingFb) {
    esp_lcd_panel_draw_bitmap(p, 0, 0, SCREEN_W, SCREEN_H, pendingFb);
    pendingFb = nullptr;
    BaseType_t w = pdFALSE;
    xSemaphoreGiveFromISR(swapSem, &w);
    return w == pdTRUE;
  }
  return false;
}

static bool IRAM_ATTR onVsync(esp_lcd_panel_handle_t p, const esp_lcd_rgb_panel_event_data_t*, void*) {
#if !USE_BOUNCE
  esp_lcd_rgb_panel_restart(p);   // re-align the DMA with the panel at every frame start
  BaseType_t w = pdFALSE;
  xSemaphoreGiveFromISR(vsyncSem, &w);
  return w == pdTRUE;
#endif
  int32_t d = (int32_t)(esp_cpu_get_cycle_count() - tFinish);
  lastD = d;
  if (!settle) { if (d < minD) minD = d; if (d > maxD) maxD = d; }
  bool restart = false;
  if (resyncFrames) {
    resyncFrames = 0;
    restart = true;
  } else if (settle) {
    settle--;
  } else if (baseline < 0) {
    // learn the in-sync timing: median of 8 frames that agree with each other
    learnWin[learnN++] = d;
    if (learnN == 8) {
      int32_t s[8];
      memcpy(s, learnWin, sizeof(s));
      for (int i = 1; i < 8; i++)
        for (int k = i; k > 0 && s[k - 1] > s[k]; k--) { int32_t x = s[k]; s[k] = s[k - 1]; s[k - 1] = x; }
      if (s[6] - s[1] < SHIFT_THRESHOLD) baseline = (s[3] + s[4]) / 2;
      learnN = 0;
    }
  } else if (d - baseline > SHIFT_THRESHOLD || baseline - d > SHIFT_THRESHOLD) {
    // a late interrupt changes one measurement; a real shift stays -> 3 frames in a row
    if (++offFrames >= 3) restart = true;
  } else {
    offFrames = 0;
    baseline += (d - baseline) / 16;   // follow slow drift of the clocks
  }
  if (framesSinceFix < 0xFFFF) framesSinceFix++;
  if (restart) {
    esp_lcd_rgb_panel_restart(p);
    settle = 4;
    offFrames = 0;
    resyncCount++;
    // corrections in quick succession mean the reference is wrong -> learn it again
    if (framesSinceFix < 90) {
      if (++quickFixes >= 3) { baseline = -1; learnN = 0; quickFixes = 0; settle = 8; }
    } else {
      quickFixes = 0;
    }
    framesSinceFix = 0;
  }
  BaseType_t woken = pdFALSE;
  xSemaphoreGiveFromISR(vsyncSem, &woken);
  return woken == pdTRUE;
}

static void panelInit() {
  esp_lcd_rgb_panel_config_t cfg = {};
  cfg.clk_src = LCD_CLK_SRC_DEFAULT;
  cfg.timings.pclk_hz = PCLK_HZ;   // 14 MHz = 34 frames/s, less PSRAM load than 16 MHz
  cfg.timings.h_res = SCREEN_W;
  cfg.timings.v_res = SCREEN_H;
  cfg.timings.hsync_pulse_width = 4;
  cfg.timings.hsync_back_porch = 8;
  cfg.timings.hsync_front_porch = 8;
  cfg.timings.vsync_pulse_width = 4;
  cfg.timings.vsync_back_porch = 8;
  cfg.timings.vsync_front_porch = 8;
  cfg.timings.flags.pclk_active_neg = 1;
  cfg.data_width = 16;
  cfg.bits_per_pixel = 16;
  cfg.num_fbs = 2;
  cfg.bounce_buffer_size_px = USE_BOUNCE ? SCREEN_W * BOUNCE_LINES : 0;
  cfg.psram_trans_align = 64;
  cfg.hsync_gpio_num = 46;
  cfg.vsync_gpio_num = 3;
  cfg.de_gpio_num = 5;
  cfg.pclk_gpio_num = 7;
  cfg.disp_gpio_num = -1;
  const int data[16] = { 14, 38, 18, 17, 10,        // B3-B7
                         39, 0, 45, 48, 47, 21,     // G2-G7
                         1, 2, 42, 41, 40 };        // R3-R7
  for (int i = 0; i < 16; i++) cfg.data_gpio_nums[i] = data[i];
  cfg.flags.fb_in_psram = 1;
  ESP_ERROR_CHECK(esp_lcd_new_rgb_panel(&cfg, &panel));
  vsyncSem = xSemaphoreCreateBinary();
  swapSem = xSemaphoreCreateBinary();
  esp_lcd_rgb_panel_event_callbacks_t cbs = {};
  cbs.on_vsync = onVsync;
#if USE_BOUNCE
  cbs.on_bounce_frame_finish = onBounceFinish;
#endif
  esp_lcd_rgb_panel_register_event_callbacks(panel, &cbs, nullptr);
  ESP_ERROR_CHECK(esp_lcd_panel_reset(panel));
  ESP_ERROR_CHECK(esp_lcd_panel_init(panel));
}

// The panel interrupt is bound to the core that creates the panel -> create it on core 0.
static void panelInitOnCore0() {
  SemaphoreHandle_t done = xSemaphoreCreateBinary();
  xTaskCreatePinnedToCore([](void* d) {
    panelInit();
    xSemaphoreGive((SemaphoreHandle_t)d);
    vTaskDelete(nullptr);
  }, "lcdinit", 4096, done, 5, nullptr, 0);
  xSemaphoreTake(done, portMAX_DELAY);
  vSemaphoreDelete(done);
}

static uint32_t tRefrStart, perfRender, perfWait;
void board_perf(uint32_t& renderUs, uint32_t& waitUs) { renderUs = perfRender; waitUs = perfWait; }
static void refrStartCb(lv_event_t*) { tRefrStart = micros(); }

// ---------------------------------------------------------------------
//  Drawing pipeline
//  - LVGL draws strips into two small buffers in fast internal RAM (drawing directly
//    into PSRAM was the bottleneck).
//  - Two frame buffers in PSRAM: strips are copied into the hidden one ("back"). At the
//    end of a refresh the panel switches to it at the next frame start, so a moving
//    object never tears. Then the changed areas are copied into the other buffer too,
//    so both stay identical.
//  - The copy is done here line by line with clipping to the screen (the ESP-IDF copy
//    function used a wrong line width for areas cut at the screen edge).
// ---------------------------------------------------------------------
#define MAX_DIRTY 48
static uint8_t*  fbs[2];
static uint8_t   back = 1;                // buffer not on screen
static lv_area_t dirty[MAX_DIRTY];
static uint8_t   dirtyCount = 0;
static bool      dirtyAll = false;

// picture currently on screen (RGB565); only valid between LVGL refreshes
const uint16_t* board_screen_pixels() { return (const uint16_t*)fbs[back ^ 1]; }

static void copyRect(uint8_t* dst, const uint8_t* src, int srcStride, int x1, int y1, int x2, int y2) {
  int w = (x2 - x1 + 1) * 2;
  for (int y = y1; y <= y2; y++)
    memcpy(dst + ((size_t)y * SCREEN_W + x1) * 2, src + (size_t)(y - y1) * srcStride, w);
}

static void flushCb(lv_display_t* disp, const lv_area_t* a, uint8_t* px) {
  uint32_t t = micros();
  int srcW = lv_area_get_width(a);
  // clip to the screen
  int x1 = max((int)a->x1, 0), y1 = max((int)a->y1, 0);
  int x2 = min((int)a->x2, SCREEN_W - 1), y2 = min((int)a->y2, SCREEN_H - 1);
  if (x1 <= x2 && y1 <= y2) {
    const uint8_t* src = px + ((size_t)(y1 - a->y1) * srcW + (x1 - a->x1)) * 2;
    copyRect(fbs[back], src, srcW * 2, x1, y1, x2, y2);
    if (dirtyCount < MAX_DIRTY) dirty[dirtyCount++] = { (int32_t)x1, (int32_t)y1, (int32_t)x2, (int32_t)y2 };
    else dirtyAll = true;
  }
  if (lv_display_flush_is_last(disp)) {
    perfRender = t - tRefrStart;
    uint32_t w0 = micros();
    // show the finished frame from the next frame on; afterwards the old buffer is free
    xSemaphoreTake(swapSem, 0);
    pendingFb = fbs[back];
    if (xSemaphoreTake(swapSem, pdMS_TO_TICKS(80)) != pdTRUE) {   // fallback (should not happen)
      pendingFb = nullptr;
      esp_lcd_panel_draw_bitmap(panel, 0, 0, SCREEN_W, SCREEN_H, fbs[back]);
    }
    // bring the other buffer up to date
    uint8_t front = back;
    back ^= 1;
    if (dirtyAll) {
      memcpy(fbs[back], fbs[front], (size_t)SCREEN_W * SCREEN_H * 2);
    } else {
      for (uint8_t i = 0; i < dirtyCount; i++) {
        const lv_area_t& d = dirty[i];
        copyRect(fbs[back], fbs[front] + ((size_t)d.y1 * SCREEN_W + d.x1) * 2, SCREEN_W * 2, d.x1, d.y1, d.x2, d.y2);
      }
    }
    dirtyCount = 0;
    dirtyAll = false;
    perfWait = micros() - w0;
  }
  lv_display_flush_ready(disp);
}
static uint32_t tickCb() { return millis(); }

void board_set_pclk(uint32_t hz) { esp_lcd_rgb_panel_set_pclk(panel, hz); }

// ---------------------------------------------------------------------
void board_init() {
  Wire.begin(PIN_I2C_SDA, PIN_I2C_SCL, 400000);
  Wire.beginTransmission(CH422_MODE);
  Wire.write(0x01);                     // EXIO0-7 as outputs
  Wire.endTransmission();
  exio = EXIO_LCD_RST | EXIO_SD_CS;     // backlight off until the first frame is drawn
  exioWrite();

  touchInit();
  panelInitOnCore0();

  lv_init();
  lv_tick_set_cb(tickCb);
  lv_display_t* disp = lv_display_create(SCREEN_W, SCREEN_H);
  const size_t bytes = SCREEN_W * DRAW_LINES * 2;
  void* b1 = heap_caps_aligned_alloc(64, bytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  void* b2 = heap_caps_aligned_alloc(64, bytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  if (!b1 || !b2) {   // fallback: slower, but works
    Serial.println("Draw buffers: not enough internal RAM, using PSRAM");
    if (b1) heap_caps_free(b1);
    if (b2) heap_caps_free(b2);
    b1 = heap_caps_aligned_alloc(64, bytes, MALLOC_CAP_SPIRAM);
    b2 = heap_caps_aligned_alloc(64, bytes, MALLOC_CAP_SPIRAM);
  }
  lv_display_set_buffers(disp, b1, b2, bytes, LV_DISPLAY_RENDER_MODE_PARTIAL);
  void *f0 = nullptr, *f1 = nullptr;
  ESP_ERROR_CHECK(esp_lcd_rgb_panel_get_frame_buffer(panel, 2, &f0, &f1));
  fbs[0] = (uint8_t*)f0;
  fbs[1] = (uint8_t*)f1;
  memset(fbs[0], 0, (size_t)SCREEN_W * SCREEN_H * 2);
  memset(fbs[1], 0, (size_t)SCREEN_W * SCREEN_H * 2);
  lv_display_set_flush_cb(disp, flushCb);
  lv_display_add_event_cb(disp, refrStartCb, LV_EVENT_REFR_START, nullptr);

  lv_indev_t* indev = lv_indev_create();
  lv_indev_set_type(indev, LV_INDEV_TYPE_POINTER);
  lv_indev_set_read_cb(indev, touchRead);
}

void board_brightness(uint8_t) {}   // the backlight of this board cannot be dimmed
const char* board_name() { return "Waveshare ESP32-S3-Touch-LCD-7"; }
bool board_power(BoardPower&) { return false; }   // no battery on this board
void board_diag(char* out, size_t n) { if (n) out[0] = 0; }
#endif
