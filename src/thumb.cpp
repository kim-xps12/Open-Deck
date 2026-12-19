// Model preview image: the print file (.gcode.3mf) on the printer's storage is a ZIP
// that contains Metadata/plate_<n>.png - the same picture the slicer shows.
// We read only that entry over FTPS (port 990, user "bblp", LAN access code):
//   1. SIZE + REST/RETR of the file tail -> ZIP central directory
//   2. REST/RETR of the PNG entry only -> inflate -> PNG decode -> scale
// The A1 mini's FTP server has no REST: there each RETR starts at the beginning of the file
// and the bytes before the wanted part are read and dropped.
// The printer's FTP server needs TLS session reuse on the data connection, so
// mbedTLS is used directly here.
#include "model.h"
#include "ui.h"   // g_theme: card color for the glow decision
#include <WiFi.h>
#include <esp_heap_caps.h>
#include <freertos/idf_additions.h>
#include <lwip/sockets.h>
#include <lwip/netdb.h>
#include <mbedtls/ssl.h>
#include <mbedtls/entropy.h>
#include <mbedtls/ctr_drbg.h>
#include <mbedtls/net_sockets.h>
#include <mbedtls/base64.h>
#include <lvgl.h>
#define LODEPNG_NO_COMPILE_CPP
#include <libs/lodepng/lodepng.h>

// ---------------------------------------------------------------------
//  Hand-over to the UI
// ---------------------------------------------------------------------
struct Pending {
  bool     ready = false;
  uint8_t* small = nullptr;
  uint8_t* fin = nullptr;
  uint8_t* large = nullptr;
};
static Pending pending[MAX_PRINTERS];
static char    loadedKey[MAX_PRINTERS][160];
static char    failedKey[MAX_PRINTERS][160];
static uint32_t failedAt[MAX_PRINTERS];
static uint8_t failCount[MAX_PRINTERS];
static volatile bool forget[MAX_PRINTERS];

bool thumb_take(uint8_t slot, uint8_t*& small, uint8_t*& fin, uint8_t*& large) {
  bool r = false;
  LOCK();
  if (pending[slot].ready) {
    small = pending[slot].small;
    fin = pending[slot].fin;
    large = pending[slot].large;
    pending[slot] = Pending();
    r = true;
  }
  UNLOCK();
  return r;
}

void thumb_forget(uint8_t slot) { forget[slot] = true; }

static void deliver(uint8_t slot, uint8_t* small, uint8_t* fin, uint8_t* large) {
  LOCK();
  if (pending[slot].ready) {   // UI did not take the previous one yet
    free(pending[slot].small);
    free(pending[slot].fin);
    free(pending[slot].large);
  }
  pending[slot].small = small;
  pending[slot].fin = fin;
  pending[slot].large = large;
  pending[slot].ready = true;
  UNLOCK();
}

// ---------------------------------------------------------------------
//  TLS socket
// ---------------------------------------------------------------------
static mbedtls_entropy_context  entropy;
static mbedtls_ctr_drbg_context drbg;

struct Tls {
  int fd = -1;
  bool up = false;
  mbedtls_ssl_context ssl;
  mbedtls_ssl_config  conf;
};

static int sendCb(void* ctx, const unsigned char* buf, size_t len) {
  int fd = *(int*)ctx;
  int r = send(fd, buf, len, 0);
  if (r < 0) return (errno == EAGAIN || errno == EWOULDBLOCK) ? MBEDTLS_ERR_SSL_WANT_WRITE : MBEDTLS_ERR_NET_SEND_FAILED;
  return r;
}
static int recvCb(void* ctx, unsigned char* buf, size_t len) {
  int fd = *(int*)ctx;
  int r = recv(fd, buf, len, 0);
  if (r == 0) return MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY;
  if (r < 0) return (errno == EAGAIN || errno == EWOULDBLOCK) ? MBEDTLS_ERR_SSL_TIMEOUT : MBEDTLS_ERR_NET_RECV_FAILED;
  return r;
}

static void tlsClose(Tls& t) {
  if (t.up) {
    mbedtls_ssl_close_notify(&t.ssl);
    mbedtls_ssl_free(&t.ssl);
    mbedtls_ssl_config_free(&t.conf);
    t.up = false;
  }
  if (t.fd >= 0) { close(t.fd); t.fd = -1; }
}

