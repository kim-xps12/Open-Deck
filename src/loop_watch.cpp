// Watch on the main loop.
//
// loop() counts its rounds (g_loopBeat) and marks what it is doing (g_loopStage, see
// board.h). A separate task (core 0) checks the count twice a second. When it has not
// changed for LOOP_STALL_MS, the screen is frozen and nothing answers, so the task writes
// what the loop was doing into RAM that survives a restart (stage, holder of the shared
// lock, display transfer counters), prints it and restarts the board. The next start
// prints the record ("Last stop of the main loop: ...") and the serial command "stall"
// shows it until the next power-off.
//
// Long but normal work in the loop: firmware update over WiFi (the watch pauses) and
// screenshots over USB (loop_watch_feed() in the transfer loop).
// Active on the M5Stack Tab5 (LOOP_WATCH in board.h).
#include "model.h"
#include <esp_attr.h>
#include <esp_system.h>
#include <freertos/task.h>

volatile uint32_t g_loopBeat = 0;
volatile uint8_t  g_loopStage = LS_START;

#if LOOP_WATCH
#define LOOP_STALL_MS 20000
#define REC_MAGIC     0x57415443u   // "WATC"

struct StallRecord {
  uint32_t magic;
  uint32_t count;        // stops since power-on (counts across restarts)
  uint32_t uptimeS;      // when the last one happened
  uint32_t silentMs;     // how long the loop had not moved
  uint8_t  stage;
  char     lockHolder[16];
  char     board[200];
};
static __NOINIT_ATTR StallRecord rec;   // kept over esp_restart(), garbage after power-on
static volatile bool paused = false;
static volatile uint32_t fed = 0;

static const char* stageName(uint8_t s) {
  static const char* const N[] = { "start", "LVGL (drawing, events)", "waiting for a display transfer",
                                   "serial commands", "UI update (ui_tick)", "test mode step", "log output",
                                   "firmware update", "pause between rounds", "touch read (I2C)",
                                   "battery read (I2C)" };
  return s < sizeof(N) / sizeof(N[0]) ? N[s] : "?";
}

static bool recValid() {
  return rec.magic == REC_MAGIC && rec.stage < 16 && rec.count < 100000 &&
         memchr(rec.board, 0, sizeof(rec.board)) && memchr(rec.lockHolder, 0, sizeof(rec.lockHolder));
}

void loop_watch_feed() { fed++; }
void loop_watch_pause(bool on) { paused = on; fed++; }

static void watchTask(void*) {
  uint32_t lastBeat = g_loopBeat, lastFed = fed, since = millis();
  for (;;) {
    vTaskDelay(pdMS_TO_TICKS(500));
    const uint32_t b = g_loopBeat, f = fed;
    if (b != lastBeat || f != lastFed || paused) {
      lastBeat = b;
      lastFed = f;
      since = millis();
      continue;
    }
    const uint32_t silent = millis() - since;
    if (silent < LOOP_STALL_MS) continue;

    // the loop has stopped: keep what it was doing, then restart
    const uint32_t count = recValid() ? rec.count + 1 : 1;
    memset(&rec, 0, sizeof(rec));
    rec.count = count;
    rec.uptimeS = millis() / 1000;
    rec.silentMs = silent;
    rec.stage = g_loopStage;
    TaskHandle_t h = g_mtx ? xSemaphoreGetMutexHolder(g_mtx) : nullptr;
    strlcpy(rec.lockHolder, h ? pcTaskGetName(h) : "-", sizeof(rec.lockHolder));
    board_diag(rec.board, sizeof(rec.board));
    rec.magic = REC_MAGIC;
    // printing can wait up to ~2 s when USB is busy; the record is already safe
    Serial.printf("\n[watch] main loop stopped for %lu s while: %s; lock held by: %s; %s. Restarting.\n",
                  (unsigned long)(silent / 1000), stageName(rec.stage), rec.lockHolder, rec.board);
    delay(300);   // let the USB interrupt send it
    esp_restart();
  }
}

// printed once at start, after the reset reason
void loop_watch_boot_report() {
  if (esp_reset_reason() == ESP_RST_POWERON || esp_reset_reason() == ESP_RST_BROWNOUT || !recValid()) {
    memset(&rec, 0, sizeof(rec));   // fresh RAM content is random
    return;
  }
  Serial.printf("Last stop of the main loop (%lu since power-on): after %lu s running, %lu s without a round, while: %s; "
                "lock held by: %s; %s\n", (unsigned long)rec.count, (unsigned long)rec.uptimeS,
                (unsigned long)(rec.silentMs / 1000), stageName(rec.stage), rec.lockHolder, rec.board);
}

void loop_watch_start() {
  xTaskCreatePinnedToCore(watchTask, "loopwatch", 4096, nullptr, 5, nullptr, 0);
}

void loop_watch_info() {
  char d[200];
  board_diag(d, sizeof(d));
  Serial.printf("#STALL uptime %lu s, loop rounds %lu, now: %s; %s\n", (unsigned long)(millis() / 1000),
                (unsigned long)g_loopBeat, stageName(g_loopStage), d);
  if (recValid())
    Serial.printf("#STALL last stop (%lu since power-on): after %lu s running, %lu s silent, while: %s; lock held by: %s; %s\n",
                  (unsigned long)rec.count, (unsigned long)rec.uptimeS, (unsigned long)(rec.silentMs / 1000),
                  stageName(rec.stage), rec.lockHolder, rec.board);
  else
    Serial.println("#STALL no stop of the main loop since power-on");
}
#else
void loop_watch_feed() {}
void loop_watch_pause(bool) {}
void loop_watch_boot_report() {}
void loop_watch_start() {}
void loop_watch_info() { Serial.println("#STALL the main loop watch is not used on this board"); }
#endif
