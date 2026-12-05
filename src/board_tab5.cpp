// M5Stack Tab5 (ESP32-P4): display, touch, backlight.
//
// M5GFX (through M5Unified) powers the board up (IO expanders, WiFi module, LCD and touch
// reset), finds which of the three panel types is built in and starts the MIPI-DSI video
// stream from one frame buffer in PSRAM. The panel is 720 x 1280 (portrait); the
// interface is drawn in landscape (1280 x 720).
//
// Drawing pipeline:
//  - LVGL draws strips into two buffers in internal RAM.
//  - Each strip is copied into the panel's frame buffer by the PPA (the P4's 2D unit), which
//    rotates it at the same time. The CPU does not touch the frame buffer. The copy runs in
//    the background: LVGL draws the next strip into the other buffer meanwhile.
//  - LVGL draws whole 16-row bands only (roundArea). The PPA of the P4 before rev 3 works
//    in 16 x 16 macro blocks, and a strip of 6 or 7 rows (6 or 7 pixels wide after the
//    turn) can stop it for good: no "done" interrupt, and it takes no further copies until
//    a restart. Measured with "ppastress": crossing a multiple of 16 rows, the PPA stopped
//    within 1 to 52 copies (12 of 12 tries); inside one band once in ~25,000 copies; all
//    other heights 1-24 never (~6,000 copies each). In normal use about once in 200,000
//    copies (a 30-minute screensaver test).
//  - Before LVGL reuses a buffer it waits for that copy in flushWait(), at most
//    XFER_TIMEOUT_MS. LVGL's own wait has no time limit: one missing "done" interrupt
//    stopped the whole main loop (screen frozen, no serial answer, no restart). A copy
//    that does not finish in time is counted, and the CPU draws the strip instead.
//  - Screenshots (tools/screenshot.py) read the frame buffer back and turn it into landscape.
//
// The rotation is not hard-coded: at start M5GFX draws three pixels at the chosen
// rotation, their place in the frame buffer gives the mapping, and a small test picture
// shows which PPA rotation / mirror setting produces the same mapping. So the picture
// always has the same orientation as M5GFX's (and the touch coordinates).
#if BOARD_TAB5
#include <driver/ppa.h>
#include <esp_heap_caps.h>
#include <esp_cache.h>
#include <esp_random.h>
#include <soc/dma2d_struct.h>
#include <soc/ppa_struct.h>
#include <soc/ext_mem_defs.h>
#include <soc/soc.h>
#include "board.h"
#include <M5Unified.h>
#include <lgfx/v1/platforms/esp32p4/Panel_DSI.hpp>
#include <lvgl.h>

// M5GFX rotation of the landscape picture (1 or 3); 3 = turned by 180 degrees
#ifndef TAB5_ROTATION
#define TAB5_ROTATION 3
#endif

#define DRAW_LINES 48   // LVGL draw buffers: 2 x 1280 x 48 x 2 bytes = 240 KB internal RAM

static uint16_t* fb = nullptr;        // panel frame buffer (portrait, PW x PH)
static int       PW = 0, PH = 0;
static size_t    fbBytes = 0;
static uint16_t* shadow = nullptr;    // landscape copy of the screen (screenshots only)
static ppa_client_handle_t ppa = nullptr;
static bool      useSoft = false;     // no PPA: rotate with the CPU

// PPA copies in flight. Every copy gets a number; the "done" interrupt stores the number
// of the copy it belongs to, so a late interrupt of an earlier copy is not mistaken for
// the current one.
#define XFER_TIMEOUT_MS 200            // a 1280 x 48 strip takes well under 10 ms
static SemaphoreHandle_t xferSem = nullptr;
static volatile uint32_t xferSent = 0, xferDone = 0;
static volatile bool     xferDropNext = false;   // test: ignore the next "done" interrupt
static uint32_t xferCount = 0, xferLost = 0, xferRefused = 0, xferMaxWaitUs = 0, xferLostAt = 0;
static uint32_t xferAvoided = 0;   // strips of 6 or 7 rows drawn by the CPU (roundArea: should stay 0)
static struct { const uint16_t* src; int srcW, x1, y1, x2, y2; } xferLast, xferPrev, xferLostArea;
static uint16_t* drawBuf = nullptr;   // first LVGL draw buffer (source for "ppastress")
static int       drawBufPx = 0;

// logical (x, y) -> panel (px, py):  px = ax*x + bx*y + cx,  py = ay*x + by*y + cy
static int ax, bx, cx, ay, by, cy;
static ppa_srm_rotation_angle_t ppaAngle = PPA_SRM_ROTATION_ANGLE_0;
static bool ppaMirX = false, ppaMirY = false;

static bool    blOn = false;
static uint8_t blLevel = 255;

const char* board_name() { return "M5Stack Tab5"; }

// ---------------------------------------------------------------------
//  Backlight (PWM through M5GFX)
// ---------------------------------------------------------------------
void board_backlight(bool on) {
  blOn = on;
  M5.Display.setBrightness(on ? blLevel : 0);
}
bool board_backlight_on() { return blOn; }

// 100 % = full PWM; the perceived brightness follows roughly the square of the duty cycle
void board_brightness(uint8_t percent) {
  percent = constrain(percent, 5, 100);
  uint8_t lvl = (uint8_t)(255 * (percent / 100.0f) * (percent / 100.0f) + 0.5f);
  if (lvl < 8) lvl = 8;
  if (lvl == blLevel) return;
  blLevel = lvl;
  if (blOn) M5.Display.setBrightness(blLevel);
}

