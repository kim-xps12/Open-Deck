// First-run WiFi setup, printer search ("Add Printer") and the printer form.
#include "ui.h"
#include "printer_art.h"
#include <WiFi.h>

// =====================================================================
//  WiFi
// =====================================================================
static lv_obj_t *wifiOv = nullptr, *wifiList = nullptr, *wifiScanLbl = nullptr;
static lv_obj_t *pwOv = nullptr, *pwTa = nullptr, *pwStatus = nullptr, *pwConnect = nullptr;
static bool      wifiFirst = false, scanning = false, connecting = false;
static uint32_t  connectStart = 0;
static char      pendSsid[33];

static void startScan() {
  WiFi.scanDelete();
  WiFi.scanNetworks(true);
  scanning = true;
  if (wifiScanLbl) lv_label_set_text(wifiScanLbl, ICO_WIFI_FIND "  Searching for networks...");
}

static void wifiOvDeleted(lv_event_t*) { wifiOv = nullptr; wifiList = nullptr; wifiScanLbl = nullptr; scanning = false; }
static void pwOvDeleted(lv_event_t*) { pwOv = nullptr; pwTa = nullptr; pwStatus = nullptr; connecting = false; }

// last reason the WiFi driver gave for a failed / lost connection
static volatile int wifiReason = 0;
static bool reasonHooked = false;

static const char* reasonText(int r) {
  switch (r) {
    case 2: case 15: case 204: case 202:
      return "The router rejected the password.";
    case 201: case 210: case 211:
      return "Network not found on 2.4 GHz (5 GHz only, or WPA3-only security?).";
    case 212: return "Signal too weak.";
    case 203: case 205: return "The router refused the connection (MAC filter / client limit?).";
    default: return "Could not connect.";
  }
}

static void doConnect() {
  const char* pw = lv_textarea_get_text(pwTa);
  if (!pendSsid[0]) return;
  if (!reasonHooked) {
    reasonHooked = true;
    WiFi.onEvent([](arduino_event_id_t ev, arduino_event_info_t info) {
      if (ev == ARDUINO_EVENT_WIFI_STA_DISCONNECTED) {
        wifiReason = info.wifi_sta_disconnected.reason;
        Serial.printf("WiFi disconnected, reason %d\n", wifiReason);
      }
    });
  }
  // a running scan or an old connection attempt blocks a new one
  for (int i = 0; i < 50 && WiFi.scanComplete() == WIFI_SCAN_RUNNING; i++) delay(100);
  WiFi.scanDelete();
  scanning = false;
  WiFi.disconnect(false, true);
  delay(400);
  wifiReason = 0;
  Serial.printf("Connecting to \"%s\" (password %u characters)\n", pendSsid, (unsigned)strlen(pw));
  WiFi.begin(pendSsid, pw);
  connecting = true;
  connectStart = millis();
  lv_label_set_text(pwStatus, ICO_WIFI_FIND "  Connecting...");
  lv_obj_set_style_text_color(pwStatus, C_DIM, 0);
}

static void pwConnectCb(lv_event_t*) { doConnect(); }
static void pwKbCb(lv_event_t* e) {
  if (lv_event_get_code(e) == LV_EVENT_READY) doConnect();
}
static void pwEyeCb(lv_event_t* e) {
  bool hidden = lv_textarea_get_password_mode(pwTa);
  lv_textarea_set_password_mode(pwTa, !hidden);
  lv_label_set_text(lv_obj_get_child((lv_obj_t*)lv_event_get_target(e), 0), hidden ? ICO_VIS_OFF : ICO_VISIBILITY);
}

