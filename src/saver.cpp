// Screensaver (shown after the set idle time when no printer is preparing / printing / paused):
//  - background: dithered dark teal gradient (a small tiled strip) and a glowing divider
//  - large glowing particles in two sizes drifting slowly upwards (25 updates per second,
//    sub-pixel smooth); the big ones are slower and softer, which gives some depth
//  - big seven-segment clock (DSEG7, unlit segments faintly visible) with pulsing cyan
//    colon dots, seconds, date
//  - one pill per reachable printer: status dot, name, percent + thin progress bar
// Tap anywhere to close.
#include "ui.h"
#include <esp_heap_caps.h>
#include <freertos/idf_additions.h>
#include <esp_random.h>

#define CLOCK_Y    S(76)
#define DIGIT_H    S(160)   // SEG160: the font size is the digit height
#define SEC_H      S(48)    // SEG48
#define DATE_Y     S(274)
#define DIVIDER_Y  S(310)
#define PILL_Y     S(408)
#define PILL_H     S(56)
#define PILL_W     S(186)   // 4 in a row still fit on the 7" screen
#define N_BIG      8      // large, slow, soft particles
#define N_PART     24     // all particles (the rest are smaller and brighter)

// ---------------------------------------------------------------------
//  Background: near black with a soft teal glow around the clock. The panel has only
//  16-bit color, so a plain gradient shows bands; this one is dithered (4 x 4 Bayer) into
//  a strip that LVGL tiles across the screen. LVGL goes through every tile of the row for
//  each redrawn area, so the strip is 128 px wide (10 tiles across the Tab5 instead of 160
//  with 8 px); it is made when the screensaver opens and freed when it closes
//  (Tab5 180 KB, 7" 120 KB PSRAM).
// ---------------------------------------------------------------------
#define STRIP_W 128
static lv_obj_t*      bg = nullptr;
static lv_image_dsc_t bgDsc;

static bool makeBgStrip() {
  uint16_t* px = (uint16_t*)heap_caps_malloc(STRIP_W * SCREEN_H * 2, MALLOC_CAP_SPIRAM);
  if (!px) return false;
  static const uint8_t bayer[4][4] = { { 0, 8, 2, 10 }, { 12, 4, 14, 6 }, { 3, 11, 1, 9 }, { 15, 7, 13, 5 } };
  for (int y = 0; y < SCREEN_H; y++) {
    float v = y / (float)SCREEN_H;
    float glow = expf(-((v - 0.45f) / 0.33f) * ((v - 0.45f) / 0.33f));   // brightest behind the clock
    float fade = v > 0.8f ? 1 - (v - 0.8f) * 1.5f : 1;                      // darker at the very bottom
    float r = 2 + 4 * glow * fade, g = 4 + 26 * glow * fade, b = 6 + 30 * glow * fade;
    for (int x = 0; x < STRIP_W; x++) {
      float d = (bayer[y & 3][x & 3] - 7.5f) / 16.0f;
      int R = constrain((int)(r / 8.0f + 0.5f + d), 0, 31);
      int G = constrain((int)(g / 4.0f + 0.5f + d), 0, 63);
      int B = constrain((int)(b / 8.0f + 0.5f + d), 0, 31);
      px[y * STRIP_W + x] = (R << 11) | (G << 5) | B;
    }
  }
  bgDsc.header.magic = LV_IMAGE_HEADER_MAGIC;
  bgDsc.header.cf = LV_COLOR_FORMAT_RGB565;
  bgDsc.header.w = STRIP_W;
  bgDsc.header.h = SCREEN_H;
  bgDsc.header.stride = STRIP_W * 2;
  bgDsc.data_size = STRIP_W * SCREEN_H * 2;
  bgDsc.data = (const uint8_t*)px;
  return true;
}

static void freeBgStrip() {
  lv_image_set_src(bg, nullptr);
  free((void*)bgDsc.data);
  bgDsc.data = nullptr;
}

// ---------------------------------------------------------------------
//  Own background from the SD card (/sd/backgrounds/*.jpg, Settings > SD card).
//  Decoded once when the screensaver opens (TJpgDec, with its 1/2 .. 1/8 pre-scaling),
//  scaled to fill the screen (cut at the edges, proportions right on the non-square
//  pixels) and darkened so that the clock stays readable. 768 KB PSRAM while visible.
// ---------------------------------------------------------------------
#include <libs/tjpgd/tjpgd.h>
static lv_obj_t*      photo = nullptr;
static lv_image_dsc_t photoDsc;