// ---------------------------------------------------------------------
//  Battery: NP-F550 (2 Li-ion cells in series), charger IP2326; the INA226 measures the
//  pack voltage and the battery current.
//   - level: from the cell voltage with a Li-ion open-circuit curve (smoothed). While
//     charging the voltage reads high, so then the level from before the charge or from
//     the last measurement with the charger off is shown (see charge limit).
//   - charging: more than 25 mA flow into the battery.
//   - external power: charging, or the battery gives less than 100 mA (on its own it has
//     to carry the whole board, several hundred mA).
//   - battery present? Without a battery the charger keeps its output at about 8.4 V, so a
//     missing battery looks like a full one (measured: 8.36 V, 0 mA). A current means a
//     battery; below 5.5 V there is none; with the charger off only a battery holds the
//     voltage. Otherwise charging is switched off for 80 ms: without a battery the voltage
//     falls below 3.4 V within 50 ms (measured), a battery holds it. At most every 30 s.
//
//  Charge limit: on USB power the battery is kept between 70 and 80 %.
//   A Li-ion battery loses capacity faster when it is kept full (and warm). On its own the
//   IP2326 charges to 8.4 V (4.2 V per cell) and starts again below 8.0 V, so a Tab5 left
//   on USB keeps its battery at 80-100 %. Switching the charger off (CHG_EN) does not
//   affect the supply of the board: USB 5 V reaches it through the ideal diode MAX40200
//   and the switch LPW5209, not through the charger, and the battery's 5 V converter is cut
//   off while USB is there (Tab5 schematic).
//   - ON: charger on. After CHG_RUN_MS of charging (CHG_RUN_NEAR_MS from CHG_NEAR % on)
//     the charger is switched off for CHG_REST_MS and the level is read (REST).
//   - REST: below chgStop: ON again. At chgStop or more the charger stays off until
//     CHG_CONFIRM_MS and the level is read again: after a long charge the voltage keeps
//     falling for minutes (measured after 64 -> 80 %: 41 mV above the settled value
//     20 s after the stop, 19 mV after 2 min, 8 mV after 5 min; 10 mV is about 0.7 %).
//     Still at chgStop or more: HOLD, otherwise ON again. The reading after 20 s is
//     always the higher one, so below chgStop there is no need to wait longer.
//   - HOLD: charger off until the level is chgStart or less.
//   - ON, no charge current, on USB, at chgStop or more (a full battery at start, or the
//     IP2326 stopped by itself): HOLD.
//   After the charger is switched on, current flows within 2.5-4.6 s (measured). For
//   CHG_START_MS the charging mark stays on, and a battery that was there stays there
//   (no 80 ms test while no current flows yet).
//   At start and when a battery is put in, the level is read first (REST). Without a
//   battery the charger stays on, as before. Serial "charge" shows the state.
// ---------------------------------------------------------------------
#define CHG_RUN_MS      180000   // charging between two readings of the level
#define CHG_RUN_NEAR_MS  60000   //   from CHG_NEAR % on (less overshoot)
#define CHG_NEAR            75
#define CHG_REST_MS      20000   // charger off before the level is read
#define CHG_CONFIRM_MS  300000   // charger off before a reading at the limit is confirmed
#define CHG_START_MS      8000   // charger switched on: time until current flows
enum : uint8_t { CL_ON, CL_REST, CL_HOLD, CL_MANUAL };
static const char* const CL_NAME[] = { "on", "rest", "hold", "manual" };
static uint8_t  chgStop = 80, chgStart = 70;   // serial "charge limit" changes them until restart
static uint8_t  cl = CL_ON;
static uint32_t clT = 0, clRun = CHG_RUN_MS;
static bool     clWait = false;    // REST: reading at the limit, waiting for the voltage to settle
static bool     chgOn = true;      // CHG_EN as last written (M5Unified switches charging on at start)
static uint32_t chgOnAt = 0;       // when the charger was last switched on
static int8_t   restPct = -1;      // level read at the end of the last REST
static int16_t  restMv = 0;

static void setCharge(bool on) {
  M5.Power.setBatteryCharge(on);
  if (on && !chgOn) chgOnAt = millis();
  chgOn = on;
}

static void clEnter(uint8_t s) {
  cl = s;
  clT = millis();
  clWait = false;
  if (s == CL_ON) setCharge(true);
  else if (s == CL_REST || s == CL_HOLD) setCharge(false);
}

static int cellPercent(float mvCell) {
  static const int16_t MV[] = { 3300, 3500, 3600, 3650, 3700, 3750, 3800, 3850, 3900, 3950, 4000, 4100, 4200 };
  static const int8_t PCT[] = { 0, 4, 9, 15, 24, 34, 45, 55, 64, 72, 79, 90, 100 };
  if (mvCell <= MV[0]) return 0;
  for (int i = 1; i < (int)(sizeof(MV) / sizeof(MV[0])); i++)
    if (mvCell <= MV[i]) return PCT[i - 1] + (int)((mvCell - MV[i - 1]) * (PCT[i] - PCT[i - 1]) / (MV[i] - MV[i - 1]));
  return 100;
}