static bool tlsOpen(Tls& t, uint32_t ip, uint16_t port, mbedtls_ssl_session* resume) {
  t.fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (t.fd < 0) return false;
  struct timeval tv = { 6, 0 };
  setsockopt(t.fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
  setsockopt(t.fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
  sockaddr_in a = {};
  a.sin_family = AF_INET;
  a.sin_port = htons(port);
  a.sin_addr.s_addr = ip;
  if (connect(t.fd, (sockaddr*)&a, sizeof(a)) != 0) { tlsClose(t); return false; }

  mbedtls_ssl_init(&t.ssl);
  mbedtls_ssl_config_init(&t.conf);
  t.up = true;
  if (mbedtls_ssl_config_defaults(&t.conf, MBEDTLS_SSL_IS_CLIENT, MBEDTLS_SSL_TRANSPORT_STREAM,
                                  MBEDTLS_SSL_PRESET_DEFAULT) != 0) { tlsClose(t); return false; }
  mbedtls_ssl_conf_authmode(&t.conf, MBEDTLS_SSL_VERIFY_NONE);   // self-signed printer certificate
  mbedtls_ssl_conf_rng(&t.conf, mbedtls_ctr_drbg_random, &drbg);
  mbedtls_ssl_conf_max_tls_version(&t.conf, MBEDTLS_SSL_VERSION_TLS1_2);
  if (mbedtls_ssl_setup(&t.ssl, &t.conf) != 0) { tlsClose(t); return false; }
  mbedtls_ssl_set_bio(&t.ssl, &t.fd, sendCb, recvCb, nullptr);
  if (resume) mbedtls_ssl_set_session(&t.ssl, resume);
  int r;
  while ((r = mbedtls_ssl_handshake(&t.ssl)) != 0) {
    if (r != MBEDTLS_ERR_SSL_WANT_READ && r != MBEDTLS_ERR_SSL_WANT_WRITE) {
      Serial.printf("FTPS handshake failed: -0x%04x\n", -r);
      tlsClose(t);
      return false;
    }
  }
  return true;
}

static bool tlsWrite(Tls& t, const char* s) {
  size_t n = strlen(s), off = 0;
  while (off < n) {
    int r = mbedtls_ssl_write(&t.ssl, (const unsigned char*)s + off, n - off);
    if (r == MBEDTLS_ERR_SSL_WANT_WRITE || r == MBEDTLS_ERR_SSL_WANT_READ) continue;
    if (r <= 0) return false;
    off += r;
  }
  return true;
}

// reads exactly n bytes (or until the server closes when n == 0 is not used)
static size_t tlsReadN(Tls& t, uint8_t* buf, size_t n) {
  size_t got = 0;
  while (got < n) {
    int r = mbedtls_ssl_read(&t.ssl, buf + got, n - got);
    if (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE) continue;
    if (r <= 0) break;
    got += r;
  }
  return got;
}

// FTP reply: returns the 3-digit code, the last line in `line`
static int ftpReply(Tls& t, char* line, size_t n) {
  int code = -1;
  for (int lines = 0; lines < 30; lines++) {
    size_t i = 0;
    for (;;) {
      unsigned char ch;
      int r = mbedtls_ssl_read(&t.ssl, &ch, 1);
      if (r == MBEDTLS_ERR_SSL_WANT_READ) continue;
      if (r <= 0) return -1;
      if (ch == '\n') break;
      if (ch != '\r' && i < n - 1) line[i++] = ch;
    }
    line[i] = 0;
    if (i >= 4 && isdigit(line[0]) && isdigit(line[1]) && isdigit(line[2]) && line[3] == ' ') {
      code = atoi(line);
      break;
    }
  }
  return code;
}

static int ftpCmd(Tls& t, const char* cmd, char* line, size_t n) {
  char buf[200];
  snprintf(buf, sizeof(buf), "%s\r\n", cmd);
  if (!tlsWrite(t, buf)) return -1;
  return ftpReply(t, line, n);
}

// ---------------------------------------------------------------------
//  FTP session
// ---------------------------------------------------------------------
struct Ftp {
  Tls ctrl;
  uint32_t ip;
  mbedtls_ssl_session sess;
  bool hasSess = false;
  bool rest = true;   // server can start a transfer at an offset (REST); the A1 mini cannot
};

static bool ftpLogin(Ftp& f, const char* ipStr, const char* code) {
  IPAddress ip;
  if (!ip.fromString(ipStr)) return false;
  f.ip = (uint32_t)ip;
  if (!tlsOpen(f.ctrl, f.ip, 990, nullptr)) return false;
  char line[160];
  if (ftpReply(f.ctrl, line, sizeof(line)) != 220) return false;
  if (ftpCmd(f.ctrl, "USER bblp", line, sizeof(line)) != 331) return false;
  char pass[40];
  snprintf(pass, sizeof(pass), "PASS %s", code);
  if (ftpCmd(f.ctrl, pass, line, sizeof(line)) != 230) { Serial.println("FTPS login refused"); return false; }
  ftpCmd(f.ctrl, "PBSZ 0", line, sizeof(line));
  if (ftpCmd(f.ctrl, "PROT P", line, sizeof(line)) != 200) return false;
  if (ftpCmd(f.ctrl, "TYPE I", line, sizeof(line)) != 200) return false;
  mbedtls_ssl_session_init(&f.sess);
  f.hasSess = mbedtls_ssl_get_session(&f.ctrl.ssl, &f.sess) == 0;
  // A1 mini firmware answers REST with 502 (not implemented): there every read starts at
  // the beginning of the file and the bytes before the wanted part are skipped
  f.rest = ftpCmd(f.ctrl, "REST 0", line, sizeof(line)) == 350;
  return true;
}

static void ftpClose(Ftp& f) {
  char line[100];
  if (f.ctrl.up) ftpCmd(f.ctrl, "QUIT", line, sizeof(line));
  tlsClose(f.ctrl);
  if (f.hasSess) mbedtls_ssl_session_free(&f.sess);
  f.hasSess = false;
}

static long ftpSize(Ftp& f, const char* path) {
  char cmd[180], line[160];
  snprintf(cmd, sizeof(cmd), "SIZE %s", path);
  if (ftpCmd(f.ctrl, cmd, line, sizeof(line)) != 213) return -1;
  return atol(line + 4);
}

// PASV: port of the data connection
static bool ftpPasv(Ftp& f, uint16_t& port) {
  char line[160];
  if (ftpCmd(f.ctrl, "PASV", line, sizeof(line)) != 227) return false;
  const char* p = strchr(line, '(');
  int h1, h2, h3, h4, p1, p2;
  if (!p || sscanf(p + 1, "%d,%d,%d,%d,%d,%d", &h1, &h2, &h3, &h4, &p1, &p2) != 6) return false;
  port = p1 * 256 + p2;
  return true;
}

// reads and drops n bytes; buf (cap bytes) is used as scratch space
static bool tlsSkip(Tls& t, uint32_t n, uint8_t* buf, size_t cap) {
  uint8_t small[512];
  if (cap < sizeof(small)) { buf = small; cap = sizeof(small); }
  while (n) {
    size_t k = min((size_t)n, cap);
    if (tlsReadN(t, buf, k) != k) return false;
    n -= k;
  }
  return true;
}

// Reads `len` bytes from `offset` of `path` into buf
static bool ftpRead(Ftp& f, const char* path, uint32_t offset, uint8_t* buf, size_t len) {
  char cmd[180], line[160];
  uint16_t port;
  if (!ftpPasv(f, port)) return false;
  if (f.rest) {
    snprintf(cmd, sizeof(cmd), "REST %u", (unsigned)offset);
    if (ftpCmd(f.ctrl, cmd, line, sizeof(line)) != 350) return false;
  }
  snprintf(cmd, sizeof(cmd), "RETR %s\r\n", path);
  if (!tlsWrite(f.ctrl, cmd)) return false;
  Tls data;
  bool ok = tlsOpen(data, f.ip, port, f.hasSess ? &f.sess : nullptr);
  int code = ftpReply(f.ctrl, line, sizeof(line));   // 150 opening data connection
  if (ok && (code == 150 || code == 125)) {
    if (!f.rest && offset) ok = tlsSkip(data, offset, buf, len);
    ok = ok && tlsReadN(data, buf, len) == len;
  } else {
    ok = false;
  }
  tlsClose(data);
  ftpReply(f.ctrl, line, sizeof(line));   // 226 or 426 (we stopped early)
  return ok;
}

// ---------------------------------------------------------------------
//  ZIP
// ---------------------------------------------------------------------
static uint16_t le16(const uint8_t* p) { return p[0] | (p[1] << 8); }
static uint32_t le32(const uint8_t* p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24); }

// the central directory inside the file tail (or nullptr), its length in cdSize
static const uint8_t* zipDir(const uint8_t* tail, size_t tailLen, uint32_t tailStart, uint32_t& cdSize) {
  long eocd = -1;
  for (long i = (long)tailLen - 22; i >= 0; i--)
    if (le32(tail + i) == 0x06054b50) { eocd = i; break; }
  if (eocd < 0) return nullptr;
  cdSize = le32(tail + eocd + 12);
  uint32_t cdOff = le32(tail + eocd + 16);
  if (cdOff == 0xFFFFFFFF) {   // ZIP64
    long loc = eocd - 20;
    if (loc < 0 || le32(tail + loc) != 0x07064b50) return nullptr;
    uint32_t z64 = le32(tail + loc + 8);
    if (z64 < tailStart) return nullptr;
    const uint8_t* r = tail + (z64 - tailStart);
    cdSize = le32(r + 40);
    cdOff = le32(r + 48);
  }
  if (cdOff < tailStart || cdOff - tailStart + cdSize > tailLen) return nullptr;
  return tail + (cdOff - tailStart);
}

// The print file holds the pictures of all plates but only the G-code of the plate that is
// printed ("Metadata/plate_9.gcode"). Returns that plate number, 0 when there is not exactly one.
static int zipGcodePlate(const uint8_t* tail, size_t tailLen, uint32_t tailStart) {
  uint32_t cdSize;
  const uint8_t* p = zipDir(tail, tailLen, tailStart, cdSize);
  if (!p) return 0;
  const uint8_t* end = p + cdSize;
  int plate = 0, count = 0;
  while (p + 46 <= end && le32(p) == 0x02014b50) {
    uint16_t fnl = le16(p + 28), exl = le16(p + 30), cml = le16(p + 32);
    char nm[48];
    if (fnl < sizeof(nm)) {
      memcpy(nm, p + 46, fnl);
      nm[fnl] = 0;
      int n = 0, used = 0;
      if (sscanf(nm, "Metadata/plate_%d.gcode%n", &n, &used) == 1 && used == fnl && n > 0 && n < 100) {
        plate = n;
        count++;
      }
    }
    p += 46 + fnl + exl + cml;
  }
  return count == 1 ? plate : 0;
}

// finds `name` in the central directory, returns local header offset / sizes
static bool zipFind(const uint8_t* tail, size_t tailLen, uint32_t tailStart, const char* name,
                    uint32_t& lho, uint32_t& csize, uint32_t& usize, uint16_t& method) {
  uint32_t cdSize;
  const uint8_t* p = zipDir(tail, tailLen, tailStart, cdSize);
  if (!p) return false;
  const uint8_t* end = p + cdSize;
  size_t nl = strlen(name);
  while (p + 46 <= end && le32(p) == 0x02014b50) {
    uint16_t fnl = le16(p + 28), exl = le16(p + 30), cml = le16(p + 32);
    if (fnl == nl && !memcmp(p + 46, name, nl)) {
      method = le16(p + 10);
      csize = le32(p + 20);
      usize = le32(p + 24);
      lho = le32(p + 42);
      // ZIP64 extra field
      const uint8_t* x = p + 46 + fnl;
      const uint8_t* xe = x + exl;
      while (x + 4 <= xe) {
        uint16_t id = le16(x), sz = le16(x + 2);
        if (id == 0x0001) {
          const uint8_t* q = x + 4;
          if (usize == 0xFFFFFFFF) { usize = le32(q); q += 8; }
          if (csize == 0xFFFFFFFF) { csize = le32(q); q += 8; }
          if (lho == 0xFFFFFFFF)   { lho = le32(q); }
        }
        x += 4 + sz;
      }
      return true;
    }
    p += 46 + fnl + exl + cml;
  }
  return false;
}

// ---------------------------------------------------------------------
//  Image scaling: RGBA (lodepng) -> LVGL ARGB8888 (B,G,R,A), fit into TW(d) x d.
//  The panel's pixels are not square (PIX_ASPECT), so the width is reduced to keep the
//  model's proportions right on the glass.
//
//  The slicer's plate picture shows the whole plate, so the parts are often small in it,
//  and dark filament almost disappears on the dark cards. Therefore:
//   1. the picture is cut to the parts (transparent border removed, 8 % margin left), at
//      most about 3 times enlarged;
//   2. when the parts are about as bright as the card, a soft glow of the opposite
//      brightness is put behind them, so their outline stands out. Their colors stay.
// ---------------------------------------------------------------------
struct Frame { float x0, y0, side; };   // square part of the source picture that is shown

static Frame findFrame(const uint8_t* src, unsigned w, unsigned h) {
  int x0 = (int)w, y0 = (int)h, x1 = -1, y1 = -1;
  for (unsigned y = 0; y < h; y++) {
    const uint8_t* row = src + (size_t)y * w * 4;
    for (unsigned x = 0; x < w; x++)
      if (row[x * 4 + 3] > 16) {
        if ((int)x < x0) x0 = x;
        if ((int)x > x1) x1 = x;
        if ((int)y < y0) y0 = y;
        y1 = y;
      }
  }
  const float full = (float)max(w, h);
  if (x1 < 0) return { (w - full) / 2, (h - full) / 2, full };   // nothing visible: whole picture
  float side = max(x1 - x0 + 1, y1 - y0 + 1) * 1.16f;
  side = constrain(side, full * 0.33f, full);
  const float cx = (x0 + x1 + 1) * 0.5f, cy = (y0 + y1 + 1) * 0.5f;
  return { cx - side / 2, cy - side / 2, side };
}

// mean brightness (0..1, sRGB luma) of the clearly visible pixels
static float meanLuma(const uint8_t* src, unsigned w, unsigned h) {
  uint64_t sum = 0, n = 0;
  for (size_t i = 0; i < (size_t)w * h; i++) {
    const uint8_t* s = src + i * 4;
    if (s[3] < 128) continue;
    sum += 54 * s[0] + 183 * s[1] + 19 * s[2];   // 0.2126, 0.7152, 0.0722 in 1/256
    n++;
  }
  return n ? sum / (255.0f * 256.0f * n) : -1;
}

static uint8_t* scaleTo(const uint8_t* src, unsigned w, unsigned h, const Frame& f, int d) {
  int dw = TW(d);
  uint8_t* out = (uint8_t*)heap_caps_calloc(dw * d, 4, MALLOC_CAP_SPIRAM);
  if (!out) return nullptr;
  const float sc = f.side / d;          // source pixels per output line
  const float scx = sc / PIX_ASPECT;    // source pixels per output column
  for (int y = 0; y < d; y++) {
    for (int x = 0; x < dw; x++) {
      uint32_t r = 0, g = 0, b = 0, a = 0, n = 0;
      if (sc >= 1) {   // smaller: average of the source pixels under the output pixel
        int sy0 = (int)floorf(f.y0 + y * sc), sy1 = max(sy0 + 1, (int)floorf(f.y0 + (y + 1) * sc));
        int sx0 = (int)floorf(f.x0 + x * scx), sx1 = max(sx0 + 1, (int)floorf(f.x0 + (x + 1) * scx));
        for (int sy = sy0; sy < sy1; sy++)
          for (int sx = sx0; sx < sx1; sx++) {
            n++;
            if (sx < 0 || sy < 0 || sx >= (int)w || sy >= (int)h) continue;   // outside: transparent
            const uint8_t* s = src + ((size_t)sy * w + sx) * 4;
            uint32_t al = s[3];
            r += s[0] * al; g += s[1] * al; b += s[2] * al; a += al;
          }
      } else {         // larger: bilinear between the 4 nearest source pixels (weights in 1/256)
        float fx = f.x0 + (x + 0.5f) * scx - 0.5f, fy = f.y0 + (y + 0.5f) * sc - 0.5f;
        int ix = (int)floorf(fx), iy = (int)floorf(fy);
        int tx = (int)((fx - ix) * 256), ty = (int)((fy - iy) * 256);
        for (int k = 0; k < 4; k++) {
          int sx = ix + (k & 1), sy = iy + (k >> 1);
          uint32_t wgt = ((k & 1) ? tx : 256 - tx) * ((k >> 1) ? ty : 256 - ty);   // sum 65536
          n += wgt;
          if (sx < 0 || sy < 0 || sx >= (int)w || sy >= (int)h || !wgt) continue;
          const uint8_t* s = src + ((size_t)sy * w + sx) * 4;
          uint32_t al = s[3] * (wgt >> 8);   // max 255 * 256
          r += s[0] * al; g += s[1] * al; b += s[2] * al; a += al;
        }
        n >>= 8;   // so that a / n is the alpha again
      }
      uint8_t* o = out + ((size_t)y * dw + x) * 4;
      if (a) {   // original colors (LVGL order: B, G, R, A)
        o[0] = (uint8_t)(b / a);
        o[1] = (uint8_t)(g / a);
        o[2] = (uint8_t)(r / a);
      }
      o[3] = n ? (uint8_t)min<uint32_t>(255, a / n) : 0;
    }
  }
  return out;
}

// box blur of a W x H byte mask along rows (step 1) or columns (step W), radius r
static void boxPass(uint8_t* m, uint8_t* tmp, int W, int H, int r, bool cols) {
  const int len = cols ? H : W, lines = cols ? W : H, step = cols ? W : 1, next = cols ? 1 : W;
  for (int l = 0; l < lines; l++) {
    uint8_t* p = m + (size_t)l * next;
    int sum = 0;
    for (int i = -r; i <= r; i++) sum += (i >= 0 && i < len) ? p[i * step] : 0;
    for (int i = 0; i < len; i++) {
      tmp[i] = (uint8_t)(sum / (2 * r + 1));
      int add = i + r + 1, sub = i - r;
      if (add < len) sum += p[add * step];
      if (sub >= 0) sum -= p[sub * step];
    }
    for (int i = 0; i < len; i++) p[i * step] = tmp[i];
  }
}

// grow a mask by r pixels (maximum along rows, then columns)
static void maxPass(uint8_t* m, uint8_t* tmp, int W, int H, int r, bool cols) {
  const int len = cols ? H : W, lines = cols ? W : H, step = cols ? W : 1, next = cols ? 1 : W;
  for (int l = 0; l < lines; l++) {
    uint8_t* p = m + (size_t)l * next;
    for (int i = 0; i < len; i++) {
      uint8_t v = 0;
      for (int k = max(0, i - r); k <= min(len - 1, i + r); k++) v = max(v, p[k * step]);
      tmp[i] = v;
    }
    for (int i = 0; i < len; i++) p[i * step] = tmp[i];
  }
}

// soft glow of color `gc` behind the visible parts (image: B, G, R, A, W x H)
static void addGlow(uint8_t* img, int W, int H, int d, uint8_t gc, float strength) {
  uint8_t* m = (uint8_t*)heap_caps_malloc((size_t)W * H, MALLOC_CAP_SPIRAM);
  uint8_t* tmp = (uint8_t*)heap_caps_malloc(max(W, H), MALLOC_CAP_SPIRAM);
  if (!m || !tmp) { free(m); free(tmp); return; }
  for (size_t i = 0; i < (size_t)W * H; i++) m[i] = img[i * 4 + 3];
  const int grow = max(1, d / 100), soft = max(2, d * 3 / 100);   // 315 px: 3 / 9 px
  maxPass(m, tmp, W, H, grow, false);
  maxPass(m, tmp, W, H, grow, true);
  for (int k = 0; k < 3; k++) {   // three box blurs ~ a Gaussian
    boxPass(m, tmp, W, H, soft, false);
    boxPass(m, tmp, W, H, soft, true);
  }
  for (size_t i = 0; i < (size_t)W * H; i++) {
    uint8_t* o = img + i * 4;
    float a = o[3] / 255.0f, ga = m[i] / 255.0f * strength * (1 - a);
    float oa = a + ga;
    if (oa <= 0) continue;
    for (int c = 0; c < 3; c++) o[c] = (uint8_t)((o[c] * a + gc * ga) / oa + 0.5f);
    o[3] = (uint8_t)(oa * 255 + 0.5f);
  }
  free(m);
  free(tmp);
}

// ---------------------------------------------------------------------
static int plateFromPath(const char* f) {
  const char* p = strstr(f, "plate_");
  if (p) { int n = atoi(p + 6); if (n > 0 && n < 100) return n; }
  return 1;
}

// preview cache on the SD card: the PNG of a job is kept, so after a restart it does not
// have to be downloaded again (for big print files that takes a while)
static char cacheSave[64];   // set while a download runs: decodeDeliver stores the PNG here

static void cachePathFor(const char* key, char* out, size_t n) {
  uint32_t h = 2166136261u;
  for (const char* p = key; *p; p++) h = (h ^ (uint8_t)*p) * 16777619u;
  snprintf(out, n, "/sd/opendeck/cache/%08lx.png", (unsigned long)h);
}

static bool decodeDeliver(uint8_t slot, const uint8_t* png, size_t len);

static bool fromCache(uint8_t slot, const char* path) {
  if (!sd_ok()) return false;
  size_t len;
  uint8_t* png = sd_read(path, len, 1024 * 1024);
  if (!png) return false;
  bool ok = decodeDeliver(slot, png, len);
  free(png);
  return ok;
}

// PNG in memory -> three scaled images for the UI
static bool decodeDeliver(uint8_t slot, const uint8_t* png, size_t len) {
  if (cacheSave[0] && sd_ok() && len < 1024 * 1024) {   // downloaded: keep a copy on the SD card
    if (sd_write(cacheSave, png, len)) sd_trim_cache(60);
    cacheSave[0] = 0;
  }
  // Note: LVGL's copy of lodepng returns an lv_draw_buf_t* (not the raw pixels).
  // The pixels (R,G,B,A per pixel) are in ->data. Reading the struct itself as pixels
  // gave a noisy band at the top and a shifted picture.
  unsigned char* out = nullptr;
  unsigned w, h;
  unsigned err = lodepng_decode32(&out, &w, &h, png, len);
  if (err || !out) {
    unsigned pw = len > 24 ? (png[16] << 24 | png[17] << 16 | png[18] << 8 | png[19]) : 0;
    unsigned ph = len > 24 ? (png[20] << 24 | png[21] << 16 | png[22] << 8 | png[23]) : 0;
    Serial.printf("PNG error %u (%s): %u x %u, %u bytes; PSRAM free %u, largest block %u\n", err,
                  lodepng_error_text(err), pw, ph, (unsigned)len, heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
                  heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM));
    return false;
  }
  lv_draw_buf_t* db = (lv_draw_buf_t*)out;
  const uint8_t* rgba = db->data;
  const Frame fr = findFrame(rgba, w, h);
  // parts about as bright as the card: glow behind them (light on dark looks, dark on light)
  const float yObj = meanLuma(rgba, w, h);
  const lv_color_t pc = g_theme.panel;
  const float yCard = (0.2126f * pc.red + 0.7152f * pc.green + 0.0722f * pc.blue) / 255.0f;
  const bool glow = yObj >= 0 && fabsf(yObj - yCard) < 0.18f;
  uint8_t* s = scaleTo(rgba, w, h, fr, THUMB_S);
  uint8_t* m = scaleTo(rgba, w, h, fr, THUMB_F);
  uint8_t* l = scaleTo(rgba, w, h, fr, THUMB_L);
  lv_draw_buf_destroy(db);
  if (glow) {
    const uint8_t gc = yCard < 0.5f ? 205 : 40;
    const float gs = yCard < 0.5f ? 0.35f : 0.28f;
    if (s) addGlow(s, TW(THUMB_S), THUMB_S, THUMB_S, gc, gs);
    if (m) addGlow(m, TW(THUMB_F), THUMB_F, THUMB_F, gc, gs);
    if (l) addGlow(l, TW(THUMB_L), THUMB_L, THUMB_L, gc, gs);
  }
  Serial.printf("[thumb] %ux%u, parts %.0f px wide at (%.0f, %.0f), brightness %.2f (card %.2f)%s\n", w, h, fr.side,
                fr.x0, fr.y0, yObj, yCard, glow ? ", glow" : "");
#ifdef DEBUG_THUMB_DUMP   // temporary: send the small image over the serial port
  if (s) {
    int sw = TW(THUMB_S), n = sw * THUMB_S * 4;
    Serial.printf("THUMBDUMP %d %d %u %u\n", sw, THUMB_S, w, h);
    static const char* hx = "0123456789abcdef";
    char line[257];
    for (int i = 0; i < n; i += 128) {
      int k = 0;
      for (int j = i; j < i + 128 && j < n; j++) { line[k++] = hx[s[j] >> 4]; line[k++] = hx[s[j] & 15]; }
      line[k] = 0;
      Serial.println(line);
    }
    Serial.println("THUMBEND");
  }
#endif
  if (s && m && l) { deliver(slot, s, m, l); return true; }
  free(s);
  free(m);
  free(l);
  return false;
}