struct PhotoDec { const uint8_t* src; size_t len, pos; uint16_t* out; float kd, offX, offY; };

static size_t photoIn(JDEC* jd, uint8_t* buf, size_t n) {
  PhotoDec* d = (PhotoDec*)jd->device;
  size_t left = d->len - d->pos;
  if (n > left) n = left;
  if (buf) memcpy(buf, d->src + d->pos, n);
  d->pos += n;
  return n;
}

static int photoOut(JDEC* jd, void* bmp, JRECT* r) {
  PhotoDec* d = (PhotoDec*)jd->device;
  const uint8_t* p = (const uint8_t*)bmp;   // RGB888
  for (int y = r->top; y <= r->bottom; y++) {
    int y0 = (int)(y * d->kd + d->offY), y1 = (int)((y + 1) * d->kd + d->offY);
    for (int x = r->left; x <= r->right; x++, p += 3) {
      int x0 = (int)((x * d->kd + d->offX) * PIX_ASPECT), x1 = (int)(((x + 1) * d->kd + d->offX) * PIX_ASPECT);
      // darken to 55 % for the clock
      uint16_t c = (((p[0] * 140) >> 8 & 0xF8) << 8) | (((p[1] * 140) >> 8 & 0xFC) << 3) | ((p[2] * 140) >> 8 >> 3);
      for (int yy = max(y0, 0); yy < min(max(y1, y0 + 1), SCREEN_H); yy++)
        for (int xx = max(x0, 0); xx < min(max(x1, x0 + 1), SCREEN_W); xx++) d->out[yy * SCREEN_W + xx] = c;
    }
  }
  return 1;
}

static void photoFree() {
  lv_obj_remove_flag(bg, LV_OBJ_FLAG_HIDDEN);
  if (photo) lv_obj_add_flag(photo, LV_OBJ_FLAG_HIDDEN);
  if (photo) lv_image_set_src(photo, nullptr);
  free((void*)photoDsc.data);
  photoDsc.data = nullptr;
}