static void openPassword(const char* ssid, bool askSsid) {
  strlcpy(pendSsid, ssid, sizeof(pendSsid));
  pwOv = ui_overlay("WiFi password", true);
  lv_obj_add_event_cb(pwOv, pwOvDeleted, LV_EVENT_DELETE, nullptr);
  lv_obj_t* b = ui_overlay_body(pwOv);
  char t[80];
  snprintf(t, sizeof(t), ICO_WIFI "  %s", askSsid ? "Network name and password" : ssid);
  lv_obj_t* l = ui_label(b, B18, C_TEXT, t);
  lv_obj_set_pos(l, S(24), S(14));
  int y = S(50);
  if (askSsid) {
    lv_obj_t* st = ui_textarea(b, "Network name (SSID)", false);
    lv_obj_set_pos(st, S(24), y);
    lv_obj_set_width(st, S(360));
    lv_obj_add_event_cb(st, [](lv_event_t* e) {
      strlcpy(pendSsid, lv_textarea_get_text((lv_obj_t*)lv_event_get_target(e)), sizeof(pendSsid));
    }, LV_EVENT_VALUE_CHANGED, nullptr);
    pwTa = ui_textarea(b, "Password", true);
    lv_obj_set_pos(pwTa, S(400), y);
    lv_obj_set_width(pwTa, S(300));
    lv_obj_t* kb = ui_keyboard(b, st);
    lv_obj_add_event_cb(kb, pwKbCb, LV_EVENT_READY, nullptr);
    auto attach = [](lv_event_t* e) {
      ui_keyboard_attach((lv_obj_t*)lv_event_get_user_data(e), (lv_obj_t*)lv_event_get_target(e));
    };
    lv_obj_add_event_cb(st, attach, LV_EVENT_FOCUSED, kb);
    lv_obj_add_event_cb(pwTa, attach, LV_EVENT_FOCUSED, kb);
    ui_focus(st);
  } else {
    pwTa = ui_textarea(b, "Password", true);
    lv_obj_set_pos(pwTa, S(24), y);
    lv_obj_set_width(pwTa, S(520));
    lv_obj_t* kb = ui_keyboard(b, pwTa);
    lv_obj_add_event_cb(kb, pwKbCb, LV_EVENT_READY, nullptr);
    ui_focus(pwTa);
  }
  lv_obj_t* eye = ui_icon_button(b, ICO_VISIBILITY, I24, C_DIM);
  lv_obj_set_pos(eye, askSsid ? S(704) : S(552), y + S(2));
  lv_obj_add_event_cb(eye, pwEyeCb, LV_EVENT_CLICKED, nullptr);
  pwConnect = ui_button(b, "Connect", C_GREEN, true);
  lv_obj_set_pos(pwConnect, askSsid ? S(24) : S(610), askSsid ? y + S(56) : y + S(2));
  lv_obj_add_event_cb(pwConnect, pwConnectCb, LV_EVENT_CLICKED, nullptr);
  pwStatus = ui_label(b, F14, C_DIM, "Only 2.4 GHz networks are supported.");
  lv_obj_set_pos(pwStatus, askSsid ? S(160) : S(24), askSsid ? y + S(66) : y + S(58));
}

static void netClick(lv_event_t* e) {
  lv_obj_t* row = (lv_obj_t*)lv_event_get_current_target(e);
  const char* ssid = (const char*)lv_obj_get_user_data(row);
  openPassword(ssid, false);
}
static void otherClick(lv_event_t*) { openPassword("", true); }
static void rescanClick(lv_event_t*) { startScan(); }
static void freeSsid(lv_event_t* e) { free(lv_obj_get_user_data((lv_obj_t*)lv_event_get_target(e))); }