// Printers that print from internal storage (H2/H3 series, P2S ...) report the unpacked job
// as e.g. "/data/Metadata/plate_3.gcode". Some firmware exposes that folder over FTPS while
// printing; then the preview is the plain file "/data/Metadata/plate_3.png".
static bool fetchDirectPng(uint8_t slot, Ftp& f, const PrinterConfig& pc, const char* gcodeFile) {
  if (!strstr(gcodeFile, "Metadata/plate_")) return false;
  char p[160];
  strlcpy(p, gcodeFile, sizeof(p));
  char* dot = strrchr(p, '.');
  if (!dot) return false;
  strcpy(dot, ".png");
  const char* variants[2] = { p, p[0] == '/' ? p + 1 : p };
  for (const char* v : variants) {
    long size = ftpSize(f, v);
    if (size <= 0 || size > 4 * 1024 * 1024) continue;
    uint8_t* buf = (uint8_t*)heap_caps_malloc(size, MALLOC_CAP_SPIRAM);
    bool ok = buf && ftpRead(f, v, 0, buf, size) && decodeDeliver(slot, buf, size);
    free(buf);
    if (ok) {
      Serial.printf("[%s] preview read directly from %s\n", pc.name, v);
      return true;
    }
  }
  Serial.printf("[%s] %s is not reachable over FTPS\n", pc.name, p);
  return false;
}