static bool photoLoad() {
  if (!sd_ok() || !g_set.saverBg[0] || !photo) return false;
  char name[40];
  if (!strcmp(g_set.saverBg, "*")) {   // random
    static char names[16][40];
    int n = sd_list_backgrounds(names, 16);
    if (!n) return false;
    strlcpy(name, names[esp_random() % n], sizeof(name));
  } else {
    strlcpy(name, g_set.saverBg, sizeof(name));
  }
  char path[64];
  snprintf(path, sizeof(path), "/sd/backgrounds/%s", name);
  uint32_t t0 = millis();
  size_t len;
  uint8_t* jpg = sd_read(path, len, 6 * 1024 * 1024);
  if (!jpg) { Serial.printf("[saver] %s not readable\n", path); return false; }
  uint16_t* out = (uint16_t*)heap_caps_calloc(SCREEN_W * SCREEN_H, 2, MALLOC_CAP_SPIRAM);
  void* pool = heap_caps_malloc(8192, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  bool ok = false;
  if (out && pool) {
    PhotoDec d = { jpg, len, 0, out, 1, 0, 0 };
    JDEC jd;
    if (jd_prepare(&jd, photoIn, pool, 8192, &d) == JDR_OK) {
      // screen in "square units": 800 px are 861 units wide (the pixels are wider than high)
      float sw = SCREEN_W / PIX_ASPECT, sh = SCREEN_H;
      float k = fmaxf(sw / jd.width, sh / jd.height);   // cover: units per source pixel
      int sc = 0;   // TJpgDec pre-scaling 1/1 .. 1/8 while the result stays at least screen size
      while (sc < 3 && k * (2 << sc) <= 1.0f) sc++;
      d.kd = k * (1 << sc);
      float dw = (jd.width >> sc) * d.kd, dh = (jd.height >> sc) * d.kd;
      d.offX = (sw - dw) / 2;
      d.offY = (sh - dh) / 2;
      ok = jd_decomp(&jd, photoOut, sc) == JDR_OK;
      if (!ok) Serial.println("[saver] JPEG error");
    } else {
      Serial.printf("[saver] %s: unsupported JPEG (progressive JPEGs are not supported)\n", name);
    }
  }
  heap_caps_free(pool);
  free(jpg);
  if (!ok) { free(out); return false; }
  photoDsc.header.magic = LV_IMAGE_HEADER_MAGIC;
  photoDsc.header.cf = LV_COLOR_FORMAT_RGB565;
  photoDsc.header.w = SCREEN_W;
  photoDsc.header.h = SCREEN_H;
  photoDsc.header.stride = SCREEN_W * 2;
  photoDsc.data_size = SCREEN_W * SCREEN_H * 2;
  photoDsc.data = (const uint8_t*)out;
  lv_image_set_src(photo, &photoDsc);
  lv_obj_remove_flag(photo, LV_OBJ_FLAG_HIDDEN);
  lv_obj_add_flag(bg, LV_OBJ_FLAG_HIDDEN);   // covered by the photo: not drawn
  Serial.printf("[saver] background %s in %lu ms\n", name, (unsigned long)(millis() - t0));
  return true;
}

// ---------------------------------------------------------------------
//  Particles
// ---------------------------------------------------------------------
// Glowing dots: bright core + wide soft gradient. Objects can only sit on whole pixels, so
// each size and color is pre-rendered with 4 x 4 quarter-pixel offsets; per frame the
// variant matching the exact position is used -> smooth movement, no pixel jumps.
// The big ones are very soft and slow, half-pixel steps (2 x 2 variants) are enough there.
// Memory: ~200 KB PSRAM, only while the screensaver is visible (computed in ~50 ms when it
// opens, freed when it closes): decoding a preview image needs ~2-3 MB PSRAM in one piece.
#define SPR_SUB 4
struct SpriteSet { int h, sub; float core, glow, glowA; lv_image_dsc_t dsc[2][SPR_SUB * SPR_SUB]; };
static SpriteSet sprBig   = { S(56), 2, 0.07f, 0.55f, 0.55f, {} };
static SpriteSet sprSmall = { S(30), 4, 0.12f, 0.50f, 0.50f, {} };

static void makeSprites(SpriteSet& set, int ci, uint8_t r, uint8_t g, uint8_t b) {
  const int H = set.h, W = TW(set.h);
  for (int qy = 0; qy < set.sub; qy++)
    for (int qx = 0; qx < set.sub; qx++) {
      uint8_t* buf = (uint8_t*)heap_caps_calloc(W * H, 4, MALLOC_CAP_SPIRAM);
      if (!buf) return;
      float cx = (W - 1) * 0.5f + qx / (float)set.sub, cy = (H - 1) * 0.5f + qy / (float)set.sub;
      for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) {
          float dx = (x - cx) / PIX_ASPECT, dy = y - cy;
          float d = sqrtf(dx * dx + dy * dy) / (H * 0.5f);   // 0 center .. 1 edge
          float core = expf(-(d / set.core) * (d / set.core));
          float glow = set.glowA * expf(-(d / set.glow) * (d / set.glow));
          float a = fminf(1.0f, core + glow) * fmaxf(0.0f, 1 - d * d * d);   // fades out before the edge
          uint8_t* p = buf + (y * W + x) * 4;
          p[0] = (uint8_t)(b + (250 - b) * core);   // core tints to near-white
          p[1] = (uint8_t)(g + (253 - g) * core);
          p[2] = (uint8_t)(r + (240 - r) * core);
          p[3] = (uint8_t)(a * 255);
        }
      lv_image_dsc_t& d = set.dsc[ci][qy * set.sub + qx];
      d.header.magic = LV_IMAGE_HEADER_MAGIC;
      d.header.cf = LV_COLOR_FORMAT_ARGB8888;
      d.header.w = W;
      d.header.h = H;
      d.header.stride = W * 4;
      d.data_size = W * H * 4;
      d.data = buf;
    }
}

static void freeSprites(SpriteSet& set) {
  for (auto& c : set.dsc)
    for (auto& d : c) {
      free((void*)d.data);
      d.data = nullptr;
    }
}

