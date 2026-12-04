// Main frame: top bar (dashboard name, tabs, WiFi, clock, settings), content area.
// Snapshot refresh, preview images, history storage, screensaver with printer overview.
#include "ui.h"
#include <WiFi.h>

PrinterState   g_snap[MAX_PRINTERS];
PrinterConfig  g_snapCfg[MAX_PRINTERS];
bool           g_snapUsed[MAX_PRINTERS];
bool           g_docShots = false;
lv_image_dsc_t g_thS[MAX_PRINTERS], g_thF[MAX_PRINTERS], g_thL[MAX_PRINTERS];
bool           g_hasThumb[MAX_PRINTERS];

static uint32_t  snapVer[MAX_PRINTERS];
static lv_obj_t *appLbl, *timeLbl, *wifiIco, *titleRight, *content;
static lv_obj_t *tabBtn[3], *tabLbl[3], *tabLine[3], *gearBtn;
static Tab       curTab = TAB_PRINTERS;
static uint32_t  lastFilamentRefresh = 0, lastTimeRefresh = 0;
static bool      filamentDirty = false;

// ---------------------------------------------------------------------
//  Helpers
// ---------------------------------------------------------------------
void ui_set_text(lv_obj_t* l, const char* t) {
  const char* cur = lv_label_get_text(l);
  if (cur && !strcmp(cur, t)) return;
  lv_label_set_text(l, t);
}

bool ui_online(uint8_t s) { return g_snap[s].conn == CONN_ONLINE && g_snap[s].hasData; }

// "Finished" / "Failed" stays until it is dismissed with the button on the card. The
// printer itself keeps reporting FINISH until the next print, so the dismissed job is
// remembered by a key made of job name, file and start time (saved, survives a restart).
static uint32_t jobKey(uint8_t s) {
  const PrinterState& st = g_snap[s];
  uint32_t h = 2166136261u;
  for (const char* p = st.subtask; *p; p++) h = (h ^ (uint8_t)*p) * 16777619u;
  for (const char* p = st.gcodeFile; *p; p++) h = (h ^ (uint8_t)*p) * 16777619u;
  h = (h ^ st.startTime) * 16777619u;
  return h ? h : 1;
}

bool ui_finished_visible(uint8_t s) { return g_ack[s] != jobKey(s); }

void ui_dismiss(uint8_t s) {
  g_ack[s] = jobKey(s);
  storage_save_ack(s);
  cards_update(s);
  detail_update(s);
}
JobState ui_job(uint8_t s) {
  if (!ui_online(s)) return ST_UNKNOWN;
  JobState j = g_snap[s].state;
  if ((j == ST_FINISH || j == ST_FAILED) && !ui_finished_visible(s)) return ST_IDLE;
  return j;
}

lv_color_t ui_state_color(uint8_t s) {
  switch (ui_job(s)) {
    case ST_RUNNING: return C_RUN;
    case ST_PREPARE: return C_RUN;
    case ST_PAUSE:   return C_YELLOW;
    case ST_FINISH:  return C_BLUE;
    case ST_FAILED:  return C_RED;
    case ST_IDLE:    return C_DIM;
    default:         return g_snap[s].conn == CONN_AUTH ? C_ORANGE : C_FAINT;
  }
}

const char* ui_state_text(uint8_t s) {
  if (ui_online(s)) {
    switch (ui_job(s)) {
      case ST_IDLE:    return "IDLE";
      case ST_PREPARE: return "PREPARING";
      case ST_RUNNING: return "RUNNING";
      case ST_PAUSE:   return "PAUSED";
      case ST_FINISH:  return "FINISHED";
      case ST_FAILED:  return "FAILED";
      default:         return "ONLINE";
    }
  }
  switch (g_snap[s].conn) {
    case CONN_AUTH:       return "WRONG CODE";
    case CONN_CONNECTING: return "CONNECTING";
    case CONN_ONLINE:     return "LOADING";
    default:              return "OFFLINE";
  }
}

// Printer WiFi: signal strength as bars, always in neutral white. Only "not connected"
// gets its own (crossed-out, grey) symbol - colors would look like an error.
const char* ui_wifi_icon(uint8_t s) {
  if (!ui_online(s)) return ICO_WIFI_OFF;
  int dbm = g_snap[s].wifiDbm;
  if (dbm == 0 || dbm > -60) return ICO_WIFI_BAR4;   // 0 = not reported yet
  if (dbm > -70) return ICO_WIFI_BAR3;
  if (dbm > -80) return ICO_WIFI_BAR2;
  return ICO_WIFI_BAR1;
}
lv_color_t ui_wifi_color(uint8_t s) { return ui_online(s) ? C_TEXT : C_FAINT; }