static bool fetchThumb(uint8_t slot, const PrinterConfig& pc, const char* gcodeFile, const char* subtask) {
  // candidate locations of the job file on the printer
  // (A1 mini: gcode_file stays empty, the job is "/cache/<job>.3mf")
  char cand[5][160];
  int nc = 0;
  if (strstr(gcodeFile, ".3mf")) {
    const char* g = gcodeFile;
    if (!strncmp(g, "/sdcard/", 8)) g += 7;
    snprintf(cand[nc++], 160, "%s%s", g[0] == '/' ? "" : "/", g);
  }
  if (subtask[0]) {
    snprintf(cand[nc++], 160, "/cache/%s.gcode.3mf", subtask);
    snprintf(cand[nc++], 160, "/cache/%s.3mf", subtask);
    snprintf(cand[nc++], 160, "/%s.gcode.3mf", subtask);
    snprintf(cand[nc++], 160, "/%s.3mf", subtask);
  }
  Ftp f;
  if (!ftpLogin(f, pc.ip, pc.code)) { ftpClose(f); return false; }
  if (fetchDirectPng(slot, f, pc, gcodeFile)) { ftpClose(f); return true; }
  if (!nc) { ftpClose(f); return false; }
  long size = -1;
  int ci = 0;
  for (; ci < nc; ci++) {
    size = ftpSize(f, cand[ci]);
    if (size > 0) break;
  }
  if (size <= 0) {
    Serial.printf("[%s] print file not found on the printer storage (gcode_file='%s', job='%s', tried %d paths)\n",
                  pc.name, gcodeFile, subtask, nc);
    ftpClose(f);
    return false;
  }
  const char* path = cand[ci];
  Serial.printf("[%s] reading preview from %s (%ld bytes%s)\n", pc.name, path, size,
                f.rest ? "" : ", no REST: read from the start");

  bool ok = false;
  uint8_t *tail = nullptr, *ent = nullptr, *png = nullptr, *rgba = nullptr;
  do {
    size_t tailLen = min((long)66000, size);
    uint32_t tailStart = size - tailLen;
    tail = (uint8_t*)heap_caps_malloc(tailLen, MALLOC_CAP_SPIRAM);
    if (!tail || !ftpRead(f, path, tailStart, tail, tailLen)) break;
    int plate = zipGcodePlate(tail, tailLen, tailStart);
    if (!plate) plate = plateFromPath(gcodeFile);
    Serial.printf("[%s] preview of plate %d\n", pc.name, plate);
    char name[40];
    snprintf(name, sizeof(name), "Metadata/plate_%d.png", plate);
    uint32_t lho, csize, usize;
    uint16_t method;
    if (!zipFind(tail, tailLen, tailStart, name, lho, csize, usize, method) &&
        !zipFind(tail, tailLen, tailStart, "Metadata/plate_1.png", lho, csize, usize, method)) {
      Serial.println("preview image not in the file");
      break;
    }
    if (csize > 2 * 1024 * 1024 || usize > 4 * 1024 * 1024) break;
    size_t want = 30 + 512 + csize;
    if (lho + want > (uint32_t)size) want = size - lho;
    ent = (uint8_t*)heap_caps_malloc(want, MALLOC_CAP_SPIRAM);
    if (!ent || !ftpRead(f, path, lho, ent, want) || le32(ent) != 0x04034b50) break;
    size_t dataOff = 30 + le16(ent + 26) + le16(ent + 28);
    if (dataOff + csize > want) break;
    size_t pngLen = usize;
    if (method == 0) {
      png = ent + dataOff;
      pngLen = csize;
    } else if (method == 8) {
      unsigned char* outp = nullptr;
      size_t outLen = 0;
      LodePNGDecompressSettings ds;
      lodepng_decompress_settings_init(&ds);
      if (lodepng_inflate(&outp, &outLen, ent + dataOff, csize, &ds) != 0) break;
      png = outp;
      pngLen = outLen;
    } else {
      break;
    }
    ok = decodeDeliver(slot, png, pngLen);
    if (method == 8) lv_free(png);
    png = nullptr;
  } while (false);
  free(tail);
  free(ent);
  if (rgba) lv_free(rgba);
  ftpClose(f);
  return ok;
}

