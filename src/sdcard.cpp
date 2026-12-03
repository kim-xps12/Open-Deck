// microSD card (optional), mounted as FAT at /sd.
// 7" board: SPI on GPIO 11 (MOSI), 12 (SCK), 13 (MISO); the chip select is on the CH422G IO
// expander, so it is held low for the whole time and the SPI driver runs without a CS pin.
// Tab5: SPI on GPIO 44 (MOSI), 43 (SCK), 39 (MISO), 42 (CS).
//   /sd/backgrounds/*.jpg   own screensaver backgrounds (shown dimmed behind the clock)
//   /sd/opendeck/cache/     preview images of print jobs (no download after a restart)
//   /sd/opendeck/backup.json  printers + settings (Settings > SD card)
#include "model.h"
#include "board.h"
#include <esp_vfs_fat.h>
#include <sdmmc_cmd.h>
#include <driver/sdspi_host.h>
#include <sys/stat.h>
#include <dirent.h>
#include <esp_heap_caps.h>

static bool     mounted = false;
static sdmmc_card_t* card = nullptr;

bool sd_ok() { return mounted; }

#if BOARD_TAB5   // Tab5: SPI mode on the card slot's pins, with its own chip select
#define SD_MOSI 44
#define SD_MISO 39
#define SD_SCK  43
#define SD_CS   GPIO_NUM_42
#else
#define SD_MOSI 11
#define SD_MISO 13
#define SD_SCK  12
#define SD_CS   GPIO_NUM_NC   // chip select is on the IO expander (held low)
#endif

bool sd_mount() {
  board_sd_select(true);
  spi_bus_config_t bus = {};
  bus.mosi_io_num = SD_MOSI;
  bus.miso_io_num = SD_MISO;
  bus.sclk_io_num = SD_SCK;
  bus.quadwp_io_num = -1;
  bus.quadhd_io_num = -1;
  bus.max_transfer_sz = 4096;   // small DMA buffers: internal RAM is needed for the printer connections
  if (spi_bus_initialize(SPI2_HOST, &bus, SPI_DMA_CH_AUTO) != ESP_OK) {
    Serial.println("[sd] SPI bus init failed");
    return false;
  }
  sdmmc_host_t host = SDSPI_HOST_DEFAULT();
  host.slot = SPI2_HOST;
  host.max_freq_khz = 20000;
  sdspi_device_config_t slot = SDSPI_DEVICE_CONFIG_DEFAULT();
  slot.gpio_cs = SD_CS;
  slot.host_id = SPI2_HOST;
  esp_vfs_fat_sdmmc_mount_config_t mc = {};
  mc.format_if_mount_failed = false;   // never wipe a card
  mc.max_files = 2;
  mc.allocation_unit_size = 16 * 1024;
  esp_err_t e = esp_vfs_fat_sdspi_mount("/sd", &host, &slot, &mc, &card);
  if (e != ESP_OK) {
    Serial.printf("[sd] no card (%s)\n", esp_err_to_name(e));
    spi_bus_free(SPI2_HOST);
    board_sd_select(false);
    return false;
  }
  mounted = true;
  mkdir("/sd/opendeck", 0777);
  mkdir("/sd/opendeck/cache", 0777);
  mkdir("/sd/backgrounds", 0777);
  Serial.printf("[sd] card mounted: %s, %llu MB\n", card->cid.name,
                (unsigned long long)card->csd.capacity * card->csd.sector_size / (1024 * 1024));
  return true;
}

// whole file into PSRAM (caller frees); nullptr if missing or larger than maxLen
uint8_t* sd_read(const char* path, size_t& len, size_t maxLen) {
  len = 0;
  if (!mounted) return nullptr;
  FILE* f = fopen(path, "rb");
  if (!f) return nullptr;
  fseek(f, 0, SEEK_END);
  long n = ftell(f);
  fseek(f, 0, SEEK_SET);
  uint8_t* buf = nullptr;
  if (n > 0 && (size_t)n <= maxLen) {
    buf = (uint8_t*)heap_caps_malloc(n + 1, MALLOC_CAP_SPIRAM);
    if (buf && fread(buf, 1, n, f) == (size_t)n) { len = n; buf[n] = 0; }
    else { free(buf); buf = nullptr; }
  }
  fclose(f);
  return buf;
}

