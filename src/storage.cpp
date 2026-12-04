// Settings and printer list, stored in the ESP32's NVS flash (Preferences).
#include "model.h"
#include <Preferences.h>
#include "board.h"

SemaphoreHandle_t g_mtx;
PrinterSlot  g_slots[MAX_PRINTERS];
PrinterState g_state[MAX_PRINTERS];
uint8_t      g_order[MAX_PRINTERS];
uint8_t      g_orderCount = 0;
Discovered   g_disc[MAX_DISCOVERED];
uint8_t      g_discCount = 0;
volatile bool g_discoverFast = false;
volatile bool g_ipChanged = false;
Settings     g_set;
uint32_t     g_ack[MAX_PRINTERS];
uint8_t      g_art[MAX_PRINTERS];
bool         g_demo = false;

static Preferences prefs;

static void keyFor(uint8_t slot, char* k) { snprintf(k, 4, "p%u", slot); }

void storage_load() {
  if (!g_mtx) g_mtx = xSemaphoreCreateMutex();
  prefs.begin("dash", false);
  memset(&g_set, 0, sizeof(g_set));
  // isKey() first: reading a missing key logs an error in the ESP32 core
  if (prefs.isKey("ssid")) prefs.getString("ssid", g_set.ssid, sizeof(g_set.ssid));
  if (prefs.isKey("pass")) prefs.getString("pass", g_set.pass, sizeof(g_set.pass));
  if (!prefs.isKey("tz") || !prefs.getString("tz", g_set.tz, sizeof(g_set.tz))) strlcpy(g_set.tz, DEFAULT_TZ, sizeof(g_set.tz));
  g_demo = DEMO_MODE || (prefs.isKey("demo") && prefs.getBool("demo", false));
  g_set.saverMin = prefs.getUChar("saver", 5);
  g_set.saverLast = prefs.isKey("saverL") ? prefs.getUChar("saverL", 5) : 5;
  if (g_set.saverMin) g_set.saverLast = g_set.saverMin;
  if (!g_set.saverLast) g_set.saverLast = 5;
  g_set.finishKeepMin = prefs.getUShort("keep", 60);
  if (!prefs.isKey("app") || !prefs.getString("app", g_set.appName, sizeof(g_set.appName))) strlcpy(g_set.appName, DEFAULT_APP_NAME, sizeof(g_set.appName));
  g_set.theme = prefs.isKey("theme") ? prefs.getUChar("theme", 0) : 0;
  g_set.bright = prefs.isKey("bright") ? prefs.getUChar("bright", 100) : 100;
  g_set.nightMode = prefs.isKey("nmode") ? prefs.getUChar("nmode", 0) : 0;
  g_set.nightFrom = prefs.isKey("nfrom") ? prefs.getUChar("nfrom", 22) : 22;
  g_set.nightTo = prefs.isKey("nto") ? prefs.getUChar("nto", 7) : 7;
  if (!prefs.isKey("sbg") || !prefs.getString("sbg", g_set.saverBg, sizeof(g_set.saverBg))) g_set.saverBg[0] = 0;

  for (uint8_t i = 0; i < MAX_PRINTERS; i++) {
    char k[4];
    keyFor(i, k);
    g_slots[i].used = prefs.isKey(k) && prefs.getBytesLength(k) == sizeof(PrinterConfig) &&
                      prefs.getBytes(k, &g_slots[i].cfg, sizeof(PrinterConfig)) == sizeof(PrinterConfig);
    char ak[6];
    snprintf(ak, sizeof(ak), "a%u", i);
    g_ack[i] = prefs.isKey(ak) ? prefs.getULong(ak, 0) : 0;
    ak[0] = 'g';   // "g<slot>": chosen picture
    g_art[i] = prefs.isKey(ak) ? prefs.getUChar(ak, 0) : 0;
    ak[0] = 'k';   // "k<slot>": maker (missing = Bambu Lab, as before)
    g_slots[i].brand = prefs.isKey(ak) ? prefs.getUChar(ak, 0) : BRAND_BAMBU;
    if (g_slots[i].brand >= BRAND_COUNT) g_slots[i].brand = BRAND_BAMBU;
    ak[0] = 'w';   // "w<slot>": PrusaLink password
    g_slots[i].secret[0] = 0;
    if (prefs.isKey(ak)) prefs.getString(ak, g_slots[i].secret, sizeof(g_slots[i].secret));
    // printers added with the network name ("3DP-32X-338"): use the model name instead
    PrinterConfig& c = g_slots[i].cfg;
    const char* mn = modelName(c.model);
    if (g_slots[i].used && !strncmp(c.name, "3DP-", 4) && mn[0] && strcmp(mn, c.model)) {
      strlcpy(c.name, mn, sizeof(c.name));
      prefs.putBytes(k, &c, sizeof(c));
    }
  }
  // display order: saved order first, then any slot that is missing in it
  uint8_t saved[MAX_PRINTERS];
  size_t n = prefs.isKey("order") ? prefs.getBytes("order", saved, sizeof(saved)) : 0;
  g_orderCount = 0;
  bool inList[MAX_PRINTERS] = {};
  for (size_t i = 0; i < n; i++) {
    uint8_t s = saved[i];
    if (s < MAX_PRINTERS && g_slots[s].used && !inList[s]) { g_order[g_orderCount++] = s; inList[s] = true; }
  }
  for (uint8_t s = 0; s < MAX_PRINTERS; s++)
    if (g_slots[s].used && !inList[s]) g_order[g_orderCount++] = s;

  for (uint8_t s = 0; s < MAX_PRINTERS; s++) {
    char k[4];
    keyFor(s, k);
    if (g_slots[s].used) Serial.printf("[storage] slot %u: %s (%s, %s)\n", s, g_slots[s].cfg.name, g_slots[s].cfg.model, g_slots[s].cfg.ip);
    else if (prefs.isKey(k)) Serial.printf("[storage] slot %u: stored entry has the wrong size (%u bytes)\n", s, (unsigned)prefs.getBytesLength(k));
  }
  Serial.printf("[storage] %u printers, saved order had %u entries\n", g_orderCount, (unsigned)n);
}