bool board_power(BoardPower& p) {
  static float mvAvg = -1, maAvg = 0;
  static bool charging = false;
  static int shown = -1, chgShown = -1;   // chgShown: level kept while charging
  static int8_t hasBat = -1;   // -1 not known yet
  static uint32_t lastProbe = 0;
  const uint8_t stage = g_loopStage;
  g_loopStage = LS_POWER;
  const float mv = M5.Power.getBatteryVoltage();
  const float ma = M5.Power.getBatteryCurrent();
  const uint32_t now = millis();
  int8_t was = hasBat;
  if (fabsf(ma) > 5) hasBat = 1;
  else if (mv < 5500) hasBat = 0;
  else if (!chgOn) hasBat = 1;   // charger off: only a battery holds the voltage
  else if (hasBat == 1 && now - chgOnAt < CHG_START_MS) {}   // charger just switched on: no current yet
  else if (hasBat < 0 || now - lastProbe > 30000) {
    lastProbe = now;
    setCharge(false);
    delay(80);
    const float off = M5.Power.getBatteryVoltage();
    setCharge(true);
    hasBat = off >= 5500;
    Serial.printf("[power] %.0f mV, no current: charging off -> %.0f mV: %s\n", mv, off, hasBat ? "battery" : "no battery");
  }
  if (hasBat != was || mvAvg < 0) {   // start, battery put in / taken out
    mvAvg = mv; maAvg = ma; shown = -1; chgShown = -1; restPct = -1;
    if (cl != CL_MANUAL) clEnter(hasBat == 1 ? CL_REST : CL_ON);
  }
  g_loopStage = stage;
  mvAvg += (mv - mvAvg) * 0.2f;
  maAvg += (ma - maAvg) * 0.3f;
  if (maAvg > 25) charging = true;
  else if (maAvg < 10 && !(chgOn && now - chgOnAt < CHG_START_MS)) charging = false;

  if (hasBat == 1) switch (cl) {
    case CL_ON:
      if (!charging) {
        clT = now;   // the run time counts while current flows into the battery
        if (maAvg > -100 && cellPercent(mvAvg / 2) >= chgStop) {
          clEnter(CL_HOLD);
          Serial.printf("[charge] not charging, %d %% (%.0f mV): hold\n", cellPercent(mvAvg / 2), mvAvg);
        }
      } else if (now - clT >= clRun) {
        clEnter(CL_REST);
      }
      break;
    case CL_REST:
      if (now - clT >= CHG_REST_MS) {
        const int lvl = cellPercent(mv / 2);
        const unsigned long restS = (now - clT) / 1000;
        if (lvl >= chgStop && now - clT < CHG_CONFIRM_MS) {   // at the limit: wait until the voltage settles
          if (!clWait) Serial.printf("[charge] charger off %lu s: %.0f mV, %d %%: read again after %d s\n", restS, mv, lvl, CHG_CONFIRM_MS / 1000);
          clWait = true;
          break;
        }
        restMv = (int16_t)mv;
        restPct = (int8_t)lvl;
        mvAvg = mv;
        maAvg = ma;
        if (restPct >= chgStop) {
          clEnter(CL_HOLD);
          charging = false;
        } else {
          clRun = restPct >= CHG_NEAR ? CHG_RUN_NEAR_MS : CHG_RUN_MS;
          clEnter(CL_ON);
          charging = true;   // no gap in the charging mark; cleared again if no current flows
        }
        chgShown = restPct;
        shown = restPct;   // show the reading, even if it differs by 1 from the level shown
        Serial.printf("[charge] charger off %lu s: %d mV, %d %% -> %s\n", restS, restMv, restPct, CL_NAME[cl]);
      }
      break;
    case CL_HOLD:
      if (cellPercent(mvAvg / 2) <= chgStart) {
        clRun = cellPercent(mvAvg / 2) >= CHG_NEAR ? CHG_RUN_NEAR_MS : CHG_RUN_MS;
        clEnter(CL_ON);
        Serial.printf("[charge] %d %% (%.0f mV): charger on\n", cellPercent(mvAvg / 2), mvAvg);
      }
      break;
  }

  p.mv = (int16_t)mvAvg;
  p.ma = (int16_t)maAvg;
  p.battery = hasBat == 1;
  // charging, or the charger is off for a moment to read the level during a charge
  p.charging = p.battery && (charging || (cl == CL_REST && chgShown >= 0));
  p.external = !p.battery || p.charging || maAvg > -100;
  int pct = p.battery ? cellPercent(mvAvg / 2) : -1;
  if (p.charging) {   // the voltage reads high: keep the level from before / from the last REST
    if (chgShown < 0) chgShown = shown >= 0 ? shown : pct;
    pct = chgShown;
  } else {
    chgShown = -1;
  }
  if (shown < 0 || pct < 0 || abs(pct - shown) >= 2) shown = pct;   // no flicker between two values
  p.percent = (int8_t)shown;
  return true;
}

// serial "charge": state of the charge limit; "charge on|off" switches the charger by hand
// (test), "charge auto" back to the limit (reads the level first), "charge limit S T" stop /
// start levels until restart (test)
void board_charge_cmd(const char* arg) {
  if (arg && !strcmp(arg, "on")) { cl = CL_MANUAL; setCharge(true); }
  else if (arg && !strcmp(arg, "off")) { cl = CL_MANUAL; setCharge(false); }
  else if (arg && !strcmp(arg, "auto")) clEnter(CL_REST);
  else if (arg && !strncmp(arg, "limit", 5)) {
    int s = 0, t = 0;
    if (sscanf(arg + 5, "%d %d", &s, &t) != 2 || t < 10 || s > 100 || t >= s) {
      Serial.println("#ERR charge limit STOP START (10 <= START < STOP <= 100)");
      return;
    }
    chgStop = s;
    chgStart = t;   // applies from the next reading; "charge auto" reads the level now
  }
  else if (arg && *arg) { Serial.println("#ERR charge [on|off|auto|limit STOP START]"); return; }
  Serial.printf("#CHARGE %s, charger %s, stop %d %%, start %d %%, last reading %d %% (%d mV), now %d mV %d mA\n",
                CL_NAME[cl], chgOn ? "on" : "off", chgStop, chgStart, restPct, restMv,
                (int)M5.Power.getBatteryVoltage(), (int)M5.Power.getBatteryCurrent());
}