bool sd_write(const char* path, const uint8_t* data, size_t len) {
  if (!mounted) return false;
  char tmp[128];
  snprintf(tmp, sizeof(tmp), "%s.tmp", path);
  FILE* f = fopen(tmp, "wb");
  if (!f) return false;
  bool ok = fwrite(data, 1, len, f) == len;
  ok = (fclose(f) == 0) && ok;
  if (ok) { remove(path); ok = rename(tmp, path) == 0; }   // replace only a complete file
  if (!ok) remove(tmp);
  return ok;
}

// names of the .jpg files in /sd/backgrounds (sorted), returns the count
int sd_list_backgrounds(char names[][40], int max) {
  if (!mounted) return 0;
  DIR* d = opendir("/sd/backgrounds");
  if (!d) return 0;
  int n = 0;
  struct dirent* e;
  while ((e = readdir(d)) && n < max) {
    const char* dot = strrchr(e->d_name, '.');
    if (!dot || (strcasecmp(dot, ".jpg") && strcasecmp(dot, ".jpeg"))) continue;
    if (e->d_name[0] == '.') continue;
    strlcpy(names[n++], e->d_name, 40);
  }
  closedir(d);
  for (int i = 0; i < n; i++)   // sort by name
    for (int j = i + 1; j < n; j++)
      if (strcasecmp(names[j], names[i]) < 0) { char t[40]; strcpy(t, names[i]); strcpy(names[i], names[j]); strcpy(names[j], t); }
  return n;
}

// "1.8 GB card, 1.7 GB free  ·  12 preview images cached"
void sd_info(char* out, size_t n) {
  uint64_t total = 0, freeB = 0;
  esp_vfs_fat_info("/sd", &total, &freeB);
  int files = 0;
  if (DIR* d = opendir("/sd/opendeck/cache")) {
    struct dirent* e;
    while ((e = readdir(d))) if (e->d_name[0] != '.') files++;
    closedir(d);
  }
  snprintf(out, n, "%.1f GB card, %.1f GB free   \xC2\xB7   %d preview image%s kept on the card", total / 1073741824.0,
           freeB / 1073741824.0, files, files == 1 ? "" : "s");
}

// delete all cached preview images
int sd_clear_cache() {
  int n = 0;
  DIR* d = opendir("/sd/opendeck/cache");
  if (!d) return 0;
  struct dirent* e;
  char p[96];
  while ((e = readdir(d))) {
    if (e->d_name[0] == '.') continue;
    snprintf(p, sizeof(p), "/sd/opendeck/cache/%s", e->d_name);
    if (remove(p) == 0) n++;
  }
  closedir(d);
  return n;
}

// keep the preview cache small: delete the oldest files beyond maxFiles
void sd_trim_cache(int maxFiles) {
  if (!mounted) return;
  DIR* d = opendir("/sd/opendeck/cache");
  if (!d) return;
  struct Item { char name[40]; time_t t; };
  Item* items = (Item*)heap_caps_malloc(128 * sizeof(Item), MALLOC_CAP_SPIRAM);   // not in internal RAM
  if (!items) { closedir(d); return; }
  int n = 0;
  struct dirent* e;
  while ((e = readdir(d)) && n < 128) {
    if (e->d_name[0] == '.') continue;
    char p[96];
    snprintf(p, sizeof(p), "/sd/opendeck/cache/%s", e->d_name);
    struct stat st;
    if (stat(p, &st) == 0) { strlcpy(items[n].name, e->d_name, sizeof(items[n].name)); items[n].t = st.st_mtime; n++; }
  }
  closedir(d);
  while (n > maxFiles) {   // remove the oldest
    int old = 0;
    for (int i = 1; i < n; i++) if (items[i].t < items[old].t) old = i;
    char p[96];
    snprintf(p, sizeof(p), "/sd/opendeck/cache/%s", items[old].name);
    remove(p);
    items[old] = items[--n];
  }
  free(items);
}