static void fillNetworks(int n) {
  lv_obj_clean(wifiList);
  // strongest first, without duplicates
  int idx[40];
  int cnt = 0;
  for (int i = 0; i < n && cnt < 40; i++) {
    String s = WiFi.SSID(i);
    if (!s.length()) continue;
    bool dup = false;
    for (int k = 0; k < cnt; k++) if (WiFi.SSID(idx[k]) == s) dup = true;
    if (!dup) idx[cnt++] = i;
  }
  for (int a = 0; a < cnt; a++)
    for (int b2 = a + 1; b2 < cnt; b2++)
      if (WiFi.RSSI(idx[b2]) > WiFi.RSSI(idx[a])) { int t = idx[a]; idx[a] = idx[b2]; idx[b2] = t; }
  for (int k = 0; k < cnt; k++) {
    int i = idx[k];
    lv_obj_t* r = ui_panel(wifiList, 0, 0, SCREEN_W - S(48), S(52));
    lv_obj_add_flag(r, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_bg_color(r, C_CARD2, LV_STATE_PRESSED);
    lv_obj_set_user_data(r, strdup(WiFi.SSID(i).c_str()));
    lv_obj_add_event_cb(r, netClick, LV_EVENT_CLICKED, nullptr);
    lv_obj_add_event_cb(r, freeSsid, LV_EVENT_DELETE, nullptr);
    int rssi = WiFi.RSSI(i);
    lv_obj_t* ic = ui_label(r, I24, rssi > -67 ? C_GREEN : (rssi > -78 ? C_YELLOW : C_RED), ICO_WIFI);
    lv_obj_align(ic, LV_ALIGN_LEFT_MID, S(14), 0);
    lv_obj_t* nm = ui_label(r, B16, C_TEXT, WiFi.SSID(i).c_str());
    lv_obj_align(nm, LV_ALIGN_LEFT_MID, S(52), 0);
    if (WiFi.encryptionType(i) != WIFI_AUTH_OPEN) {
      lv_obj_t* lk = ui_label(r, I20, C_FAINT, ICO_LOCK);
      lv_obj_align(lk, LV_ALIGN_RIGHT_MID, -S(16), 0);
    }
  }
  char t[48];
  snprintf(t, sizeof(t), ICO_WIFI "  %d networks found", cnt);
  lv_label_set_text(wifiScanLbl, t);
}

void setup_wifi_open(bool firstRun) {
  if (wifiOv) return;
  wifiFirst = firstRun;
  wifiOv = ui_overlay(firstRun ? "Welcome - connect to WiFi" : "WiFi", !firstRun);
  lv_obj_add_event_cb(wifiOv, wifiOvDeleted, LV_EVENT_DELETE, nullptr);
  lv_obj_t* b = ui_overlay_body(wifiOv);
  wifiScanLbl = ui_label(b, F14, C_DIM, "");
  lv_obj_set_pos(wifiScanLbl, S(24), S(16));
  lv_obj_t* other = ui_button(b, "Other network", C_DIM, false);
  lv_obj_set_pos(other, SCREEN_W - S(340), S(6));
  lv_obj_add_event_cb(other, otherClick, LV_EVENT_CLICKED, nullptr);
  lv_obj_t* re = ui_button(b, ICO_REFRESH "  Search again", C_GREEN, false);
  lv_obj_set_pos(re, SCREEN_W - S(190), S(6));
  lv_obj_add_event_cb(re, rescanClick, LV_EVENT_CLICKED, nullptr);
  wifiList = ui_box(b, S(24), S(56), SCREEN_W - S(48), SCREEN_H - HEADER_H - S(6) - S(66));
  lv_obj_add_flag(wifiList, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_set_scroll_dir(wifiList, LV_DIR_VER);
  lv_obj_set_flex_flow(wifiList, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_style_pad_row(wifiList, S(8), 0);
  startScan();
}

// =====================================================================
//  Add printer: search list
// =====================================================================
static lv_obj_t *addOv = nullptr, *addList = nullptr, *addStatus = nullptr;
static char      addListKey[MAX_DISCOVERED * 40];

static void addOvDeleted(lv_event_t*) { addOv = nullptr; addList = nullptr; g_discoverFast = false; }
static void manualClick(lv_event_t*) { setup_printer_form(-1, nullptr); }
static void discClick(lv_event_t* e) {
  Discovered* d = (Discovered*)lv_obj_get_user_data((lv_obj_t*)lv_event_get_current_target(e));
  setup_printer_form(-1, d);
}
static void freeDisc(lv_event_t* e) { free(lv_obj_get_user_data((lv_obj_t*)lv_event_get_target(e))); }

static void refreshAddList() {
  static Discovered list[MAX_DISCOVERED];   // static: keeps ~1.5 KB off the UI task's stack
  static char key[sizeof(addListKey)];
  uint8_t n = 0;
  key[0] = 0;
  LOCK();
  for (uint8_t i = 0; i < g_discCount; i++) {
    bool known = false;
    const Discovered& dd = g_disc[i];
    for (uint8_t s = 0; s < MAX_PRINTERS; s++) {
      if (!g_slots[s].used) continue;
      if (dd.brand == BRAND_BAMBU ? !strcmp(g_slots[s].cfg.serial, dd.serial) : !strcmp(g_slots[s].cfg.ip, dd.ip))
        known = true;   // Creality / Prusa: by address (they have no serial number in the config)
    }
    if (!known) list[n++] = g_disc[i];
  }
  UNLOCK();
  for (uint8_t i = 0; i < n; i++) {
    strlcat(key, list[i].serial, sizeof(key));
    strlcat(key, list[i].ip, sizeof(key));
  }
  if (!strcmp(key, addListKey) && lv_obj_get_child_count(addList)) return;
  strlcpy(addListKey, key, sizeof(addListKey));
  lv_obj_clean(addList);
  for (uint8_t i = 0; i < n; i++) {
    lv_obj_t* r = ui_panel(addList, 0, 0, SCREEN_W - S(48), S(64));
    lv_obj_add_flag(r, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_bg_color(r, C_CARD2, LV_STATE_PRESSED);
    Discovered* d = (Discovered*)malloc(sizeof(Discovered));
    *d = list[i];
    lv_obj_set_user_data(r, d);
    lv_obj_add_event_cb(r, discClick, LV_EVENT_CLICKED, nullptr);
    lv_obj_add_event_cb(r, freeDisc, LV_EVENT_DELETE, nullptr);
    lv_obj_t* ic = ui_label(r, I32, C_GREEN, ICO_PRINT);
    lv_obj_align(ic, LV_ALIGN_LEFT_MID, S(14), 0);
    const char* mn = modelName(d->model);
    lv_obj_t* nm = ui_label(r, B16, C_TEXT, d->name[0] ? d->name : mn);
    lv_obj_set_pos(nm, S(60), S(10));
    char sub[96], bm[40];
    if (d->brand == BRAND_SNAPMAKER) brandModelText(d->brand, d->model, bm, sizeof(bm));   // "Snapmaker U1" / "Klipper"
    else snprintf(bm, sizeof(bm), "%s %s", brandName(d->brand), strcmp(mn, d->name) ? mn : "");
    snprintf(sub, sizeof(sub), "%s   \xC2\xB7   %s%s", bm, d->ip,
             d->brand == BRAND_PRUSA || d->brand == BRAND_SNAPMAKER ? "   \xC2\xB7   beta" : "");
    lv_obj_t* sl = ui_label(r, F12, C_DIM, sub);
    lv_obj_set_pos(sl, S(60), S(34));
    lv_obj_t* add = ui_button(r, ICO_ADD "  Add", C_GREEN, true);
    lv_obj_align(add, LV_ALIGN_RIGHT_MID, -S(12), 0);
    lv_obj_remove_flag(add, LV_OBJ_FLAG_CLICKABLE);   // the whole row is the button
  }
  lv_label_set_text(addStatus, n ? ICO_WIFI_FIND "  Printers found on your network - tap one to add it"
                                 : ICO_WIFI_FIND "  Searching for Bambu Lab, Creality, Prusa and Klipper printers...");
}

void setup_add_printer_open() {
  if (addOv) return;
  addOv = ui_overlay("Add Printer", true);
  lv_obj_add_event_cb(addOv, addOvDeleted, LV_EVENT_DELETE, nullptr);
  g_discoverFast = true;
  addListKey[0] = 0;
  lv_obj_t* b = ui_overlay_body(addOv);
  addStatus = ui_label(b, F14, C_DIM, "");
  lv_obj_set_pos(addStatus, S(24), S(16));
  lv_obj_t* sp = lv_spinner_create(b);
  lv_obj_set_size(sp, S(24), S(24));
  lv_obj_set_pos(sp, SCREEN_W - S(48), S(12));
  lv_obj_set_style_arc_width(sp, S(3), 0);
  lv_obj_set_style_arc_width(sp, S(3), LV_PART_INDICATOR);
  lv_obj_set_style_arc_color(sp, C_TRACK, 0);
  lv_obj_set_style_arc_color(sp, C_GREEN, LV_PART_INDICATOR);
  addList = ui_box(b, S(24), S(50), SCREEN_W - S(48), S(290));
  lv_obj_add_flag(addList, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_set_scroll_dir(addList, LV_DIR_VER);
  lv_obj_set_flex_flow(addList, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_style_pad_row(addList, S(8), 0);
  lv_obj_t* bottom = ui_box(b, S(24), SCREEN_H - HEADER_H - S(6) - S(66), SCREEN_W - S(48), S(56));
  lv_obj_t* l = ui_label(bottom, F14, C_DIM, "Printer not listed (other network, search blocked)?");
  lv_obj_align(l, LV_ALIGN_LEFT_MID, 0, 0);
  lv_obj_t* man = ui_button(bottom, ICO_EDIT "  Enter manually", C_TEXT, false);
  lv_obj_align(man, LV_ALIGN_RIGHT_MID, 0, 0);
  lv_obj_add_event_cb(man, manualClick, LV_EVENT_CLICKED, nullptr);
  refreshAddList();
}

// =====================================================================
//  Printer form (new from search / manual / edit)
// =====================================================================
static lv_obj_t *formOv = nullptr, *fName, *fIp, *fSerial, *fCode, *fMsg, *fKb;
static lv_obj_t* fPics[PIC_COUNT];
static lv_obj_t* fPicBox;
static lv_obj_t* fBrandBtn[BRAND_COUNT];
static lv_obj_t* fSave;
static int       formSlot = -1;
static char      formModel[16];
static uint8_t   formPic = PIC_AUTO;
static uint8_t   formBrand = BRAND_BAMBU, formBrandOrig = BRAND_BAMBU;

static const char* brandHint(uint8_t b) {
  if (b == BRAND_CREALITY)
    return "Creality printers with Creality OS (K1, K2, Hi, Ender-3 V3 KE, SparkX): only the IP address is "
           "needed (printer screen > Settings > Network).";
  if (b == BRAND_PRUSA)
    return "BETA - PrusaLink (MK4, MK3.9, XL, MINI+, Core One): user \"maker\" and the password from the printer: "
           "Settings > Network > PrusaLink. Or leave the user empty and enter an API key.";
  if (b == BRAND_SNAPMAKER)
    return "BETA - Klipper printers with Moonraker (Snapmaker U1, Voron, RatRig, Sovol, ...): only the IP "
           "address is needed. API key only if Moonraker asks for a login.";
  return "Access code: printer screen > Settings > Network / WLAN. LAN Only mode is not needed.";
}

static void markPic() {
  for (uint8_t i = 0; i < PIC_COUNT; i++)
    if (fPics[i]) lv_obj_set_style_border_color(fPics[i], i == formPic ? C_GREEN : C_PANEL2, 0);
}
static void picClick(lv_event_t* e) {
  formPic = (uint8_t)(intptr_t)lv_event_get_user_data(e);
  markPic();
}

// pictures to choose from: "Auto" (picture of the detected model), the pictures of the
// selected maker, and the fun ones
static void buildPics() {
  lv_obj_clean(fPicBox);
  memset(fPics, 0, sizeof(fPics));
  if (formPic != PIC_AUTO && printer_pic_brand(formPic) >= 0 && printer_pic_brand(formPic) != formBrand) formPic = PIC_AUTO;
  lv_obj_t* cap = ui_label(fPicBox, F12, C_DIM, "PICTURE ON THE CARD");
  lv_obj_set_pos(cap, 0, 0);
  const int tw = S(70), gap = S(5);
  int x = 0;
  // Auto, the maker's pictures, then the fun ones (new pictures are appended to the list)
  uint8_t order[PIC_COUNT];
  int no = 0;
  order[no++] = PIC_AUTO;
  for (uint8_t i = 1; i < PIC_COUNT; i++) if (printer_pic_brand(i) == formBrand) order[no++] = i;
  for (uint8_t i = 1; i < PIC_COUNT; i++) if (printer_pic_brand(i) < 0) order[no++] = i;
  for (int k = 0; k < no; k++) {
    uint8_t i = order[k];
    lv_obj_t* t = ui_panel(fPicBox, x, S(20), tw, S(96));
    x += tw + gap;
    lv_obj_set_style_bg_color(t, C_PANEL, 0);
    lv_obj_set_style_border_width(t, S(2), 0);
    lv_obj_set_style_radius(t, S(10), 0);
    lv_obj_add_flag(t, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(t, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(t, C_PRESSED, LV_STATE_PRESSED);
    lv_obj_add_event_cb(t, picClick, LV_EVENT_CLICKED, (void*)(intptr_t)i);
    lv_obj_t* img = lv_image_create(t);
    lv_image_set_src(img, printer_pic(i, formModel, S(56), formBrand));
    lv_obj_align(img, LV_ALIGN_TOP_MID, 0, S(5));
    lv_obj_remove_flag(img, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t* l = ui_label(t, F11, i == PIC_AUTO ? C_DIM : C_TEXT, printer_pic_name(i));
    lv_label_set_long_mode(l, LV_LABEL_LONG_DOT);
    lv_obj_set_width(l, tw - S(6));
    lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(l, LV_ALIGN_BOTTOM_MID, 0, -S(5));
    fPics[i] = t;
  }
  markPic();
}

// Bambu Lab: serial number + access code; Creality: only the IP address;
// Prusa: PrusaLink user + password
static void showBrand() {
  for (uint8_t b = 0; b < BRAND_COUNT; b++) {
    lv_obj_set_style_bg_color(fBrandBtn[b], b == formBrand ? C_GREEN : C_PANEL2, 0);
    lv_obj_set_style_text_color(lv_obj_get_child(fBrandBtn[b], 0), b == formBrand ? lv_color_white() : C_TEXT, 0);
  }
  bool row2 = formBrand != BRAND_CREALITY;
  bool snap = formBrand == BRAND_SNAPMAKER;   // Snapmaker: only the (optional) API key in the second row
  for (lv_obj_t* ta : { fSerial, fCode }) {
    lv_obj_t* cap = (lv_obj_t*)lv_obj_get_user_data(ta);
    bool show = row2 && !(snap && ta == fSerial);
    if (show) { lv_obj_remove_flag(ta, LV_OBJ_FLAG_HIDDEN); lv_obj_remove_flag(cap, LV_OBJ_FLAG_HIDDEN); }
    else { lv_obj_add_flag(ta, LV_OBJ_FLAG_HIDDEN); lv_obj_add_flag(cap, LV_OBJ_FLAG_HIDDEN); }
  }
  bool prusa = formBrand == BRAND_PRUSA;
  lv_label_set_text((lv_obj_t*)lv_obj_get_user_data(fSerial), prusa ? "PRUSALINK USER" : "SERIAL NUMBER");
  lv_label_set_text((lv_obj_t*)lv_obj_get_user_data(fCode),
                    prusa ? "PASSWORD / API KEY" : snap ? "API KEY (OPTIONAL)" : "ACCESS CODE");
  lv_textarea_set_placeholder_text(fSerial, prusa ? "maker" : "e.g. 01P00A000000000");
  lv_textarea_set_placeholder_text(fCode, prusa ? "from the printer menu" : snap ? "usually empty" : "8 characters");
  lv_label_set_text(fMsg, brandHint(formBrand));
  lv_obj_set_style_text_color(fMsg, C_DIM, 0);
  // without the second row of fields, hint and Save move up
  lv_obj_set_y(fMsg, row2 ? S(190) : S(124));
  lv_obj_set_y(fSave, row2 ? S(188) : S(122));
  buildPics();
}
static void brandClick(lv_event_t* e) {
  uint8_t b = (uint8_t)(intptr_t)lv_event_get_user_data(e);
  if (b == formBrand) return;
  // the fields of the second row mean something else for the other maker
  lv_textarea_set_text(fSerial, b == BRAND_PRUSA ? "maker" : "");
  lv_textarea_set_text(fCode, "");
  formBrand = b;
  showBrand();
}

static void formOvDeleted(lv_event_t*) { formOv = nullptr; }
// the keyboard appears when a field is tapped and goes away with its OK key
static void taFocus(lv_event_t* e) {
  ui_keyboard_attach(fKb, (lv_obj_t*)lv_event_get_target(e));
  lv_obj_remove_flag(fKb, LV_OBJ_FLAG_HIDDEN);
}
static void kbDone(lv_event_t*) {
  ui_defocus(lv_keyboard_get_textarea(fKb));
  lv_keyboard_set_textarea(fKb, nullptr);
  lv_obj_add_flag(fKb, LV_OBJ_FLAG_HIDDEN);
}

static lv_obj_t* field(lv_obj_t* parent, int x, int y, int w, const char* cap, const char* val, const char* ph) {
  lv_obj_t* c = ui_label(parent, F12, C_DIM, cap);
  lv_obj_set_pos(c, x, y);
  lv_obj_t* ta = ui_textarea(parent, ph, false);
  lv_obj_set_pos(ta, x, y + S(18));
  lv_obj_set_width(ta, w);
  lv_textarea_set_text(ta, val ? val : "");
  lv_obj_add_event_cb(ta, taFocus, LV_EVENT_FOCUSED, nullptr);
  lv_obj_set_user_data(ta, c);   // caption, hidden together with the field
  return ta;
}

static void formSave(lv_event_t*) {
  PrinterConfig c = {};
  strlcpy(c.name, lv_textarea_get_text(fName), sizeof(c.name));
  strlcpy(c.ip, lv_textarea_get_text(fIp), sizeof(c.ip));
  bool bambu = formBrand == BRAND_BAMBU, prusa = formBrand == BRAND_PRUSA;
  char secret[48] = "";
  if (bambu) {
    strlcpy(c.serial, lv_textarea_get_text(fSerial), sizeof(c.serial));
    strlcpy(c.code, lv_textarea_get_text(fCode), sizeof(c.code));
  } else if (prusa) {
    strlcpy(c.serial, lv_textarea_get_text(fSerial), sizeof(c.serial));   // PrusaLink user (empty: API key)
    strlcpy(secret, lv_textarea_get_text(fCode), sizeof(secret));
  } else if (formBrand == BRAND_SNAPMAKER) {
    strlcpy(secret, lv_textarea_get_text(fCode), sizeof(secret));         // Moonraker API key, usually empty
  }
  // the model belongs to the maker (Creality / Prusa fill it in themselves after connecting)
  if (formBrand == formBrandOrig) strlcpy(c.model, formModel, sizeof(c.model));
  IPAddress ip;
  const char* err = nullptr;
  if (!c.name[0]) err = "Please enter a name.";
  else if (!ip.fromString(c.ip)) err = "Please enter a valid IP address, e.g. 192.168.1.50";
  else if (bambu && strlen(c.serial) < 8) err = "Please enter the serial number (printer screen or Bambu Handy).";
  else if (bambu && strlen(c.code) < 6) err = "Please enter the access code (8 characters).";
  else if (prusa && !secret[0]) err = "Please enter the PrusaLink password (or API key).";
  if (err) {
    lv_label_set_text(fMsg, err);
    lv_obj_set_style_text_color(fMsg, C_RED, 0);
    return;
  }
  if (formSlot < 0) {
    int slot = printers_add(c, formBrand, secret);
    if (slot < 0) {
      lv_label_set_text(fMsg, "Maximum number of printers reached.");
      lv_obj_set_style_text_color(fMsg, C_RED, 0);
      return;
    }
    g_art[slot] = formPic;
    storage_save_art(slot);
    ui_toast("Printer added - connecting...");
  } else {
    printers_update(formSlot, c, formBrand, secret);
    g_art[formSlot] = formPic;
    storage_save_art(formSlot);
    thumb_forget(formSlot);
    ui_toast("Printer saved");
  }
  ui_overlay_close(formOv);
  ui_overlay_close(addOv);
  ui_rebuild_printers();
}

void setup_printer_form(int slot, const Discovered* d) {
  if (formOv) return;
  formSlot = slot;
  PrinterConfig c = {};
  char secret[48] = "";
  uint8_t brand = slot >= 0 ? printer_brand(slot) : (d ? d->brand : BRAND_BAMBU);
  if (slot >= 0) {
    c = g_snapCfg[slot];
    strlcpy(secret, g_slots[slot].secret, sizeof(secret));
  } else if (d) {   // found by the network search
    const char* mn = modelName(d->model);
    strlcpy(c.name, mn[0] && strcmp(mn, d->model) ? mn : d->name, sizeof(c.name));
    strlcpy(c.ip, d->ip, sizeof(c.ip));
    if (brand == BRAND_BAMBU) strlcpy(c.serial, d->serial, sizeof(c.serial));
    strlcpy(c.model, d->model, sizeof(c.model));
  }
  if (brand == BRAND_PRUSA) {   // second row: PrusaLink user + password
    if (slot < 0) strlcpy(c.serial, "maker", sizeof(c.serial));
    strlcpy(c.code, "", sizeof(c.code));
  }
  strlcpy(formModel, c.model, sizeof(formModel));
  formPic = slot >= 0 ? g_art[slot] : PIC_AUTO;
  formBrand = formBrandOrig = brand;
  formOv = ui_overlay(slot >= 0 ? "Edit Printer" : "Add Printer", true);
  lv_obj_add_event_cb(formOv, formOvDeleted, LV_EVENT_DELETE, nullptr);
  lv_obj_t* b = ui_overlay_body(formOv);
  const int w = (SCREEN_W - S(48) - S(16)) / 2;
  // maker (fixed for a printer found by the network search)
  lv_obj_t* mk = ui_label(b, F12, C_DIM, "MAKER");
  lv_obj_set_pos(mk, S(24), S(16));
  for (uint8_t i = 0; i < BRAND_COUNT; i++) {
    lv_obj_t* bt = ui_button(b, i == BRAND_PRUSA ? "Prusa (beta)" : i == BRAND_SNAPMAKER ? "Klipper / U1 (beta)" : brandName(i),
                             C_TEXT, true);
    lv_obj_set_pos(bt, S(90) + i * S(162), S(6));
    lv_obj_set_width(bt, S(154));
    lv_obj_add_event_cb(bt, brandClick, LV_EVENT_CLICKED, (void*)(intptr_t)i);
    lv_obj_set_style_opa(bt, LV_OPA_40, LV_STATE_DISABLED);
    if (d && i != brand) lv_obj_add_state(bt, LV_STATE_DISABLED);
    fBrandBtn[i] = bt;
  }
  const int Y = S(54);
  fName = field(b, S(24), Y, w, "NAME ON THE DISPLAY", c.name, "e.g. P1S");
  fIp = field(b, S(24) + w + S(16), Y, w, "IP ADDRESS", c.ip, "e.g. 192.168.1.50");
  fSerial = field(b, S(24), Y + S(66), w, "SERIAL NUMBER", c.serial, "e.g. 01P00A000000000");
  fCode = field(b, S(24) + w + S(16), Y + S(66), w, "ACCESS CODE",
                brand == BRAND_PRUSA || brand == BRAND_SNAPMAKER ? secret : c.code, "8 characters");
  fMsg = ui_label(b, F12, C_DIM, "");
  lv_obj_set_pos(fMsg, S(24), Y + S(136));
  lv_obj_set_width(fMsg, SCREEN_W - S(48) - S(150));
  lv_label_set_long_mode(fMsg, LV_LABEL_LONG_WRAP);
  lv_obj_t* save = ui_button(b, ICO_CHECK "  Save", C_GREEN, true);
  lv_obj_set_pos(save, SCREEN_W - S(24) - S(120), Y + S(134));
  lv_obj_set_width(save, S(120));
  lv_obj_add_event_cb(save, formSave, LV_EVENT_CLICKED, nullptr);
  fSave = save;
  ui_textarea_autocap(fName);
  fPicBox = ui_box(b, S(24), Y + S(186), SCREEN_W - S(48), S(120));
  showBrand();
  // keyboard on top of the picture row, hidden until a field is tapped
  fKb = ui_keyboard(b, nullptr);
  lv_obj_add_flag(fKb, LV_OBJ_FLAG_HIDDEN);
  lv_obj_add_event_cb(fKb, kbDone, LV_EVENT_READY, nullptr);
}

// =====================================================================
void setup_tick() {
  // WiFi scan finished?
  if (scanning && wifiList) {
    int n = WiFi.scanComplete();
    if (n >= 0) {
      scanning = false;
      fillNetworks(n);
    } else if (n == WIFI_SCAN_FAILED) {
      scanning = false;
      lv_label_set_text(wifiScanLbl, "Search failed - tap \"Search again\"");
    }
  }
  // connecting with new WiFi credentials
  if (connecting && pwOv) {
    if (WiFi.status() == WL_CONNECTED) {
      connecting = false;
      strlcpy(g_set.ssid, pendSsid, sizeof(g_set.ssid));
      strlcpy(g_set.pass, lv_textarea_get_text(pwTa), sizeof(g_set.pass));
      storage_save_wifi();
      bool first = wifiFirst;
      ui_overlay_close(pwOv);
      ui_overlay_close(wifiOv);
      ui_toast("WiFi connected");
      if (first && !g_orderCount) setup_add_printer_open();
    } else if (millis() - connectStart > 20000) {
      connecting = false;
      char m[160];
      snprintf(m, sizeof(m), ICO_WARNING "  %s  (code %d)", reasonText(wifiReason), wifiReason);
      lv_label_set_text(pwStatus, m);
      lv_obj_set_style_text_color(pwStatus, C_RED, 0);
      if (g_set.ssid[0]) WiFi.begin(g_set.ssid, g_set.pass);   // back to the saved network
    }
  }
  // printer search list
  static uint32_t lastList = 0;
  if (addOv && millis() - lastList > 1000) {
    lastList = millis();
    refreshAddList();
  }
}