// test: charging off for 1 s, battery voltage every 50 ms (serial "probe")
void board_power_probe() {
  for (int i = 0; i < 30; i++) {
    if (i == 4) M5.Power.setBatteryCharge(false);
    if (i == 24) M5.Power.setBatteryCharge(chgOn);
    Serial.printf("#PROBE %4d ms %s %5d mV %5d mA\n", i * 50, (i >= 4 && i < 24) ? "off" : "on ",
                  (int)M5.Power.getBatteryVoltage(), (int)M5.Power.getBatteryCurrent());
    delay(50);
  }
}

void board_sd_select(bool) {}                 // the SD card has its own chip select pin
void board_resync() {}                         // DSI video stream: nothing to re-align
uint32_t board_resync_count() { return 0; }
void board_set_pclk(uint32_t) {}
void board_sync_info(int32_t& b, int32_t& mn, int32_t& mx) { b = mn = mx = 0; }

// ---------------------------------------------------------------------
//  Orientation: where does M5GFX put logical pixels in the frame buffer?
// ---------------------------------------------------------------------
static bool findPixel(uint16_t v, int& px, int& py) {
  uint16_t sw = (uint16_t)((v >> 8) | (v << 8));
  for (int i = 0; i < PW * PH; i++)
    if (fb[i] == v || fb[i] == sw) { px = i % PW; py = i / PW; return true; }
  return false;
}

static bool learnMapping() {
  M5.Display.fillScreen(0);
  M5.Display.drawPixel(0, 0, 0xF800);
  M5.Display.drawPixel(1, 0, 0x07E0);
  M5.Display.drawPixel(0, 1, 0x001F);
  M5.Display.display();
  int x0, y0, x1, y1, x2, y2;
  if (!findPixel(0xF800, x0, y0) || !findPixel(0x07E0, x1, y1) || !findPixel(0x001F, x2, y2)) return false;
  ax = x1 - x0; ay = y1 - y0;   // one step in logical x
  bx = x2 - x0; by = y2 - y0;   // one step in logical y
  cx = x0; cy = y0;
  M5.Display.fillScreen(0);
  Serial.printf("[display] panel %dx%d, logical (x,y) -> (%d*x%+d*y%+d, %d*x%+d*y%+d)\n", PW, PH, ax, bx, cx, ay, by, cy);
  return (abs(ax) + abs(ay) == 1) && (abs(bx) + abs(by) == 1);
}

// Which PPA setting gives the learned mapping? Try all 8 on a 4 x 2 test picture.
static bool learnPpa() {
  const int W = 4, H = 2;
  const bool swap = ax == 0;   // logical x runs along panel y
  const int OW = swap ? H : W, OH = swap ? W : H;
  uint16_t* in = (uint16_t*)heap_caps_aligned_calloc(128, 1, 128, MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);
  uint16_t* out = (uint16_t*)heap_caps_aligned_calloc(128, 1, 128, MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);
  uint16_t want[8];
  // expected output: mapping without the offset, shifted to start at 0
  int minX = INT32_MAX, minY = INT32_MAX;
  for (int y = 0; y < H; y++)
    for (int x = 0; x < W; x++) {
      minX = min(minX, ax * x + bx * y);
      minY = min(minY, ay * x + by * y);
    }
  for (int y = 0; y < H; y++)
    for (int x = 0; x < W; x++) {
      in[y * W + x] = (uint16_t)(0x1000 + y * W + x);
      int ox = ax * x + bx * y - minX, oy = ay * x + by * y - minY;
      want[oy * OW + ox] = in[y * W + x];
    }
  static const ppa_srm_rotation_angle_t ANG[4] = { PPA_SRM_ROTATION_ANGLE_0, PPA_SRM_ROTATION_ANGLE_90,
                                                    PPA_SRM_ROTATION_ANGLE_180, PPA_SRM_ROTATION_ANGLE_270 };
  bool found = false;
  for (int a = 0; a < 4 && !found; a++) {
    bool rotSwap = (a & 1);
    if (rotSwap != swap) continue;
    for (int m = 0; m < 2 && !found; m++) {
      memset(out, 0, 128);
      ppa_srm_oper_config_t op = {};
      op.in.buffer = in;
      op.in.pic_w = W; op.in.pic_h = H; op.in.block_w = W; op.in.block_h = H;
      op.in.srm_cm = PPA_SRM_COLOR_MODE_RGB565;
      op.out.buffer = out; op.out.buffer_size = 128;
      op.out.pic_w = OW; op.out.pic_h = OH;
      op.out.srm_cm = PPA_SRM_COLOR_MODE_RGB565;
      op.rotation_angle = ANG[a];
      op.scale_x = 1; op.scale_y = 1;
      op.mirror_x = m == 1;
      op.mode = PPA_TRANS_MODE_BLOCKING;
      if (ppa_do_scale_rotate_mirror(ppa, &op) != ESP_OK) continue;
      if (!memcmp(out, want, sizeof(want))) {
        ppaAngle = ANG[a];
        ppaMirX = m == 1;
        ppaMirY = false;
        found = true;
      }
    }
  }
  heap_caps_free(in);
  heap_caps_free(out);
  Serial.printf("[display] PPA rotation %d, mirror x %d: %s\n", (int)ppaAngle * 90, ppaMirX, found ? "ok" : "NOT FOUND");
  return found;
}