struct Particle { float x, y, vy, ph, fr, amp, alpha, pulse; uint8_t color; int8_t sub; SpriteSet* set; lv_obj_t* img; };
static Particle parts[N_PART];

static float frand() { return (esp_random() & 0xFFFF) / 65535.0f; }

static void resetParticle(Particle& p, bool anyY) {
  bool big = p.set == &sprBig;
  p.x = frand() * SCREEN_W;
  p.y = anyY ? frand() * SCREEN_H : SCREEN_H + p.set->h;
  p.vy = (big ? -(0.08f + frand() * 0.12f) : -(0.14f + frand() * 0.24f)) * UI_SCALE_F;   // pixels per frame (25/s)
  p.ph = frand() * 6.28f;
  p.fr = 0.006f + frand() * 0.014f;
  p.amp = (big ? 0.12f + frand() * 0.2f : 0.15f + frand() * 0.3f) * UI_SCALE_F;
  p.alpha = big ? 0.30f + frand() * 0.30f : 0.45f + frand() * 0.45f;
  p.pulse = frand() * 6.28f;
}
// ---------------------------------------------------------------------
//  UI
// ---------------------------------------------------------------------
static lv_obj_t *root = nullptr, *hh, *mm, *ss, *date, *dots[2], *pillRow;
static lv_obj_t *ghostH, *ghostM, *ghostS;   // "88" behind the digits: the unlit segments
static lv_timer_t* animTimer = nullptr;
static bool        active = false;
static bool        preview = false;   // opened from the settings: stays until touched
static uint32_t    lastPills = 0;
static char        pillKey[256];

static void onTap(lv_event_t*) { saver_hide(); }

// The screen and the top layer lie under the screensaver. LVGL looks for objects that cover
// a changed area only on the screen, so it would draw the whole page under the screensaver
// for every changed area (measured: ~30 % of the drawing time). Hidden while it is shown.
static lv_obj_t* coveredScr = nullptr;

