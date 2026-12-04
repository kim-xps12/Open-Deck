#pragma once
// Fonts are rendered at runtime from the embedded TTF files (LVGL Tiny TTF),
// so any size works and umlauts are included.
//   Text:  Inter Medium / SemiBold / Bold, Latin subset (SIL Open Font License)
//   Icons: Google Material Icons (Apache License 2.0)
//   Clock: DSEG7 Classic Bold, seven-segment digits (SIL Open Font License), screensaver only
// Every text font falls back to the icon font, so icons can sit inside text.
// The names give the size on the 800 x 480 layout; on the Tab5 they are drawn 1.5 times
// larger (S() in board.h), e.g. B24 is 36 px there.
#include <lvgl.h>

extern const lv_font_t *F11, *F12, *F14, *F16;          // Medium (body text)
extern const lv_font_t *S12, *S14, *S16, *S18;          // SemiBold
extern const lv_font_t *B14, *B16, *B18, *B20, *B24, *B28, *B36;   // Bold
extern const lv_font_t *I16, *I20, *I24, *I28, *I32, *I48;    // icons only
extern const lv_font_t *SEG160, *SEG48;                        // seven-segment digits (screensaver clock)

void fonts_init();

#define ICO_SAVER        "\xEE\xA9\x86"   // nights_stay (moon): open the screensaver
#define ICO_SD           "\xEE\x98\xA3"   // sd_card
#define ICO_BAR_CHART    "\xEE\x89\x8B"   // insert_chart (statistics)
#define ICO_USB          "\xEE\x87\xA0"   // usb: powered over USB, no battery
#define ICO_BOLT         "\xEE\xA8\x8B"   // bolt: battery is charging

// Material Icons code points (UTF-8 via \u escapes)
#define ICO_ADD          ""
#define ICO_ARROW_BACK   ""
#define ICO_BED          ""
#define ICO_CHECK        ""
#define ICO_CHECK_CIRCLE ""
#define ICO_CLOSE        ""
#define ICO_DELETE       ""
#define ICO_EDIT         ""
#define ICO_ERROR        ""
#define ICO_EXPAND_MORE  ""
#define ICO_FAN          ""
#define ICO_FLAG         ""
#define ICO_HISTORY      ""
#define ICO_HOME         ""
#define ICO_ARROW_FWD    ""
#define ICO_SQUARE       ""
#define ICO_LIGHT_OFF    ""
#define ICO_CAMERA       ""
#define ICO_HOURGLASS    ""
#define ICO_INFO         ""
#define ICO_LAYERS       ""
#define ICO_LIGHT        ""
#define ICO_LOCK         ""
#define ICO_MORE_VERT    ""
#define ICO_NOZZLE       ""
#define ICO_PALETTE      ""
#define ICO_PAUSE        ""
#define ICO_PLAY         ""
#define ICO_PRINT        ""
#define ICO_PRINT_OFF    ""
#define ICO_PRIORITY     ""
#define ICO_REFRESH      ""
#define ICO_RESTART      ""
#define ICO_SCHEDULE     ""
#define ICO_SEARCH       ""
#define ICO_SETTINGS     ""
#define ICO_SPEED        ""
#define ICO_SPOOL        ""
#define ICO_STOP         ""
#define ICO_THERMO       ""
#define ICO_TIMER        ""
#define ICO_UPDATE       ""
#define ICO_VISIBILITY   ""
#define ICO_VIS_OFF      ""
#define ICO_WARNING      ""
#define ICO_WIFI         ""
#define ICO_WIFI_OFF     ""
#define ICO_WIFI_FIND    ""
#define ICO_WIFI_BAR4    ""   // signal strength as bars (like a phone)
#define ICO_WIFI_BAR3    ""
#define ICO_WIFI_BAR2    ""
#define ICO_WIFI_BAR1    ""
#define ICO_WATER        ""
#define ICO_HVAC         ""
