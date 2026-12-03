// Detail page of one printer, laid out like the printer's own home screen:
// image + progress/controls on the left, light + values column in the middle,
// model, speed and fans on the right. Plus the card's "more" menu and the commands.
#include "ui.h"
#include "printer_art.h"

static lv_obj_t* det = nullptr;
static int8_t    detSlot = -1;
static uint32_t  detSquaresSig = 1;
static const void* detImgSrc = nullptr;

// ---------------------------------------------------------------------
//  Camera snapshot over the image tile (X closes it again)
// ---------------------------------------------------------------------
#define TILE_W S(300)
#define TILE_H S(262)
static lv_obj_t *camBtn = nullptr, *camBox = nullptr, *camImg = nullptr, *camMsgLbl = nullptr, *camSpin = nullptr;
static lv_timer_t* camTimer = nullptr;
static lv_image_dsc_t camDsc;

static void camCleanup() {
  if (camTimer) { lv_timer_delete(camTimer); camTimer = nullptr; }
  if (camDsc.data) { free((void*)camDsc.data); memset(&camDsc, 0, sizeof(camDsc)); }
  camBox = camImg = camMsgLbl = camSpin = nullptr;
}

static void camClose(lv_event_t*) {
  if (camBox) lv_obj_delete(camBox);
  camCleanup();
}

static void camPoll(lv_timer_t*) {
  uint16_t* px;
  int w, h;
  const char* msg;
  int r = camera_take(px, w, h, msg);
  if (r == 0 || !camBox) return;
  lv_timer_delete(camTimer);
  camTimer = nullptr;
  if (camSpin) { lv_obj_delete(camSpin); camSpin = nullptr; }
  if (r > 0) {
    camDsc.header.magic = LV_IMAGE_HEADER_MAGIC;
    camDsc.header.cf = LV_COLOR_FORMAT_RGB565;
    camDsc.header.w = w;
    camDsc.header.h = h;
    camDsc.header.stride = w * 2;
    camDsc.data_size = w * h * 2;
    camDsc.data = (const uint8_t*)px;
    camImg = lv_image_create(camBox);
    lv_image_set_src(camImg, &camDsc);
    lv_obj_center(camImg);
    lv_obj_move_background(camImg);
    lv_obj_add_flag(camMsgLbl, LV_OBJ_FLAG_HIDDEN);
  } else {
    lv_label_set_text_fmt(camMsgLbl, ICO_CAMERA "  %s", msg);
  }
}