static void coverBelow(bool on) {
  if (on) {
    coveredScr = lv_screen_active();
    lv_obj_add_flag(coveredScr, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(lv_layer_top(), LV_OBJ_FLAG_HIDDEN);
  } else {
    if (coveredScr && lv_obj_is_valid(coveredScr)) lv_obj_remove_flag(coveredScr, LV_OBJ_FLAG_HIDDEN);
    coveredScr = nullptr;
    lv_obj_remove_flag(lv_layer_top(), LV_OBJ_FLAG_HIDDEN);
  }
}

static lv_obj_t* lbl(lv_obj_t* p, const lv_font_t* f, lv_color_t c) {
  lv_obj_t* l = ui_label(p, f, c, "");
  lv_obj_remove_flag(l, LV_OBJ_FLAG_CLICKABLE);
  return l;
}

void saver_build() {
  root = ui_box(lv_layer_sys(), 0, 0, SCREEN_W, SCREEN_H);
  lv_obj_add_flag(root, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_set_style_bg_color(root, lv_color_hex(0x020406), 0);
  lv_obj_set_style_bg_opa(root, LV_OPA_COVER, 0);
  lv_obj_add_event_cb(root, onTap, LV_EVENT_CLICKED, nullptr);
  // background: a dithered strip, tiled across the screen (made in saver_show)
  bg = lv_image_create(root);
  lv_image_set_inner_align(bg, LV_IMAGE_ALIGN_TILE);
  lv_obj_set_size(bg, SCREEN_W, SCREEN_H);
  lv_obj_remove_flag(bg, LV_OBJ_FLAG_CLICKABLE);
  // own picture from the SD card (over the gradient, hidden when not used)
  photo = lv_image_create(root);
  lv_obj_set_pos(photo, 0, 0);
  lv_obj_remove_flag(photo, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_add_flag(photo, LV_OBJ_FLAG_HIDDEN);

  // glowing divider under the date: cyan in the middle, fading out to both sides
  for (int side = 0; side < 2; side++) {
    lv_obj_t* d = ui_box(root, side ? SCREEN_W / 2 : SCREEN_W / 2 - S(170), DIVIDER_Y, S(170), S(2));
    lv_obj_set_style_bg_color(d, side ? lv_color_hex(0x22D3EE) : lv_color_hex(0x10B981), 0);
    lv_obj_set_style_bg_grad_color(d, side ? lv_color_hex(0x10B981) : lv_color_hex(0x22D3EE), 0);
    lv_obj_set_style_bg_grad_dir(d, LV_GRAD_DIR_HOR, 0);
    lv_obj_set_style_bg_main_opa(d, side ? LV_OPA_80 : LV_OPA_0, 0);
    lv_obj_set_style_bg_grad_opa(d, side ? LV_OPA_0 : LV_OPA_80, 0);
    lv_obj_set_style_bg_opa(d, LV_OPA_COVER, 0);
    lv_obj_remove_flag(d, LV_OBJ_FLAG_CLICKABLE);
  }

  for (int i = 0; i < N_PART; i++) {
    parts[i].img = lv_image_create(root);
    parts[i].set = i < N_BIG ? &sprBig : &sprSmall;
    parts[i].color = i % 3 == 0 ? 1 : 0;
    parts[i].sub = -1;
    lv_obj_remove_flag(parts[i].img, LV_OBJ_FLAG_CLICKABLE);
    resetParticle(parts[i], true);
  }

  // clock: HH : MM ss in seven-segment digits over faint "88" (all segments)
  ghostH = lbl(root, SEG160, lv_color_white());
  ghostM = lbl(root, SEG160, lv_color_white());
  ghostS = lbl(root, SEG48, lv_color_white());
  for (auto g : { ghostH, ghostM, ghostS }) {
    lv_label_set_text(g, "88");
    lv_obj_set_style_text_opa(g, 18, 0);
  }
  hh = lbl(root, SEG160, lv_color_white());
  mm = lbl(root, SEG160, lv_color_white());
  ss = lbl(root, SEG48, lv_color_hex(0x67C8D8));
  for (int i = 0; i < 2; i++) {   // colon: size and place of the DSEG7 ':' dots
    dots[i] = ui_box(root, 0, 0, TW(DIGIT_H * 124 / 1000), DIGIT_H * 124 / 1000);
    lv_obj_set_style_radius(dots[i], LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(dots[i], lv_color_hex(0x22D3EE), 0);
    lv_obj_set_style_bg_opa(dots[i], LV_OPA_COVER, 0);
    lv_obj_remove_flag(dots[i], LV_OBJ_FLAG_CLICKABLE);
  }
  date = lbl(root, S14, lv_color_hex(0xB4BEC8));
  lv_obj_set_style_text_letter_space(date, S(4), 0);

  // room for a second row above (5-8 printers)
  pillRow = ui_box(root, 0, PILL_Y - S(50) - (PILL_H + S(8)), SCREEN_W, PILL_H * 3 + S(76));
  lv_obj_remove_flag(pillRow, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_add_flag(root, LV_OBJ_FLAG_HIDDEN);
}

static void layoutClock() {
  lv_obj_update_layout(root);
  // DSEG7 digits are all equally wide, so the clock does not shift when the time changes
  int wh = lv_obj_get_width(hh), wm = lv_obj_get_width(mm), wsec = lv_obj_get_width(ss);
  int gap = DIGIT_H * 2 / 5, sgap = DIGIT_H / 25;   // colon (0.2 of the height) + room on both sides
  int total = wh + gap + wm + sgap + wsec;
  int x = (SCREEN_W - total) / 2;
  lv_obj_set_pos(hh, x, CLOCK_Y);
  lv_obj_set_pos(ghostH, x, CLOCK_Y);
  int dot = DIGIT_H * 124 / 1000;
  int cx = x + wh + gap / 2 - TW(dot) / 2;
  lv_obj_set_pos(dots[0], cx, CLOCK_Y + DIGIT_H * 246 / 1000);
  lv_obj_set_pos(dots[1], cx, CLOCK_Y + DIGIT_H * 657 / 1000);
  lv_obj_set_pos(mm, x + wh + gap, CLOCK_Y);
  lv_obj_set_pos(ghostM, x + wh + gap, CLOCK_Y);
  lv_obj_set_pos(ss, x + wh + gap + wm + sgap, CLOCK_Y + DIGIT_H - SEC_H);
  lv_obj_set_pos(ghostS, x + wh + gap + wm + sgap, CLOCK_Y + DIGIT_H - SEC_H);
  lv_obj_update_layout(date);
  lv_obj_set_pos(date, (SCREEN_W - lv_obj_get_width(date)) / 2, DATE_Y);
}

static void updateClock() {
  time_t now = time(nullptr);
  if (now < 1700000000) return;
  struct tm t;
  localtime_r(&now, &t);
  static const char* const DAYS[] = { "SUNDAY", "MONDAY", "TUESDAY", "WEDNESDAY", "THURSDAY", "FRIDAY", "SATURDAY" };
  static const char* const MON[] = { "JAN", "FEB", "MAR", "APR", "MAY", "JUN", "JUL", "AUG", "SEP", "OCT", "NOV", "DEC" };
  char b[48];
  bool relayout = false;
  snprintf(b, sizeof(b), "%02d", t.tm_hour);
  if (strcmp(lv_label_get_text(hh), b)) { lv_label_set_text(hh, b); relayout = true; }
  snprintf(b, sizeof(b), "%02d", t.tm_min);
  if (strcmp(lv_label_get_text(mm), b)) { lv_label_set_text(mm, b); relayout = true; }
  snprintf(b, sizeof(b), "%02d", t.tm_sec);
  ui_set_text(ss, b);
  snprintf(b, sizeof(b), "%s  \xE2\x80\xA2  %s %02d, %d", DAYS[t.tm_wday], MON[t.tm_mon], t.tm_mday, t.tm_year + 1900);
  if (strcmp(lv_label_get_text(date), b)) { lv_label_set_text(date, b); relayout = true; }
  if (relayout) layoutClock();
}

// pills for reachable printers, rebuilt only when something visible changes
static void updatePills(bool force) {
  char key[sizeof(pillKey)] = "";
  int n = 0;
  uint8_t list[MAX_PRINTERS];
  for (uint8_t p = 0; p < g_orderCount; p++) {
    uint8_t s = g_order[p];
    if (!ui_online(s)) continue;
    list[n++] = s;
    char k[24];
    snprintf(k, sizeof(k), "%u:%u:%d;", s, (unsigned)ui_job(s), g_snap[s].percent);
    strlcat(key, k, sizeof(key));
  }
  if (!force && !strcmp(key, pillKey)) return;
  strlcpy(pillKey, key, sizeof(pillKey));
  lv_obj_clean(pillRow);
  if (!n) return;
  const int pw = PILL_W, gap = S(10);
  int perRow = min(n, 4), rows = (n + 3) / 4;
  for (int i = 0; i < n; i++) {
    uint8_t s = list[i];
    JobState j = ui_job(s);
    lv_color_t col = j == ST_IDLE ? lv_color_white() : ui_state_color(s);
    bool pct = jobActive(j);
    int row = i / 4, inRow = (row == rows - 1) ? n - row * 4 : perRow;
    int x0 = (SCREEN_W - (inRow * pw + (inRow - 1) * gap)) / 2;
    int y = S(50) + (PILL_H + S(8)) + row * (PILL_H + S(8)) - (rows - 1) * (PILL_H + S(8));   // last row stays at PILL_Y
    lv_obj_t* p = ui_box(pillRow, x0 + (i % 4) * (pw + gap), y, pw, PILL_H);
    lv_obj_set_style_bg_color(p, lv_color_hex(0x0B1015), 0);
    lv_obj_set_style_bg_opa(p, LV_OPA_80, 0);
    lv_obj_set_style_radius(p, S(12), 0);
    lv_obj_set_style_border_width(p, S(1), 0);
    lv_obj_set_style_border_color(p, col, 0);
    lv_obj_set_style_border_opa(p, LV_OPA_40, 0);
    lv_obj_remove_flag(p, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t* dot = ui_box(p, S(14), pct ? S(13) : (PILL_H - S(11)) / 2, TW(S(11)), S(11));
    lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(dot, col, 0);
    lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
    lv_obj_t* nm = ui_label(p, S16, lv_color_white(), g_snapCfg[s].name);
    lv_obj_set_width(nm, pct ? pw - S(93) : pw - S(47));
    ui_label_one_line(nm);
    if (pct) lv_obj_set_pos(nm, S(33), S(9));
    else lv_obj_align(nm, LV_ALIGN_LEFT_MID, S(33), 0);
    if (pct) {
      char b[12];
      snprintf(b, sizeof(b), "%d%%", g_snap[s].percent);
      lv_obj_t* pl = ui_label(p, B16, col, b);
      lv_obj_align(pl, LV_ALIGN_TOP_RIGHT, -S(14), S(9));
      lv_obj_t* tr = ui_box(p, S(14), S(41), pw - S(28), S(3));
      lv_obj_set_style_bg_color(tr, lv_color_white(), 0);
      lv_obj_set_style_bg_opa(tr, LV_OPA_10, 0);
      int w = max(S(4), (pw - S(28)) * g_snap[s].percent / 100);
      lv_obj_t* br = ui_box(p, S(14), S(41), w, S(3));
      lv_obj_set_style_bg_color(br, col, 0);
      lv_obj_set_style_bg_opa(br, LV_OPA_COVER, 0);
    }
  }
}

static void animate(lv_timer_t*) {
  if (!active) return;
  for (auto& p : parts) {
    p.y += p.vy;
    p.ph += p.fr;
    p.x += sinf(p.ph) * p.amp;
    p.pulse += 0.03f;
    const int h = p.set->h;
    if (p.y < -h) resetParticle(p, false);
    if (p.x < -h) p.x += SCREEN_W + 2 * h;
    else if (p.x > SCREEN_W + h) p.x -= SCREEN_W + 2 * h;
    float a = p.alpha * (0.65f + 0.35f * sinf(p.pulse));
    // whole-pixel position + the pre-rendered quarter-pixel variant
    float fx = floorf(p.x), fy = floorf(p.y);
    const int ns = p.set->sub;
    int qx = (int)((p.x - fx) * ns), qy = (int)((p.y - fy) * ns);
    int sub = qy * ns + qx;
    if (sub != p.sub) {
      p.sub = sub;
      const lv_image_dsc_t* d = &p.set->dsc[p.color][sub];
      lv_image_set_src(p.img, d->data ? d : nullptr);
    }
    lv_obj_set_pos(p.img, (int)fx - TW(h) / 2, (int)fy - h / 2);
    lv_obj_set_style_image_opa(p.img, (lv_opa_t)(a * 255), 0);
  }
  // colon dots pulse (2 s period)
  float c = 0.71f + 0.29f * cosf(millis() * 0.00314f);
  for (auto d : dots) lv_obj_set_style_bg_opa(d, (lv_opa_t)(c * 255), 0);
}

bool saver_active() { return active; }
bool saver_is_preview() { return preview; }
void saver_preview() {
  saver_show();
  preview = true;
}

void saver_show() {
  if (active) return;
  active = true;
  pillKey[0] = 0;
  updateClock();
  updatePills(true);
  layoutClock();
  if (makeBgStrip()) lv_image_set_src(bg, &bgDsc);
  photoLoad();                              // own background, if one is chosen
  makeSprites(sprBig, 0, 34, 211, 238);     // cyan
  makeSprites(sprBig, 1, 16, 185, 129);     // emerald
  makeSprites(sprSmall, 0, 34, 211, 238);
  makeSprites(sprSmall, 1, 16, 185, 129);
  for (auto& p : parts) p.sub = -1;         // pick up the new images
  lv_obj_remove_flag(root, LV_OBJ_FLAG_HIDDEN);
  coverBelow(true);
  if (!animTimer) animTimer = lv_timer_create(animate, 40, nullptr);
  else lv_timer_resume(animTimer);
}

void saver_hide() {
  if (!active) return;
  active = false;
  preview = false;
  photoFree();
  coverBelow(false);
  lv_obj_add_flag(root, LV_OBJ_FLAG_HIDDEN);
  if (animTimer) lv_timer_pause(animTimer);
  for (auto& p : parts) lv_image_set_src(p.img, nullptr);   // release the particle images
  freeSprites(sprBig);
  freeSprites(sprSmall);
  freeBgStrip();
  lv_display_trigger_activity(nullptr);
}

// called from ui_tick (every 200 ms)
void saver_update() {
  if (!active) return;
  updateClock();
  if (millis() - lastPills > 2000) { lastPills = millis(); updatePills(false); }
}
