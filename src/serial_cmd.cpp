// Commands over the USB serial port (115200 baud), mainly for documentation screenshots.
// tools/screenshot.py uses them; they can also be typed into any serial monitor.
//
//   shot [baud]   send the picture on screen (see below); with a baud rate (e.g. 921600)
//                 the transfer runs at that speed and switches back to 115200 afterwards
//   tab N         0 printers, 1 filament, 2 history, 3 settings
//   detail N      open the detail page of printer slot N   (close: back to the grid)
//   close         close the detail page / screensaver
//   filament N    filament page of printer slot N
//   saver         show the screensaver
//   add / name    open the add-printer sheet / the dashboard name sheet
//   edit N        open the printer form of slot N
//   addprinter B IP NAME   add a printer without the form (B: 0 Bambu Lab, 1 Creality)
//   remove N      remove printer slot N
//   theme N       look (0 Bambu Lab, 1 White, 2 Prusa, 3 Colorful), restarts
//   set K V       bright 40-100, nmode 0-2, nfrom / nto hour, sbg file ("-" = standard, "*" = random),
//                 tz POSIX time zone (e.g. JST-9)
//   sdnew P / sdput P B64   write a file on the SD card (P like /backgrounds/x.jpg), in base64 pieces
//   backup        write the SD backup now
//   tap X Y [ms]  simulated finger press at X, Y (screen pixels, default 120 ms)
//   mem           free memory and the lowest free stack of the UI task so far
//   power         battery voltage, current and level (Tab5)
//   probe         Tab5: charging off for 1 s, battery voltage every 50 ms (battery present?)
//   charge [on|off|auto|limit S T]  Tab5: charge limit (battery kept at 70-80 % on USB):
//                 state; on / off switches the charger by hand (test), auto back to the limit,
//                 limit S T stop at S %, start again at T % (until restart)
//   powertest     Tab5: power measurement on battery (pull USB when asked), ~8 min
//   powerlog      Tab5: results of the power measurement
//   stall         main loop watch: display transfer counters, last stop of the main loop
//   bench         10 full-screen redraws: time per redraw
//   ppa 0|1       Tab5 test: rotate with the CPU instead of the PPA (as after a lost PPA copy)
//   ppastress S [H [P]]  Tab5 test: S seconds of PPA copies of random strips (H rows high;
//                 P 0 anywhere, 1 crossing a multiple of 16 rows, 2 inside one 16-row band,
//                 3 whole 16-row bands, 4 any height but 6 and 7); restarts after a lost copy
//   xferlose      Tab5 test: ignore the next "transfer done" interrupt (the wait gives up after 200 ms)
//   stalltest     Tab5 test: stop the main loop; the watch restarts the board after 20 s
//   thumb N       the large preview image of printer slot N as hex lines (#THUMB w h, #H..., #THUMB-END)
//   demo 1|0      switch test mode on / off (restarts)
//   docs 1|0      plain top bar (name "Open Deck", no TEST MODE mark) until restart
//   hold N        test mode: stop cycling, printer i shows state (i + N) % 8; "hold -1" cycles again
//
// Screenshot format: text lines, so log lines of other tasks in between do no harm.
//   #SHOT-BEGIN <w> <h> <bytes> <parts>
//   #S<part hex>,<crc32 hex>,<base64>   ... packed pixels, RGB565 little endian
//   #SHOT-END
// Then the display waits for "part N" (send a damaged part again) or "done".
// Packing (per 16-bit pixel): header byte h < 128 -> h+1 literal pixels follow;
// h >= 128 -> the next pixel repeats h-126 times (2..129).
#include "ui.h"
#include <mbedtls/base64.h>
#include <esp_rom_crc.h>
#include <esp_heap_caps.h>

#if BOARD_TAB5
// Tab5 (USB Serial/JTAG): bytes that reached the chip before Serial.begin() leave their
// "packet received" flag cleared by begin(). Then the receive interrupt never comes again
// and nothing is read. In that state the bytes are taken from the hardware here; after
// that the interrupt works again.
#include <hal/usb_serial_jtag_ll.h>
static uint8_t  stuckBuf[64];
static uint32_t stuckLen = 0, stuckPos = 0;
static int rxByte() {
  if (stuckPos < stuckLen) return stuckBuf[stuckPos++];
  int c = Serial.read();
  if (c >= 0) return c;
  if (usb_serial_jtag_ll_rxfifo_data_available() &&
      !(usb_serial_jtag_ll_get_intraw_mask() & USB_SERIAL_JTAG_INTR_SERIAL_OUT_RECV_PKT)) {
    stuckLen = usb_serial_jtag_ll_read_rxfifo(stuckBuf, sizeof(stuckBuf));
    stuckPos = 0;
    if (stuckPos < stuckLen) return stuckBuf[stuckPos++];
  }
  return -1;
}
#else
static int rxByte() { return Serial.read(); }
#endif