void ui_fmt_duration(int m, char* out, size_t n) {
  if (m < 0) snprintf(out, n, "\xE2\x80\x94");   // em dash
  else if (m >= 60) snprintf(out, n, "%dh %02dm", m / 60, m % 60);
  else snprintf(out, n, "%dm", m);
}

void ui_fmt_temp(float t, char* out, size_t n) {
  if (isnan(t)) snprintf(out, n, "\xE2\x80\x94");
  else snprintf(out, n, "%d\xC2\xB0" "C", (int)lroundf(t));
}

bool ui_active_tray(const PrinterState& s, int& ams, int& slot) {
  if (s.hasExtruderInfo) {
    int snow = s.extSnow[s.activeExtruder & 1];
    if (snow >= 0 && snow != 0xFFFF && (snow & 0xFF) != 0xFF) {
      ams = snow >> 8;
      slot = ams >= 254 ? 0 : (snow & 0xFF);
      return true;
    }
  }
  int tn = s.trayNow;
  if (tn >= 0 && tn < 16)    { ams = tn / 4; slot = tn % 4; return true; }
  if (tn >= 128 && tn < 136) { ams = tn; slot = 0; return true; }
  if (tn == 254)             { ams = 254; slot = 0; return true; }
  return false;
}

void ui_tray_text(const PrinterState& s, char* out, size_t n, uint32_t& color, bool& ok) {
  int ams = -1, slot = -1;
  ok = ui_active_tray(s, ams, slot);
  color = 0;
  if (!ok) { snprintf(out, n, "\xE2\x80\x94"); return; }
  for (uint8_t i = 0; i < s.trayCount; i++)
    if (s.trays[i].ams == ams && s.trays[i].slot == slot) color = s.trays[i].color;
  if (ams >= 254)      snprintf(out, n, "Ext");
  else if (ams >= 128) snprintf(out, n, "HT%d", ams - 127);
  else if (ams < 4)    snprintf(out, n, "%c%d", 'A' + ams, slot + 1);
  else                 snprintf(out, n, "%d", slot + 1);
}

// ---------------------------------------------------------------------
//  Frame
// ---------------------------------------------------------------------
lv_obj_t* ui_content() { return content; }
lv_obj_t* ui_title_right() { return titleRight; }
void ui_set_title(const char*, bool) {}

static void tabCb(lv_event_t* e) { ui_show_tab((Tab)(intptr_t)lv_event_get_user_data(e)); }
static void gearCb(lv_event_t*) { ui_show_tab(TAB_SETTINGS); }

// ---------------------------------------------------------------------
//  Battery in the top bar (Tab5): outline with a fill for the level, the percentage next
//  to it; a bolt and a green fill while charging, red at 15 % and below; a USB symbol
//  when the display runs without a battery.
// ---------------------------------------------------------------------
static lv_obj_t *batBox = nullptr, *batBody, *batFill, *batTip, *batBolt, *batPct, *batUsb;
#define BAT_W  S(24)   // outline
#define BAT_H  S(13)
#define BAT_B  S(2)    // outline width
#define BAT_IN (BAT_B + S(1))   // fill inset

static void buildBattery(lv_obj_t* parent) {
  batBox = ui_box(parent, 0, 0, S(88), TOP_H);
  batBolt = ui_label(batBox, I20, C_RUN, ICO_BOLT);
  lv_obj_align(batBolt, LV_ALIGN_LEFT_MID, 0, 0);
  batBody = ui_box(batBox, S(16), (TOP_H - BAT_H) / 2, BAT_W, BAT_H);
  lv_obj_set_style_border_width(batBody, BAT_B, 0);
  lv_obj_set_style_border_color(batBody, C_TEXT, 0);
  lv_obj_set_style_radius(batBody, S(3), 0);
  batFill = ui_box(batBody, BAT_IN - BAT_B, BAT_IN - BAT_B, 0, BAT_H - 2 * BAT_IN);
  lv_obj_set_style_radius(batFill, S(1), 0);
  lv_obj_set_style_bg_opa(batFill, LV_OPA_COVER, 0);
  batTip = ui_box(batBox, S(16) + BAT_W, (TOP_H - S(5)) / 2, S(2), S(5));
  lv_obj_set_style_bg_color(batTip, C_TEXT, 0);
  lv_obj_set_style_bg_opa(batTip, LV_OPA_COVER, 0);
  lv_obj_set_style_radius(batTip, S(1), 0);
  batPct = ui_label(batBox, S14, C_TEXT, "");
  lv_obj_align(batPct, LV_ALIGN_LEFT_MID, S(16) + BAT_W + S(6), 0);
  batUsb = ui_label(batBox, I24, C_TEXT, ICO_USB);
  lv_obj_align(batUsb, LV_ALIGN_RIGHT_MID, 0, 0);
}