// ---------------------------------------------------------------------
//  Creality: slicers put the preview into the G-code file itself, as base64 PNG between
//  "; thumbnail begin 300x300 12345" and "; thumbnail end" near the top. The file is read
//  over Moonraker's HTTP API (port 7125, no password), only the first 128 KB.
// ---------------------------------------------------------------------
static void urlEncodePath(const char* in, char* out, size_t n) {
  static const char* hex = "0123456789ABCDEF";
  size_t o = 0;
  for (; *in && o + 4 < n; in++) {
    unsigned char ch = *in;
    if (isalnum(ch) || strchr("/-_.~", ch)) out[o++] = ch;
    else { out[o++] = '%'; out[o++] = hex[ch >> 4]; out[o++] = hex[ch & 15]; }
  }
  out[o] = 0;
}

static bool fetchCrealityThumb(uint8_t slot, const PrinterConfig& pc, const char* file, uint16_t port = 7125,
                               const char* apiKey = "") {
  // "/usr/data/printer_data/gcodes/Benchy.gcode" -> "Benchy.gcode" (relative to the gcodes folder)
  const char* rel = strstr(file, "gcodes/");
  rel = rel ? rel + 7 : (file[0] == '/' ? file + 1 : file);
  char enc[320];
  urlEncodePath(rel, enc, sizeof(enc));
  WiFiClient cl;
  if (!cl.connect(pc.ip, port, 1500)) {
    Serial.printf("[%s] preview: Moonraker (port %u) not reachable\n", pc.name, port);
    return false;
  }
  char key[80] = "";
  if (apiKey && apiKey[0]) snprintf(key, sizeof(key), "X-Api-Key: %s\r\n", apiKey);
  cl.printf("GET /server/files/gcodes/%s HTTP/1.1\r\nHost: %s:%u\r\n%sRange: bytes=0-131071\r\nConnection: close\r\n\r\n",
            enc, pc.ip, port, key);
  const size_t MAXN = 131072 + 2048;
  char* buf = (char*)heap_caps_malloc(MAXN + 1, MALLOC_CAP_SPIRAM);
  if (!buf) { cl.stop(); return false; }
  size_t n = 0;
  uint32_t t0 = millis();
  while (n < MAXN && millis() - t0 < 8000 && (cl.connected() || cl.available())) {
    int av = cl.available();
    if (av <= 0) { delay(5); continue; }
    int r = cl.read((uint8_t*)buf + n, min((size_t)av, MAXN - n));
    if (r > 0) n += r;
  }
  cl.stop();
  buf[n] = 0;
  char* body = strstr(buf, "\r\n\r\n");
  bool ok = false;
  if (body && (strstr(buf, " 200") || strstr(buf, " 206"))) {
    body += 4;
    // the largest PNG thumbnail in the file
    // "; thumbnail begin 300x300 n" (Orca, Cura, PrusaSlicer) or "; png begin 300*300 n" (Creality Print);
    // "; thumbnail_JPG begin" / "_QOI" are other formats and do not match
    char *best = nullptr, *bestEnd = nullptr;
    long bestArea = 0;
    static const char* const MARK[2][2] = { { "thumbnail begin", "thumbnail end" }, { "png begin", "png end" } };
    for (auto& mk : MARK) {
      size_t ml = strlen(mk[0]);
      for (char* p = strstr(body, mk[0]); p; p = strstr(p + 1, mk[0])) {
        int w = 0, h = 0;
        char sep;
        sscanf(p + ml, " %d%c%d", &w, &sep, &h);
        char* data = strchr(p, '\n');
        char* end = data ? strstr(data, mk[1]) : nullptr;
        if (!end) break;
        if ((long)w * h > bestArea) { bestArea = (long)w * h; best = data + 1; bestEnd = end; }
      }
    }
    if (best) {
      // collect the base64 text without "; " and line breaks
      size_t o = 0;
      for (char* q = best; q < bestEnd; q++)
        if (isalnum((unsigned char)*q) || *q == '+' || *q == '/' || *q == '=') best[o++] = *q;
      size_t pngLen = 0;
      uint8_t* png = (uint8_t*)heap_caps_malloc(o, MALLOC_CAP_SPIRAM);
      if (png && mbedtls_base64_decode(png, o, &pngLen, (const unsigned char*)best, o) == 0)
        ok = decodeDeliver(slot, png, pngLen);
      free(png);
    } else {
      Serial.printf("[%s] preview: no thumbnail in the first 128 KB of the G-code\n", pc.name);
    }
  } else {
    Serial.printf("[%s] preview: Moonraker could not read %s\n", pc.name, rel);
  }
  free(buf);
  if (ok) Serial.printf("[%s] preview read from the G-code\n", pc.name);
  return ok;
}