// The picture is packed on the fly into 360-byte parts (no big buffer: PSRAM can be
// nearly full with 8 printers). Each part goes out as one text line with its CRC.
#define PART_BYTES 360

struct PartWriter {
  int      want;          // -1: send every part, otherwise only this one
  size_t   part = 0, fill = 0, total = 0;
  uint8_t  buf[PART_BYTES];
  void flush() {
    if (!fill) return;
    if (want < 0 || (size_t)want == part) {
      char line[32 + PART_BYTES * 4 / 3 + 8];
      size_t outLen = 0;
      int h = snprintf(line, sizeof(line), "#S%x,%08lx,", (unsigned)part, (unsigned long)esp_rom_crc32_le(0, buf, fill));
      mbedtls_base64_encode((unsigned char*)line + h, sizeof(line) - h - 1, &outLen, buf, fill);
      line[h + outLen] = '\n';
      Serial.write((const uint8_t*)line, h + outLen + 1);   // one write: stays one line
    }
    part++;
    fill = 0;
  }
  void put(uint8_t b) {
    buf[fill++] = b;
    total++;
    if (fill == PART_BYTES) flush();
  }
};

static void packPixels(const uint16_t* px, size_t n, PartWriter& w) {
  size_t i = 0;
  while (i < n) {
    size_t run = 1;
    while (i + run < n && run < 129 && px[i + run] == px[i]) run++;
    if (run >= 2) {
      w.put((uint8_t)(run + 126));
      w.put(px[i] & 0xFF);
      w.put(px[i] >> 8);
      i += run;
      continue;
    }
    // literal block until the next repeat (or 128 pixels)
    size_t start = i, len = 0;
    while (i < n && len < 128 && !(i + 1 < n && px[i + 1] == px[i])) { i++; len++; }
    if (!len) { i++; len = 1; }
    w.put((uint8_t)(len - 1));
    for (size_t k = 0; k < len; k++) {
      w.put(px[start + k] & 0xFF);
      w.put(px[start + k] >> 8);
    }
  }
  w.flush();
}

static size_t sendParts(int want) {
  PartWriter w;
  w.want = want;
  packPixels(board_screen_pixels(), (size_t)SCREEN_W * SCREEN_H, w);
  return w.total;
}

// The UI stays frozen until the PC says "done" (or 10 s pass), so damaged parts can be
// requested again ("part N") from exactly the same picture.
static void sendShot(int baud) {
  lv_refr_now(nullptr);   // make sure the screen is up to date
  // optional faster transfer: switch the baud rate, the PC follows
  bool fast = baud >= 230400 && baud <= 2000000;
  if (fast) {
    Serial.printf("#SHOT-BAUD %d\n", baud);
    Serial.flush();
    Serial.updateBaudRate(baud);
    delay(150);   // time for the PC to switch
  }
  PartWriter count;       // first pass: size only
  count.want = -2;
  packPixels(board_screen_pixels(), (size_t)SCREEN_W * SCREEN_H, count);
  Serial.printf("#SHOT-BEGIN %d %d %u %u\n", SCREEN_W, SCREEN_H, (unsigned)count.total, (unsigned)count.part);
  sendParts(-1);
  Serial.println("#SHOT-END");
  char line[24];
  uint8_t len = 0;
  uint32_t until = millis() + 10000;
  while (millis() < until) {
    loop_watch_feed();   // a slow transfer is no stopped loop
    int ci = rxByte();
    if (ci < 0) { delay(2); continue; }
    char c = (char)ci;
    if (c == '\r') continue;
    if (c != '\n') { if (len < sizeof(line) - 1) line[len++] = c; continue; }
    line[len] = 0;
    len = 0;
    if (!strcmp(line, "done")) break;
    if (!strncmp(line, "part ", 5)) { sendParts(atoi(line + 5)); until = millis() + 10000; }
  }
  Serial.println("#OK done");
  if (fast) {
    Serial.flush();
    Serial.updateBaudRate(115200);
  }
}

