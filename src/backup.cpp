// Backup of printers and settings on the SD card: /sd/opendeck/backup.json
//  - written automatically a few seconds after printers or settings change
//  - "Restore" in the settings writes it back (new display, after a firmware erase ...)
//  - at start: printers that are in the backup but missing on the display are offered
//    for restoring (protects against the rare case of a lost printer entry)
// The file contains the WiFi password and the printers' access codes / passwords in
// plain text: keep the card at home.
#include "ui.h"
#include <ArduinoJson.h>
#include <Preferences.h>

#define BACKUP_PATH "/sd/opendeck/backup.json"

static uint32_t dirtyAt = 0;

bool backup_write() {
  if (!sd_ok() || g_demo) return false;
  JsonDocument doc;
  doc["version"] = 1;
  time_t now = time(nullptr);
  doc["saved"] = now > 1700000000 ? (uint32_t)now : 0;   // 0: clock not set yet
  JsonObject s = doc["settings"].to<JsonObject>();
  s["ssid"] = g_set.ssid;
  s["pass"] = g_set.pass;
  s["tz"] = g_set.tz;
  s["saver"] = g_set.saverMin;
  s["saverLast"] = g_set.saverLast;
  s["app"] = g_set.appName;
  s["theme"] = g_set.theme;
  s["bright"] = g_set.bright;
  s["nmode"] = g_set.nightMode;
  s["nfrom"] = g_set.nightFrom;
  s["nto"] = g_set.nightTo;
  s["sbg"] = g_set.saverBg;
  JsonArray order = doc["order"].to<JsonArray>();
  JsonArray arr = doc["printers"].to<JsonArray>();
  LOCK();
  for (uint8_t i = 0; i < g_orderCount; i++) order.add(g_order[i]);
  for (uint8_t i = 0; i < MAX_PRINTERS; i++) {
    if (!g_slots[i].used) continue;
    const PrinterConfig& c = g_slots[i].cfg;
    JsonObject p = arr.add<JsonObject>();
    p["slot"] = i;
    p["name"] = c.name;
    p["ip"] = c.ip;
    p["serial"] = c.serial;
    p["code"] = c.code;
    p["model"] = c.model;
    p["brand"] = g_slots[i].brand;
    p["secret"] = g_slots[i].secret;
    p["pic"] = g_art[i];
  }
  UNLOCK();
  String out;
  serializeJsonPretty(doc, out);
  bool ok = sd_write(BACKUP_PATH, (const uint8_t*)out.c_str(), out.length());
  Serial.printf("[backup] %s (%u printers)\n", ok ? "saved" : "FAILED", (unsigned)arr.size());
  return ok;
}

void backup_mark() { dirtyAt = millis() | 1; }

void backup_tick() {
  static bool dated = false;   // once the clock is set: write a backup with a date
  if (!dated && time(nullptr) > 1700000000) {
    dated = true;
    if (sd_ok() && !g_demo) backup_mark();
  }
  if (dirtyAt && millis() - dirtyAt > 5000) {
    dirtyAt = 0;
    backup_write();
  }
}

static bool readBackup(JsonDocument& doc) {
  size_t len;
  uint8_t* buf = sd_read(BACKUP_PATH, len, 64 * 1024);
  if (!buf) return false;
  bool ok = !deserializeJson(doc, (const char*)buf, len) && doc["version"] == 1;
  free(buf);
  return ok;
}

void backup_info(char* out, size_t n) {
  JsonDocument doc;
  if (!readBackup(doc)) { strlcpy(out, "No backup yet - it is made automatically when you\nchange printers or settings.", n); return; }
  time_t t = doc["saved"] | 0;
  char when[32] = "";
  if (t > 1700000000) {
    struct tm tm;
    localtime_r(&t, &tm);
    strftime(when, sizeof(when), " from %d.%m.%Y %H:%M", &tm);
  }
  snprintf(out, n, "Backup%s: %u printer(s) and all settings. Contains the WiFi password and access codes.", when,
           (unsigned)doc["printers"].size());
}