// Prusa: PrusaLink serves the slicer's thumbnail as PNG (path from /api/v1/job, refs.thumbnail)
static bool fetchPrusaThumb(uint8_t slot, const PrinterConfig& pc, const char* path) {
  if (!path[0]) return false;
  char secret[48];
  LOCK();
  strlcpy(secret, g_slots[slot].secret, sizeof(secret));
  UNLOCK();
  const size_t MAXN = 512 * 1024;
  uint8_t* buf = (uint8_t*)heap_caps_malloc(MAXN, MALLOC_CAP_SPIRAM);
  if (!buf) return false;
  size_t n = 0;
  char ctype[48];
  int st = http_request(pc.ip, 80, "GET", path, pc.serial, secret, buf, MAXN, &n, ctype, sizeof(ctype), 8000);
  bool ok = st == 200 && n > 8 && buf[0] == 0x89 && buf[1] == 'P' && decodeDeliver(slot, buf, n);
  if (!ok) Serial.printf("[%s] preview: PrusaLink %s -> %d (%s, %u bytes)\n", pc.name, path, st, ctype, (unsigned)n);
  free(buf);
  return ok;
}

// Snapmaker U1 / Klipper: Moonraker lists the slicer's thumbnails in the file metadata
// ("png:.thumbs/x-300x300.png", below /server/files/gcodes/); without them the preview is read from
// the G-code header like on Creality ("gcode:<file>").
static bool fetchMoonrakerThumb(uint8_t slot, const PrinterConfig& pc, const char* ref) {
  uint16_t port = moonraker_port(slot);
  if (!port) return false;
  char secret[48];
  LOCK();
  strlcpy(secret, g_slots[slot].secret, sizeof(secret));
  UNLOCK();
  if (!strncmp(ref, "gcode:", 6)) return fetchCrealityThumb(slot, pc, ref + 6, port, secret);
  if (strncmp(ref, "png:", 4)) return false;
  const size_t MAXN = 512 * 1024;
  uint8_t* buf = (uint8_t*)heap_caps_malloc(MAXN, MALLOC_CAP_SPIRAM);
  if (!buf) return false;
  size_t n = 0;
  char path[200];
  snprintf(path, sizeof(path), "/server/files/gcodes/%s", ref + 4);
  int st = http_request(pc.ip, port, "GET", path, "", secret, buf, MAXN, &n, nullptr, 0, 8000);
  bool ok = st == 200 && n > 8 && buf[0] == 0x89 && buf[1] == 'P' && decodeDeliver(slot, buf, n);
  if (!ok) Serial.printf("[%s] preview: Moonraker %s -> %d (%u bytes)\n", pc.name, path, st, (unsigned)n);
  else Serial.printf("[%s] preview from Moonraker\n", pc.name);
  free(buf);
  return ok;
}

