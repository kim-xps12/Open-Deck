// Printer cards, 4 per row (scroll for more). Each active state gets a colored card edge;
// the ring, the state symbols and the state word use the same color.
//   printing / preparing : ring with percent + model image; time left below the ring
//   paused               : ring + pause symbol, "Resume" button below
//   failed               : full red ring + warning, "Dismiss" button below
//   finished             : model image + check mark + finish time, "Dismiss" button
//   wrong access code    : lock symbol, "Edit printer" button
//   idle / offline       : drawing of the printer / WiFi symbol, temperatures
// Finished / failed stay until dismissed; the printer then counts as idle.
// Drag: press and hold the 6 dots at the top of a card. New printers: Settings.
#include "ui.h"
#include "printer_art.h"

#define GRID_X   S(12)
#define GRID_Y   S(8)
#define GAP      S(10)
#define CARD_W   ((CONTENT_W - 2 * GRID_X - 3 * GAP) / 4)
#define CARD_H   S(404)
#define RING     S(160)
#define RING_Y   S(92)
#define RCX      (CARD_W / 2)                 // ring center
#define BELOW_Y  (RING_Y + RING + S(10))         // area below the ring
#define TEMPS_Y  (CARD_H - S(72))

struct Card {
  lv_obj_t *card = nullptr, *name, *state, *wifi, *more, *handle;
  lv_obj_t *ring, *ringBox, *img, *art, *pct, *sym, *symTxt, *symSub;
  lv_obj_t *remV, *remL, *eta;
  lv_obj_t *act, *actLbl;
  lv_obj_t *finImg, *finBadge, *finTitle, *finTime;
  lv_obj_t *temps, *noz, *bed, *amsDot, *amsV;
  int8_t   pos = -1;
};

static Card      cards[MAX_PRINTERS];
static lv_obj_t* grid = nullptr;
static int8_t    dragSlot = -1;
static lv_point_t grabOff;

// ---------------------------------------------------------------------
//  Progress ring as an image. The panel pixels are 7 % wider than high, so a circle has
//  to be drawn as an ellipse (TW(RING) x RING) to look round. LVGL can only draw circular
//  arcs; squeezing them with a transform was slow (every frame), so the ring is computed
//  here only when the percentage or color changes, with smooth edges and round ends.
// ---------------------------------------------------------------------
#define RING_W S(8)
static uint8_t*       ringBuf[MAX_PRINTERS];
static lv_image_dsc_t ringDsc[MAX_PRINTERS];
static int16_t        ringPct[MAX_PRINTERS];
static uint32_t       ringCol[MAX_PRINTERS];

static void renderRing(uint8_t s, int pct, lv_color_t col) {
  const int W = TW(RING), H = RING;
  if (!ringBuf[s]) {
    ringBuf[s] = (uint8_t*)heap_caps_calloc(W * H, 4, MALLOC_CAP_SPIRAM);
    if (!ringBuf[s]) return;
    ringDsc[s].header.magic = LV_IMAGE_HEADER_MAGIC;
    ringDsc[s].header.cf = LV_COLOR_FORMAT_ARGB8888;
    ringDsc[s].header.w = W;
    ringDsc[s].header.h = H;
    ringDsc[s].header.stride = W * 4;
    ringDsc[s].data_size = W * H * 4;
    ringDsc[s].data = ringBuf[s];
  }
  ringPct[s] = pct;
  ringCol[s] = lv_color_to_u32(col);
  const float cx = (W - 1) * 0.5f, cy = (H - 1) * 0.5f;
  const float half = RING_W * 0.5f, rm = H * 0.5f - half - 0.5f;
  const float sweep = constrain(pct, 0, 100) / 100.0f * 6.2831853f;
  // round ends of the indicator (start at the top, end at the sweep angle)
  const float c0u = 0, c0v = -rm, c1u = rm * sinf(sweep), c1v = -rm * cosf(sweep);
  const lv_color_t trk = C_PANEL2;
  uint8_t* p = ringBuf[s];
  for (int y = 0; y < H; y++) {
    for (int x = 0; x < W; x++, p += 4) {
      float u = (x - cx) / PIX_ASPECT, v = y - cy;
      float r = sqrtf(u * u + v * v);
      float cov = half + 0.5f - fabsf(r - rm);
      if (cov <= 0) { p[3] = 0; continue; }
      if (cov > 1) cov = 1;
      float ind = 0;
      if (pct > 0) {
        float a = atan2f(u, -v);
        if (a < 0) a += 6.2831853f;
        if (a <= sweep || pct >= 100) ind = 1;
        else {
          float d0 = sqrtf((u - c0u) * (u - c0u) + (v - c0v) * (v - c0v));
          float d1 = sqrtf((u - c1u) * (u - c1u) + (v - c1v) * (v - c1v));
          float cap = half + 0.5f - min(d0, d1);
          if (cap > 0) ind = cap > 1 ? 1 : cap;
        }
      }
      lv_color_t m = lv_color_mix(col, trk, (uint8_t)(ind * 255));
      p[0] = m.blue;
      p[1] = m.green;
      p[2] = m.red;
      p[3] = (uint8_t)(cov * 255);
    }
  }
}