// The display order must contain every used slot exactly once. Repairs it if not
// (returns true when something was wrong).
bool storage_check_order() {
  bool inList[MAX_PRINTERS] = {};
  uint8_t fixed[MAX_PRINTERS], n = 0;
  bool bad = g_orderCount > MAX_PRINTERS;
  uint8_t cnt = min<uint8_t>(g_orderCount, MAX_PRINTERS);
  for (uint8_t i = 0; i < cnt; i++) {
    uint8_t s = g_order[i];
    if (s < MAX_PRINTERS && g_slots[s].used && !inList[s]) { fixed[n++] = s; inList[s] = true; }
    else bad = true;
  }
  for (uint8_t s = 0; s < MAX_PRINTERS; s++)
    if (g_slots[s].used && !inList[s]) { fixed[n++] = s; bad = true; }
  if (bad) {
    memcpy(g_order, fixed, n);
    g_orderCount = n;
    Serial.printf("[storage] display order was inconsistent, repaired (%u printers)\n", n);
  }
  return bad;
}

void storage_save_wifi() {
  backup_mark();
  if (g_demo) return;   // demo: never overwrite the real settings
  prefs.putString("ssid", g_set.ssid);
  prefs.putString("pass", g_set.pass);
  board_resync();
}

void storage_save_settings() {
  backup_mark();
  if (g_demo) return;   // demo: never overwrite the real settings
  prefs.putString("tz", g_set.tz);
  prefs.putUChar("saver", g_set.saverMin);
  prefs.putUShort("keep", g_set.finishKeepMin);
  prefs.putString("app", g_set.appName);
  // only write what changed: NVS space is small and shared with WiFi
  auto putU8 = [](const char* k, uint8_t v) { if (!prefs.isKey(k) || prefs.getUChar(k, 0) != v) prefs.putUChar(k, v); };
  putU8("saverL", g_set.saverLast);
  putU8("theme", g_set.theme);
  putU8("bright", g_set.bright);
  putU8("nmode", g_set.nightMode);
  putU8("nfrom", g_set.nightFrom);
  putU8("nto", g_set.nightTo);
  if (!prefs.isKey("sbg") || prefs.getString("sbg", "") != String(g_set.saverBg)) prefs.putString("sbg", g_set.saverBg);
  board_resync();
}