static void thumbTask(void*) {
  vTaskDelay(pdMS_TO_TICKS(8000));
  for (;;) {
    vTaskDelay(pdMS_TO_TICKS(2000));
    if (WiFi.status() != WL_CONNECTED) continue;
    for (uint8_t i = 0; i < MAX_PRINTERS; i++) {
      if (forget[i]) {
        forget[i] = false;
        loadedKey[i][0] = failedKey[i][0] = 0;
        failCount[i] = 0;
      }
      PrinterConfig pc;
      char gf[128], st[96];
      bool want;
      uint8_t brand;
      LOCK();
      const PrinterState& s = g_state[i];
      want = g_slots[i].used && s.conn == CONN_ONLINE && s.hasData && s.state != ST_IDLE && s.subtask[0];
      pc = g_slots[i].cfg;
      brand = g_slots[i].brand;
      strlcpy(gf, s.gcodeFile, sizeof(gf));
      strlcpy(st, s.subtask, sizeof(st));
      UNLOCK();
      if (!want) continue;
      char key[160];
      snprintf(key, sizeof(key), "%s|%s", st, gf);
      if (!strcmp(key, loadedKey[i])) continue;
      if (!strcmp(key, failedKey[i])) {
        // retry a few times (the file may still be uploading), then give up for this job
        if (failCount[i] >= 3 || millis() - failedAt[i] < 60000UL * failCount[i]) continue;
      } else {
        failCount[i] = 0;
        deliver(i, nullptr, nullptr, nullptr);   // new job: remove the old picture right away
      }
      // a copy on the SD card from before? (printer name + job: the same file name on two
      // printers can be different prints)
      char ckey[200], cpath[64];
      snprintf(ckey, sizeof(ckey), "%s|%s", pc.ip, key);
      cachePathFor(ckey, cpath, sizeof(cpath));
      bool got = fromCache(i, cpath);
      if (got) Serial.printf("[%s] preview from the SD card\n", pc.name);
      if (!got) {
        strlcpy(cacheSave, cpath, sizeof(cacheSave));
        got = brand == BRAND_CREALITY ? fetchCrealityThumb(i, pc, gf)
            : brand == BRAND_PRUSA    ? fetchPrusaThumb(i, pc, gf)
            : brand == BRAND_SNAPMAKER ? fetchMoonrakerThumb(i, pc, gf)
                                      : fetchThumb(i, pc, gf, st);
        cacheSave[0] = 0;
      }
      if (got) {
        strlcpy(loadedKey[i], key, sizeof(loadedKey[i]));
        failedKey[i][0] = 0;
      } else {
        strlcpy(failedKey[i], key, sizeof(failedKey[i]));
        failedAt[i] = millis();
        failCount[i]++;
      }
    }
  }
}