// Rows with fewer than 4 printers are centered (also the last row).
static int slotX(int pos) {
  int row = pos / 4;
  int inRow = min(4, (int)g_orderCount - row * 4);
  if (inRow < 1) inRow = 1;
  int rowW = inRow * CARD_W + (inRow - 1) * GAP;
  return (CONTENT_W - rowW) / 2 + (pos % 4) * (CARD_W + GAP);
}
static int slotY(int pos) { return GRID_Y + (pos / 4) * (CARD_H + GAP); }

static void animTo(lv_obj_t* o, int x, int y) {
  lv_anim_delete(o, nullptr);
  lv_anim_t a;
  lv_anim_init(&a);
  lv_anim_set_var(&a, o);
  lv_anim_set_duration(&a, 160);
  lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
  lv_anim_set_exec_cb(&a, (lv_anim_exec_xcb_t)lv_obj_set_x);
  lv_anim_set_values(&a, lv_obj_get_x(o), x);
  lv_anim_start(&a);
  lv_anim_set_exec_cb(&a, (lv_anim_exec_xcb_t)lv_obj_set_y);
  lv_anim_set_values(&a, lv_obj_get_y(o), y);
  lv_anim_start(&a);
}

static void layoutAll(bool animate, int8_t skipSlot) {
  for (uint8_t p = 0; p < g_orderCount; p++) {
    uint8_t s = g_order[p];
    Card& c = cards[s];
    if (!c.card) continue;
    c.pos = p;
    if (s == skipSlot) continue;
    if (animate) animTo(c.card, slotX(p), slotY(p));
    else lv_obj_set_pos(c.card, slotX(p), slotY(p));
  }
}

// ---------------------------------------------------------------------
//  Events
// ---------------------------------------------------------------------
static void cardClick(lv_event_t* e) {
  if (dragSlot >= 0) return;
  detail_open((uint8_t)(intptr_t)lv_event_get_user_data(e));
}
static void amsClick(lv_event_t* e) { ui_show_filament((uint8_t)(intptr_t)lv_event_get_user_data(e)); }
static void moreClick(lv_event_t* e) {
  printer_menu((uint8_t)(intptr_t)lv_event_get_user_data(e), (lv_obj_t*)lv_event_get_target(e));
}
// button below the ring: Resume / Dismiss / Edit printer, depending on the state
static void actClick(lv_event_t* e) {
  uint8_t s = (uint8_t)(intptr_t)lv_event_get_user_data(e);
  JobState j = ui_job(s);
  if (j == ST_PAUSE) cmd_pause_resume(s);
  else if (j == ST_FINISH || j == ST_FAILED) ui_dismiss(s);
  else if (g_snap[s].conn == CONN_AUTH) setup_printer_form(s, nullptr);
}