// ---------------------------------------------------------------------
//  Touch (M5GFX gives coordinates in the same rotation as the picture)
// ---------------------------------------------------------------------
static int16_t  fakeX = 0, fakeY = 0;
static uint32_t fakeUntil = 0;

static void touchRead(lv_indev_t*, lv_indev_data_t* data) {
  static int16_t x = 0, y = 0;
  static bool down = false;
  lgfx::touch_point_t tp;
  const uint8_t stage = g_loopStage;
  g_loopStage = LS_TOUCH;
  const bool touched = M5.Display.getTouch(&tp, 1);
  g_loopStage = stage;
  if (touched) {
    x = constrain(tp.x, 0, SCREEN_W - 1);
    y = constrain(tp.y, 0, SCREEN_H - 1);
    down = true;
  } else {
    down = false;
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

void board_fake_touch(int x, int y, uint32_t ms) {
  fakeX = x;
  fakeY = y;
  fakeUntil = millis() + ms;
  if (!fakeUntil) fakeUntil = 1;
}

// ---------------------------------------------------------------------
//  Drawing
// ---------------------------------------------------------------------
static uint32_t tRefrStart, perfRender, perfWait;
void board_perf(uint32_t& renderUs, uint32_t& waitUs) { renderUs = perfRender; waitUs = perfWait; }
static void refrStartCb(lv_event_t*) { tRefrStart = micros(); perfWait = 0; }

// The picture on screen in landscape (for screenshots). Called from the UI task; the last
// strip of the last refresh can still be on its way, so it waits for that first.
static void flushWait(lv_display_t* disp);

const uint16_t* board_screen_pixels() {
  if (!shadow) shadow = (uint16_t*)heap_caps_malloc((size_t)SCREEN_W * SCREEN_H * 2, MALLOC_CAP_SPIRAM);
  if (!shadow) return nullptr;
  flushWait(nullptr);
  esp_cache_msync(fb, fbBytes, ESP_CACHE_MSYNC_FLAG_DIR_M2C);   // the PPA wrote behind the cache
  for (int y = 0; y < SCREEN_H; y++) {
    uint16_t* d = shadow + (size_t)y * SCREEN_W;
    for (int x = 0; x < SCREEN_W; x++) d[x] = fb[(size_t)(ay * x + by * y + cy) * PW + (ax * x + bx * y + cx)];
  }
  return shadow;
}

// "done" interrupt of a PPA copy (user = number of the copy)
static bool IRAM_ATTR ppaDone(ppa_client_handle_t, ppa_event_data_t*, void* user) {
  if (xferDropNext) { xferDropNext = false; return false; }   // test "xferlose"
  xferDone = (uint32_t)(uintptr_t)user;
  BaseType_t woken = pdFALSE;
  xSemaphoreGiveFromISR(xferSem, &woken);
  return woken == pdTRUE;
}

// panel position of the top-left corner of a logical block
static void blockOrigin(int x1, int y1, int x2, int y2, int& px, int& py) {
  const int xs[2] = { x1, x2 }, ys[2] = { y1, y2 };
  px = INT32_MAX; py = INT32_MAX;
  for (int i = 0; i < 2; i++)
    for (int k = 0; k < 2; k++) {
      px = min(px, ax * xs[i] + bx * ys[k] + cx);
      py = min(py, ay * xs[i] + by * ys[k] + cy);
    }
}

static void softRotate(const uint16_t* src, int srcW, int x1, int y1, int x2, int y2) {
  for (int y = y1; y <= y2; y++) {
    const uint16_t* s = src + (size_t)(y - y1) * srcW;
    for (int x = x1; x <= x2; x++) fb[(ay * x + by * y + cy) * PW + (ax * x + bx * y + cx)] = s[x - x1];
  }
  int px, py;
  blockOrigin(x1, y1, x2, y2, px, py);
  int rows = (ax == 0) ? (x2 - x1 + 1) : (y2 - y1 + 1);
  uintptr_t a0 = (uintptr_t)(fb + (size_t)py * PW) & ~(uintptr_t)127;
  uintptr_t a1 = ((uintptr_t)(fb + (size_t)(py + rows) * PW) + 127) & ~(uintptr_t)127;
  esp_cache_msync((void*)a0, a1 - a0, ESP_CACHE_MSYNC_FLAG_DIR_C2M);
}

// State of the 2D-DMA channels and the PPA when a copy does not finish (serial log).
// Descriptors are read through the non-cacheable address alias (they sit in internal RAM,
// each in its own cache line), so the values are what the DMA sees.
static void xferDump() {
  const int nOut = sizeof(DMA2D.out_channel) / sizeof(DMA2D.out_channel[0]);
  const int nIn = sizeof(DMA2D.in_channel) / sizeof(DMA2D.in_channel[0]);
  Serial.printf("[dma2d] PPA int_raw 0x%lx param_err 0x%lx sr_status 0x%lx scal_rotate 0x%lx\n",
                (unsigned long)PPA.int_raw.val, (unsigned long)PPA.sr_param_err_st.val, (unsigned long)PPA.sr_status.val,
                (unsigned long)PPA.sr_scal_rotate.val);
  for (int c = 0; c < nOut; c++) {
    volatile dma2d_out_chn_reg_t& o = DMA2D.out_channel[c];
    Serial.printf("[dma2d] out%d conf0 0x%lx raw 0x%lx ena 0x%lx link 0x%lx state 0x%lx eof 0x%lx dscr 0x%lx peri 0x%lx ro 0x%lx\n",
                  c, (unsigned long)o.out_conf0.val, (unsigned long)o.out_int_raw.val, (unsigned long)o.out_int_ena.val,
                  (unsigned long)o.out_link_addr.val, (unsigned long)o.out_state.val, (unsigned long)o.out_eof_des_addr.val,
                  (unsigned long)o.out_dscr.val, (unsigned long)o.out_peri_sel.val, (unsigned long)o.out_ro_status.val);
  }
  for (int c = 0; c < nIn; c++) {
    volatile dma2d_in_chn_reg_t& i = DMA2D.in_channel[c];
    Serial.printf("[dma2d] in%d conf0 0x%lx raw 0x%lx ena 0x%lx link 0x%lx linkconf 0x%lx state 0x%lx suc 0x%lx err 0x%lx "
                  "dscr 0x%lx peri 0x%lx fifo 0x%lx\n",
                  c, (unsigned long)i.in_conf0.val, (unsigned long)i.in_int_raw.val, (unsigned long)i.in_int_ena.val,
                  (unsigned long)i.in_link_addr.val, (unsigned long)i.in_link_conf.val, (unsigned long)i.in_state.val,
                  (unsigned long)i.in_suc_eof_des_addr.val, (unsigned long)i.in_err_eof_des_addr.val,
                  (unsigned long)i.in_dscr.val, (unsigned long)i.in_peri_sel.val, (unsigned long)i.infifo_status.val);
  }
  // descriptors named by the channels (internal RAM only)
  auto desc = [](const char* what, uint32_t a) {
    if (a < SOC_IRAM_LOW || a >= SOC_IRAM_LOW + 0x100000) return;
    const volatile uint32_t* d = (const volatile uint32_t*)(a + SOC_NON_CACHEABLE_OFFSET);
    Serial.printf("[dma2d] %s desc @0x%lx: %08lx %08lx %08lx %08lx %08lx %08lx\n", what, (unsigned long)a,
                  (unsigned long)d[0], (unsigned long)d[1], (unsigned long)d[2], (unsigned long)d[3], (unsigned long)d[4],
                  (unsigned long)d[5]);
  };
  for (int c = 0; c < nOut; c++) desc("out", DMA2D.out_channel[c].out_eof_des_addr.val);
  for (int c = 0; c < nIn; c++) {
    desc("in suc", DMA2D.in_channel[c].in_suc_eof_des_addr.val);
    desc("in err", DMA2D.in_channel[c].in_err_eof_des_addr.val);
  }
}

// Wait until the last PPA copy is done (LVGL calls this before it reuses a buffer, and
// before it starts a copy of the other buffer). Called from the UI task only.
static void flushWait(lv_display_t*) {
  const uint32_t want = xferSent;
  if (xferDone == want) return;
  const uint8_t stage = g_loopStage;
  g_loopStage = LS_FLUSH_WAIT;
  const uint32_t t0 = micros();
  while (xferDone != want) {
    // the semaphore can also hold a give from an earlier copy: then just wait again
    if (xSemaphoreTake(xferSem, pdMS_TO_TICKS(XFER_TIMEOUT_MS)) == pdTRUE) continue;
    if (xferDone == want) break;
    // No "done" in time. The source strip is still untouched (LVGL waits before it
    // reuses the buffer), so the CPU draws it. Should the PPA finish it later, it writes
    // the same pixels.
    xferLost++;
    xferLostAt = millis();
    xferLostArea = xferLast;
    xferDump();
    softRotate(xferLast.src, xferLast.srcW, xferLast.x1, xferLast.y1, xferLast.x2, xferLast.y2);
    xferDone = want;
    Serial.printf("[display] PPA copy %lu (%d,%d)-(%d,%d) not finished after %d ms (%lu of %lu copies so far); "
                  "drawn by the CPU\n", (unsigned long)want, xferLast.x1, xferLast.y1, xferLast.x2, xferLast.y2,
                  XFER_TIMEOUT_MS, (unsigned long)xferLost, (unsigned long)xferCount);
    break;
  }
  const uint32_t us = micros() - t0;
  if (us > xferMaxWaitUs) xferMaxWaitUs = us;
  g_loopStage = stage;
}

void board_xfer_drop_next() { xferDropNext = true; }
void board_ppa_enable(bool on) { useSoft = !on || !ppa; }   // test: rotate with the CPU

void board_diag(char* out, size_t n) {
  int k = snprintf(out, n, "PPA copies %lu, lost %lu, refused %lu, 6/7-row strips %lu, longest wait %lu us, in flight %d%s",
                   (unsigned long)xferCount, (unsigned long)xferLost, (unsigned long)xferRefused,
                   (unsigned long)xferAvoided, (unsigned long)xferMaxWaitUs, xferDone != xferSent,
                   useSoft ? ", CPU rotation" : "");
  if (xferLost && k > 0 && (size_t)k < n)
    snprintf(out + k, n - k, " (last lost %lu s ago: (%d,%d)-(%d,%d))", (unsigned long)((millis() - xferLostAt) / 1000),
             xferLostArea.x1, xferLostArea.y1, xferLostArea.x2, xferLostArea.y2);
}

// Start a PPA copy of the block (x1, y1)-(x2, y2) (screen coordinates) from a source picture
// of srcW x srcH pixels whose top-left pixel is the screen pixel (ax0, ay0). false: not started.
static bool xferStart(const uint16_t* pic, int srcW, int srcH, int ax0, int ay0, int x1, int y1, int x2, int y2) {
  int ox, oy;
  blockOrigin(x1, y1, x2, y2, ox, oy);
  ppa_srm_oper_config_t op = {};
  op.in.buffer = pic;
  op.in.pic_w = srcW;
  op.in.pic_h = srcH;
  op.in.block_w = x2 - x1 + 1;
  op.in.block_h = y2 - y1 + 1;
  op.in.block_offset_x = x1 - ax0;
  op.in.block_offset_y = y1 - ay0;
  op.in.srm_cm = PPA_SRM_COLOR_MODE_RGB565;
  op.out.buffer = fb;
  op.out.buffer_size = fbBytes;
  op.out.pic_w = PW;
  op.out.pic_h = PH;
  op.out.block_offset_x = ox;
  op.out.block_offset_y = oy;
  op.out.srm_cm = PPA_SRM_COLOR_MODE_RGB565;
  op.rotation_angle = ppaAngle;
  op.scale_x = 1;
  op.scale_y = 1;
  op.mirror_x = ppaMirX;
  op.mirror_y = ppaMirY;
  op.mode = PPA_TRANS_MODE_NON_BLOCKING;   // ppaDone() reports the end, flushWait() waits for it
  uint32_t seq = xferSent + 1;
  if (!seq) seq = 1;   // 0 is never a copy number
  op.user_data = (void*)(uintptr_t)seq;
  xferPrev = xferLast;
  xferLast = { pic + (size_t)(y1 - ay0) * srcW + (x1 - ax0), srcW, x1, y1, x2, y2 };
  xferSent = seq;   // before the start: the interrupt can come before ppa_do_... returns
  if (ppa_do_scale_rotate_mirror(ppa, &op) == ESP_OK) {
    xferCount++;
    return true;
  }
  xferDone = seq;   // not started (e.g. a lost copy still counts as pending in the driver)
  xferRefused++;
  return false;
}

// Test (serial "ppastress S"): S seconds of PPA copies of random blocks, like LVGL's strips,
// from the first draw buffer into the frame buffer, each waited for like in drawing.
// Stops at the first copy that does not finish (state dump in flushWait) and restarts,
// because the PPA takes no further copies then.
// fixH > 0: only blocks of that height; place: 0 any y, 1 crossing a multiple of 16 in y,
// 2 inside one 16-row band (y1 % 16 + h <= 16), 3 whole 16-row bands (y1 and h multiples of
// 16, as drawn with the rounding), 4 any y but no height 6 or 7
void board_ppa_stress(uint32_t seconds, int fixH, int place) {
  void loop_watch_feed();
  if (useSoft || !drawBuf) { Serial.println("#ERR PPA not in use"); return; }
  flushWait(nullptr);
  const uint32_t lost0 = xferLost, n0 = xferCount, t0 = millis();
  uint32_t lastReport = t0;
  while (millis() - t0 < seconds * 1000UL) {
    const int w = 1 + esp_random() % SCREEN_W;
    const int h = fixH > 0 ? fixH : 1 + esp_random() % 48;
    const int x1 = esp_random() % (SCREEN_W - w + 1);
    int y1 = esp_random() % (SCREEN_H - h + 1);
    if (place == 1 && h >= 2) y1 = (int)(esp_random() % (SCREEN_H / 16 - 2)) * 16 + 16 - h + 1 + (int)(esp_random() % (h - 1 < 15 ? h - 1 : 15));
    if (place == 2 && h <= 16) y1 = (int)(esp_random() % (SCREEN_H / 16 - 1)) * 16 + (int)(esp_random() % (16 - h + 1));
    if (place == 3) {
      const int bands = 1 + esp_random() % 3;
      y1 = (int)(esp_random() % (SCREEN_H / 16 - bands + 1)) * 16;
      if (xferStart(drawBuf, w, bands * 16, x1, y1, x1, y1, x1 + w - 1, y1 + bands * 16 - 1)) flushWait(nullptr);
      goto check;
    }
    if (place == 4 && (h == 6 || h == 7)) continue;
    if (y1 < 0 || y1 + h > SCREEN_H) continue;
    if (xferStart(drawBuf, w, h, x1, y1, x1, y1, x1 + w - 1, y1 + h - 1)) flushWait(nullptr);
  check:
    if (xferLost != lost0) {
      Serial.printf("#PPASTRESS LOST after %lu copies, %lu s: block x %d y %d w %d h %d, previous x %d y %d w %d h %d, "
                    "sr_status 0x%lx\n", (unsigned long)(xferCount - n0), (unsigned long)((millis() - t0) / 1000),
                    xferLostArea.x1, xferLostArea.y1, xferLostArea.x2 - xferLostArea.x1 + 1, xferLostArea.y2 - xferLostArea.y1 + 1,
                    xferPrev.x1, xferPrev.y1, xferPrev.x2 - xferPrev.x1 + 1, xferPrev.y2 - xferPrev.y1 + 1,
                    (unsigned long)PPA.sr_status.val);
      delay(500);
      esp_restart();
    }
    if (millis() - lastReport > 5000) {
      lastReport = millis();
      loop_watch_feed();
      Serial.printf("#PPASTRESS %lu copies, %lu s\n", (unsigned long)(xferCount - n0), (unsigned long)((millis() - t0) / 1000));
    }
  }
  Serial.printf("#PPASTRESS done: %lu copies in %lu s, none lost\n", (unsigned long)(xferCount - n0),
                (unsigned long)((millis() - t0) / 1000));
  lv_obj_invalidate(lv_screen_active());
  lv_obj_invalidate(lv_layer_top());
  lv_obj_invalidate(lv_layer_sys());
}

// LVGL asks this for every area to redraw, and for the height of its strips: widen to whole
// 16-row bands (720 = 45 x 16, so the screen edge is a band edge).
static void roundArea(lv_event_t* e) {
  lv_area_t* a = (lv_area_t*)lv_event_get_param(e);
  a->y1 &= ~15;
  a->y2 |= 15;
}

static void flushCb(lv_display_t* disp, const lv_area_t* a, uint8_t* px) {
  uint32_t t = micros();
  const int srcW = lv_area_get_width(a);
  const int x1 = max((int)a->x1, 0), y1 = max((int)a->y1, 0);
  const int x2 = min((int)a->x2, SCREEN_W - 1), y2 = min((int)a->y2, SCREEN_H - 1);
  if (x1 <= x2 && y1 <= y2) {
    const uint16_t* src = (const uint16_t*)px + (size_t)(y1 - a->y1) * srcW + (x1 - a->x1);
    const int h = y2 - y1 + 1;
    if (h == 6 || h == 7) xferAvoided++;   // never to the PPA (see top), even if an area slips past roundArea
    else if (!useSoft && xferStart((const uint16_t*)px, srcW, lv_area_get_height(a), a->x1, a->y1, x1, y1, x2, y2)) {
      perfWait += micros() - t;
      if (lv_display_flush_is_last(disp)) perfRender = micros() - tRefrStart - perfWait;
      return;   // LVGL keeps "flushing" set; flushWait() waits for the copy
    }
    softRotate(src, srcW, x1, y1, x2, y2);
  }
  perfWait += micros() - t;
  if (lv_display_flush_is_last(disp)) perfRender = micros() - tRefrStart - perfWait;
  lv_display_flush_ready(disp);
}

static uint32_t tickCb() { return millis(); }

// ---------------------------------------------------------------------
void board_init() {
  auto cfg = M5.config();
  cfg.serial_baudrate = 0;        // Serial is started by setup()
  cfg.clear_display = false;
  cfg.output_power = true;
  cfg.internal_imu = false;
  cfg.internal_rtc = false;
  cfg.internal_spk = false;
  cfg.internal_mic = false;
  M5.begin(cfg);
  M5.Display.setBrightness(0);    // dark until the first frame is drawn
  M5.Display.setRotation(TAB5_ROTATION);
  Serial.printf("[display] board %d, %dx%d at rotation %d\n", (int)M5.getBoard(), (int)M5.Display.width(),
                (int)M5.Display.height(), TAB5_ROTATION);

  auto* panel = (lgfx::Panel_DSI*)M5.Display.getPanel();
  fb = (uint16_t*)panel->config_detail().buffer;
  PW = panel->config().panel_width;
  PH = panel->config().panel_height;
  fbBytes = ((size_t)PW * PH * 2 + 127) & ~(size_t)127;
  if (!fb) Serial.println("[display] no frame buffer!");

  if (!learnMapping()) {
    Serial.println("[display] orientation not found, using the default");
    ax = 0; bx = 1; cx = 0; ay = -1; by = 0; cy = PH - 1;
  }
  ppa_client_config_t pc = {};
  pc.oper_type = PPA_OPERATION_SRM;
  pc.max_pending_trans_num = 1;
  if (ppa_register_client(&pc, &ppa) != ESP_OK || !learnPpa()) {
    Serial.println("[display] PPA not used: rotating with the CPU");
    useSoft = true;
  }

  lv_init();
  lv_tick_set_cb(tickCb);
  lv_display_t* disp = lv_display_create(SCREEN_W, SCREEN_H);
  const size_t bytes = SCREEN_W * DRAW_LINES * 2;
  void* b1 = heap_caps_aligned_alloc(128, bytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);
  void* b2 = heap_caps_aligned_alloc(128, bytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);
  if (!b1 || !b2) {
    Serial.println("Draw buffers: not enough internal RAM, using PSRAM");
    if (b1) heap_caps_free(b1);
    if (b2) heap_caps_free(b2);
    b1 = heap_caps_aligned_alloc(128, bytes, MALLOC_CAP_SPIRAM);
    b2 = heap_caps_aligned_alloc(128, bytes, MALLOC_CAP_SPIRAM);
  }
  lv_display_set_buffers(disp, b1, b2, bytes, LV_DISPLAY_RENDER_MODE_PARTIAL);
  drawBuf = (uint16_t*)b1;
  drawBufPx = bytes / 2;
  lv_display_set_flush_cb(disp, flushCb);
  if (ppa && !useSoft) {
    xferSem = xSemaphoreCreateBinary();
    // PPA's own error flags are not used by the driver: report and clear them, so that a
    // flag seen in a later dump belongs to the running session
    Serial.printf("[display] PPA int_raw 0x%lx, param_err 0x%lx at start\n", (unsigned long)PPA.int_raw.val,
                  (unsigned long)PPA.sr_param_err_st.val);
    PPA.int_clr.val = PPA.int_raw.val;
    ppa_event_callbacks_t cbs = {};
    cbs.on_trans_done = ppaDone;
    ppa_client_register_event_callbacks(ppa, &cbs);
    lv_display_set_flush_wait_cb(disp, flushWait);   // instead of LVGL's endless wait
    lv_display_add_event_cb(disp, roundArea, LV_EVENT_INVALIDATE_AREA, nullptr);
  }
  lv_display_add_event_cb(disp, refrStartCb, LV_EVENT_REFR_START, nullptr);

  lv_indev_t* indev = lv_indev_create();
  lv_indev_set_type(indev, LV_INDEV_TYPE_POINTER);
  lv_indev_set_read_cb(indev, touchRead);
}
#endif