void thumb_start() {
  mbedtls_entropy_init(&entropy);
  mbedtls_ctr_drbg_init(&drbg);
  mbedtls_ctr_drbg_seed(&drbg, mbedtls_entropy_func, &entropy, (const unsigned char*)"thumb", 5);
  if (xTaskCreatePinnedToCoreWithCaps(thumbTask, "thumb", 16384, nullptr, 1, nullptr, 0, MALLOC_CAP_SPIRAM) != pdPASS)
    xTaskCreatePinnedToCore(thumbTask, "thumb", 16384, nullptr, 1, nullptr, 0);
}

// ---------------------------------------------------------------------
//  Demo mode: a shaded cube in the filament color as "model preview"
// ---------------------------------------------------------------------
static bool inQuad(float x, float y, const float* q) {   // convex quad, 4 points (x,y)
  bool pos = false, neg = false;
  for (int i = 0; i < 4; i++) {
    float x1 = q[i * 2], y1 = q[i * 2 + 1], x2 = q[((i + 1) % 4) * 2], y2 = q[((i + 1) % 4) * 2 + 1];
    float c = (x2 - x1) * (y - y1) - (y2 - y1) * (x - x1);
    if (c > 0) pos = true;
    if (c < 0) neg = true;
  }
  return !(pos && neg);
}

void thumb_demo(uint8_t slot, uint32_t rgb) {
  const int N = 256;
  uint8_t* img = (uint8_t*)heap_caps_calloc(N * N, 4, MALLOC_CAP_SPIRAM);
  if (!img) return;
  const float top[8]   = { 128, 30, 222, 84, 128, 138, 34, 84 };
  const float left[8]  = { 34, 84, 128, 138, 128, 238, 34, 184 };
  const float right[8] = { 128, 138, 222, 84, 222, 184, 128, 238 };
  int r = (rgb >> 16) & 0xFF, g = (rgb >> 8) & 0xFF, b = rgb & 0xFF;
  for (int y = 0; y < N; y++)
    for (int x = 0; x < N; x++) {
      float f;
      if (inQuad(x + 0.5f, y + 0.5f, top)) f = 1.35f;
      else if (inQuad(x + 0.5f, y + 0.5f, left)) f = 1.0f;
      else if (inQuad(x + 0.5f, y + 0.5f, right)) f = 0.65f;
      else continue;
      uint8_t* p = img + (y * N + x) * 4;
      p[0] = min(255, (int)(r * f + (f > 1 ? 30 : 0)));
      p[1] = min(255, (int)(g * f + (f > 1 ? 30 : 0)));
      p[2] = min(255, (int)(b * f + (f > 1 ? 30 : 0)));
      p[3] = 255;
    }
  const Frame fr = findFrame(img, N, N);
  uint8_t* s = scaleTo(img, N, N, fr, THUMB_S);
  uint8_t* m = scaleTo(img, N, N, fr, THUMB_F);
  uint8_t* l = scaleTo(img, N, N, fr, THUMB_L);
  free(img);
  if (s && m && l) deliver(slot, s, m, l);
}