static void batteryTick(bool now) {
  static uint32_t last = 0;
  if (!batBox || (!now && millis() - last < 2000)) return;
  last = millis();
  BoardPower p;
  if (!board_power(p)) return;
  auto show = [](lv_obj_t* o, bool on) {
    if (on) lv_obj_remove_flag(o, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
  };
  const bool bat = p.battery && p.percent >= 0;
  show(batUsb, !bat);
  show(batBody, bat);
  show(batTip, bat);
  show(batPct, bat);
  show(batBolt, bat && p.charging);
  if (!bat) return;
  const int inner = BAT_W - 2 * BAT_IN;
  lv_obj_set_width(batFill, max(p.percent > 0 ? S(2) : 0, inner * p.percent / 100));
  lv_color_t c = p.charging ? C_RUN : (p.percent <= 15 ? C_RED : C_TEXT);
  lv_obj_set_style_bg_color(batFill, c, 0);
  char b[8];
  snprintf(b, sizeof(b), "%d%%", p.percent);
  ui_set_text(batPct, b);
  lv_obj_set_style_text_color(batPct, p.percent <= 15 && !p.charging ? C_RED : C_TEXT, 0);
}

// ---------------------------------------------------------------------
//  Moon button in the top bar: tap = automatic screensaver on / off (dim moon = off; on
//  goes back to the last time chosen, 5 minutes at first), hold = screensaver now.
// ---------------------------------------------------------------------
static lv_obj_t* saverBtn = nullptr;

void ui_saver_button_update() {
  if (saverBtn) lv_obj_set_style_text_color(lv_obj_get_child(saverBtn, 0), g_set.saverMin ? C_TEXT : C_FAINT, 0);
}

static void saverToggle(lv_event_t*) {
  if (g_set.saverMin) {
    g_set.saverLast = g_set.saverMin;
    g_set.saverMin = 0;
  } else {
    g_set.saverMin = g_set.saverLast ? g_set.saverLast : 5;
  }
  storage_save_settings();
  ui_saver_button_update();
  settings_saver_sync();
  char b[48];
  if (g_set.saverMin) snprintf(b, sizeof(b), ICO_SAVER "  Auto screensaver: after %u min", (unsigned)g_set.saverMin);
  else snprintf(b, sizeof(b), ICO_SAVER "  Auto screensaver: off");
  ui_toast(b);
}

static void buildTop(lv_obj_t* scr) {
  lv_obj_t* t = ui_box(scr, 0, 0, SCREEN_W, TOP_H);
  lv_obj_set_style_bg_color(t, C_SIDEBAR, 0);
  lv_obj_set_style_bg_opa(t, LV_OPA_COVER, 0);

  appLbl = ui_label(t, B18, C_TEXT, g_set.appName);
  lv_obj_set_width(appLbl, S(236));
  ui_label_one_line(appLbl);
  lv_obj_align(appLbl, LV_ALIGN_LEFT_MID, S(18), 0);

  static const char* const names[3] = { "Printers", "Filament", "History" };
  for (int i = 0; i < 3; i++) {
    lv_obj_t* b = lv_button_create(t);
    lv_obj_remove_style_all(b);
    lv_obj_set_size(b, S(100), TOP_H);
    lv_obj_set_pos(b, S(266) + i * S(102), 0);
    lv_obj_set_style_bg_color(b, C_PRESSED, 0);
    lv_obj_set_style_bg_opa(b, LV_OPA_TRANSP, 0);
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, LV_STATE_PRESSED);
    lv_obj_add_event_cb(b, tabCb, LV_EVENT_CLICKED, (void*)(intptr_t)i);
    tabLbl[i] = ui_label(b, S16, C_DIM, names[i]);
    lv_obj_center(tabLbl[i]);
    tabLine[i] = ui_box(b, S(20), TOP_H - S(4), S(60), S(4));
    lv_obj_set_style_radius(tabLine[i], S(2), 0);
    lv_obj_set_style_bg_color(tabLine[i], C_GREEN, 0);
    lv_obj_set_style_bg_opa(tabLine[i], LV_OPA_COVER, 0);
    tabBtn[i] = b;
  }

  // tap: automatic screensaver on / off; hold: screensaver now (stays until the screen is touched)
  saverBtn = ui_icon_button(t, ICO_SAVER, I24, C_TEXT);
  lv_obj_align(saverBtn, LV_ALIGN_RIGHT_MID, -S(176), 0);
  lv_obj_add_event_cb(saverBtn, saverToggle, LV_EVENT_SHORT_CLICKED, nullptr);
  lv_obj_add_event_cb(saverBtn, [](lv_event_t*) { saver_preview(); }, LV_EVENT_LONG_PRESSED, nullptr);
  ui_saver_button_update();

  wifiIco = ui_label(t, I24, C_TEXT, ICO_WIFI);
  lv_obj_align(wifiIco, LV_ALIGN_RIGHT_MID, -S(136), 0);
  timeLbl = ui_label(t, B20, C_TEXT, "--:--");
  lv_obj_align(timeLbl, LV_ALIGN_RIGHT_MID, -S(62), 0);
  gearBtn = ui_icon_button(t, ICO_SETTINGS, I28, C_TEXT);
  lv_obj_align(gearBtn, LV_ALIGN_RIGHT_MID, -S(10), 0);
  lv_obj_add_event_cb(gearBtn, gearCb, LV_EVENT_CLICKED, nullptr);

  titleRight = ui_box(t, 0, 0, S(1), S(1));   // page buttons now live in the pages themselves
  lv_obj_add_flag(titleRight, LV_OBJ_FLAG_HIDDEN);

  BoardPower pw;
  if (board_power(pw)) {   // boards with a battery: moon - battery - WiFi - clock - gear, right to left
    buildBattery(t);
    lv_obj_set_width(timeLbl, S(64));   // fixed: nothing moves when the minutes change
    lv_obj_set_style_text_align(timeLbl, LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_update_layout(t);
    lv_obj_t* order[5] = { gearBtn, timeLbl, wifiIco, batBox, saverBtn };
    int x = S(10);
    for (int i = 0; i < 5; i++) {
      lv_obj_align(order[i], LV_ALIGN_RIGHT_MID, -x, 0);
      x += lv_obj_get_width(order[i]) + S(8);
    }
    batteryTick(true);
  }
}

void ui_show_tab(Tab t) {
  curTab = t;
  detail_close();
  for (int i = 0; i < 3; i++) {
    bool on = i == (int)t;
    lv_obj_set_style_text_color(tabLbl[i], on ? C_TEXT : C_DIM, 0);
    if (on) lv_obj_remove_flag(tabLine[i], LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(tabLine[i], LV_OBJ_FLAG_HIDDEN);
  }
  lv_obj_set_style_text_color(lv_obj_get_child(gearBtn, 0), t == TAB_SETTINGS ? C_GREEN : C_TEXT, 0);
  lv_obj_clean(titleRight);
  lv_obj_clean(content);
  lv_obj_scroll_to_y(content, 0, LV_ANIM_OFF);
  switch (t) {
    case TAB_PRINTERS: cards_build(content); break;
    case TAB_FILAMENT: page_filament_build(content); lastFilamentRefresh = millis(); filamentDirty = false; break;
    case TAB_HISTORY:  page_history_build(content); break;
    case TAB_SETTINGS: page_settings_build(content); break;
  }
}

void ui_rebuild_printers() {
  LOCK();
  for (uint8_t i = 0; i < MAX_PRINTERS; i++) {
    g_snapUsed[i] = g_slots[i].used;
    g_snapCfg[i] = g_slots[i].cfg;
    g_snap[i] = g_state[i];
    snapVer[i] = g_state[i].version;
  }
  UNLOCK();
  // test mode is clearly marked in the top bar
  bool mark = g_demo && !g_docShots;
  ui_set_text(appLbl, mark ? ICO_INFO " TEST MODE" : g_docShots ? "Open Deck" : g_set.appName);
  lv_obj_set_style_text_color(appLbl, mark ? C_ORANGE : C_TEXT, 0);
  ui_show_tab(curTab);
}

// ---------------------------------------------------------------------
//  Preview images
// ---------------------------------------------------------------------
static void setThumb(lv_image_dsc_t& d, uint8_t* px, int size) {
  if (d.data) free((void*)d.data);
  memset(&d, 0, sizeof(d));
  if (!px) return;
  d.header.magic = LV_IMAGE_HEADER_MAGIC;
  d.header.cf = LV_COLOR_FORMAT_ARGB8888;
  d.header.w = TW(size);   // narrower: the panel pixels are not square
  d.header.h = size;
  d.header.stride = TW(size) * 4;
  d.data_size = TW(size) * size * 4;
  d.data = px;
}

// ---------------------------------------------------------------------
//  Screensaver (saver.cpp): only when no printer is preparing / printing / paused
// ---------------------------------------------------------------------
static void saverTick() {
  bool anyJob = false;
  for (uint8_t i = 0; i < MAX_PRINTERS; i++)
    if (g_snapUsed[i] && jobActive(ui_job(i))) anyJob = true;
  if (saver_active()) {
    if (anyJob && !saver_is_preview()) saver_hide();
    else saver_update();
    return;
  }
  if (!g_set.saverMin || anyJob || !g_set.ssid[0]) return;
  if (lv_obj_get_child_count(lv_layer_top()) > 0) return;   // a setup sheet or dialog is open
  if (lv_display_get_inactive_time(nullptr) > (uint32_t)g_set.saverMin * 60000UL) saver_show();
}

// ---------------------------------------------------------------------
//  Brightness and night mode. The backlight of the 7" board is only on / off, so
//  "darker" is a black layer with some transparency over everything (it does not
//  catch touches); on the Tab5 the backlight itself is dimmed. Night mode "screen off"
//  switches the backlight off; a touch turns it on again for 30 seconds.
// ---------------------------------------------------------------------
static lv_obj_t* dimLayer = nullptr;

bool ui_night_now() {
  if (!g_set.nightMode) return false;
  time_t now = time(nullptr);
  if (now < 1700000000) return false;
  struct tm t;
  localtime_r(&now, &t);
  uint8_t f = g_set.nightFrom % 24, to = g_set.nightTo % 24;
  if (f == to) return false;
  return f < to ? (t.tm_hour >= f && t.tm_hour < to) : (t.tm_hour >= f || t.tm_hour < to);
}

static void brightnessTick() {
  bool night = ui_night_now();
  int bright = constrain((int)g_set.bright, 40, 100);
  if (night && g_set.nightMode == 1) bright = min(bright, 35);   // night: darker
#if BOARD_HAS_DIMMING   // Tab5: the backlight itself is dimmed (PWM), no layer needed
  board_brightness((uint8_t)bright);
#else
  lv_opa_t opa = (lv_opa_t)((100 - bright) * 255 / 100);
  if (lv_obj_get_style_bg_opa(dimLayer, 0) != opa) lv_obj_set_style_bg_opa(dimLayer, opa, 0);
#endif
  // night: screen off unless touched in the last 30 s
  bool want = !(night && g_set.nightMode == 2 && lv_display_get_inactive_time(nullptr) > 30000);
  if (want != board_backlight_on()) {
    board_backlight(want);
    Serial.printf("[night] screen %s\n", want ? "on" : "off");
  }
}
// ---------------------------------------------------------------------
void ui_init() {
  lv_obj_t* scr = lv_screen_active();
  lv_obj_set_style_bg_color(scr, C_BG, 0);
  lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
  lv_obj_remove_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_set_style_text_font(scr, F14, 0);
  lv_obj_set_style_text_color(scr, C_TEXT, 0);
  lv_obj_set_style_bg_opa(lv_layer_top(), LV_OPA_TRANSP, 0);

  buildTop(scr);
  content = lv_obj_create(scr);
  lv_obj_remove_style_all(content);
  lv_obj_set_pos(content, CONTENT_X, CONTENT_Y);
  lv_obj_set_size(content, CONTENT_W, CONTENT_H);
  lv_obj_set_scroll_dir(content, LV_DIR_VER);
  lv_obj_set_scrollbar_mode(content, LV_SCROLLBAR_MODE_OFF);
  lv_obj_set_style_pad_bottom(content, S(12), 0);
  saver_build();
  // brightness layer: on top of everything, transparent for touches
  dimLayer = ui_box(lv_layer_sys(), 0, 0, SCREEN_W, SCREEN_H);
  lv_obj_set_style_bg_color(dimLayer, lv_color_black(), 0);
  lv_obj_set_style_bg_opa(dimLayer, LV_OPA_TRANSP, 0);
  lv_obj_remove_flag(dimLayer, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_add_flag(dimLayer, LV_OBJ_FLAG_IGNORE_LAYOUT);
  ui_rebuild_printers();

  if (!g_set.ssid[0]) setup_wifi_open(true);
  else backup_check_missing();
}

void ui_tick() {
  // ---- copy changed printer states ----
  bool changed[MAX_PRINTERS] = {};
  bool listChanged = false;
  LOCK();
  for (uint8_t i = 0; i < MAX_PRINTERS; i++) {
    if (g_snapUsed[i] != g_slots[i].used) listChanged = true;
    if (g_state[i].version != snapVer[i] || memcmp(&g_snapCfg[i], &g_slots[i].cfg, sizeof(PrinterConfig))) {
      g_snap[i] = g_state[i];
      g_snapCfg[i] = g_slots[i].cfg;
      snapVer[i] = g_state[i].version;
      changed[i] = true;
    }
  }
  UNLOCK();
  if (listChanged) { ui_rebuild_printers(); return; }
  // safety net: a printer must never drop out of the display order
  bool orderBad;
  LOCK();
  orderBad = storage_check_order();
  UNLOCK();
  if (orderBad) { storage_save_order(); ui_rebuild_printers(); return; }

  // time-based changes (finish time, "Finished" -> "Idle") once every 30 s
  if (millis() - lastTimeRefresh > 30000) {
    lastTimeRefresh = millis();
    for (uint8_t i = 0; i < MAX_PRINTERS; i++) changed[i] = changed[i] || g_snapUsed[i];
  }

  for (uint8_t i = 0; i < MAX_PRINTERS; i++) {
    uint8_t *s, *m, *l;
    if (thumb_take(i, s, m, l)) {
      setThumb(g_thS[i], s, THUMB_S);
      setThumb(g_thF[i], m, THUMB_F);
      setThumb(g_thL[i], l, THUMB_L);
      g_hasThumb[i] = s != nullptr;
      if (curTab == TAB_PRINTERS) cards_update_thumb(i);
      detail_update_thumb(i);
    }
    if (!changed[i] || !g_snapUsed[i]) continue;
    filamentDirty = true;
    if (curTab == TAB_PRINTERS) cards_update(i);
    detail_update(i);
  }
  if (curTab == TAB_FILAMENT && filamentDirty && millis() - lastFilamentRefresh > 5000) {
    lastFilamentRefresh = millis();
    filamentDirty = false;
    page_filament_update();
  }

  // ---- history ----
  HistoryEvent ev;
  while (history_pop(ev)) {
    history_store(ev);
    board_resync();
    if (curTab == TAB_HISTORY) ui_show_tab(TAB_HISTORY);
  }

  // ---- printer IP changed (found under a new address) ----
  if (g_ipChanged) {
    g_ipChanged = false;
    for (uint8_t i = 0; i < MAX_PRINTERS; i++)
      if (g_snapUsed[i]) storage_save_printer(i);
  }

  // ---- clock ----
  static int lastMin = -1;
  time_t now = time(nullptr);
  if (now > 1700000000) {
    struct tm t;
    localtime_r(&now, &t);
    if (t.tm_min != lastMin) {
      lastMin = t.tm_min;
      char b[40];
      strftime(b, sizeof(b), "%H:%M", &t);
      ui_set_text(timeLbl, b);
    }
  }

  // ---- WiFi icon ----
  static int wifiShown = -1;
  int w = (WiFi.status() == WL_CONNECTED || g_docShots) ? 1 : 0;
  if (w != wifiShown) {
    wifiShown = w;
    lv_label_set_text(wifiIco, w ? ICO_WIFI : ICO_WIFI_OFF);
    lv_obj_set_style_text_color(wifiIco, w ? C_TEXT : C_RED, 0);
  }

  setup_tick();
#if BOARD_TAB5
  extern bool g_powerTest;
  if (g_powerTest) return;   // power measurement sets brightness and screensaver itself
#endif
  saverTick();
  brightnessTick();
  batteryTick(false);
  backup_tick();
}