void storage_save_printer(uint8_t slot) {
  backup_mark();
  if (g_demo) return;   // demo: never overwrite the real settings
  char k[4];
  keyFor(slot, k);
  PrinterConfig c;
  uint8_t brand;
  char secret[48];
  LOCK();
  c = g_slots[slot].cfg;
  brand = g_slots[slot].brand;
  strlcpy(secret, g_slots[slot].secret, sizeof(secret));
  UNLOCK();
  prefs.putBytes(k, &c, sizeof(c));
  char bk[6];
  snprintf(bk, sizeof(bk), "k%u", slot);
  if (brand != BRAND_BAMBU) prefs.putUChar(bk, brand);
  else if (prefs.isKey(bk)) prefs.remove(bk);
  bk[0] = 'w';
  if (secret[0]) prefs.putString(bk, secret);
  else if (prefs.isKey(bk)) prefs.remove(bk);
  board_resync();
}

void storage_delete_printer(uint8_t slot) {
  if (g_demo) return;   // demo: never overwrite the real settings
  char k[6];
  keyFor(slot, k);
  prefs.remove(k);
  snprintf(k, sizeof(k), "k%u", slot);
  if (prefs.isKey(k)) prefs.remove(k);
  k[0] = 'w';
  if (prefs.isKey(k)) prefs.remove(k);
  board_resync();
}

const char* brandName(uint8_t b) {
  switch (b) {
    case BRAND_CREALITY: return "Creality";
    case BRAND_PRUSA:    return "Prusa";
    case BRAND_SNAPMAKER: return "Klipper";
    default:             return "Bambu Lab";
  }
}

// "P1S", "Creality K1C", "Prusa MK4", "Snapmaker U1", "Klipper"
void brandModelText(uint8_t brand, const char* code, char* out, size_t n) {
  const char* mn = modelName(code);
  if (brand == BRAND_BAMBU) strlcpy(out, mn[0] ? mn : "Bambu Lab", n);
  else if (brand == BRAND_SNAPMAKER) strlcpy(out, mn[0] ? mn : "Klipper", n);   // U1 names its maker itself
  else snprintf(out, n, "%s %s", brandName(brand), mn);
}

void storage_set_demo(bool on) { prefs.putBool("demo", on); }

void storage_save_ack(uint8_t slot) {
  if (g_demo) return;
  char ak[6];
  snprintf(ak, sizeof(ak), "a%u", slot);
  prefs.putULong(ak, g_ack[slot]);
  board_resync();
}

void storage_save_art(uint8_t slot) {
  backup_mark();
  if (g_demo) return;
  char k[6];
  snprintf(k, sizeof(k), "g%u", slot);
  if (g_art[slot]) prefs.putUChar(k, g_art[slot]);
  else if (prefs.isKey(k)) prefs.remove(k);
  board_resync();
}

void storage_save_order() {
  backup_mark();
  if (g_demo) return;   // demo: never overwrite the real settings
  storage_check_order();   // never store a broken list
  prefs.putBytes("order", g_order, g_orderCount);
  board_resync();
}

int printers_add(const PrinterConfig& c, uint8_t brand, const char* secret) {
  int slot = -1;
  LOCK();
  for (uint8_t i = 0; i < MAX_PRINTERS; i++) {
    if (!g_slots[i].used) { slot = i; break; }
  }
  if (slot >= 0) {
    g_slots[slot].cfg = c;
    g_slots[slot].brand = brand;
    strlcpy(g_slots[slot].secret, secret ? secret : "", sizeof(g_slots[slot].secret));
    g_slots[slot].gen++;
    g_slots[slot].used = true;
    g_state[slot] = PrinterState();
    g_order[g_orderCount++] = slot;
  }
  UNLOCK();
  if (slot >= 0) { storage_save_printer(slot); storage_save_order(); }
  return slot;
}