#include <stdio.h>
static void runCommand(char* cmd) {
  char* arg = strchr(cmd, ' ');
  int n = -1;
  if (arg) { *arg++ = 0; n = atoi(arg); }
  bool slotOk = n >= 0 && n < MAX_PRINTERS && g_snapUsed[n];
  if (!strcmp(cmd, "shot")) { sendShot(n); return; }
  if (!strcmp(cmd, "tab") && n >= 0 && n <= TAB_SETTINGS) { detail_close(); ui_show_tab((Tab)n); }
  else if (!strcmp(cmd, "detail") && slotOk) detail_open(n);
  else if (!strcmp(cmd, "filament") && slotOk) { detail_close(); ui_show_filament(n); }
  else if (!strcmp(cmd, "close")) {   // detail page, screensaver and any open sheet or dialog
    detail_close();
    if (saver_active()) saver_hide();
    lv_obj_clean(lv_layer_top());
  }
  else if (!strcmp(cmd, "saver")) saver_preview();
  else if (!strcmp(cmd, "add")) setup_add_printer_open();
  else if (!strcmp(cmd, "edit") && slotOk) setup_printer_form(n, nullptr);
  else if (!strcmp(cmd, "addprinter") && arg) {   // addprinter <brand> <ip> <name>  (testing)
    PrinterConfig c = {};
    int brand = 0;
    char ip[16] = "", name[32] = "";
    if (sscanf(arg, "%d %15s %31[^\n]", &brand, ip, name) < 3 || brand < 0 || brand >= BRAND_COUNT) {
      Serial.println("#ERR usage: addprinter <brand 0|1> <ip> <name>");
      return;
    }
    strlcpy(c.ip, ip, sizeof(c.ip));
    strlcpy(c.name, name, sizeof(c.name));
    printers_add(c, (uint8_t)brand);
    ui_rebuild_printers();
  } else if (!strcmp(cmd, "theme") && n >= 0 && n < THEME_COUNT) {   // theme N: save + restart
    g_set.theme = n;
    storage_save_settings();
    Serial.println("#OK restarting");
    delay(100);
    ESP.restart();
  } else if (!strcmp(cmd, "set") && arg) {   // set bright|nmode|nfrom|nto|sbg|tz <value>
    char key[12] = "", val[40] = "";
    sscanf(arg, "%11s %39[^\n]", key, val);
    if (!strcmp(key, "bright")) g_set.bright = atoi(val);
    else if (!strcmp(key, "nmode")) g_set.nightMode = atoi(val);
    else if (!strcmp(key, "nfrom")) g_set.nightFrom = atoi(val);
    else if (!strcmp(key, "nto")) g_set.nightTo = atoi(val);
    else if (!strcmp(key, "sbg")) strlcpy(g_set.saverBg, strcmp(val, "-") ? val : "", sizeof(g_set.saverBg));
    else if (!strcmp(key, "tz")) { strlcpy(g_set.tz, val, sizeof(g_set.tz)); setenv("TZ", g_set.tz, 1); tzset(); }
    else { Serial.println("#ERR unknown setting"); return; }
    storage_save_settings();
  } else if ((!strcmp(cmd, "sdnew") || !strcmp(cmd, "sdput")) && arg) {   // sdnew <path> / sdput <path> <base64>
    char path[64] = "", b64[400] = "";
    sscanf(arg, "%63s %399s", path, b64);
    char full[80];
    snprintf(full, sizeof(full), "/sd%s", path);
    FILE* f = fopen(full, !strcmp(cmd, "sdnew") ? "wb" : "ab");
    if (!f) { Serial.println("#ERR cannot open"); return; }
    if (b64[0]) {
      uint8_t bin[300];
      size_t bl = 0;
      mbedtls_base64_decode(bin, sizeof(bin), &bl, (const unsigned char*)b64, strlen(b64));
      fwrite(bin, 1, bl, f);
    }
    fclose(f);
  } else if (!strcmp(cmd, "scroll")) {   // scroll Y: scroll the page content
    lv_obj_scroll_to_y(ui_content(), n < 0 ? 0 : n, LV_ANIM_OFF);
  } else if (!strcmp(cmd, "backup")) {
    backup_write();
  } else if (!strcmp(cmd, "sdcat") && arg) {   // sdcat <path>: print a text file (without passwords)
    char full[80];
    snprintf(full, sizeof(full), "/sd%s", arg);
    size_t len;
    uint8_t* t = sd_read(full, len, 32768);
    if (!t) { Serial.println("#ERR not found"); return; }
    for (char* l = strtok((char*)t, "\n"); l; l = strtok(nullptr, "\n"))
      if (!strstr(l, "\"pass\"") && !strstr(l, "\"code\"") && !strstr(l, "\"secret\"") && !strstr(l, "\"serial\""))
        Serial.printf("#T %s\n", l);
    free(t);
  } else if (!strcmp(cmd, "check") && arg) {   // check <ip>: is a Creality / Prusa printer there?
    discover_check(arg);
  } else if (!strcmp(cmd, "remove") && slotOk) {
    printers_remove(n, "serial command");
    ui_rebuild_printers();
  }
  else if (!strcmp(cmd, "tap") && arg) {   // tap X Y [ms]
    int x = 0, y = 0, ms = 120;
    sscanf(arg, "%d %d %d", &x, &y, &ms);
    board_fake_touch(x, y, ms);
  }
  else if (!strcmp(cmd, "thumb") && slotOk) {   // thumb N: large preview image as hex lines (B, G, R, A)
    const lv_image_dsc_t& d = g_thL[n];
    if (!g_hasThumb[n] || !d.data) { Serial.println("#ERR no preview image"); return; }
    Serial.printf("#THUMB %u %u\n", (unsigned)d.header.w, (unsigned)d.header.h);
    static const char* hx = "0123456789abcdef";
    char line[2 + 256 + 2];
    const size_t total = (size_t)d.header.w * d.header.h * 4;
    for (size_t i = 0; i < total; i += 128) {
      int k = 0;
      line[k++] = '#'; line[k++] = 'H';
      for (size_t j = i; j < i + 128 && j < total; j++) { line[k++] = hx[d.data[j] >> 4]; line[k++] = hx[d.data[j] & 15]; }
      line[k++] = '\n';
      Serial.write((const uint8_t*)line, k);
    }
    Serial.println("#THUMB-END");
  }
  else if (!strcmp(cmd, "power")) {   // battery: voltage, current, level
    BoardPower pw = {};
    if (!board_power(pw)) { Serial.println("#ERR no battery measurement on this board"); return; }
    Serial.printf("#POWER %d mV, %d mA, %d %%, battery %d, charging %d, external %d\n", pw.mv, pw.ma, pw.percent,
                  pw.battery, pw.charging, pw.external);
  }
#if BOARD_TAB5
  else if (!strcmp(cmd, "probe")) { void board_power_probe(); board_power_probe(); }
  else if (!strcmp(cmd, "charge")) { void board_charge_cmd(const char*); board_charge_cmd(arg); }
  else if (!strcmp(cmd, "powertest")) { void powertest_start(); powertest_start(); }
  else if (!strcmp(cmd, "xferlose")) { void board_xfer_drop_next(); board_xfer_drop_next(); }
  else if (!strcmp(cmd, "ppastress") && arg) {   // ppastress SECONDS [HEIGHT [PLACE]], see board_ppa_stress()
    void board_ppa_stress(uint32_t, int, int);
    int sec = 0, h = 0, place = 0;
    sscanf(arg, "%d %d %d", &sec, &h, &place);
    board_ppa_stress(sec, h, place);
  }
  else if (!strcmp(cmd, "ppa") && arg) { void board_ppa_enable(bool); board_ppa_enable(atoi(arg) != 0); }
  else if (!strcmp(cmd, "stalltest")) {   // stop the main loop on purpose: the watch restarts after 20 s
    Serial.println("#OK stalltest (no further answers; restart in ~20 s)");
    for (;;) delay(100);
  }
  else if (!strcmp(cmd, "powerlog")) { void powertest_log(); powertest_log(); }
#endif
  else if (!strcmp(cmd, "stall")) loop_watch_info();
  else if (!strcmp(cmd, "bench")) redraw_bench("full");
  else if (!strcmp(cmd, "name")) settings_name_edit();
  else if (!strcmp(cmd, "mem")) {
    Serial.printf("#MEM internal %u (largest %u), PSRAM %u (largest %u), loop stack free %u\n",
                  heap_caps_get_free_size(MALLOC_CAP_INTERNAL), heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
                  heap_caps_get_free_size(MALLOC_CAP_SPIRAM), heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM),
                  (unsigned)uxTaskGetStackHighWaterMark(nullptr));
  }
  else if (!strcmp(cmd, "docs")) { g_docShots = n != 0; ui_rebuild_printers(); }
  else if (!strcmp(cmd, "hold") && g_demo) demo_hold(n);
  else if (!strcmp(cmd, "demo") && (n == 0 || n == 1)) {
    storage_set_demo(n == 1);
    Serial.println("#OK restarting");
    delay(100);
    ESP.restart();
  } else {
    Serial.printf("#ERR unknown command '%s'\n", cmd);
    return;
  }
  Serial.printf("#OK %s\n", cmd);
}

void serial_cmd_poll() {
  static char line[480];   // long enough for "sdput" lines
  static uint16_t len = 0;
  int ci;
  while ((ci = rxByte()) >= 0) {
    char c = (char)ci;
    if (c == '\r') continue;
    if (c == '\n') {
      line[len] = 0;
      if (len) runCommand(line);
      len = 0;
    } else if (len < sizeof(line) - 1) {
      line[len++] = c;
    }
  }
}