static void camOpen(lv_event_t* e) {
  if (detSlot < 0 || camBox) return;
  lv_obj_t* tile = lv_obj_get_parent((lv_obj_t*)lv_event_get_target(e));
  camBox = ui_box(tile, 0, 0, TILE_W, TILE_H);
  lv_obj_add_flag(camBox, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_set_style_bg_color(camBox, lv_color_black(), 0);
  lv_obj_set_style_bg_opa(camBox, LV_OPA_COVER, 0);
  lv_obj_set_style_radius(camBox, S(12), 0);
  lv_obj_set_style_clip_corner(camBox, false, 0);
  camSpin = lv_spinner_create(camBox);
  lv_obj_set_size(camSpin, S(40), S(40));
  lv_obj_align(camSpin, LV_ALIGN_CENTER, 0, -S(14));
  lv_obj_set_style_arc_width(camSpin, S(4), 0);
  lv_obj_set_style_arc_width(camSpin, S(4), LV_PART_INDICATOR);
  lv_obj_set_style_arc_color(camSpin, C_PANEL2, 0);
  lv_obj_set_style_arc_color(camSpin, C_GREEN, LV_PART_INDICATOR);
  camMsgLbl = ui_label(camBox, F14, C_DIM, "Loading camera...");
  lv_obj_set_width(camMsgLbl, TILE_W - S(40));
  lv_label_set_long_mode(camMsgLbl, LV_LABEL_LONG_WRAP);
  lv_obj_set_style_text_align(camMsgLbl, LV_TEXT_ALIGN_CENTER, 0);
  lv_obj_align(camMsgLbl, LV_ALIGN_CENTER, 0, S(30));
  lv_obj_t* x = ui_icon_button(camBox, ICO_CLOSE, I28, C_TEXT);
  lv_obj_set_size(x, S(44), S(44));
  lv_obj_align(x, LV_ALIGN_TOP_RIGHT, -S(6), S(6));
  lv_obj_set_style_bg_color(x, C_STRIP, 0);
  lv_obj_set_style_bg_opa(x, LV_OPA_80, 0);
  lv_obj_set_style_radius(x, LV_RADIUS_CIRCLE, 0);
  lv_obj_add_event_cb(x, camClose, LV_EVENT_CLICKED, nullptr);
  if (camera_request(detSlot, TILE_W, TILE_H)) camTimer = lv_timer_create(camPoll, 150, nullptr);
  else lv_label_set_text(camMsgLbl, ICO_CAMERA "  Camera busy - try again");
}
static lv_obj_t *dImg, *dPh, *dJob, *dPct, *dLayer, *dRemain, *dBar, *dFinish;
static lv_obj_t *bPause, *bPauseLbl, *bStop, *bLightIco, *bLight;
static lv_obj_t *vWifi, *vNoz, *vBed, *vCham, *vSquares, *vSqBox;
static lv_obj_t *rBrand, *rModel, *rState, *spBtn[4], *fanV[3], *rMsg;

// ---------------------------------------------------------------------
//  Commands (MQTT "request" topic of the printer)
// ---------------------------------------------------------------------
static void sendPrint(uint8_t s, const char* cmd, const char* param) {
  char j[200];
  snprintf(j, sizeof(j), "{\"print\":{\"sequence_id\":\"0\",\"command\":\"%s\",\"param\":\"%s\"}}", cmd, param);
  net_command(s, j);
}
// Creality: {"method":"set","params":{"<key>":<value>}}
static void sendCreality(uint8_t s, const char* key, int value) {
  char j[96];
  snprintf(j, sizeof(j), "{\"method\":\"set\",\"params\":{\"%s\":%d}}", key, value);
  net_command(s, j);
}

void cmd_pause_resume(uint8_t s) {
  bool paused = ui_job(s) == ST_PAUSE;
  if (printer_brand(s) == BRAND_PRUSA) prusa_command(s, paused ? "resume" : "pause");
  else if (printer_brand(s) == BRAND_SNAPMAKER) moonraker_command(s, paused ? "resume" : "pause");
  else if (printer_brand(s) == BRAND_CREALITY) sendCreality(s, "pause", paused ? 0 : 1);
  else sendPrint(s, paused ? "resume" : "pause", "");
  ui_toast(paused ? "Resume sent" : "Pause sent");
}

static void stopConfirmed(void* u) {
  uint8_t s = (uint8_t)(intptr_t)u;
  if (printer_brand(s) == BRAND_PRUSA) prusa_command(s, "stop");
  else if (printer_brand(s) == BRAND_SNAPMAKER) moonraker_command(s, "stop");
  else if (printer_brand(s) == BRAND_CREALITY) sendCreality(s, "stop", 1);
  else sendPrint(s, "stop", "");
  ui_toast("Stop sent");
}

void cmd_stop(uint8_t s) {
  char t[96];
  snprintf(t, sizeof(t), "The print on %s will be cancelled. This cannot be undone.", g_snapCfg[s].name);
  ui_confirm("Stop print?", t, "Stop", C_RED, stopConfirmed, (void*)(intptr_t)s);
}

void cmd_light(uint8_t s) {
  bool on = g_snap[s].light != 1;
  if (printer_brand(s) == BRAND_CREALITY) {
    sendCreality(s, "lightSw", on ? 1 : 0);
    ui_toast(on ? "Light on" : "Light off");
    return;
  }
  char j[240];
  snprintf(j, sizeof(j),
           "{\"system\":{\"sequence_id\":\"0\",\"command\":\"ledctrl\",\"led_node\":\"chamber_light\",\"led_mode\":\"%s\","
           "\"led_on_time\":500,\"led_off_time\":500,\"loop_times\":0,\"interval_time\":0}}",
           on ? "on" : "off");
  net_command(s, j);
  ui_toast(on ? "Light on" : "Light off");
}

void cmd_speed(uint8_t s, int level) {
  static const int PCT[4] = { 50, 100, 124, 166 };   // same steps as Bambu
  if (printer_brand(s) == BRAND_CREALITY) {
    sendCreality(s, "setFeedratePct", PCT[constrain(level, 1, 4) - 1]);
    ui_toast("Speed changed");
    return;
  }
  if (printer_brand(s) == BRAND_SNAPMAKER) {   // Klipper: M220 S<percent>
    char c[16];
    snprintf(c, sizeof(c), "speed %d", PCT[constrain(level, 1, 4) - 1]);
    moonraker_command(s, c);
    ui_toast("Speed changed");
    return;
  }
  char p[4];
  snprintf(p, sizeof(p), "%d", level);
  sendPrint(s, "print_speed", p);
  ui_toast("Speed changed");
}

// ---------------------------------------------------------------------
//  Build
// ---------------------------------------------------------------------
static void pauseCb(lv_event_t*) { if (detSlot >= 0) cmd_pause_resume(detSlot); }
static void stopCb(lv_event_t*) { if (detSlot >= 0) cmd_stop(detSlot); }
static void lightCb(lv_event_t*) { if (detSlot >= 0) cmd_light(detSlot); }
static void speedCb(lv_event_t* e) {
  if (detSlot >= 0) cmd_speed(detSlot, (int)(intptr_t)lv_event_get_user_data(e));
}

static lv_obj_t* flatButton(lv_obj_t* parent, int x, int y, int w, int h) {
  lv_obj_t* b = lv_button_create(parent);
  lv_obj_remove_style_all(b);
  lv_obj_set_pos(b, x, y);
  lv_obj_set_size(b, w, h);
  lv_obj_set_style_radius(b, S(8), 0);
  lv_obj_set_style_bg_color(b, C_PRESSED, 0);
  lv_obj_set_style_bg_opa(b, LV_OPA_TRANSP, 0);
  lv_obj_set_style_bg_opa(b, LV_OPA_COVER, LV_STATE_PRESSED);
  return b;
}

static lv_obj_t* valueBlock(lv_obj_t* parent, int y, const char* icon, const lv_image_dsc_t* img = nullptr) {
  lv_obj_t* i;
  if (img) { i = lv_image_create(parent); lv_image_set_src(i, img); }
  else i = ui_label(parent, I28, C_DIM, icon);
  lv_obj_align(i, LV_ALIGN_TOP_MID, 0, y);
  lv_obj_t* v = ui_label(parent, B20, C_TEXT, "");
  lv_obj_align(v, LV_ALIGN_TOP_MID, 0, y + S(32));
  return v;
}

void detail_open(uint8_t s) {
  detail_close();
  detSlot = s;
  detSquaresSig = 1;
  detImgSrc = (const void*)1;   // force the first image update
  det = ui_box(lv_screen_active(), CONTENT_X, CONTENT_Y, CONTENT_W, CONTENT_H);
  lv_obj_add_flag(det, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_set_style_bg_color(det, C_BG, 0);
  lv_obj_set_style_bg_opa(det, LV_OPA_COVER, 0);
  ui_set_title(g_snapCfg[s].name, true);

  // ---- left: image tile ----
  lv_obj_t* tile = ui_box(det, S(12), S(4), S(300), S(262));
  lv_obj_set_style_bg_color(tile, C_PANEL2, 0);
  lv_obj_set_style_bg_opa(tile, LV_OPA_COVER, 0);
  lv_obj_set_style_radius(tile, S(12), 0);
  dPh = ui_label(tile, I48, C_FAINT, ICO_PRINT);
  lv_obj_align(dPh, LV_ALIGN_TOP_MID, 0, S(90));
  dImg = lv_image_create(tile);
  lv_image_set_inner_align(dImg, LV_IMAGE_ALIGN_CENTER);
  lv_obj_set_size(dImg, THUMB_L, THUMB_L);
  lv_obj_align(dImg, LV_ALIGN_TOP_MID, 0, S(10));
  lv_obj_add_flag(dImg, LV_OBJ_FLAG_HIDDEN);
  lv_obj_t* strip = ui_box(tile, 0, S(228), S(300), S(34));
  lv_obj_set_style_bg_color(strip, C_STRIP, 0);
  lv_obj_set_style_bg_opa(strip, LV_OPA_COVER, 0);
  lv_obj_set_style_radius(strip, S(12), 0);
  lv_obj_t* sq = ui_box(tile, 0, S(228), S(300), S(12));
  lv_obj_set_style_bg_color(sq, C_STRIP, 0);
  lv_obj_set_style_bg_opa(sq, LV_OPA_COVER, 0);
  dJob = ui_label(tile, S14, C_TEXT, "");
  lv_obj_set_pos(dJob, S(12), S(236));
  lv_obj_set_width(dJob, S(276));
  lv_label_set_long_mode(dJob, LV_LABEL_LONG_DOT);
  lv_obj_t* back = ui_icon_button(tile, ICO_ARROW_BACK, I28, C_TEXT);
  lv_obj_set_pos(back, S(8), S(8));
  lv_obj_set_size(back, S(48), S(48));
  lv_obj_set_style_bg_color(back, C_STRIP, 0);
  lv_obj_set_style_bg_opa(back, LV_OPA_80, 0);
  lv_obj_set_style_radius(back, S(24), 0);
  lv_obj_add_event_cb(back, [](lv_event_t*) { detail_close(); }, LV_EVENT_CLICKED, nullptr);
  camBtn = ui_icon_button(tile, ICO_CAMERA, I28, C_TEXT);
  lv_obj_set_pos(camBtn, TILE_W - S(56), S(8));
  lv_obj_set_size(camBtn, S(48), S(48));
  lv_obj_set_style_bg_color(camBtn, C_STRIP, 0);
  lv_obj_set_style_bg_opa(camBtn, LV_OPA_80, 0);
  lv_obj_set_style_radius(camBtn, LV_RADIUS_CIRCLE, 0);
  lv_obj_add_event_cb(camBtn, camOpen, LV_EVENT_CLICKED, nullptr);

  // ---- left: progress + controls ----
  lv_obj_t* pp = ui_panel(det, S(12), S(276), S(300), S(148));
  dPct = ui_label(pp, B24, C_TEXT, "");
  lv_obj_set_pos(dPct, S(16), S(12));
  dLayer = ui_label(pp, S14, C_DIM, "");
  lv_obj_align(dLayer, LV_ALIGN_TOP_MID, 0, S(18));
  dRemain = ui_label(pp, S14, C_TEXT, "");
  lv_obj_align(dRemain, LV_ALIGN_TOP_RIGHT, -S(16), S(18));
  dBar = lv_bar_create(pp);
  lv_obj_set_pos(dBar, S(16), S(52));
  lv_obj_set_size(dBar, S(268), S(10));
  lv_bar_set_range(dBar, 0, 100);
  lv_obj_set_style_radius(dBar, S(5), 0);
  lv_obj_set_style_radius(dBar, S(5), LV_PART_INDICATOR);
  lv_obj_set_style_bg_opa(dBar, LV_OPA_COVER, 0);
  lv_obj_set_style_anim_duration(dBar, 0, 0);
  dFinish = ui_label(pp, F12, C_DIM, "");
  lv_obj_set_pos(dFinish, S(16), S(70));
  bPause = flatButton(pp, S(8), S(96), S(138), S(44));
  bPauseLbl = ui_label(bPause, S16, C_TEXT, ICO_PAUSE " Pause");
  lv_obj_center(bPauseLbl);
  lv_obj_add_event_cb(bPause, pauseCb, LV_EVENT_CLICKED, nullptr);
  lv_obj_t* div = ui_box(pp, S(150), S(106), S(1), S(24));
  lv_obj_set_style_bg_color(div, C_BORDER, 0);
  lv_obj_set_style_bg_opa(div, LV_OPA_COVER, 0);
  bStop = flatButton(pp, S(154), S(96), S(138), S(44));
  lv_obj_t* sIco = ui_label(bStop, I20, C_ORANGE, ICO_STOP);
  lv_obj_align(sIco, LV_ALIGN_CENTER, -S(26), 0);
  lv_obj_t* sl = ui_label(bStop, S16, C_TEXT, "Stop");
  lv_obj_align(sl, LV_ALIGN_CENTER, S(12), 0);
  lv_obj_add_event_cb(bStop, stopCb, LV_EVENT_CLICKED, nullptr);

  // ---- middle: light + values ----
  bLight = lv_button_create(det);
  lv_obj_remove_style_all(bLight);
  lv_obj_set_pos(bLight, S(324), S(4));
  lv_obj_set_size(bLight, S(100), S(70));
  lv_obj_set_style_radius(bLight, S(12), 0);
  lv_obj_set_style_bg_color(bLight, C_PANEL2, 0);
  lv_obj_set_style_bg_opa(bLight, LV_OPA_COVER, 0);
  lv_obj_set_style_bg_color(bLight, C_PRESSED, LV_STATE_PRESSED);
  bLightIco = ui_label(bLight, I32, C_TEXT, ICO_LIGHT_OFF);
  lv_obj_center(bLightIco);
  lv_obj_add_event_cb(bLight, lightCb, LV_EVENT_CLICKED, nullptr);

  lv_obj_t* vp = ui_panel(det, S(324), S(84), S(100), S(340));
  vNoz = valueBlock(vp, S(14), nullptr, icon_art(ART_NOZZLE, S(28), C_DIM));
  vBed = valueBlock(vp, S(92), nullptr, icon_art(ART_BED, S(28), C_DIM));
  vCham = valueBlock(vp, S(170), ICO_THERMO);
  // filament colors, 3 per row; tap -> Filament page of this printer
  vSqBox = ui_box(vp, S(6), S(236), S(88), S(96));
  lv_obj_add_flag(vSqBox, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_set_style_radius(vSqBox, S(8), 0);
  lv_obj_set_style_pad_all(vSqBox, S(6), 0);
  lv_obj_set_style_bg_color(vSqBox, C_PRESSED, 0);
  lv_obj_set_style_bg_opa(vSqBox, LV_OPA_COVER, LV_STATE_PRESSED);
  lv_obj_add_event_cb(vSqBox, [](lv_event_t*) { if (detSlot >= 0) ui_show_filament(detSlot); }, LV_EVENT_CLICKED, nullptr);
  vSquares = nullptr;

  // ---- right: model, speed, fans, messages ----
  lv_obj_t* rp = ui_panel(det, S(436), S(4), CONTENT_W - S(436) - S(12), S(420));
  vWifi = ui_label(rp, I28, C_TEXT, ICO_WIFI);   // printer WiFi: top right corner
  lv_obj_align(vWifi, LV_ALIGN_TOP_RIGHT, -S(16), S(16));
  int rw = CONTENT_W - S(436) - S(12);
  rBrand = ui_label(rp, S16, C_GREEN, "");
  lv_obj_set_pos(rBrand, S(18), S(16));
  rModel = ui_label(rp, B28, C_TEXT, "");
  lv_obj_set_pos(rModel, S(18), S(38));
  rState = ui_label(rp, S14, C_DIM, "");
  lv_obj_set_pos(rState, S(18), S(76));

  lv_obj_t* l = ui_label(rp, F12, C_DIM, "SPEED");
  lv_obj_set_pos(l, S(18), S(110));
  static const char* const sp[4] = { "Silent", "Standard", "Sport", "Ludicrous" };
  int bw = (rw - S(36) - S(8)) / 2;
  for (int i = 0; i < 4; i++) {
    lv_obj_t* b = lv_button_create(rp);
    lv_obj_remove_style_all(b);
    lv_obj_set_pos(b, S(18) + (i % 2) * (bw + S(8)), S(130) + (i / 2) * S(44));
    lv_obj_set_size(b, bw, S(38));
    lv_obj_set_style_radius(b, S(8), 0);
    lv_obj_set_style_bg_color(b, C_PANEL2, 0);
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(b, C_PRESSED, LV_STATE_PRESSED);
    lv_obj_t* t = ui_label(b, S14, C_TEXT, sp[i]);
    lv_obj_center(t);
    lv_obj_add_event_cb(b, speedCb, LV_EVENT_CLICKED, (void*)(intptr_t)(i + 1));
    spBtn[i] = b;
  }

  l = ui_label(rp, F12, C_DIM, "FANS");
  lv_obj_set_pos(l, S(18), S(228));
  static const char* const fans[3] = { "Part cooling", "Auxiliary", "Chamber" };
  for (int i = 0; i < 3; i++) {
    lv_obj_t* fi = ui_label(rp, I20, C_DIM, ICO_FAN);
    lv_obj_set_pos(fi, S(18), S(252) + i * S(30));
    lv_obj_t* fl = ui_label(rp, F14, C_TEXT, fans[i]);
    lv_obj_set_pos(fl, S(46), S(253) + i * S(30));
    fanV[i] = ui_label(rp, S14, C_TEXT, "");
    lv_obj_align(fanV[i], LV_ALIGN_TOP_RIGHT, -S(18), S(253) + i * S(30));
  }

  rMsg = ui_label(rp, F12, C_DIM, "");
  lv_obj_set_pos(rMsg, S(18), S(350));
  lv_obj_set_width(rMsg, rw - S(36));
  lv_label_set_long_mode(rMsg, LV_LABEL_LONG_WRAP);

  detail_update(s);
  detail_update_thumb(s);
}

void detail_close() {
  if (!det) return;
  camCleanup();
  lv_obj_delete(det);
  det = nullptr;
  detSlot = -1;
  ui_set_title("Printers", false);
}

// Image tile: model preview while a job is shown, a drawing of the printer when idle,
// otherwise a placeholder symbol.

void detail_update_thumb(uint8_t s) {
  if (!det || s != detSlot) return;
  JobState j = ui_job(s);
  const void* src = nullptr;
  if (j == ST_IDLE) src = printer_pic(g_art[s], g_snapCfg[s].model, S(200), printer_brand(s));
  else if (g_hasThumb[s] && j != ST_UNKNOWN) src = &g_thL[s];
  if (src != detImgSrc) {
    detImgSrc = src;
    lv_image_set_src(dImg, src);
  }
  if (src) {
    lv_obj_remove_flag(dImg, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(dPh, LV_OBJ_FLAG_HIDDEN);
  } else {
    lv_obj_add_flag(dImg, LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(dPh, LV_OBJ_FLAG_HIDDEN);
  }
}

static void setEnabled(lv_obj_t* b, bool on) {
  if (on) lv_obj_remove_state(b, LV_STATE_DISABLED);
  else lv_obj_add_state(b, LV_STATE_DISABLED);
  lv_obj_set_style_opa(b, on ? LV_OPA_COVER : LV_OPA_40, 0);
}

static void tempText(float cur, float tgt, char* b, size_t n) {
  if (isnan(cur)) { snprintf(b, n, "\xE2\x80\x94"); return; }
  if (!isnan(tgt) && tgt > 0) snprintf(b, n, "%d/%d\xC2\xB0", (int)lroundf(cur), (int)lroundf(tgt));
  else snprintf(b, n, "%d\xC2\xB0" "C", (int)lroundf(cur));
}

void detail_update(uint8_t s) {
  if (!det || s != detSlot) return;
  const PrinterState& st = g_snap[s];
  JobState j = ui_job(s);
  bool on = ui_online(s);
  bool job = jobActive(j);
  char b[160];

  ui_set_title(g_snapCfg[s].name, true);
  detail_update_thumb(s);
  if (on) lv_obj_remove_flag(camBtn, LV_OBJ_FLAG_HIDDEN);   // camera only when connected
  else lv_obj_add_flag(camBtn, LV_OBJ_FLAG_HIDDEN);
  ui_set_text(dJob, on && j != ST_IDLE && st.model[0] ? st.model : (on ? "Ready to print" : "Printer offline"));

  int pct = (j == ST_FINISH) ? 100 : ((job || j == ST_FAILED) ? st.percent : 0);
  snprintf(b, sizeof(b), "%d%%", pct);
  ui_set_text(dPct, on ? b : "\xE2\x80\x94");
  if (st.layer >= 0 && st.totalLayers > 0 && on && j != ST_IDLE) snprintf(b, sizeof(b), "%d/%d", st.layer, st.totalLayers);
  else b[0] = 0;
  ui_set_text(dLayer, b);
  if (job && st.remainingMin >= 0) { b[0] = '-'; ui_fmt_duration(st.remainingMin, b + 1, sizeof(b) - 1); }
  else b[0] = 0;
  ui_set_text(dRemain, b);
  lv_obj_align(dRemain, LV_ALIGN_TOP_RIGHT, -S(16), S(18));
  if (lv_bar_get_value(dBar) != pct) lv_bar_set_value(dBar, pct, LV_ANIM_OFF);
  lv_obj_set_style_bg_color(dBar, on ? C_TRACK : C_PANEL2, 0);
  lv_obj_set_style_bg_color(dBar, j == ST_PAUSE ? C_YELLOW : (j == ST_FAILED ? C_RED : C_RUN), LV_PART_INDICATOR);
  time_t now = time(nullptr);
  b[0] = 0;
  if (job && st.remainingMin >= 0 && now > 1700000000) {
    time_t fin = now + (time_t)st.remainingMin * 60;
    struct tm t;
    localtime_r(&fin, &t);
    strftime(b, sizeof(b), "Done at %H:%M", &t);
  } else if (j == ST_FINISH && st.finishedAt) {
    struct tm t;
    localtime_r(&st.finishedAt, &t);
    strftime(b, sizeof(b), "Finished at %H:%M", &t);
  }
  ui_set_text(dFinish, b);

  bool canPause = on && job;
  ui_set_text(bPauseLbl, j == ST_PAUSE ? ICO_PLAY " Resume" : ICO_PAUSE " Pause");
  setEnabled(bPause, canPause);
  setEnabled(bStop, canPause);
  bool prusa = printer_brand(s) == BRAND_PRUSA;   // PrusaLink has no light or speed command
  bool noLight = prusa || printer_brand(s) == BRAND_SNAPMAKER;   // Klipper: no standard light command
  setEnabled(bLight, on && !noLight);
  ui_set_text(bLightIco, st.light == 1 ? ICO_LIGHT : ICO_LIGHT_OFF);
  lv_obj_set_style_text_color(bLightIco, st.light == 1 ? C_GREEN : C_TEXT, 0);

  ui_set_text(vWifi, ui_wifi_icon(s));
  lv_obj_set_style_text_color(vWifi, ui_wifi_color(s), 0);
  tempText(on ? st.nozzle : NAN, st.nozzleTarget, b, sizeof(b));
  ui_set_text(vNoz, b);
  tempText(on ? st.bed : NAN, st.bedTarget, b, sizeof(b));
  ui_set_text(vBed, b);
  ui_fmt_temp(on && st.chamber > 0 ? st.chamber : NAN, b, sizeof(b));
  ui_set_text(vCham, b);

  // filament colors, rebuilt only when they change
  uint32_t sig = 2166136261u ^ (on ? 1 : 0);
  int aA = -1, aS = -1;
  ui_active_tray(st, aA, aS);
  sig = (sig ^ (aA * 31 + aS)) * 16777619u;
  for (uint8_t i = 0; i < st.trayCount; i++) sig = (sig ^ st.trays[i].color ^ (st.trays[i].present << 30)) * 16777619u;
  if (sig != detSquaresSig) {
    detSquaresSig = sig;
    lv_obj_clean(vSqBox);
    if (on && st.trayCount) {
      lv_obj_t* q = ui_color_squares(vSqBox, st, 12, S(22), S(14));
      lv_obj_set_width(q, S(76));   // 3 x 22 + 2 x 5: exactly 3 per row
      lv_obj_set_flex_flow(q, LV_FLEX_FLOW_ROW_WRAP);
      lv_obj_set_style_pad_row(q, S(6), 0);
      lv_obj_set_height(q, LV_SIZE_CONTENT);
    }
  }

  ui_set_text(rBrand, g_snapCfg[s].name);
  char modelTxt[48];
  brandModelText(printer_brand(s), g_snapCfg[s].model, modelTxt, sizeof(modelTxt));
  ui_set_text(rModel, modelTxt);
  ui_set_text(rState, ui_state_text(s));
  lv_obj_set_style_text_color(rState, ui_state_color(s), 0);
  for (int i = 0; i < 4; i++) {
    bool act = st.speedLevel == i + 1;
    lv_obj_set_style_bg_color(spBtn[i], act ? C_GREEN : C_PANEL2, 0);
    setEnabled(spBtn[i], on && job && !prusa);
  }
  int8_t fv[3] = { st.fanPart, st.fanAux, st.fanChamber };
  for (int i = 0; i < 3; i++) {
    if (on && fv[i] >= 0) snprintf(b, sizeof(b), "%d%%", fv[i]);
    else strcpy(b, "\xE2\x80\x94");
    ui_set_text(fanV[i], b);
    lv_obj_align(fanV[i], LV_ALIGN_TOP_RIGHT, -S(18), S(253) + i * S(30));
  }

  // printer messages (HMS codes) - plain text needs Bambu's online database
  b[0] = 0;
  if (on && st.hmsCount) {
    snprintf(b, sizeof(b), ICO_WARNING " %u message(s) on the printer:", st.hmsCount);
    for (uint8_t i = 0; i < st.hmsCount && i < 2; i++) {
      char h[40];
      uint32_t a = st.hms[i][0], c = st.hms[i][1];
      snprintf(h, sizeof(h), "\nHMS_%04X_%04X_%04X_%04X", (unsigned)(a >> 16), (unsigned)(a & 0xFFFF),
               (unsigned)(c >> 16), (unsigned)(c & 0xFFFF));
      strlcat(b, h, sizeof(b));
    }
  } else if (on && st.printError) {
    if (printer_brand(s) == BRAND_BAMBU) snprintf(b, sizeof(b), ICO_WARNING " Print error %08X", (unsigned)st.printError);
    else if (printer_brand(s) == BRAND_SNAPMAKER) snprintf(b, sizeof(b), ICO_WARNING " Klipper is not ready - see the printer screen");
    else snprintf(b, sizeof(b), ICO_WARNING " Error %lu on the printer - see its screen", (unsigned long)st.printError);
  }
  ui_set_text(rMsg, b);
  lv_obj_set_style_text_color(rMsg, b[0] ? C_YELLOW : C_DIM, 0);
}

// ---------------------------------------------------------------------
//  "more" menu of a card
// ---------------------------------------------------------------------
static lv_obj_t* menuBg = nullptr;
static uint8_t   menuSlot;

static void menuClose() {
  if (menuBg) lv_obj_delete_async(menuBg);
  menuBg = nullptr;
}
static void menuBgCb(lv_event_t*) { menuClose(); }
static void menuItemCb(lv_event_t* e) {
  int a = (int)(intptr_t)lv_event_get_user_data(e);
  uint8_t s = menuSlot;
  menuClose();
  switch (a) {
    case 0: detail_open(s); break;
    case 1: cmd_pause_resume(s); break;
    case 2: cmd_stop(s); break;
    case 3: cmd_light(s); break;
    case 4: setup_printer_form(s, nullptr); break;
  }
}

void printer_menu(uint8_t s, lv_obj_t* anchor) {
  menuClose();
  menuSlot = s;
  menuBg = ui_box(lv_layer_top(), 0, 0, SCREEN_W, SCREEN_H);
  lv_obj_add_flag(menuBg, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_add_event_cb(menuBg, menuBgCb, LV_EVENT_CLICKED, nullptr);
  lv_obj_t* m = ui_panel(menuBg, 0, 0, S(210), LV_SIZE_CONTENT);
  lv_obj_set_style_bg_color(m, C_PANEL2, 0);
  lv_obj_set_style_pad_ver(m, S(6), 0);
  lv_obj_set_flex_flow(m, LV_FLEX_FLOW_COLUMN);
  JobState j = ui_job(s);
  bool on = ui_online(s);
  bool canPause = on && jobActive(j);
  struct Item { const char* text; int action; bool enabled; lv_color_t col; };
  const Item items[] = {
    { ICO_INFO "  Details", 0, true, C_TEXT },
    { j == ST_PAUSE ? ICO_PLAY "  Resume" : ICO_PAUSE "  Pause", 1, canPause, C_TEXT },
    { ICO_STOP "  Stop print", 2, canPause, C_ORANGE },
    { g_snap[s].light == 1 ? ICO_LIGHT "  Light off" : ICO_LIGHT_OFF "  Light on", 3, on, C_TEXT },
    { ICO_EDIT "  Edit printer", 4, true, C_TEXT },
  };
  for (const Item& it : items) {
    lv_obj_t* b = lv_button_create(m);
    lv_obj_remove_style_all(b);
    lv_obj_set_size(b, lv_pct(100), S(44));
    lv_obj_set_style_pad_left(b, S(16), 0);
    lv_obj_set_style_bg_color(b, C_PRESSED, 0);
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, LV_STATE_PRESSED);
    lv_obj_t* l = ui_label(b, S14, it.enabled ? it.col : C_FAINT, it.text);
    lv_obj_align(l, LV_ALIGN_LEFT_MID, 0, 0);
    if (it.enabled) lv_obj_add_event_cb(b, menuItemCb, LV_EVENT_CLICKED, (void*)(intptr_t)it.action);
  }
  lv_obj_update_layout(m);
  lv_area_t a;
  lv_obj_get_coords(anchor, &a);
  int x = min((int)a.x2 - S(210), SCREEN_W - S(218));
  int y = a.y2 + S(4);
  if (y + lv_obj_get_height(m) > SCREEN_H - S(8)) y = a.y1 - lv_obj_get_height(m) - S(4);
  lv_obj_set_pos(m, max(S(8), x), max(S(8), y));
}