void printers_update(uint8_t slot, const PrinterConfig& c, uint8_t brand, const char* secret) {
  LOCK();
  g_slots[slot].cfg = c;
  strlcpy(g_slots[slot].secret, secret ? secret : "", sizeof(g_slots[slot].secret));
  if (g_slots[slot].brand != brand) g_state[slot] = PrinterState();   // other protocol: start fresh
  g_slots[slot].brand = brand;
  g_slots[slot].gen++;
  UNLOCK();
  storage_save_printer(slot);
}

void printers_remove(uint8_t slot, const char* why) {
  // logged so that a printer that "disappears" can be traced back (bug report from the field)
  Serial.printf("[storage] printer slot %u (%s) removed by: %s\n", slot, g_slots[slot].cfg.name, why ? why : "?");
  LOCK();
  g_slots[slot].used = false;
  g_slots[slot].gen++;
  g_state[slot] = PrinterState();
  uint8_t n = 0;
  for (uint8_t i = 0; i < g_orderCount; i++)
    if (g_order[i] != slot) g_order[n++] = g_order[i];
  g_orderCount = n;
  UNLOCK();
  storage_delete_printer(slot);
  storage_save_order();
  g_art[slot] = 0;
  storage_save_art(slot);
  thumb_forget(slot);
}

// ---------------------------------------------------------------------
const char* stateLabel(JobState s) {
  switch (s) {
    case ST_IDLE:    return "IDLE";
    case ST_PREPARE: return "PREPARING";
    case ST_RUNNING: return "PRINTING";
    case ST_PAUSE:   return "PAUSED";
    case ST_FINISH:  return "FINISHED";
    case ST_FAILED:  return "FAILED";
    default:         return "OFFLINE";
  }
}

bool jobActive(JobState s) { return s == ST_PREPARE || s == ST_RUNNING || s == ST_PAUSE; }

const char* modelName(const char* code) {
  static const char* const MAP[][2] = {
    { "BL-P001", "X1 Carbon" }, { "BL-P002", "X1" }, { "C13", "X1E" },
    { "C11", "P1P" }, { "C12", "P1S" }, { "N1", "A1 mini" }, { "N2S", "A1" },
    { "O1D", "H2D" }, { "O1S", "H2S" }, { "N10", "H3C" }, { "N7", "P2S" },
    // Creality board codes (the K1 family reports its name directly, e.g. "K1C")
    { "F022", "SparkX i7" }, { "F021", "K2" }, { "F012", "K2 Pro" }, { "F008", "K2 Plus" }, { "F018", "Hi" },
    { "F005", "Ender-3 V3 KE" }, { "F002", "Ender-3 V3 Plus" }, { "F001", "Ender-3 V3" },
    // Klipper (Moonraker): the U1 is recognized by its host name, everything else is generic
    { "U1", "Snapmaker U1" }, { "Klipper", "" },
  };
  if (!code || !code[0]) return "";
  for (auto& m : MAP)
    if (!strcmp(code, m[0])) return m[1];
  return code;
}

// "Benchy.gcode.3mf" -> "Benchy"
void cleanModelName(const char* in, char* out, size_t n) {
  static const char* const EXT[] = { "stl", "3mf", "gcode", "step", "stp", "obj", "amf", "ply" };
  strlcpy(out, in, n);
  bool cut = true;
  while (cut) {
    cut = false;
    char* dot = strrchr(out, '.');
    if (!dot || dot == out) break;
    for (const char* e : EXT) {
      if (strcasecmp(dot + 1, e) == 0) { *dot = 0; cut = true; break; }
    }
  }
}
