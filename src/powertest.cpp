// Power measurement on battery (Tab5), serial command "powertest", results with "powerlog".
//
// The INA226 measures the battery current, so the whole board is measured only while it
// runs from the battery alone. After "powertest" the display waits until the USB cable is
// pulled (more than 150 mA from the battery for 3 s), then steps through the states below,
// 90 s each; the first 20 s of a state are not counted (switching, settling). The results
// stay in RAM; after plugging USB in again "powerlog" prints them.
// During the test the INA226 averages 64 samples (~140 ms per reading) and is read every
// 150 ms, so short current peaks (WiFi transmissions) are included.
#if BOARD_TAB5
#include "ui.h"
#include <M5Unified.h>

struct Phase { const char* name; uint8_t bright; bool saver, off; };
static const Phase PH[] = {
  { "overview, brightness 100 %", 100, false, false },
  { "overview, brightness 70 %", 70, false, false },
  { "overview, brightness 40 %", 40, false, false },
  { "screensaver, brightness 100 %", 100, true, false },
  { "screen off (night mode)", 100, false, true },
};
#define NPH      (int)(sizeof(PH) / sizeof(PH[0]))
#define PHASE_MS 90000
#define SKIP_MS  20000

bool g_powerTest = false;              // brightness / night mode / screensaver logic paused
static int8_t   state = -2;            // -2 idle, -1 waiting for the cable to be pulled, 0.. phase, NPH done
static uint32_t tPhase, tSample, tUnplug;
static double   sumMa[NPH], sumMv[NPH], sumW[NPH];
static uint32_t cnt[NPH];
static int16_t  minMa[NPH], maxMa[NPH];
static lv_obj_t* note = nullptr;

static void meter(bool slow) {
  m5::INA226_Class::config_t cfg;
  cfg.sampling_rate = slow ? m5::INA226_Class::Sampling::Rate64 : m5::INA226_Class::Sampling::Rate16;
  cfg.bus_conversion_time = m5::INA226_Class::ConversionTime::US_1100;
  cfg.shunt_conversion_time = m5::INA226_Class::ConversionTime::US_1100;
  cfg.mode = m5::INA226_Class::Mode::ShuntAndBus;
  cfg.shunt_res = 0.005f;
  cfg.max_expected_current = 2.0f;
  M5.Power.Ina226.config(cfg);
}

static void showNote(const char* text) {
  if (note) lv_obj_delete(note);
  note = nullptr;
  if (!text) return;
  note = ui_panel(lv_layer_top(), 0, 0, S(520), S(120));
  lv_obj_center(note);
  lv_obj_set_style_border_width(note, S(2), 0);
  lv_obj_set_style_border_color(note, C_ORANGE, 0);
  lv_obj_t* l = ui_label(note, B20, C_TEXT, text);
  lv_obj_set_width(l, S(480));
  lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
  lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
  lv_obj_center(l);
}

static void enter(int8_t s) {
  state = s;
  tPhase = millis();
  if (s >= 0 && s < NPH) {
    const Phase& p = PH[s];
    board_brightness(p.bright);
    board_backlight(!p.off);
    if (p.saver) saver_preview();
    else if (saver_active()) saver_hide();
    Serial.printf("[powertest] %s\n", p.name);
  }
}

void powertest_start() {
  memset(sumMa, 0, sizeof(sumMa));
  memset(sumMv, 0, sizeof(sumMv));
  memset(sumW, 0, sizeof(sumW));
  memset(cnt, 0, sizeof(cnt));
  for (int i = 0; i < NPH; i++) { minMa[i] = INT16_MAX; maxMa[i] = INT16_MIN; }
  g_powerTest = true;
  meter(true);
  tUnplug = 0;
  ui_show_tab(TAB_PRINTERS);
  showNote("Power test: pull the USB cable now.\nThe test runs ~8 minutes.");
  state = -1;
  Serial.println("[powertest] waiting for the USB cable to be pulled");
}

void powertest_tick() {
  if (state == -2 || state == NPH) return;
  if (millis() - tSample < 150) return;
  tSample = millis();
  const float mv = M5.Power.getBatteryVoltage();
  const float ma = -M5.Power.getBatteryCurrent();   // drawn from the battery: positive
  if (state == -1) {
    if (ma > 150) {
      if (!tUnplug) tUnplug = millis();
      if (millis() - tUnplug > 3000) { showNote(nullptr); enter(0); }
    } else {
      tUnplug = 0;
    }
    return;
  }
  const uint32_t in = millis() - tPhase;
  if (in >= SKIP_MS) {
    sumMa[state] += ma;
    sumMv[state] += mv;
    sumW[state] += mv * ma / 1e6;
    cnt[state]++;
    minMa[state] = min<int16_t>(minMa[state], (int16_t)ma);
    maxMa[state] = max<int16_t>(maxMa[state], (int16_t)ma);
  }
  if (in >= PHASE_MS) {
    if (state + 1 < NPH) {
      enter(state + 1);
    } else {
      state = NPH;
      if (saver_active()) saver_hide();
      board_backlight(true);
      meter(false);
      g_powerTest = false;
      showNote("Power test finished.\nConnect USB again and send \"powerlog\".");
      Serial.println("[powertest] done");
    }
  }
}

void powertest_log() {
  if (state == -2) { Serial.println("#ERR no power test run yet"); return; }
  if (state != NPH) { Serial.printf("#ERR power test still running (step %d)\n", state); return; }
  for (int i = 0; i < NPH; i++) {
    if (!cnt[i]) continue;
    Serial.printf("#PT %-30s %6.1f mA  %5.0f mV  %5.2f W  (min %d, max %d mA, %lu readings)\n", PH[i].name,
                  sumMa[i] / cnt[i], sumMv[i] / cnt[i], sumW[i] / cnt[i], minMa[i], maxMa[i], (unsigned long)cnt[i]);
  }
  showNote(nullptr);
}
#endif