static void handleEvent(lv_event_t* e) {
  lv_event_code_t code = lv_event_get_code(e);
  uint8_t s = (uint8_t)(intptr_t)lv_event_get_user_data(e);
  Card& c = cards[s];
  lv_indev_t* indev = lv_indev_active();
  if (!indev) return;
  lv_point_t p;
  lv_indev_get_point(indev, &p);
  lv_area_t ga;
  lv_obj_get_coords(grid, &ga);
  int sy = lv_obj_get_scroll_y(grid);

  if (code == LV_EVENT_LONG_PRESSED) {
    dragSlot = s;
    grabOff.x = p.x - ga.x1 - lv_obj_get_x(c.card);
    grabOff.y = p.y - ga.y1 + sy - lv_obj_get_y(c.card);
    lv_obj_move_foreground(c.card);
    lv_obj_set_style_border_color(c.card, C_TEXT, 0);
    lv_obj_set_style_border_width(c.card, S(2), 0);
    lv_obj_remove_flag(grid, LV_OBJ_FLAG_SCROLLABLE);
  } else if (code == LV_EVENT_PRESSING && dragSlot == s) {
    int x = p.x - ga.x1 - grabOff.x;
    int y = p.y - ga.y1 + sy - grabOff.y;
    lv_obj_set_pos(c.card, x, y);
    // nearest grid position to the card center (rows can be centered, so compare centers)
    int cx = x + CARD_W / 2, cy = y + CARD_H / 2;
    int target = 0;
    long best = LONG_MAX;
    for (int p = 0; p < g_orderCount; p++) {
      long dx = cx - (slotX(p) + CARD_W / 2), dy = cy - (slotY(p) + CARD_H / 2);
      long d = dx * dx + dy * dy;
      if (d < best) { best = d; target = p; }
    }
    if (target != c.pos && target >= 0) {
      uint8_t tmp[MAX_PRINTERS];
      uint8_t n = 0;
      for (uint8_t i = 0; i < g_orderCount; i++)
        if (g_order[i] != s) tmp[n++] = g_order[i];
      LOCK();
      uint8_t k = 0;
      for (uint8_t i = 0; i < g_orderCount; i++) g_order[i] = (i == target) ? s : tmp[k++];
      UNLOCK();
      layoutAll(true, s);
    }
  } else if ((code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) && dragSlot == s) {
    dragSlot = -1;
    lv_obj_add_flag(grid, LV_OBJ_FLAG_SCROLLABLE);
    layoutAll(true, -1);
    storage_save_order();
    cards_update(s);   // restore the state edge
  }
}

// ---------------------------------------------------------------------
//  Build
// ---------------------------------------------------------------------
static lv_obj_t* centered(lv_obj_t* parent, const lv_font_t* f, lv_color_t col, const char* t, int dy) {
  lv_obj_t* l = ui_label(parent, f, col, t);
  lv_obj_align(l, LV_ALIGN_TOP_MID, 0, dy);
  return l;
}

static lv_obj_t* tempCell(lv_obj_t* parent, int x, int w, ArtIcon icon, const char* cap) {
  lv_obj_t* i = lv_image_create(parent);   // drawn icon (nozzle / bed)
  lv_image_set_src(i, icon_art(icon, S(22), C_DIM));
  lv_obj_align(i, LV_ALIGN_TOP_MID, x + w / 2 - CARD_W / 2, S(5));
  lv_obj_t* v = ui_label(parent, S14, C_TEXT, "");
  lv_obj_align(v, LV_ALIGN_TOP_MID, x + w / 2 - CARD_W / 2, S(30));
  lv_obj_t* c = ui_label(parent, F11, C_DIM, cap);
  lv_obj_align(c, LV_ALIGN_TOP_MID, x + w / 2 - CARD_W / 2, S(49));
  return v;
}