// write one printer of the backup into the slot (NVS + memory)
static void restorePrinter(JsonObjectConst p) {
  uint8_t slot = p["slot"] | 255;
  if (slot >= MAX_PRINTERS) return;
  PrinterConfig c = {};
  strlcpy(c.name, p["name"] | "", sizeof(c.name));
  strlcpy(c.ip, p["ip"] | "", sizeof(c.ip));
  strlcpy(c.serial, p["serial"] | "", sizeof(c.serial));
  strlcpy(c.code, p["code"] | "", sizeof(c.code));
  strlcpy(c.model, p["model"] | "", sizeof(c.model));
  LOCK();
  g_slots[slot].cfg = c;
  g_slots[slot].brand = p["brand"] | 0;
  strlcpy(g_slots[slot].secret, p["secret"] | "", sizeof(g_slots[slot].secret));
  g_slots[slot].used = true;
  g_slots[slot].gen++;
  g_art[slot] = p["pic"] | 0;
  bool inOrder = false;
  for (uint8_t i = 0; i < g_orderCount; i++) if (g_order[i] == slot) inOrder = true;
  if (!inOrder && g_orderCount < MAX_PRINTERS) g_order[g_orderCount++] = slot;
  UNLOCK();
  storage_save_printer(slot);
  storage_save_art(slot);
}

bool backup_restore() {
  JsonDocument doc;
  if (!readBackup(doc)) return false;
  JsonObjectConst s = doc["settings"];
  strlcpy(g_set.ssid, s["ssid"] | g_set.ssid, sizeof(g_set.ssid));
  strlcpy(g_set.pass, s["pass"] | g_set.pass, sizeof(g_set.pass));
  strlcpy(g_set.tz, s["tz"] | g_set.tz, sizeof(g_set.tz));
  strlcpy(g_set.appName, s["app"] | g_set.appName, sizeof(g_set.appName));
  strlcpy(g_set.saverBg, s["sbg"] | "", sizeof(g_set.saverBg));
  g_set.saverMin = s["saver"] | g_set.saverMin;
  g_set.saverLast = s["saverLast"] | g_set.saverLast;
  g_set.theme = s["theme"] | g_set.theme;
  g_set.bright = s["bright"] | g_set.bright;
  g_set.nightMode = s["nmode"] | g_set.nightMode;
  g_set.nightFrom = s["nfrom"] | g_set.nightFrom;
  g_set.nightTo = s["nto"] | g_set.nightTo;
  storage_save_wifi();
  storage_save_settings();
  // printers: exactly the ones of the backup
  for (uint8_t i = 0; i < MAX_PRINTERS; i++)
    if (g_slots[i].used) printers_remove(i, "restore from SD backup");
  for (JsonObjectConst p : doc["printers"].as<JsonArrayConst>()) restorePrinter(p);
  // display order
  LOCK();
  uint8_t n = 0;
  for (JsonVariantConst v : doc["order"].as<JsonArrayConst>()) {
    uint8_t sl = v | 255;
    if (sl < MAX_PRINTERS && g_slots[sl].used && n < MAX_PRINTERS) g_order[n++] = sl;
  }
  if (n) g_orderCount = n;
  UNLOCK();
  storage_save_order();
  Serial.println("[backup] restored");
  return true;
}

// ---- missing printers at start ----
static JsonDocument* missingDoc = nullptr;
static void restoreMissing(void*) {
  int n = 0;
  for (JsonObjectConst p : (*missingDoc)["printers"].as<JsonArrayConst>()) {
    uint8_t slot = p["slot"] | 255;
    if (slot < MAX_PRINTERS && !g_slots[slot].used) { restorePrinter(p); n++; }
  }
  delete missingDoc;
  missingDoc = nullptr;
  Serial.printf("[backup] %d missing printer(s) restored\n", n);
  ui_rebuild_printers();
  ui_toast("Printers restored from the SD card");
}
static void keepMissing(void*) {
  delete missingDoc;
  missingDoc = nullptr;
  backup_write();   // the user does not want them: the backup follows
}

void backup_check_missing() {
  if (!sd_ok() || g_demo) return;
  JsonDocument* doc = new JsonDocument();
  if (!readBackup(*doc)) {   // first start with a card: make the first backup
    delete doc;
    if (g_orderCount) backup_write();
    return;
  }
  char names[128] = "";
  int n = 0;
  for (JsonObjectConst p : (*doc)["printers"].as<JsonArrayConst>()) {
    uint8_t slot = p["slot"] | 255;
    if (slot < MAX_PRINTERS && !g_slots[slot].used) {
      if (n++) strlcat(names, ", ", sizeof(names));
      strlcat(names, p["name"] | "?", sizeof(names));
    }
  }
  if (!n) { delete doc; return; }
  Serial.printf("[backup] %d printer(s) of the backup are missing: %s\n", n, names);
  missingDoc = doc;
  static char text[220];
  snprintf(text, sizeof(text), "%s in the SD card backup but not on the display: %s. Restore?",
           n == 1 ? "This printer is" : "These printers are", names);
  ui_confirm2("Missing printers", text, "Restore", C_GREEN, restoreMissing, keepMissing, nullptr);
}
