#include "fonts.h"
#include "board.h"   // S(): font sizes follow the screen scale

extern "C" {
extern const uint8_t ttf_medium[];
extern const size_t  ttf_medium_size;
extern const uint8_t ttf_semibold[];
extern const size_t  ttf_semibold_size;
extern const uint8_t ttf_bold[];
extern const size_t  ttf_bold_size;
extern const uint8_t ttf_icons[];
extern const size_t  ttf_icons_size;
extern const uint8_t ttf_seg7[];
extern const size_t  ttf_seg7_size;
}

const lv_font_t *F11, *F12, *F14, *F16;
const lv_font_t *S12, *S14, *S16, *S18;
const lv_font_t *B14, *B16, *B18, *B20, *B24, *B28, *B36;
const lv_font_t *I16, *I20, *I24, *I28, *I32, *I48;
const lv_font_t *SEG160, *SEG48;

static lv_font_t* mk(const uint8_t* d, size_t n, int size, size_t cache, const lv_font_t* fallback) {
  lv_font_t* f = lv_tiny_ttf_create_data_ex(d, n, size, LV_FONT_KERNING_NONE, cache);
  if (f) f->fallback = fallback;
  return f;
}

void fonts_init() {
  I16 = mk(ttf_icons, ttf_icons_size, S(16), 32, nullptr);
  I20 = mk(ttf_icons, ttf_icons_size, S(20), 32, nullptr);
  I24 = mk(ttf_icons, ttf_icons_size, S(24), 32, nullptr);
  I28 = mk(ttf_icons, ttf_icons_size, S(28), 24, nullptr);
  I32 = mk(ttf_icons, ttf_icons_size, S(32), 16, nullptr);
  I48 = mk(ttf_icons, ttf_icons_size, S(48), 8, nullptr);

  F11 = mk(ttf_medium, ttf_medium_size, S(11), 96, I16);
  F12 = mk(ttf_medium, ttf_medium_size, S(12), 128, I16);
  F14 = mk(ttf_medium, ttf_medium_size, S(14), 128, I16);
  F16 = mk(ttf_medium, ttf_medium_size, S(16), 128, I20);

  S12 = mk(ttf_semibold, ttf_semibold_size, S(12), 96, I16);
  S14 = mk(ttf_semibold, ttf_semibold_size, S(14), 128, I16);
  S16 = mk(ttf_semibold, ttf_semibold_size, S(16), 128, I20);
  S18 = mk(ttf_semibold, ttf_semibold_size, S(18), 96, I20);

  B14  = mk(ttf_bold, ttf_bold_size, S(14), 96, I16);
  B16  = mk(ttf_bold, ttf_bold_size, S(16), 96, I20);
  B18  = mk(ttf_bold, ttf_bold_size, S(18), 96, I20);
  B20  = mk(ttf_bold, ttf_bold_size, S(20), 96, I24);
  B24  = mk(ttf_bold, ttf_bold_size, S(24), 96, I24);
  B28  = mk(ttf_bold, ttf_bold_size, S(28), 64, I32);
  B36  = mk(ttf_bold, ttf_bold_size, S(36), 32, I32);

  // DSEG7: the size is the digit height; all digits are 0.816 x size wide
  SEG160 = mk(ttf_seg7, ttf_seg7_size, S(160), 12, nullptr);
  SEG48  = mk(ttf_seg7, ttf_seg7_size, S(48), 12, nullptr);
}