static void buildCard(uint8_t s, int pos) {
  Card& c = cards[s];
  c = Card();
  c.pos = pos;
  void* u = (void*)(intptr_t)s;
  lv_obj_t* k = ui_panel(grid, slotX(pos), slotY(pos), CARD_W, CARD_H);
  lv_obj_set_style_radius(k, g_theme.radius, 0);
  c.card = k;
  lv_obj_add_flag(k, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_add_event_cb(k, cardClick, LV_EVENT_CLICKED, u);

  // drag handle top middle
  c.handle = ui_drag_dots(k, C_FAINT);
  lv_obj_set_pos(c.handle, CARD_W / 2 - S(13), S(6));
  lv_obj_add_flag(c.handle, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_set_ext_click_area(c.handle, S(16));
  lv_obj_remove_flag(c.handle, LV_OBJ_FLAG_SCROLL_CHAIN);
  lv_obj_remove_flag(c.handle, LV_OBJ_FLAG_EVENT_BUBBLE);
  lv_obj_add_event_cb(c.handle, handleEvent, LV_EVENT_ALL, u);

  c.name = ui_label(k, B20, C_TEXT, "");
  lv_obj_set_pos(c.name, S(16), S(30));
  lv_obj_set_width(c.name, CARD_W - S(84));
  lv_label_set_long_mode(c.name, LV_LABEL_LONG_DOT);
  c.state = ui_label(k, S14, C_DIM, "");
  lv_obj_set_pos(c.state, S(16), S(58));
  lv_obj_set_width(c.state, CARD_W - S(32));
  lv_label_set_long_mode(c.state, LV_LABEL_LONG_DOT);
  c.wifi = ui_label(k, I20, C_TEXT, ICO_WIFI);
  lv_obj_set_pos(c.wifi, CARD_W - S(64), S(32));
  c.more = ui_icon_button(k, ICO_MORE_VERT, I24, C_TEXT);
  lv_obj_set_pos(c.more, CARD_W - S(42), S(22));
  lv_obj_set_size(c.more, S(36), S(40));
  lv_obj_add_event_cb(c.more, moreClick, LV_EVENT_CLICKED, u);

  // ring: drawn by renderRing() as an image (elliptical so it looks round on the panel)
  c.ring = lv_image_create(k);
  lv_obj_set_size(c.ring, TW(RING), RING);
  lv_obj_set_pos(c.ring, RCX - TW(RING) / 2, RING_Y);
  lv_obj_remove_flag(c.ring, LV_OBJ_FLAG_CLICKABLE);
  ringPct[s] = -1;
  c.ringBox = ui_box(k, RCX - RING / 2, RING_Y, RING, RING);   // contents of the ring
  lv_obj_remove_flag(c.ringBox, LV_OBJ_FLAG_CLICKABLE);
  c.pct = centered(c.ringBox, B24, C_TEXT, "", S(16));
  c.img = lv_image_create(c.ringBox);
  lv_image_set_inner_align(c.img, LV_IMAGE_ALIGN_CENTER);
  lv_obj_set_size(c.img, THUMB_S, THUMB_S);
  lv_obj_align(c.img, LV_ALIGN_TOP_MID, 0, S(50));
  lv_obj_remove_flag(c.img, LV_OBJ_FLAG_CLICKABLE);
  c.art = lv_image_create(c.ringBox);   // printer drawing when idle
  lv_image_set_inner_align(c.art, LV_IMAGE_ALIGN_CENTER);
  lv_obj_set_size(c.art, THUMB_S, THUMB_S);
  lv_obj_align(c.art, LV_ALIGN_TOP_MID, 0, S(18));
  lv_obj_remove_flag(c.art, LV_OBJ_FLAG_CLICKABLE);
  c.sym = centered(c.ringBox, I48, C_DIM, "", S(34));
  c.symTxt = centered(c.ringBox, S16, C_DIM, "", S(88));
  c.symSub = centered(c.ringBox, F12, C_DIM, "", S(110));

  // below the ring: time left (printing) or an action button
  c.remV = centered(k, B20, C_TEXT, "", BELOW_Y + S(4));
  c.remL = centered(k, F11, C_DIM, "REMAINING", BELOW_Y + S(30));
  c.eta = centered(k, F12, C_DIM, "", BELOW_Y + S(46));
  c.act = lv_button_create(k);
  lv_obj_remove_style_all(c.act);
  lv_obj_set_size(c.act, CARD_W - S(40), S(42));
  lv_obj_align(c.act, LV_ALIGN_TOP_MID, 0, BELOW_Y + S(8));
  lv_obj_set_style_radius(c.act, S(10), 0);
  lv_obj_set_style_bg_color(c.act, C_PANEL2, 0);
  lv_obj_set_style_bg_opa(c.act, LV_OPA_COVER, 0);
  lv_obj_set_style_bg_color(c.act, C_PRESSED, LV_STATE_PRESSED);
  lv_obj_remove_flag(c.act, LV_OBJ_FLAG_EVENT_BUBBLE);
  lv_obj_add_event_cb(c.act, actClick, LV_EVENT_CLICKED, u);
  c.actLbl = ui_label(c.act, S16, C_TEXT, "");
  lv_obj_center(c.actLbl);

  // finished view (no ring)
  c.finImg = lv_image_create(k);
  lv_image_set_inner_align(c.finImg, LV_IMAGE_ALIGN_CENTER);
  lv_obj_set_size(c.finImg, THUMB_F, THUMB_F);
  lv_obj_set_pos(c.finImg, RCX - THUMB_F / 2, RING_Y);
  lv_obj_remove_flag(c.finImg, LV_OBJ_FLAG_CLICKABLE);
  c.finBadge = ui_box(k, RCX - TW(S(40)) / 2, RING_Y + THUMB_F + S(12), TW(S(40)), S(40));
  lv_obj_set_style_radius(c.finBadge, LV_RADIUS_CIRCLE, 0);
  lv_obj_set_style_bg_color(c.finBadge, C_PANEL, 0);
  lv_obj_set_style_bg_opa(c.finBadge, LV_OPA_COVER, 0);
  lv_obj_set_style_border_color(c.finBadge, C_BLUE, 0);
  lv_obj_set_style_border_width(c.finBadge, S(2), 0);
  lv_obj_t* chk = ui_label(c.finBadge, I24, C_BLUE, ICO_CHECK);
  lv_obj_center(chk);
  c.finTitle = centered(k, S16, C_TEXT, "Finished", RING_Y + THUMB_F + S(60));
  c.finTime = centered(k, F14, C_DIM, "", RING_Y + THUMB_F + S(82));

  // temperatures + active filament
  c.temps = ui_box(k, 0, TEMPS_Y, CARD_W, S(72));
  lv_obj_t* line = ui_box(c.temps, S(12), 0, CARD_W - S(24), S(1));
  lv_obj_set_style_bg_color(line, C_BORDER, 0);
  lv_obj_set_style_bg_opa(line, LV_OPA_COVER, 0);
  int cw = (CARD_W - S(16)) / 3;
  c.noz = tempCell(c.temps, S(8), cw, ART_NOZZLE, "NOZZLE");
  c.bed = tempCell(c.temps, S(8) + cw, cw, ART_BED, "BED");
  // AMS cell: tap -> Filament page of this printer
  lv_obj_t* ams = lv_button_create(c.temps);
  lv_obj_remove_style_all(ams);
  lv_obj_set_pos(ams, S(8) + 2 * cw, S(2));
  lv_obj_set_size(ams, cw, S(68));
  lv_obj_set_style_radius(ams, S(10), 0);
  lv_obj_set_style_bg_color(ams, C_PRESSED, 0);
  lv_obj_set_style_bg_opa(ams, LV_OPA_COVER, LV_STATE_PRESSED);
  lv_obj_add_event_cb(ams, amsClick, LV_EVENT_CLICKED, u);
  lv_obj_remove_flag(ams, LV_OBJ_FLAG_EVENT_BUBBLE);
  c.amsDot = ui_box(ams, cw / 2 - TW(S(18)) / 2, S(6), TW(S(18)), S(18));
  lv_obj_set_style_radius(c.amsDot, LV_RADIUS_CIRCLE, 0);
  lv_obj_set_style_bg_opa(c.amsDot, LV_OPA_COVER, 0);
  lv_obj_set_style_border_color(c.amsDot, C_FAINT, 0);
  lv_obj_set_style_border_width(c.amsDot, S(1), 0);
  c.amsV = ui_label(ams, S14, C_TEXT, "");
  lv_obj_align(c.amsV, LV_ALIGN_TOP_MID, 0, S(28));
  lv_obj_t* al = ui_label(ams, F11, C_DIM, "AMS");
  lv_obj_align(al, LV_ALIGN_TOP_MID, 0, S(47));

  cards_update(s);
  cards_update_thumb(s);
}

static void openSettings(lv_event_t*) { ui_show_tab(TAB_SETTINGS); }

void cards_build(lv_obj_t* parent) {
  for (auto& c : cards) c = Card();
  grid = parent;
  dragSlot = -1;
  if (!g_orderCount) {   // printers are added in the settings
    lv_obj_t* ico = ui_label(parent, I48, C_FAINT, ICO_PRINT);
    lv_obj_align(ico, LV_ALIGN_CENTER, 0, -S(70));
    lv_obj_t* t = ui_label(parent, B20, C_TEXT, "No printers yet");
    lv_obj_align(t, LV_ALIGN_CENTER, 0, -S(18));
    lv_obj_t* s = ui_label(parent, F14, C_DIM, "Add your printers in the settings.");
    lv_obj_align(s, LV_ALIGN_CENTER, 0, S(12));
    lv_obj_t* b = ui_button(parent, ICO_SETTINGS " Open Settings", C_GREEN, true);
    lv_obj_align(b, LV_ALIGN_CENTER, 0, S(66));
    lv_obj_add_event_cb(b, openSettings, LV_EVENT_CLICKED, nullptr);
    return;
  }
  for (uint8_t p = 0; p < g_orderCount; p++) buildCard(g_order[p], p);
}

// ---------------------------------------------------------------------
//  Update
// ---------------------------------------------------------------------
void cards_update_thumb(uint8_t s) {
  Card& c = cards[s];
  if (!c.card) return;
  lv_image_set_src(c.img, g_hasThumb[s] ? &g_thS[s] : nullptr);
  lv_image_set_src(c.finImg, g_hasThumb[s] ? &g_thF[s] : nullptr);
  cards_update(s);
}

static void show(lv_obj_t* o, bool on) {
  if (on) lv_obj_remove_flag(o, LV_OBJ_FLAG_HIDDEN);
  else lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
}

void cards_update(uint8_t s) {
  Card& c = cards[s];
  if (!c.card) return;
  const PrinterState& st = g_snap[s];
  JobState j = ui_job(s);
  bool on = ui_online(s);
  bool job = jobActive(j) && j != ST_PAUSE;   // printing or preparing
  bool fin = j == ST_FINISH;
  bool auth = !on && st.conn == CONN_AUTH;
  lv_color_t col = ui_state_color(s);
  char b[48];

  ui_set_text(c.name, g_snapCfg[s].name);
  ui_set_text(c.state, ui_state_text(s));
  lv_obj_set_style_text_color(c.state, col, 0);
  ui_set_text(c.wifi, ui_wifi_icon(s));
  lv_obj_set_style_text_color(c.wifi, ui_wifi_color(s), 0);

  // colored card edge: every state except offline (white when idle)
  bool edge = job || j == ST_PAUSE || j == ST_FAILED || fin || j == ST_IDLE || auth;
  if (dragSlot != s) {
    lv_obj_set_style_border_width(c.card, edge ? S(2) : 0, 0);
    lv_obj_set_style_border_color(c.card, j == ST_IDLE ? C_TEXT : col, 0);
  }

  // ---- finished: image, check mark, finish time, dismiss ----
  show(c.ring, !fin);
  show(c.ringBox, !fin);
  show(c.finImg, fin && g_hasThumb[s]);
  show(c.finBadge, fin);
  show(c.finTitle, fin);
  show(c.finTime, fin);
  // printer details only for printing / idle / offline (simpler otherwise)
  show(c.temps, !(fin || j == ST_PAUSE || j == ST_FAILED || auth));

  // action button: paused -> Resume, finished / failed -> Dismiss, wrong code -> Edit
  const char* act = nullptr;
  if (j == ST_PAUSE) act = ICO_PLAY " Resume";
  else if (fin || j == ST_FAILED) act = ICO_CHECK " Dismiss";
  else if (auth) act = ICO_EDIT " Edit printer";
  show(c.act, act != nullptr);
  if (act) {
    ui_set_text(c.actLbl, act);
    lv_obj_align(c.act, LV_ALIGN_TOP_MID, 0, fin ? CARD_H - S(54) : BELOW_Y + S(8));
  }

  // time left below the ring (printing / preparing only)
  show(c.remV, job);
  show(c.remL, job);
  show(c.eta, job);
  if (job) {
    ui_fmt_duration(st.remainingMin, b, sizeof(b));
    ui_set_text(c.remV, b);
    time_t now = time(nullptr);
    b[0] = 0;
    if (st.remainingMin >= 0 && now > 1700000000) {
      time_t f = now + (time_t)st.remainingMin * 60;
      struct tm t;
      localtime_r(&f, &t);
      strftime(b, sizeof(b), "Done at %H:%M", &t);
    }
    ui_set_text(c.eta, b);
  }

  if (fin) {
    lv_obj_set_y(c.finBadge, g_hasThumb[s] ? RING_Y + THUMB_F + S(12) : RING_Y + S(40));
    b[0] = 0;
    if (st.finishedAt) {
      struct tm t, n;
      time_t now = time(nullptr);
      localtime_r(&st.finishedAt, &t);
      localtime_r(&now, &n);
      if (t.tm_yday == n.tm_yday && t.tm_year == n.tm_year) strftime(b, sizeof(b), "Today %H:%M", &t);
      else strftime(b, sizeof(b), "%d.%m. %H:%M", &t);
    }
    ui_set_text(c.finTime, b);
    return;
  }

  // ring value and color
  int pct = 0;
  if (jobActive(j)) pct = st.percent;
  else if (j == ST_FAILED) pct = 100;
  if (ringPct[s] != pct || ringCol[s] != lv_color_to_u32(col) || lv_image_get_src(c.ring) != &ringDsc[s]) {
    renderRing(s, pct, col);
    lv_image_set_src(c.ring, &ringDsc[s]);
    lv_obj_invalidate(c.ring);
  }

  // inside the ring: percent + model while printing, otherwise a symbol
  bool imageInRing = job && g_hasThumb[s];
  show(c.pct, job);
  show(c.img, imageInRing);
  if (job) {
    snprintf(b, sizeof(b), "%d%%", st.percent);
    ui_set_text(c.pct, b);
    lv_obj_align(c.pct, LV_ALIGN_TOP_MID, 0, imageInRing ? S(16) : S(58));
  }

  const char *sym = nullptr, *txt = "", *sub = "";
  lv_color_t sc = col;
  if (j == ST_PAUSE)        { sym = ICO_PAUSE;   txt = "PAUSED"; }
  else if (j == ST_FAILED)  { sym = ICO_WARNING; txt = "FAILED"; sub = "Check printer"; }
  else if (j == ST_IDLE)    { sym = ICO_PRINT;   txt = "READY";  sc = C_DIM; }
  else if (!on)             { sym = auth ? ICO_LOCK : ICO_WIFI_OFF;
                              txt = auth ? "WRONG CODE" : (st.conn == CONN_CONNECTING ? "CONNECTING" : "OFFLINE"); }
  // idle: drawing of the printer instead of the symbol
  bool art = j == ST_IDLE;
  show(c.art, art);
  if (art) lv_image_set_src(c.art, printer_pic(g_art[s], g_snapCfg[s].model, THUMB_S, printer_brand(s)));
  show(c.sym, sym != nullptr && !art);
  show(c.symTxt, sym != nullptr);
  show(c.symSub, sym != nullptr && sub[0]);
  if (sym) {
    lv_obj_align(c.symTxt, LV_ALIGN_TOP_MID, 0, art ? S(116) : S(90));
    ui_set_text(c.sym, sym);
    lv_obj_set_style_text_color(c.sym, sc, 0);
    ui_set_text(c.symTxt, txt);
    lv_obj_set_style_text_color(c.symTxt, sc, 0);
    ui_set_text(c.symSub, sub);
  }

  // temperatures + active filament
  ui_fmt_temp(on ? st.nozzle : NAN, b, sizeof(b));
  ui_set_text(c.noz, b);
  ui_fmt_temp(on ? st.bed : NAN, b, sizeof(b));
  ui_set_text(c.bed, b);
  uint32_t tc;
  bool ok;
  ui_tray_text(st, b, sizeof(b), tc, ok);
  if (!on) ok = false;
  ui_set_text(c.amsV, ok ? b : "\xE2\x80\x94");
  lv_obj_set_style_bg_color(c.amsDot, ok ? lv_color_hex(tc) : C_PANEL, 0);
}
