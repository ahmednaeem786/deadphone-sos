#include <Arduino.h>
#include <BLE.h>
#include <DNSServer.h>
#include <LittleFS.h>
#include <Preferences.h>
#include <SD_MMC.h>
#include <SPI.h>
#include <WebServer.h>
#include <Wire.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <Adafruit_GFX.h>
#include <Adafruit_ST7789.h>
#include <Fonts/FreeSans9pt7b.h>
#include <Fonts/FreeSansBold9pt7b.h>
#include <Fonts/FreeSansBold12pt7b.h>
#include <Fonts/FreeSansBold18pt7b.h>
#include <driver/gpio.h>
#include <esp_bt.h>
#include <esp_sleep.h>
#include <mbedtls/md.h>
#include <sys/time.h>
#include <time.h>

// Dual-network BLE: Google Find Hub (0xFEAA) + Apple Find My (0x004C)
#define ENABLE_APPLE_BEACON 1

// Local gitignored keys
#include "google_eids.h"
#include "firmware_keys.h"

// Optional instant Wi-Fi SOS (copy firmware/wifi_secrets.example.h -> keys/wifi_secrets.h)
#if __has_include("wifi_secrets.h")
  #include "wifi_secrets.h"
  #define HAS_WIFI_SECRETS 1
#else
  #define HAS_WIFI_SECRETS 0
#endif

// Optional personal Emergency (ICE) card (copy firmware/ice_secrets.example.h -> keys/ice_secrets.h)
#if __has_include("ice_secrets.h")
  #include "ice_secrets.h"
#else
  #define ICE_NAME       "deadphone-sos Owner"
  #define ICE_OWN_PHONE  "Set keys/ice_secrets.h"
  #define ICE_BLOOD_TYPE "--"
  #define ICE_CONDITIONS "None"
  #define ICE_ALLERGIES  "None"
  #define ICE_DOB        "--"
  #define ICE_BODY_STATS "--"
  #define ICE_C1_LABEL   "Contact 1"
  #define ICE_C1_PHONE   "--"
  #define ICE_C2_LABEL   "Contact 2"
  #define ICE_C2_PHONE   "--"
  #define ICE_C3_LABEL   "Contact 3"
  #define ICE_C3_PHONE   "--"
  #define ICE_ADDR_LINE1 "Edit keys/ice_secrets.h"
  #define ICE_ADDR_LINE2 ""
  #define ICE_ADDR_LINE3 ""
#endif

// Optional offline 2FA / TOTP secrets (copy firmware/totp_secrets.example.h -> keys/totp_secrets.h)
#if __has_include("totp_secrets.h")
  #include "totp_secrets.h"
#else
  #define TOTP_PIN "1234"
  struct TotpAccount { const char *name; const char *base32Secret; };
  static const TotpAccount TOTP_ACCOUNTS[] = {
    { "Demo 2FA", "JBSWY3DPEHPK3PXP" },
  };
#endif
static constexpr size_t TOTP_COUNT = sizeof(TOTP_ACCOUNTS) / sizeof(TOTP_ACCOUNTS[0]);

// ---------------------------------------------------------------------------
// Waveshare ESP32-S3-Touch-LCD-1.54 Pinout
// ---------------------------------------------------------------------------
static constexpr int PIN_BAT_ADC   = 1;
static constexpr int PIN_BAT_EN    = 2;
static constexpr int PIN_CHG_STAT  = 3;   // ETA6098 CHG_STAT (active LOW when charging)
static constexpr int PIN_KEY_OK    = 0;   // KEY_MINUS / BOOT
static constexpr int PIN_KEY_SOS   = 4;   // KEY_PLUS
static constexpr int PIN_KEY_PWR   = 5;   // KEY_PWR

static constexpr int PIN_LCD_SCLK  = 38;
static constexpr int PIN_LCD_MOSI  = 39;
static constexpr int PIN_LCD_RST   = 40;
static constexpr int PIN_LCD_DC    = 45;
static constexpr int PIN_LCD_CS    = 21;
static constexpr int PIN_LCD_BL    = 46;

// Official Waveshare ESP32-S3-Touch-LCD-1.54 CST816 Touch pins
static constexpr int PIN_TP_SDA    = 42;
static constexpr int PIN_TP_SCL    = 41;
static constexpr int PIN_TP_RST    = 47;
static constexpr int PIN_TP_INT    = 48;
static constexpr uint8_t CST816_ADDR = 0x15;

// Official Waveshare ESP32-S3-Touch-LCD-1.54 MicroSD (4-bit SD_MMC) pins
static constexpr int PIN_SD_CLK    = 16;
static constexpr int PIN_SD_CMD    = 15;
static constexpr int PIN_SD_D0     = 17;
static constexpr int PIN_SD_D1     = 18;
static constexpr int PIN_SD_D2     = 13;
static constexpr int PIN_SD_D3     = 14;

// ---------------------------------------------------------------------------
// One UI 8 Watch Color System (True AMOLED Black + Soft Squircles, RGB565)
// ---------------------------------------------------------------------------
static constexpr uint16_t C_BG         = 0x0000;  // True AMOLED Pitch Black (#000000)
static constexpr uint16_t C_CARD       = 0x18E4;  // One UI Soft Charcoal (#1A1D24)
static constexpr uint16_t C_CARD_DARK  = 0x10A2;  // Deep Pill Track (#111419)
static constexpr uint16_t C_BORDER     = 0x2967;  // Subtle One UI Divider (#292E39)
static constexpr uint16_t C_HEADER     = 0x0000;  // Seamless Watch Top Bar
static constexpr uint16_t C_WHITE      = 0xFFFF;
static constexpr uint16_t C_TEXT_DIM   = 0x9CF3;  // One UI Secondary Gray
static constexpr uint16_t C_OK         = 0x262B;  // One UI Mint Emerald (#22C55E)
static constexpr uint16_t C_OK_DIM     = 0x09C4;  // Soft Mint Tint
static constexpr uint16_t C_SOS        = 0xFA27;  // One UI Signal Coral (#FF453A)
static constexpr uint16_t C_SOS_DIM    = 0x40A2;  // Soft Coral Tint
static constexpr uint16_t C_IDLE       = 0xFDE4;  // One UI Warm Amber (#FBBF24)
static constexpr uint16_t C_IDLE_DIM   = 0x39A0;  // Soft Amber Tint
static constexpr uint16_t C_GOOGLE     = 0x4C7F;  // One UI Cobalt Blue (#4A8EFF)
static constexpr uint16_t C_APPLE      = 0xE73D;  // Platinum Silver (#E2E8F0)
static constexpr uint16_t C_CYAN       = 0x3DFD;  // One UI Sky Aqua (#38BDF8)
static constexpr uint16_t C_CYAN_DIM   = 0x0A27;  // Soft Aqua Tint

enum BeaconMode : uint8_t { MODE_OK = 0, MODE_SOS = 1, MODE_IDLE = 2, MODE_TAG = 3 };
enum NetworkSlot : uint8_t { SLOT_GOOGLE = 0, SLOT_APPLE = 1 };
enum UiPage : uint8_t {
  PAGE_LOCK = 0,
  PAGE_BEACON = 1,
  PAGE_RADAR = 2,
  PAGE_SETTINGS = 3,
  PAGE_ICE = 4,
  PAGE_PIN = 5,
  PAGE_TOTP = 6,
  PAGE_SPOTIFY = 7,
  PAGE_WIFI = 8,
  PAGE_VOICE = 9,
  PAGE_MACROS = 10,
  PAGE_AI = 11
};

static BeaconMode  currentMode   = MODE_OK;
static NetworkSlot currentSlot   = SLOT_GOOGLE;
static UiPage      currentPage   = PAGE_BEACON;
static UiPage      iceReturnPage = PAGE_BEACON;
static uint8_t     iceTab        = 0;       // 0 = Contacts, 1 = Medical & Address
static bool        helpApActive  = false;   // SOS-NEED-HELP-OPEN-ME Wi-Fi Captive Portal
static DNSServer   dnsServer;
static WebServer   helpWebServer(80);

// Offline 2FA / TOTP & PIN state
static char          pinEntry[5]     = "";
static uint8_t       pinLen          = 0;
static bool          pinErrorFlash   = false;
static size_t        totpIdx         = 0;
static bool          totpUnlocked    = false;
static unsigned long lastTotpDraw    = 0;
static int           tileIndex       = 0;  // 0=Beacon, 1=AI, 2=Spotify, 3=Voice, 4=Macros, 5=ICE, 6=Radar, 7=2FA, 8=Settings
static constexpr int TILE_COUNT      = 9;
static const UiPage  TILE_PAGES[TILE_COUNT] = {
  PAGE_BEACON, PAGE_AI, PAGE_SPOTIFY, PAGE_VOICE, PAGE_MACROS, PAGE_ICE, PAGE_RADAR, PAGE_TOTP, PAGE_SETTINGS
};
static bool        screenOn    = true;
static unsigned long lastUiTouch     = 0;
static unsigned long lastSlotSwitch  = 0;
static unsigned long lastBatDraw     = 0;
static unsigned long lastWifiSosTry  = 0;

static constexpr unsigned long RADAR_TIMEOUT_MS     = 25000;
static constexpr unsigned long SLOT_DURATION_MS     = 5000;
static constexpr unsigned long TAG_SLOT_DURATION_MS = 15000;   // Longer slot window for 2-3+ day TAG mode
static constexpr unsigned long WIFI_SOS_RETRY_MS    = 180000;  // Retry open Wi-Fi every 3 min in SOS

// Slide-to-Unlock track geometry
static constexpr int SLIDE_X      = 16;
static constexpr int SLIDE_Y      = 178;
static constexpr int SLIDE_W      = 208;
static constexpr int SLIDE_H      = 48;
static constexpr int KNOB_MIN_X   = SLIDE_X + 4;
static constexpr int KNOB_MAX_X   = SLIDE_X + SLIDE_W - 44;
static constexpr int KNOB_SIZE    = 40;
static int  sliderKnobX           = KNOB_MIN_X;
static bool sliderDragging        = false;

// Persistent user settings (saved in NVS via Preferences)
static Preferences prefs;
static uint8_t lcdBrightnessPct   = 35;     // Default 35%
static uint8_t spkVolumePct       = 80;     // Default 80% speaker volume (ES8311 reg 0x32)
static unsigned long screenTimeoutMs = 8000; // 5s / 8s / 15s
static bool slideLockEnabled      = true;   // Slide-to-Unlock on wake
static uint32_t bootId            = 0;      // Persistent monotonic boot counter (NVS)
static bool sdMounted             = false;  // Full-time MicroSD logger status

struct RadarStats {
  int bleTotal   = 0;
  int bleAndroid = 0;  // Google (0x00E0) / Samsung (0x0075) / 0xFEAA
  int bleApple   = 0;  // Apple (0x004C)
  int bestRssi   = -127;
  int wifiTotal  = 0;
  int wifiOpen   = 0;
};
static RadarStats lastRadar;

static SPIClass spiLcd(FSPI);
static Adafruit_ST7789 lcd(&spiLcd, PIN_LCD_CS, PIN_LCD_DC, PIN_LCD_RST);
static GFXcanvas16 *fb         = nullptr;
static uint16_t    *prevFrame  = nullptr;  // PSRAM snapshot for 60FPS tile slide animation
static uint16_t    *compFrame  = nullptr;  // PSRAM composite buffer for smooth transitions
static bool         suppressFlush = false;
static uint8_t      pulsePhase = 0;
#define tft (*fb)

static void flushDisplay() {
  if (!fb || suppressFlush) return;
  lcd.drawRGBBitmap(0, 0, fb->getBuffer(), 240, 240);
}

// Distinct LSB-first static random MACs for Google Find Hub
static const uint8_t GOOGLE_MAC_OK[6]  = {0x01, 0x00, 0x00, 0xE2, 0xD1, 0xC2};
static const uint8_t GOOGLE_MAC_SOS[6] = {0x02, 0x00, 0x00, 0xE2, 0xD1, 0xC2};

// Forward declarations
static void startBleSlot(BeaconMode mode, NetworkSlot slot);
static void stopBle();

// ---------------------------------------------------------------------------
// Battery Helper (Waveshare 1.54" 1:2 voltage divider on GPIO 1, calibrated 3500-4180mV)
// ---------------------------------------------------------------------------
static uint32_t lastBatMvSample   = 0;
static bool     batRisingFlag     = false;
static bool     wokeFromLowBat    = false;
static unsigned long screenOffMs  = 0;
RTC_DATA_ATTR static bool     rtcTagDutyActive = false;
RTC_DATA_ATTR static bool     rtcResumeTagUi   = false;
RTC_DATA_ATTR static uint32_t rtcTagCycles     = 0;

static uint32_t readBatteryMv() {
  uint32_t sum = 0;
  for (int i = 0; i < 8; i++) {
    sum += analogReadMilliVolts(PIN_BAT_ADC);
  }
  uint32_t rawMv = sum / 8;
  if (rawMv < 500) return 0;
  return (rawMv < 1500) ? (rawMv * 3) : (rawMv * 2);
}

static int readBatteryPercent() {
  uint32_t batMv = readBatteryMv();
  if (batMv == 0) return -1;
  // Compensate ~95mV charger-rail boost while ETA6098 is actively charging (CHG_STAT LOW)
  int mv = static_cast<int>(batMv);
  if (digitalRead(PIN_CHG_STAT) == LOW) mv -= 95;

  // 11-point LiPo discharge curve calibrated from real MicroSD logs with anti-brownout sag margin
  static const int16_t kMv[11]  = { 3545, 3580, 3615, 3660, 3710, 3765, 3830, 3900, 3970, 4030, 4080 };
  static const int8_t  kPct[11] = {    0,    5,   10,   20,   30,   40,   50,   65,   80,   90,  100 };

  if (mv <= kMv[0]) return 0;
  if (mv >= kMv[10]) return 100;
  for (int i = 0; i < 10; i++) {
    if (mv >= kMv[i] && mv <= kMv[i + 1]) {
      return map(mv, kMv[i], kMv[i + 1], kPct[i], kPct[i + 1]);
    }
  }
  return 100;
}

static bool isCharging() {
  // 1. Hardware ETA6098 CHG_STAT pin (active LOW while charging)
  if (digitalRead(PIN_CHG_STAT) == LOW) return true;
  // 2. USB CDC data connection (laptop/PC USB port)
  if (Serial) return true;
  return false;
}

// ---------------------------------------------------------------------------
// CST816 Touch Helper (I2C polling, 180-deg rotated)
// ---------------------------------------------------------------------------
static bool readTouch(int16_t &x, int16_t &y) {
  Wire.beginTransmission(CST816_ADDR);
  Wire.write(0x02);  // Finger count register
  if (Wire.endTransmission(false) != 0) return false;
  if (Wire.requestFrom(CST816_ADDR, static_cast<uint8_t>(5)) != 5) return false;

  uint8_t fingers = Wire.read();
  uint8_t xh = Wire.read();
  uint8_t xl = Wire.read();
  uint8_t yh = Wire.read();
  uint8_t yl = Wire.read();

  if (fingers == 0 || fingers > 2) return false;
  int16_t rx = ((xh & 0x0F) << 8) | xl;
  int16_t ry = ((yh & 0x0F) << 8) | yl;
  // Matches lcd.setRotation(1) (90-deg clockwise from base 180-deg touch orientation)
  x = 239 - ry;
  y = rx;
  return true;
}

// ---------------------------------------------------------------------------
// Backlight & Typography Helpers
// ---------------------------------------------------------------------------
static void applyBacklight(bool on) {
  if (!on) {
    analogWrite(PIN_LCD_BL, 0);
  } else {
    uint8_t effPct = lcdBrightnessPct;
    int pct = readBatteryPercent();
    if (pct >= 0 && pct <= 12 && !isCharging() && effPct > 25) {
      effPct = 25;  // Low-battery power saver caps backlight to prevent voltage sag
    }
    uint8_t pwm = static_cast<uint8_t>(map(effPct, 0, 100, 0, 255));
    if (pwm < 15) pwm = 15;
    analogWrite(PIN_LCD_BL, pwm);
  }
}

static void setScreen(bool on) {
  screenOn = on;
  if (on) {
    setCpuFrequencyMhz(160);
    lcd.enableSleep(false);
    delay(5);
    applyBacklight(true);
    lastUiTouch = millis();
  } else {
    screenOffMs = millis();
    applyBacklight(false);
    lcd.enableSleep(true);  // ST7789 hardware SLPIN cuts display controller draw
    if (currentMode != MODE_SOS) {
      setCpuFrequencyMhz(80);  // 80MHz idle clock across OK / TAG / IDLE for longer battery life
    }
  }
}

static void drawCenteredText(const char *text, int cx, int baselineY, const GFXfont *font, uint16_t color) {
  tft.setFont(font);
  tft.setTextSize(1);
  tft.setTextColor(color);
  int16_t x1, y1;
  uint16_t w, h;
  tft.getTextBounds(text, 0, baselineY, &x1, &y1, &w, &h);
  tft.setCursor(cx - static_cast<int>(w) / 2, baselineY);
  tft.print(text);
  tft.setFont(nullptr);
}

static uint16_t modePrimaryColor(BeaconMode m) {
  if (m == MODE_SOS) return C_SOS;
  if (m == MODE_OK)  return C_OK;
  if (m == MODE_TAG) return C_CYAN;
  return C_IDLE;
}

static uint16_t modeDimColor(BeaconMode m) {
  if (m == MODE_SOS) return C_SOS_DIM;
  if (m == MODE_OK)  return C_OK_DIM;
  if (m == MODE_TAG) return C_CYAN_DIM;
  return C_IDLE_DIM;
}

// ---------------------------------------------------------------------------
// Vector Icons & Top Status Bar
// ---------------------------------------------------------------------------
static void drawLightningBolt(int x, int y, uint16_t col) {
  // Crisp 9x13 vector lightning bolt (2 filled triangles)
  tft.fillTriangle(x + 5, y,     x,     y + 7, x + 4, y + 7, col);
  tft.fillTriangle(x + 3, y + 6, x + 8, y + 6, x + 2, y + 13, col);
}

static void drawBatteryIcon(int x, int y, int pct, bool charging) {
  // Capsule outline (26x13) + positive terminal nub
  tft.drawRoundRect(x, y, 26, 13, 3, charging ? C_IDLE : C_TEXT_DIM);
  tft.fillRect(x + 26, y + 3, 2, 7, charging ? C_IDLE : C_TEXT_DIM);

  uint16_t fillCol = C_OK;
  int fillW = 20;
  if (pct < 0) {
    fillCol = C_CYAN;
    fillW = 20;
  } else {
    if (charging) fillCol = C_CYAN;
    else if (pct <= 20) fillCol = C_SOS;
    else if (pct <= 40) fillCol = C_IDLE;
    fillW = map(pct, 0, 100, 2, 22);
  }
  tft.fillRoundRect(x + 2, y + 2, fillW, 9, 2, fillCol);
}

static void drawStatusHeader(bool flush = false) {
  tft.fillRect(0, 0, 240, 30, C_HEADER);

  // Left: live mode status dot + One UI Watch MYT (UTC+8) Digital Clock
  tft.fillCircle(14, 15, 4, modePrimaryColor(currentMode));
  tft.setFont(&FreeSansBold9pt7b);
  tft.setTextSize(1);
  tft.setTextColor(C_WHITE);
  tft.setCursor(25, 20);
  time_t nowUtc = time(nullptr);
  if (nowUtc >= 1700000000) {
    time_t myt = nowUtc + 8 * 3600;
    struct tm tmLocal;
    gmtime_r(&myt, &tmLocal);
    char clk[10];
    snprintf(clk, sizeof(clk), "%02d:%02d", tmLocal.tm_hour, tmLocal.tm_min);
    tft.print(clk);
  } else {
    tft.print("WATCH");
  }
  tft.setFont(nullptr);

  // Right: optional lightning bolt + % label + battery capsule
  int pct = readBatteryPercent();
  bool chg = isCharging();
  char buf[12];
  if (pct >= 0) snprintf(buf, sizeof(buf), "%d%%", pct);
  else snprintf(buf, sizeof(buf), "USB");

  tft.setFont(&FreeSans9pt7b);
  tft.setTextColor(chg ? C_IDLE : (pct >= 0 && pct <= 20 ? C_SOS : C_TEXT_DIM));
  int16_t x1, y1;
  uint16_t w, h;
  tft.getTextBounds(buf, 0, 20, &x1, &y1, &w, &h);
  int textX = 200 - static_cast<int>(w);
  tft.setCursor(textX, 20);
  tft.print(buf);
  tft.setFont(nullptr);

  if (chg) {
    drawLightningBolt(textX - 12, 9, C_IDLE);
  }
  drawBatteryIcon(205, 9, pct, chg);
  if (flush) flushDisplay();
}

static void drawRadioIcon(int cx, int cy, BeaconMode mode, uint16_t col) {
  if (mode == MODE_IDLE) {
    tft.fillRoundRect(cx - 9, cy - 11, 6, 22, 3, col);
    tft.fillRoundRect(cx + 3, cy - 11, 6, 22, 3, col);
    return;
  }
  // Subtle One UI breathing pulse rings
  int rOuter = 16 + (pulsePhase % 3);
  int rMid   = 11 + ((pulsePhase + 1) % 2);
  tft.drawCircle(cx, cy, rOuter, modeDimColor(mode));
  tft.drawCircle(cx, cy, rMid, col);
  tft.fillCircle(cx, cy, 5, col);
}

static void drawTileDots(int activeIdx, uint16_t activeCol) {
  // Galaxy Watch-style bottom page indicator (9 tiles, centered at y = 233)
  int startX = 60;
  for (int i = 0; i < TILE_COUNT; i++) {
    int cx = startX + i * 15;
    if (i == activeIdx) {
      tft.fillRoundRect(cx - 5, 231, 11, 5, 2, activeCol);
    } else {
      tft.fillCircle(cx, 233, 2, C_BORDER);
    }
  }
}

// ---------------------------------------------------------------------------
// Hero Network Pill (updated every 5s when Google <-> Apple switches)
// ---------------------------------------------------------------------------
static void drawNetworkBadge(const char *toast = nullptr, bool flush = false) {
  // Clears & redraws the subtitle strip inside the Hero Card (y = 70..94)
  tft.fillRect(64, 70, 160, 22, C_CARD);

  if (toast) {
    tft.setFont(&FreeSans9pt7b);
    tft.setTextColor(C_CYAN);
    tft.setCursor(66, 86);
    tft.print(toast);
    tft.setFont(nullptr);
    if (flush) flushDisplay();
    return;
  }

  if (currentMode == MODE_IDLE) {
    tft.fillRoundRect(66, 72, 92, 19, 6, C_IDLE_DIM);
    tft.setFont(&FreeSansBold9pt7b);
    tft.setTextColor(C_IDLE);
    tft.setCursor(74, 86);
    tft.print("BLE OFF");
    tft.setFont(nullptr);
    if (flush) flushDisplay();
    return;
  }

  // Network pill (left) + TX power pill (right)
  bool isGoogle = (currentSlot == SLOT_GOOGLE);
  uint16_t netCol = isGoogle ? C_GOOGLE : C_APPLE;
  const char *netTxt = isGoogle ? "GOOGLE" : "APPLE";

  tft.fillRoundRect(66, 72, 82, 19, 6, C_CARD_DARK);
  tft.drawRoundRect(66, 72, 82, 19, 6, netCol);
  drawCenteredText(netTxt, 107, 86, &FreeSansBold9pt7b, netCol);

  const char *pwrTxt = (currentMode == MODE_SOS) ? "+20dB" : (currentMode == MODE_TAG ? "+6dB" : "+9dB");
  uint16_t pwrCol = (currentMode == MODE_SOS) ? C_SOS : (currentMode == MODE_TAG ? C_CYAN : C_TEXT_DIM);
  tft.fillRoundRect(154, 72, 62, 19, 6, C_CARD_DARK);
  drawCenteredText(pwrTxt, 185, 86, &FreeSans9pt7b, pwrCol);
  if (flush) flushDisplay();
}

// ---------------------------------------------------------------------------
// Screen 1: Lock Screen (Interactive Slide-to-Unlock)
// ---------------------------------------------------------------------------
static void drawSliderTrack(int knobX) {
  // Track pill
  tft.fillRoundRect(SLIDE_X, SLIDE_Y, SLIDE_W, SLIDE_H, 24, C_CARD);
  tft.drawRoundRect(SLIDE_X, SLIDE_Y, SLIDE_W, SLIDE_H, 24, C_BORDER);

  // Subtle green progress fill behind knob
  int fillW = (knobX - SLIDE_X) + KNOB_SIZE / 2;
  if (fillW > 20) {
    tft.fillRoundRect(SLIDE_X + 2, SLIDE_Y + 2, fillW, SLIDE_H - 4, 22, C_OK_DIM);
  }

  // Hint text if knob hasn't covered it yet
  if (knobX < SLIDE_X + 46) {
    drawCenteredText("SLIDE TO UNLOCK", SLIDE_X + SLIDE_W / 2 + 16, SLIDE_Y + 30, &FreeSans9pt7b, C_TEXT_DIM);
  }

  // Draggable circular/pill thumb knob
  uint16_t knobCol = (knobX >= KNOB_MAX_X - 20) ? C_OK : C_WHITE;
  tft.fillCircle(knobX + KNOB_SIZE / 2, SLIDE_Y + SLIDE_H / 2, KNOB_SIZE / 2, knobCol);
  // Crisp chevron arrow inside knob
  int cx = knobX + KNOB_SIZE / 2;
  int cy = SLIDE_Y + SLIDE_H / 2;
  tft.drawLine(cx - 4, cy - 6, cx + 3, cy,     C_BG);
  tft.drawLine(cx - 3, cy - 6, cx + 4, cy,     C_BG);
  tft.drawLine(cx + 3, cy,     cx - 4, cy + 6, C_BG);
  tft.drawLine(cx + 4, cy,     cx - 3, cy + 6, C_BG);
  flushDisplay();
}

static void drawLockScreen() {
  tft.fillScreen(C_BG);
  drawStatusHeader();

  uint16_t col = modePrimaryColor(currentMode);
  uint16_t dim = modeDimColor(currentMode);

  // 1-tap public ICE button on top-right of Lock Screen (accessible while locked!)
  tft.fillRoundRect(178, 36, 52, 26, 8, C_SOS_DIM);
  tft.drawRoundRect(178, 36, 52, 26, 8, C_SOS);
  drawCenteredText("ICE", 204, 54, &FreeSansBold9pt7b, C_WHITE);

  // Central glowing status emblem
  tft.fillCircle(120, 92, 46, dim);
  tft.drawCircle(120, 92, 46, col);
  tft.drawCircle(120, 92, 34, C_BORDER);

  const char *modeLbl = (currentMode == MODE_SOS) ? "SOS"
                        : (currentMode == MODE_OK ? "OK"
                        : (currentMode == MODE_TAG ? "TAG" : "IDLE"));
  drawCenteredText(modeLbl, 120, 102, &FreeSansBold18pt7b, C_WHITE);

  // Subtitle pill below emblem
  if (isCharging()) {
    drawLightningBolt(62, 146, C_IDLE);
    drawCenteredText("CHARGING", 126, 158, &FreeSansBold9pt7b, C_IDLE);
  } else {
    const char *sub = (currentMode == MODE_SOS)
                          ? "DUAL BLE +20dBm ACTIVE"
                          : (currentMode == MODE_OK
                                 ? "DUAL BLE +9dBm ACTIVE"
                                 : (currentMode == MODE_TAG
                                        ? "KEYCHAIN TAG (LOW PWR)"
                                        : "BROADCASTING PAUSED"));
    drawCenteredText(sub, 120, 158, &FreeSans9pt7b, col);
  }

  // Slide-to-Unlock pill at bottom
  sliderKnobX = KNOB_MIN_X;
  sliderDragging = false;
  drawSliderTrack(sliderKnobX);
}

// ---------------------------------------------------------------------------
// Tile 1: Main Beacon Dashboard (Spacious 2x2 Human-Finger Mode Grid!)
// ---------------------------------------------------------------------------
static void drawUi(const char *toast = nullptr) {
  tft.fillScreen(C_BG);
  drawStatusHeader();

  uint16_t col = modePrimaryColor(currentMode);

  // Compact One UI 8 Watch Hero Squircle Pill (y = 33..97, r = 18)
  tft.fillRoundRect(10, 33, 220, 64, 18, C_CARD);
  tft.drawRoundRect(10, 33, 220, 64, 18, modeDimColor(currentMode));
  drawRadioIcon(38, 65, currentMode, col);

  tft.setFont(&FreeSansBold12pt7b);
  tft.setTextSize(1);
  tft.setTextColor(C_WHITE);
  tft.setCursor(66, 60);
  if (currentMode == MODE_SOS) tft.print("SOS ACTIVE");
  else if (currentMode == MODE_OK) tft.print("OK ACTIVE");
  else if (currentMode == MODE_TAG) tft.print("TAG MODE");
  else tft.print("PAUSED");
  tft.setFont(nullptr);

  drawNetworkBadge(toast, false);

  // One UI 8 Watch 2x2 Soft Squircle Mode Tiles (106x56px, r = 18!)
  struct ModeBtn { int x; int y; const char *lbl; const char *sub; BeaconMode m; uint16_t activeCol; uint16_t dimCol; };
  ModeBtn btns[4] = {
    {  10, 103, "OK",   "+9dBm",   MODE_OK,   C_OK,   C_OK_DIM   },
    { 124, 103, "TAG",  "2-3 DAY", MODE_TAG,  C_CYAN, C_CYAN_DIM },
    {  10, 165, "IDLE", "BLE OFF", MODE_IDLE, C_IDLE, C_IDLE_DIM },
    { 124, 165, "SOS",  "+20dBm",  MODE_SOS,  C_SOS,  C_SOS_DIM  },
  };

  for (int i = 0; i < 4; i++) {
    bool active = (currentMode == btns[i].m);
    uint16_t bg  = active ? btns[i].activeCol : C_CARD;
    uint16_t brd = active ? C_WHITE : btns[i].dimCol;
    uint16_t txt = active ? C_BG : btns[i].activeCol;
    uint16_t sub = active ? C_BG : C_TEXT_DIM;

    tft.fillRoundRect(btns[i].x, btns[i].y, 106, 56, 18, bg);
    tft.drawRoundRect(btns[i].x, btns[i].y, 106, 56, 18, brd);
    drawCenteredText(btns[i].lbl, btns[i].x + 53, btns[i].y + 28, &FreeSansBold12pt7b, txt);
    drawCenteredText(btns[i].sub, btns[i].x + 53, btns[i].y + 47, &FreeSans9pt7b, sub);
  }

  drawTileDots(0, col);
  flushDisplay();
}

// ---------------------------------------------------------------------------
// Screen 5: Emergency Info (ICE) Card + SOS Captive Portal Wi-Fi Beacon
// ---------------------------------------------------------------------------
static String buildIcePortalHtml() {
  String clean1 = String(ICE_C1_PHONE); clean1.replace(" ", ""); clean1.replace("-", "");
  String clean2 = String(ICE_C2_PHONE); clean2.replace(" ", ""); clean2.replace("-", "");
  String clean3 = String(ICE_C3_PHONE); clean3.replace(" ", ""); clean3.replace("-", "");
  String h = "<!doctype html><html><head><meta charset='utf-8'>"
             "<meta name='viewport' content='width=device-width,initial-scale=1'>"
             "<title>EMERGENCY ICE</title><style>"
             "body{background:#090d14;color:#f8fafc;font-family:-apple-system,sans-serif;margin:0;padding:16px}"
             ".hdr{background:#dc2626;padding:14px;border-radius:12px;text-align:center;font-weight:800;font-size:20px}"
             ".card{background:#121824;border:1px solid #263248;border-radius:12px;padding:14px;margin-top:12px}"
             ".lbl{color:#94a3b8;font-size:12px;text-transform:uppercase;letter-spacing:.5px}"
             ".val{font-size:17px;font-weight:700;margin-top:2px;margin-bottom:8px}"
             ".btn{display:block;background:#10b981;color:#05070a;text-decoration:none;font-weight:800;"
             "text-align:center;padding:13px;border-radius:10px;margin-top:10px;font-size:16px}"
             ".b2{background:#38bdf8}"
             "</style></head><body>"
             "<div class='hdr'>EMERGENCY / ICE INFO</div>"
             "<div id='clk' style='text-align:center;font-size:12px;color:#94a3b8;margin-top:8px'>Offline ICE Portal</div>"
             "<div class='card'><div class='lbl'>Owner</div><div class='val'>" ICE_NAME "</div>"
             "<div class='lbl'>Blood / Conditions / Allergies</div>"
             "<div class='val'>" ICE_BLOOD_TYPE " &middot; " ICE_CONDITIONS " &middot; Allergy: " ICE_ALLERGIES "</div>"
             "<div class='lbl'>DOB &amp; Stats</div><div class='val'>" ICE_DOB " (" ICE_BODY_STATS ")</div>"
             "<div class='lbl'>Address</div><div class='val'>" ICE_ADDR_LINE1 "<br>" ICE_ADDR_LINE2 "<br>" ICE_ADDR_LINE3 "</div></div>"
             "<div class='card'><div class='lbl'>Tap to Call Family Immediately</div>"
             "<a class='btn' href='tel:" + clean1 + "'>Call " ICE_C1_LABEL " (" ICE_C1_PHONE ")</a>"
             "<a class='btn b2' href='tel:" + clean2 + "'>Call " ICE_C2_LABEL " (" ICE_C2_PHONE ")</a>"
             "<a class='btn b2' href='tel:" + clean3 + "'>Call " ICE_C3_LABEL " (" ICE_C3_PHONE ")</a>"
             "</div><script>(function(){var t=Math.floor(Date.now()/1000);if(t>1700000000){"
             "fetch('/sync?t='+t).then(function(r){if(r.ok){var e=document.getElementById('clk');"
             "if(e){e.style.color='#10b981';e.textContent='Device UTC clock auto-synced (offline)';}}})"
             ".catch(function(){});}})();</script></body></html>";
  return h;
}

static void sendPortalRedirect() {
  Serial.printf("[HELP-AP] 302 -> http://%s%s\n",
                helpWebServer.hostHeader().c_str(), helpWebServer.uri().c_str());
  helpWebServer.sendHeader("Location", String("http://") + WiFi.softAPIP().toString() + "/", true);
  helpWebServer.sendHeader("Cache-Control", "no-cache, no-store, must-revalidate");
  helpWebServer.send(302, "text/plain", "");
}

static void startHelpAp() {
  if (helpApActive) return;
  WiFi.mode(WIFI_AP);
  WiFi.softAP("SOS-NEED-HELP-OPEN-ME");
  WiFi.setTxPower(WIFI_POWER_19_5dBm);
  delay(100);
  dnsServer.setErrorReplyCode(DNSReplyCode::NoError);
  dnsServer.start(53, "*", WiFi.softAPIP());

  helpWebServer.on("/", []() {
    String ipStr = WiFi.softAPIP().toString();
    if (helpWebServer.hostHeader().length() > 0 && helpWebServer.hostHeader() != ipStr) {
      sendPortalRedirect();
      return;
    }
    Serial.println("[HELP-AP] 200 -> Serving ICE emergency page");
    helpWebServer.sendHeader("Cache-Control", "no-cache, no-store, must-revalidate");
    helpWebServer.send(200, "text/html", buildIcePortalHtml());
  });
  helpWebServer.on("/sync", []() {
    String tArg = helpWebServer.arg("t");
    long long ts = strtoll(tArg.c_str(), nullptr, 10);
    helpWebServer.sendHeader("Cache-Control", "no-cache, no-store, must-revalidate");
    helpWebServer.sendHeader("Access-Control-Allow-Origin", "*");
    if (ts >= 1700000000LL) {
      struct timeval tv;
      tv.tv_sec = static_cast<time_t>(ts);
      tv.tv_usec = 0;
      settimeofday(&tv, nullptr);
      Serial.printf("[HELP-AP] Offline UTC clock auto-synced from client: %lld\n", ts);
      helpWebServer.send(200, "text/plain", "OK");
    } else {
      helpWebServer.send(400, "text/plain", "BAD_TS");
    }
  });
  // Universal Captive Portal probe redirects (Android, iOS/macOS, Windows, Linux/Firefox)
  helpWebServer.on("/generate_204", sendPortalRedirect);
  helpWebServer.on("/gen_204", sendPortalRedirect);
  helpWebServer.on("/hotspot-detect.html", sendPortalRedirect);
  helpWebServer.on("/library/test/success.html", sendPortalRedirect);
  helpWebServer.on("/connecttest.txt", sendPortalRedirect);
  helpWebServer.on("/ncsi.txt", sendPortalRedirect);
  helpWebServer.on("/redirect", sendPortalRedirect);
  helpWebServer.on("/fwlink", sendPortalRedirect);
  helpWebServer.on("/canonical.html", sendPortalRedirect);
  helpWebServer.on("/success.txt", sendPortalRedirect);
  helpWebServer.onNotFound(sendPortalRedirect);

  helpWebServer.begin();
  helpApActive = true;
  Serial.printf("[HELP-AP] Captive Portal ON: 'SOS-NEED-HELP-OPEN-ME' (%s)\n",
                WiFi.softAPIP().toString().c_str());
}

static void stopHelpAp() {
  if (!helpApActive) return;
  helpWebServer.stop();
  dnsServer.stop();
  WiFi.softAPdisconnect(true);
  WiFi.mode(WIFI_OFF);
  helpApActive = false;
  Serial.println("[HELP-AP] Captive Portal OFF");
}

static void drawIcePage() {
  tft.fillScreen(C_BG);
  drawStatusHeader();

  // Crimson ICE Header Banner (y = 36..62)
  tft.fillRoundRect(10, 36, 220, 26, 8, C_SOS);
  // Mini white medical cross
  tft.fillRect(19, 46, 12, 6, C_WHITE);
  tft.fillRect(22, 43, 6, 12, C_WHITE);
  tft.setFont(&FreeSansBold9pt7b);
  tft.setTextColor(C_WHITE);
  tft.setCursor(38, 55);
  tft.print(iceTab == 0 ? "ICE CONTACTS" : "MEDICAL & ADDR");
  // Blood type badge on right
  tft.fillRoundRect(190, 39, 36, 20, 6, C_BG);
  drawCenteredText(ICE_BLOOD_TYPE, 208, 54, &FreeSansBold9pt7b, C_SOS);

  if (iceTab == 0) {
    // Owner strip
    tft.fillRoundRect(10, 68, 220, 34, 8, C_CARD);
    tft.drawRoundRect(10, 68, 220, 34, 8, C_BORDER);
    tft.setFont(&FreeSansBold9pt7b);
    tft.setTextColor(C_WHITE);
    tft.setCursor(16, 83);
    tft.print(ICE_NAME);
    tft.setFont(nullptr);
    tft.setTextSize(1);
    tft.setTextColor(C_CYAN);
    tft.setCursor(16, 90);
    tft.print("Self: " ICE_OWN_PHONE);

    // 3 Emergency Contacts card (y = 108..184)
    tft.fillRoundRect(10, 108, 220, 76, 8, C_CARD);
    tft.drawRoundRect(10, 108, 220, 76, 8, C_SOS_DIM);

    struct ContactRow { const char *lbl; const char *num; int y; };
    ContactRow rows[3] = {
      { ICE_C1_LABEL, ICE_C1_PHONE, 125 },
      { ICE_C2_LABEL, ICE_C2_PHONE, 150 },
      { ICE_C3_LABEL, ICE_C3_PHONE, 175 },
    };
    for (int i = 0; i < 3; i++) {
      tft.setFont(&FreeSansBold9pt7b);
      tft.setTextColor(C_OK);
      tft.setCursor(16, rows[i].y);
      tft.print(rows[i].lbl);
      tft.setFont(&FreeSans9pt7b);
      tft.setTextColor(C_WHITE);
      tft.setCursor(72, rows[i].y);
      tft.print(rows[i].num);
    }
    tft.setFont(nullptr);
  } else {
    // Medical Info Card (y = 68..126)
    tft.fillRoundRect(10, 68, 220, 58, 8, C_CARD);
    tft.drawRoundRect(10, 68, 220, 58, 8, C_SOS_DIM);
    tft.setFont(&FreeSans9pt7b);
    tft.setTextColor(C_WHITE);
    tft.setCursor(16, 85);
    tft.print("Cond: " ICE_CONDITIONS "  Allg: " ICE_ALLERGIES);
    tft.setCursor(16, 104);
    tft.print("DOB: " ICE_DOB);
    tft.setTextColor(C_TEXT_DIM);
    tft.setCursor(16, 121);
    tft.print("Stats: " ICE_BODY_STATS);
    tft.setFont(nullptr);

    // Address Card (y = 132..184)
    tft.fillRoundRect(10, 132, 220, 52, 8, C_CARD);
    tft.drawRoundRect(10, 132, 220, 52, 8, C_BORDER);
    tft.setTextSize(1);
    tft.setTextColor(C_CYAN);
    tft.setCursor(16, 138);
    tft.print("ADDRESS:");
    tft.setTextColor(C_WHITE);
    tft.setCursor(16, 150);
    tft.print(ICE_ADDR_LINE1);
    tft.setCursor(16, 161);
    tft.print(ICE_ADDR_LINE2);
    tft.setCursor(16, 172);
    tft.print(ICE_ADDR_LINE3);
  }

  // 2 BIG One UI Pill Buttons (106x38px, r = 18): [ MEDICAL/CALL ] [ HELP AP ]
  tft.fillRoundRect(10, 186, 106, 38, 18, C_CARD);
  tft.drawRoundRect(10, 186, 106, 38, 18, C_CYAN_DIM);
  drawCenteredText(iceTab == 0 ? "MEDICAL" : "CONTACTS", 63, 211, &FreeSansBold9pt7b, C_CYAN);

  if (iceReturnPage == PAGE_LOCK) {
    tft.fillRoundRect(124, 186, 106, 38, 18, C_CARD);
    tft.drawRoundRect(124, 186, 106, 38, 18, C_BORDER);
    drawCenteredText("BACK", 177, 211, &FreeSansBold9pt7b, C_WHITE);
  } else {
    tft.fillRoundRect(124, 186, 106, 38, 18, helpApActive ? C_SOS : C_CARD);
    tft.drawRoundRect(124, 186, 106, 38, 18, helpApActive ? C_WHITE : C_IDLE_DIM);
    drawCenteredText(helpApActive ? "AP: ON" : "HELP AP", 177, 211, &FreeSansBold9pt7b, helpApActive ? C_WHITE : C_IDLE);
    drawTileDots(5, C_SOS);
  }
  flushDisplay();
}

// ---------------------------------------------------------------------------
// Screen 3: Signal Radar (2x2 Tactical Metric Cards)
// ---------------------------------------------------------------------------
static void drawRadarPage(bool scanning) {
  tft.fillScreen(C_BG);
  drawStatusHeader();

  if (scanning) {
    tft.drawCircle(120, 118, 62, C_OK_DIM);
    tft.drawCircle(120, 118, 42, C_OK_DIM);
    tft.drawCircle(120, 118, 22, C_CYAN);
    tft.drawLine(58, 118, 182, 118, C_BORDER);
    tft.drawLine(120, 56, 120, 180, C_BORDER);
    tft.fillCircle(120, 118, 5, C_CYAN);
    drawCenteredText("SCANNING RF...", 120, 206, &FreeSansBold12pt7b, C_CYAN);
    flushDisplay();
    return;
  }

  // Coverage rating pill (y = 38..66)
  const char *rating = "LOW";
  uint16_t ratingCol = C_SOS;
  if (lastRadar.bleAndroid >= 3 || lastRadar.bleApple >= 5 || lastRadar.bleTotal >= 8 || lastRadar.wifiOpen > 0) {
    rating = "STRONG";
    ratingCol = C_OK;
  } else if (lastRadar.bleAndroid >= 1 || lastRadar.bleApple >= 1 || lastRadar.bleTotal >= 3) {
    rating = "FAIR";
    ratingCol = C_IDLE;
  }

  tft.fillRoundRect(12, 38, 216, 28, 8, ratingCol);
  char badge[28];
  snprintf(badge, sizeof(badge), "RELAY: %s", rating);
  drawCenteredText(badge, 120, 58, &FreeSansBold9pt7b, C_BG);

  // 2x2 Metric Grid (y = 74..184)
  auto drawCard = [](int x, int y, const char *title, const char *val, uint16_t valCol) {
    tft.fillRoundRect(x, y, 104, 52, 10, C_CARD);
    tft.drawRoundRect(x, y, 104, 52, 10, C_BORDER);
    drawCenteredText(title, x + 52, y + 18, &FreeSans9pt7b, C_TEXT_DIM);
    drawCenteredText(val,   x + 52, y + 43, &FreeSansBold12pt7b, valCol);
  };

  char vBle[16], vRssi[16], vNet[20], vWifi[16];
  snprintf(vBle,  sizeof(vBle),  "%d", lastRadar.bleTotal);
  if (lastRadar.bestRssi > -127) snprintf(vRssi, sizeof(vRssi), "%ddB", lastRadar.bestRssi);
  else snprintf(vRssi, sizeof(vRssi), "--");
  snprintf(vNet,  sizeof(vNet),  "A:%d  i:%d", lastRadar.bleAndroid, lastRadar.bleApple);
  snprintf(vWifi, sizeof(vWifi), "%d / %d", lastRadar.wifiOpen, lastRadar.wifiTotal);

  drawCard(12,  74, "BLE TOTAL",  vBle,  C_CYAN);
  drawCard(124, 74, "BEST RSSI",  vRssi, C_WHITE);
  drawCard(12, 132, "AND / IOS",  vNet,  C_GOOGLE);
  drawCard(124,132, "OPEN WIFI",  vWifi, lastRadar.wifiOpen > 0 ? C_OK : C_TEXT_DIM);

  // Full-width BIG One UI Pill [ RESCAN RF ] button (216x40px, r = 20)
  tft.fillRoundRect(12, 184, 216, 40, 20, C_GOOGLE);
  drawCenteredText("RESCAN RF", 120, 210, &FreeSansBold9pt7b, C_WHITE);
  drawTileDots(6, C_CYAN);
  flushDisplay();
}

// ---------------------------------------------------------------------------
// Screen 4: Settings Page (Brightness, Auto-Off, Slide-Lock)
// ---------------------------------------------------------------------------
static void drawSettingsPage() {
  tft.fillScreen(C_BG);
  drawStatusHeader();

  // Brightness card (y = 38..118)
  tft.fillRoundRect(12, 38, 216, 78, 12, C_CARD);
  tft.drawRoundRect(12, 38, 216, 78, 12, C_BORDER);

  char bLbl[24];
  snprintf(bLbl, sizeof(bLbl), "Brightness: %d%%", lcdBrightnessPct);
  drawCenteredText(bLbl, 120, 58, &FreeSansBold9pt7b, C_WHITE);

  // Progress bar
  tft.fillRoundRect(22, 66, 196, 10, 5, C_CARD_DARK);
  int fillW = map(lcdBrightnessPct, 0, 100, 8, 196);
  tft.fillRoundRect(22, 66, fillW, 10, 5, C_IDLE);

  // [-] and [+] buttons (y = 82..110)
  tft.fillRoundRect(22, 82, 92, 28, 8, C_CARD_DARK);
  tft.drawRoundRect(22, 82, 92, 28, 8, C_BORDER);
  drawCenteredText("-", 68, 102, &FreeSansBold12pt7b, C_WHITE);

  tft.fillRoundRect(126, 82, 92, 28, 8, C_CARD_DARK);
  tft.drawRoundRect(126, 82, 92, 28, 8, C_BORDER);
  drawCenteredText("+", 172, 102, &FreeSansBold12pt7b, C_WHITE);

  // Compact 2-column One UI pill toggles: [ Off: Xs ] | [ Lock: ON/OFF ] (y = 122..164)
  char tLbl[16];
  snprintf(tLbl, sizeof(tLbl), "Off: %lus", screenTimeoutMs / 1000);
  tft.fillRoundRect(10, 122, 106, 42, 18, C_CARD);
  tft.drawRoundRect(10, 122, 106, 42, 18, C_CYAN_DIM);
  drawCenteredText(tLbl, 63, 148, &FreeSansBold9pt7b, C_CYAN);

  char lLbl[16];
  snprintf(lLbl, sizeof(lLbl), "Lock: %s", slideLockEnabled ? "ON" : "OFF");
  uint16_t lCol = slideLockEnabled ? C_OK : C_TEXT_DIM;
  tft.fillRoundRect(124, 122, 106, 42, 18, C_CARD);
  tft.drawRoundRect(124, 122, 106, 42, 18, slideLockEnabled ? C_OK_DIM : C_BORDER);
  drawCenteredText(lLbl, 177, 148, &FreeSansBold9pt7b, lCol);

  // Full-width BIG One UI Cobalt Pill: [ WI-FI NETWORKS ] (y = 172..222, 220x50px!)
  tft.fillRoundRect(10, 172, 220, 50, 22, C_GOOGLE);
  drawCenteredText("WI-FI NETWORKS", 120, 203, &FreeSansBold9pt7b, C_WHITE);

  drawTileDots(8, C_GOOGLE);
  flushDisplay();
}

// ---------------------------------------------------------------------------
// Screen 6 & 7: 4-Digit PIN Keypad + Offline RFC 6238 TOTP 2FA Authenticator
// ---------------------------------------------------------------------------
static size_t base32Decode(const char *encoded, uint8_t *out, size_t maxOut) {
  uint32_t buffer = 0;
  int bitsLeft = 0;
  size_t count = 0;
  for (const char *p = encoded; *p && count < maxOut; p++) {
    char c = *p;
    if (c == ' ' || c == '-' || c == '=') continue;
    int val = -1;
    if (c >= 'A' && c <= 'Z') val = c - 'A';
    else if (c >= 'a' && c <= 'z') val = c - 'a';
    else if (c >= '2' && c <= '7') val = c - '2' + 26;
    if (val < 0) continue;
    buffer = (buffer << 5) | static_cast<uint32_t>(val);
    bitsLeft += 5;
    if (bitsLeft >= 8) {
      out[count++] = static_cast<uint8_t>((buffer >> (bitsLeft - 8)) & 0xFF);
      bitsLeft -= 8;
    }
  }
  return count;
}

static uint32_t computeTotp(const char *base32Secret, time_t utcNow) {
  uint8_t key[64];
  size_t keyLen = base32Decode(base32Secret, key, sizeof(key));
  if (keyLen == 0) return 0;

  uint64_t counter = static_cast<uint64_t>(utcNow) / 30ULL;
  uint8_t msg[8];
  for (int i = 7; i >= 0; i--) {
    msg[i] = static_cast<uint8_t>(counter & 0xFF);
    counter >>= 8;
  }

  // RFC 2104 HMAC-SHA1 using mbedtls_md (avoids MBEDTLS_MD_HMAC_C header mismatch in IDF 5)
  const mbedtls_md_info_t *mdInfo = mbedtls_md_info_from_type(MBEDTLS_MD_SHA1);
  if (!mdInfo) return 0;

  uint8_t kBlock[64];
  memset(kBlock, 0, sizeof(kBlock));
  memcpy(kBlock, key, keyLen);

  uint8_t innerBuf[64 + 8];
  uint8_t outerBuf[64 + 20];
  for (int i = 0; i < 64; i++) {
    innerBuf[i] = kBlock[i] ^ 0x36;
    outerBuf[i] = kBlock[i] ^ 0x5C;
  }
  memcpy(innerBuf + 64, msg, sizeof(msg));

  uint8_t innerHash[20];
  uint8_t hmac[20];
  mbedtls_md(mdInfo, innerBuf, sizeof(innerBuf), innerHash);
  memcpy(outerBuf + 64, innerHash, sizeof(innerHash));
  mbedtls_md(mdInfo, outerBuf, sizeof(outerBuf), hmac);

  int offset = hmac[19] & 0x0F;
  uint32_t binCode = ((static_cast<uint32_t>(hmac[offset] & 0x7F)) << 24) |
                     ((static_cast<uint32_t>(hmac[offset + 1] & 0xFF)) << 16) |
                     ((static_cast<uint32_t>(hmac[offset + 2] & 0xFF)) << 8) |
                     (static_cast<uint32_t>(hmac[offset + 3] & 0xFF));
  return binCode % 1000000UL;
}

static void drawPinPage() {
  tft.fillScreen(C_BG);
  drawStatusHeader();

  drawCenteredText(pinErrorFlash ? "WRONG PIN" : "ENTER 2FA PIN",
                   120, 48, &FreeSansBold9pt7b, pinErrorFlash ? C_SOS : C_CYAN);

  // 4 PIN dots (y = 58..72)
  for (int i = 0; i < 4; i++) {
    int cx = 72 + i * 32;
    if (i < pinLen) tft.fillCircle(cx, 64, 7, pinErrorFlash ? C_SOS : C_OK);
    else tft.drawCircle(cx, 64, 7, C_BORDER);
  }

  // 3x4 keypad grid (y = 80..236, 4 rows x 38px)
  static const char *keys[12] = {
    "1", "2", "3",
    "4", "5", "6",
    "7", "8", "9",
    "CLR", "0", "BACK"
  };
  for (int r = 0; r < 4; r++) {
    for (int c = 0; c < 3; c++) {
      int idx = r * 3 + c;
      int x = 12 + c * 74;
      int y = 80 + r * 39;
      uint16_t brd = (idx == 9) ? C_IDLE : (idx == 11 ? C_SOS : C_BORDER);
      uint16_t txt = (idx == 9) ? C_IDLE : (idx == 11 ? C_SOS : C_WHITE);
      tft.fillRoundRect(x, y, 68, 34, 8, C_CARD);
      tft.drawRoundRect(x, y, 68, 34, 8, brd);
      drawCenteredText(keys[idx], x + 34, y + 23, &FreeSansBold9pt7b, txt);
    }
  }
  flushDisplay();
}

static void drawTotpPage() {
  tft.fillScreen(C_BG);
  drawStatusHeader();

  if (!totpUnlocked) {
    // Locked Vault Tile (zero PIN leak when swiping past!)
    tft.fillCircle(120, 78, 28, C_OK_DIM);
    tft.drawCircle(120, 78, 28, C_OK);
    // Padlock icon
    tft.drawRoundRect(111, 63, 18, 16, 8, C_OK);
    tft.fillRoundRect(107, 74, 26, 20, 4, C_OK);
    tft.fillCircle(120, 84, 3, C_BG);
    drawCenteredText("OFFLINE 2FA VAULT", 120, 126, &FreeSansBold9pt7b, C_WHITE);
    drawCenteredText("PIN-Protected TOTP", 120, 144, &FreeSans9pt7b, C_TEXT_DIM);

    tft.fillRoundRect(20, 158, 200, 56, 26, C_OK);
    drawCenteredText("UNLOCK 2FA", 120, 192, &FreeSansBold9pt7b, C_BG);
    drawTileDots(7, C_OK);
    flushDisplay();
    return;
  }

  const TotpAccount &acc = TOTP_ACCOUNTS[totpIdx];
  time_t nowUtc = time(nullptr);
  bool timeValid = (nowUtc >= 1700000000);

  // Account header pill (y = 36..62)
  tft.fillRoundRect(12, 36, 216, 26, 8, C_CARD);
  tft.drawRoundRect(12, 36, 216, 26, 8, C_OK);
  char hdr[40];
  snprintf(hdr, sizeof(hdr), "%s (%u/%u)", acc.name,
           static_cast<unsigned>(totpIdx + 1), static_cast<unsigned>(TOTP_COUNT));
  drawCenteredText(hdr, 120, 55, &FreeSansBold9pt7b, C_OK);

  // Big 6-digit code card (y = 68..148)
  tft.fillRoundRect(12, 68, 216, 80, 12, C_CARD);
  tft.drawRoundRect(12, 68, 216, 80, 12, timeValid ? C_CYAN : C_IDLE);

  if (timeValid) {
    uint32_t code = computeTotp(acc.base32Secret, nowUtc);
    int secsLeft = 30 - static_cast<int>(nowUtc % 30);
    char codeBuf[12];
    snprintf(codeBuf, sizeof(codeBuf), "%03lu %03lu",
             static_cast<unsigned long>(code / 1000),
             static_cast<unsigned long>(code % 1000));
    drawCenteredText(codeBuf, 120, 114, &FreeSansBold18pt7b, C_WHITE);

    uint16_t barCol = (secsLeft <= 5) ? C_SOS : (secsLeft <= 10 ? C_IDLE : C_OK);
    tft.fillRoundRect(24, 128, 160, 10, 4, C_CARD_DARK);
    int w = map(secsLeft, 0, 30, 4, 160);
    tft.fillRoundRect(24, 128, w, 10, 4, barCol);

    char sBuf[8];
    snprintf(sBuf, sizeof(sBuf), "%ds", secsLeft);
    drawCenteredText(sBuf, 204, 138, &FreeSansBold9pt7b, barCol);
  } else {
    drawCenteredText("SYNC TIME", 120, 108, &FreeSansBold12pt7b, C_IDLE);
    drawCenteredText("Use HELP AP or USB", 120, 132, &FreeSans9pt7b, C_TEXT_DIM);
  }

  // UTC status line (y = 154..176) — tap to force Wi-Fi NTP sync anytime!
  if (timeValid) {
    struct tm tmUtc;
    gmtime_r(&nowUtc, &tmUtc);
    char tBuf[32];
    snprintf(tBuf, sizeof(tBuf), "UTC %02d:%02d:%02d  (Tap Sync)",
             tmUtc.tm_hour, tmUtc.tm_min, tmUtc.tm_sec);
    drawCenteredText(tBuf, 120, 170, &FreeSans9pt7b, C_TEXT_DIM);
  } else {
    drawCenteredText("Tap here for Wi-Fi Sync", 120, 170, &FreeSans9pt7b, C_CYAN);
  }

  // 2 BIG One UI Pill Buttons: [ PREV ] [ NEXT ] (106x40px, r = 20)
  tft.fillRoundRect(10, 184, 106, 40, 20, C_CARD);
  tft.drawRoundRect(10, 184, 106, 40, 20, C_CYAN_DIM);
  drawCenteredText("PREV", 63, 210, &FreeSansBold9pt7b, C_CYAN);

  tft.fillRoundRect(124, 184, 106, 40, 20, C_CARD);
  tft.drawRoundRect(124, 184, 106, 40, 20, C_CYAN_DIM);
  drawCenteredText("NEXT", 177, 210, &FreeSansBold9pt7b, C_CYAN);
  drawTileDots(7, C_OK);
  flushDisplay();
}

// ---------------------------------------------------------------------------
// Dual-Network BLE Advertising (Google Find Hub + Apple Find My) & IDLE Stop
// ---------------------------------------------------------------------------
static void stopBle() {
  BLEAdvertising adv = BLE.getAdvertising();
  adv.stop();
  Serial.println("[BLE] PAUSED / IDLE (radio silent)");
}

static void startBleSlot(BeaconMode mode, NetworkSlot slot) {
  if (mode == MODE_IDLE) {
    stopBle();
    return;
  }

  BLEAdvertising adv = BLE.getAdvertising();
  adv.stop();
  delay(35);

  BLEAdvertisementData advData;
  uint8_t macLsb[6];

  if (slot == SLOT_GOOGLE) {
    const uint8_t *eid = (mode == MODE_SOS) ? GOOGLE_SOS_EID : GOOGLE_OK_EID;
    memcpy(macLsb, (mode == MODE_SOS) ? GOOGLE_MAC_SOS : GOOGLE_MAC_OK, 6);

    uint8_t svcData[22];
    svcData[0] = 0x41;               // FMDN frame type
    memcpy(&svcData[1], eid, 20);    // 20-byte EID
    svcData[21] = 0x00;              // Hashed flags

    advData.setFlags(BLEAdvFlag::GeneralDisc | BLEAdvFlag::BrEdrNotSupported);
    advData.setServiceData(BLEUUID(static_cast<uint16_t>(0xFEAA)), svcData, sizeof(svcData));
  } else {
    const uint8_t *key = (mode == MODE_SOS) ? SOS_ADV_KEY : OK_ADV_KEY;
    macLsb[5] = static_cast<uint8_t>(key[0] | 0xC0);
    macLsb[4] = key[1];
    macLsb[3] = key[2];
    macLsb[2] = key[3];
    macLsb[1] = key[4];
    macLsb[0] = key[5];

    uint8_t mfgData[27];
    mfgData[0] = 0x12;  // Offline Finding type
    mfgData[1] = 0x19;  // Length (25 bytes follow)
    mfgData[2] = 0x00;  // Status byte
    memcpy(&mfgData[3], &key[6], 22);
    mfgData[25] = static_cast<uint8_t>(key[0] >> 6);
    mfgData[26] = 0x00;  // Hint

    advData.setManufacturerData(0x004C, mfgData, sizeof(mfgData));
  }

  BLE.setOwnAddressType(BTAddress::Type::Random);
  BTAddress customAddr(macLsb, BTAddress::Type::Random);
  BLE.setOwnAddress(customAddr);

  esp_power_level_t targetPwr = (mode == MODE_SOS)
                                    ? ESP_PWR_LVL_P20
                                    : (mode == MODE_TAG ? ESP_PWR_LVL_P6 : ESP_PWR_LVL_P9);
  esp_err_t pwrErr = esp_ble_tx_power_set(ESP_BLE_PWR_TYPE_ADV, targetPwr);
  esp_ble_tx_power_set(ESP_BLE_PWR_TYPE_DEFAULT, targetPwr);
  esp_power_level_t actualPwr = esp_ble_tx_power_get(ESP_BLE_PWR_TYPE_ADV);
  int actualDbm = (actualPwr == ESP_PWR_LVL_P20) ? 20 : (-24 + static_cast<int>(actualPwr) * 3);

  adv.reset();
  adv.setScanResponse(false);
  adv.setType(BLEAdvType::NonConnectable);
  if (mode == MODE_SOS) {
    adv.setInterval(20, 30);      // BLE spec minimum for fastest passerby pickup
  } else if (mode == MODE_TAG) {
    adv.setInterval(800, 1000);   // Ultra-low-power multi-day keychain tracking
  } else {
    adv.setInterval(100, 200);    // Balanced check-in interval for OK
  }
  adv.setAdvertisementData(advData);

  BTStatus st = adv.start(0);
  Serial.printf("[BLE] Mode=%s | Slot=%s | MAC=%02X:%02X:%02X:%02X:%02X:%02X | txPwr=%+ddBm (err=%d) | st=%d\n",
                mode == MODE_SOS ? "SOS" : (mode == MODE_TAG ? "TAG" : "OK"),
                slot == SLOT_GOOGLE ? "GOOGLE" : "APPLE",
                macLsb[5], macLsb[4], macLsb[3], macLsb[2], macLsb[1], macLsb[0],
                actualDbm, static_cast<int>(pwrErr), static_cast<int>(st));
}

// ---------------------------------------------------------------------------
// Optional Instant + Periodic Wi-Fi SOS Fallback
// ---------------------------------------------------------------------------
#if HAS_WIFI_SECRETS
static bool smtpReadLine(WiFiClientSecure &cli, const char *expect) {
  unsigned long t = millis();
  while (millis() - t < 4000) {
    if (cli.available()) {
      String line = cli.readStringUntil('\n');
      if (line.startsWith(expect)) return true;
    }
    delay(10);
  }
  return false;
}

static bool trySmtpOverCurrentWifi(const char *ssidLabel) {
  WiFiClientSecure cli;
  cli.setInsecure();
  cli.setTimeout(4);
  if (!cli.connect(WIFI_SMTP_HOST, WIFI_SMTP_PORT)) {
    return false;
  }

  auto b64 = [](const String &s) -> String {
    static const char *tbl = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    String out;
    int val = 0, valb = -6;
    for (uint8_t c : s) {
      val = (val << 8) + c;
      valb += 8;
      while (valb >= 0) { out += tbl[(val >> valb) & 0x3F]; valb -= 6; }
    }
    if (valb > -6) out += tbl[((val << 8) >> (valb + 8)) & 0x3F];
    while (out.length() % 4) out += '=';
    return out;
  };

  String cleanPass = String(WIFI_SMTP_PASS);
  cleanPass.replace(" ", "");

  bool ok = smtpReadLine(cli, "220");
  cli.println("EHLO deadphone-sos");
  ok = ok && smtpReadLine(cli, "250");
  cli.println("AUTH LOGIN");
  ok = ok && smtpReadLine(cli, "334");
  cli.println(b64(String(WIFI_SMTP_USER)));
  ok = ok && smtpReadLine(cli, "334");
  cli.println(b64(cleanPass));
  ok = ok && smtpReadLine(cli, "235");
  cli.printf("MAIL FROM:<%s>\r\n", WIFI_SMTP_USER);
  ok = ok && smtpReadLine(cli, "250");
  cli.printf("RCPT TO:<%s>\r\n", WIFI_ALERT_TO);
  ok = ok && smtpReadLine(cli, "250");
  cli.println("DATA");
  ok = ok && smtpReadLine(cli, "354");
  cli.printf("From: %s\r\nTo: %s\r\nSubject: SOS ALERT [DIRECT WIFI]\r\n\r\n"
             "INSTANT SOS triggered on Waveshare ESP32-S3!\r\n"
             "Wi-Fi SSID: %s\r\nRSSI: %d dBm\r\n"
             "Battery: %d%%\r\n"
             "Continuing Dual Google+Apple BLE beacon now.\r\n.\r\n",
             WIFI_SMTP_USER, WIFI_ALERT_TO, ssidLabel, WiFi.RSSI(), readBatteryPercent());
  ok = ok && smtpReadLine(cli, "250");
  cli.println("QUIT");
  cli.stop();
  return ok;
}

static bool sendInstantWifiSos() {
  Serial.println("[WIFI] Trying saved & open Wi-Fi for instant SOS...");
  WiFi.mode(WIFI_STA);

  for (size_t i = 0; i < sizeof(SAVED_WIFIS) / sizeof(SAVED_WIFIS[0]); i++) {
    WiFi.begin(SAVED_WIFIS[i].ssid, SAVED_WIFIS[i].password);
    unsigned long t = millis();
    while (WiFi.status() != WL_CONNECTED && millis() - t < 4000) delay(100);
    if (WiFi.status() == WL_CONNECTED) {
      bool sent = trySmtpOverCurrentWifi(SAVED_WIFIS[i].ssid);
      WiFi.disconnect(true);
      if (sent) { WiFi.mode(WIFI_OFF); return true; }
    } else {
      WiFi.disconnect(true);
    }
  }

  int n = WiFi.scanNetworks(/*async=*/false, /*show_hidden=*/false);
  int tried = 0;
  for (int i = 0; i < n && tried < 3; i++) {
    if (WiFi.encryptionType(i) != WIFI_AUTH_OPEN) continue;
    String ssid = WiFi.SSID(i);
    if (ssid.isEmpty()) continue;
    tried++;
    Serial.printf("[WIFI] Trying open Wi-Fi '%s' (%ld dBm)...\n", ssid.c_str(), static_cast<long>(WiFi.RSSI(i)));
    WiFi.begin(ssid.c_str());
    unsigned long t = millis();
    while (WiFi.status() != WL_CONNECTED && millis() - t < 4000) delay(100);
    if (WiFi.status() == WL_CONNECTED) {
      bool sent = trySmtpOverCurrentWifi(ssid.c_str());
      WiFi.disconnect(true);
      if (sent) {
        WiFi.scanDelete();
        WiFi.mode(WIFI_OFF);
        return true;
      }
    } else {
      WiFi.disconnect(true);
    }
  }

  WiFi.scanDelete();
  WiFi.mode(WIFI_OFF);
  return false;
}
#endif

// ---------------------------------------------------------------------------
// Persistent Dual Event Logger (Internal LittleFS + Crash-Safe MicroSD CSV)
// ---------------------------------------------------------------------------
static const char *modeNameStr(BeaconMode m) {
  if (m == MODE_SOS)  return "SOS";
  if (m == MODE_OK)   return "OK";
  if (m == MODE_TAG)  return "TAG";
  return "IDLE";
}

static void initSdLogger() {
  SD_MMC.setPins(PIN_SD_CLK, PIN_SD_CMD, PIN_SD_D0, PIN_SD_D1, PIN_SD_D2, PIN_SD_D3);
  bool ok = SD_MMC.begin("/sdcard", false, false, SDMMC_FREQ_DEFAULT);
  if (!ok) {
    // Fallback to 1-bit SD_MMC if card prefers 1-bit bus
    ok = SD_MMC.begin("/sdcard", true, false, SDMMC_FREQ_DEFAULT);
  }
  if (!ok || SD_MMC.cardType() == CARD_NONE) {
    sdMounted = false;
    Serial.println("[SD] No MicroSD card mounted (continuing with internal LittleFS only)");
    return;
  }
  sdMounted = true;
  uint64_t cardMb = SD_MMC.cardSize() / (1024ULL * 1024ULL);
  Serial.printf("[SD] MicroSD mounted! Size=%llu MB (full-time CSV logging active)\n",
                static_cast<unsigned long long>(cardMb));

  if (!SD_MMC.exists("/deadphone_log.csv")) {
    File hdr = SD_MMC.open("/deadphone_log.csv", FILE_WRITE);
    if (hdr) {
      hdr.println("boot_id,utc_iso,uptime_s,bat_pct,bat_mv,charging,mode,event");
      hdr.flush();
      hdr.close();
    }
  }
}

static const char *resetReasonStr(esp_reset_reason_t r) {
  switch (r) {
    case ESP_RST_POWERON:   return "POWERON";
    case ESP_RST_EXT:       return "EXT_PIN";
    case ESP_RST_SW:        return "SW_RESET";
    case ESP_RST_PANIC:     return "PANIC_CRASH";
    case ESP_RST_INT_WDT:   return "INT_WDT";
    case ESP_RST_TASK_WDT:  return "TASK_WDT";
    case ESP_RST_WDT:       return "OTHER_WDT";
    case ESP_RST_DEEPSLEEP: return "DEEPSLEEP";
    case ESP_RST_BROWNOUT:  return "BROWNOUT";
    case ESP_RST_USB:       return "USB_RESET";
    default:                return "UNKNOWN";
  }
}

static void logEvent(const char *msg) {
  Serial.println(msg);
  int pct = readBatteryPercent();
  uint32_t batMv = readBatteryMv();
  bool chg = isCharging();
  unsigned long upSec = millis() / 1000;

  File f = LittleFS.open("/events.log", FILE_APPEND);
  if (f) {
    f.printf("[#%lu][%lus][BAT=%d%%] %s\n",
             static_cast<unsigned long>(bootId), upSec, pct, msg);
    f.close();
  }

  if (sdMounted) {
    time_t nowUtc = time(nullptr);
    char utcBuf[24];
    if (nowUtc >= 1700000000) {
      struct tm tmUtc;
      gmtime_r(&nowUtc, &tmUtc);
      snprintf(utcBuf, sizeof(utcBuf), "%04d-%02d-%02dT%02d:%02d:%02dZ",
               tmUtc.tm_year + 1900, tmUtc.tm_mon + 1, tmUtc.tm_mday,
               tmUtc.tm_hour, tmUtc.tm_min, tmUtc.tm_sec);
    } else {
      snprintf(utcBuf, sizeof(utcBuf), "UNSYNCED");
    }

    String cleanMsg(msg);
    cleanMsg.replace(",", ";");
    cleanMsg.replace("\r", " ");
    cleanMsg.replace("\n", " ");

    File sf = SD_MMC.open("/deadphone_log.csv", FILE_APPEND);
    if (sf) {
      sf.printf("%lu,%s,%lu,%d,%lu,%d,%s,%s\n",
                static_cast<unsigned long>(bootId), utcBuf, upSec, pct,
                static_cast<unsigned long>(batMv), chg ? 1 : 0,
                modeNameStr(currentMode), cleanMsg.c_str());
      sf.flush();
      sf.close();
    }
  }
}

static void dumpEventLog() {
  Serial.println("=== INTERNAL LITTLEFS LOG START ===");
  File f = LittleFS.open("/events.log", FILE_READ);
  if (!f) {
    Serial.println("(empty)");
  } else {
    while (f.available()) Serial.write(f.read());
    f.close();
  }
  Serial.println("=== INTERNAL LITTLEFS LOG END ===");
}

static void dumpSdLog() {
  if (!sdMounted) {
    Serial.println("[SD] Not mounted (insert a FAT32 MicroSD card and reboot).");
    return;
  }
  File sf = SD_MMC.open("/deadphone_log.csv", FILE_READ);
  if (!sf) {
    Serial.println("[SD] /deadphone_log.csv not found.");
    return;
  }
  size_t sz = sf.size();
  uint64_t cardMb = SD_MMC.cardSize() / (1024ULL * 1024ULL);
  Serial.printf("=== SD LOG (/deadphone_log.csv | %lu bytes | Card %llu MB) ===\n",
                static_cast<unsigned long>(sz), static_cast<unsigned long long>(cardMb));
  // Show last 4096 bytes if file is large
  if (sz > 4096) {
    sf.seek(sz - 4096);
    sf.readStringUntil('\n');
    Serial.println("...(showing tail)...");
  }
  while (sf.available()) Serial.write(sf.read());
  sf.close();
  Serial.println("=== SD LOG END ===");
}

#include "wifi_manager.h"
#include "spotify_remote.h"
#include "usb_hid_tools.h"
#include "sd_file_server.h"
#include "voice_recorder.h"
#include "voice_ai.h"

static void drawCurrentTile() {
  if (currentPage == PAGE_BEACON)        drawUi();
  else if (currentPage == PAGE_AI)       drawAiPage();
  else if (currentPage == PAGE_SPOTIFY)  drawSpotifyPage();
  else if (currentPage == PAGE_VOICE)    drawVoicePage();
  else if (currentPage == PAGE_MACROS)   drawMacrosPage();
  else if (currentPage == PAGE_ICE)      drawIcePage();
  else if (currentPage == PAGE_RADAR)    drawRadarPage(false);
  else if (currentPage == PAGE_TOTP)     drawTotpPage();
  else if (currentPage == PAGE_SETTINGS) drawSettingsPage();
  else if (currentPage == PAGE_WIFI)     drawWifiPage();
  else if (currentPage == PAGE_LOCK)     drawLockScreen();
  else if (currentPage == PAGE_PIN)      drawPinPage();
}

static void animateTileSlide(int dir) {
  // Smooth 6-frame ease-out horizontal slide (keeps top 30px status bar anchored!)
  if (!fb || !prevFrame || !compFrame) {
    flushDisplay();
    return;
  }
  uint16_t *nextBuf = fb->getBuffer();
  // Copy steady top status header (rows 0..29) from new frame
  memcpy(compFrame, nextBuf, 240 * 30 * sizeof(uint16_t));

  static const int offsets[6] = { 54, 112, 162, 200, 224, 240 };
  for (int f = 0; f < 6; f++) {
    int shift = offsets[f];
    if (shift >= 240) {
      flushDisplay();
      return;
    }
    int rem = 240 - shift;
    for (int y = 30; y < 240; y++) {
      uint16_t *dst = compFrame + y * 240;
      const uint16_t *oldRow = prevFrame + y * 240;
      const uint16_t *newRow = nextBuf + y * 240;
      if (dir > 0) {
        // Next tile slides in from right -> left
        memcpy(dst, oldRow + shift, rem * sizeof(uint16_t));
        memcpy(dst + rem, newRow, shift * sizeof(uint16_t));
      } else {
        // Prev tile slides in from left -> right
        memcpy(dst, newRow + rem, shift * sizeof(uint16_t));
        memcpy(dst + shift, oldRow, rem * sizeof(uint16_t));
      }
    }
    lcd.drawRGBBitmap(0, 0, compFrame, 240, 240);
  }
}

static void switchTile(int delta) {
  if (currentPage == PAGE_AI) stopAiChat();
  if (currentPage == PAGE_SPOTIFY) closeSpotifyRemote();
  if (currentPage == PAGE_VOICE && voiceRecActive) stopVoiceRecording();
  if (currentPage == PAGE_VOICE && sdFilesApActive) stopSdFilesAp();
  if (currentPage == PAGE_TOTP) totpUnlocked = false;
  iceReturnPage = PAGE_BEACON;

  // Snapshot outgoing tile in PSRAM before rendering incoming tile
  if (fb && prevFrame) {
    memcpy(prevFrame, fb->getBuffer(), 240 * 240 * sizeof(uint16_t));
  }
  tileIndex = (tileIndex + delta + TILE_COUNT) % TILE_COUNT;
  currentPage = TILE_PAGES[tileIndex];
  lastUiTouch = millis();

  suppressFlush = true;
  drawCurrentTile();
  suppressFlush = false;
  animateTileSlide(delta);
}

// ---------------------------------------------------------------------------
// Live Signal Radar
// ---------------------------------------------------------------------------
static void runSignalRadar() {
  currentPage = PAGE_RADAR;
  setScreen(true);
  drawRadarPage(true);

  BLEAdvertising adv = BLE.getAdvertising();
  adv.stop();
  delay(40);

  RadarStats st;
  BLEScan scan = BLE.getScan();
  scan.clearResults();
  BLEScan::Results results = scan.startBlocking(2500);
  st.bleTotal = static_cast<int>(results.size());

  for (size_t i = 0; i < results.size(); i++) {
    BLEAdvertisedDevice dev = results.getDevice(i);
    int rssi = dev.getRSSI();
    if (rssi > st.bestRssi) st.bestRssi = rssi;

    uint16_t mfgId = dev.getManufacturerCompanyId();
    if (mfgId == 0x004C) {
      st.bleApple++;
    } else if (mfgId == 0x00E0 || mfgId == 0x0075 ||
               dev.isAdvertisingService(BLEUUID(static_cast<uint16_t>(0xFEAA)))) {
      st.bleAndroid++;
    }
  }
  scan.clearResults();

  // Resume beacon if not IDLE
  if (currentMode != MODE_IDLE) {
    startBleSlot(currentMode, currentSlot);
  }

  WiFi.mode(WIFI_STA);
  WiFi.disconnect(true);
  int wn = WiFi.scanNetworks(/*async=*/false, /*show_hidden=*/false);
  if (wn > 0) {
    st.wifiTotal = wn;
    for (int i = 0; i < wn; i++) {
      if (WiFi.encryptionType(i) == WIFI_AUTH_OPEN) st.wifiOpen++;
    }
  }
  WiFi.scanDelete();
  WiFi.mode(WIFI_OFF);

  lastRadar = st;
  drawRadarPage(false);
  lastUiTouch = millis();

  char summary[112];
  snprintf(summary, sizeof(summary),
           "[RADAR] BLE=%d (Android=%d Apple=%d) WiFi=%d/%d open Best=%ddBm",
           st.bleTotal, st.bleAndroid, st.bleApple,
           st.wifiOpen, st.wifiTotal, st.bestRssi);
  logEvent(summary);
}

// ---------------------------------------------------------------------------
// Mode Switcher (OK / SOS / IDLE)
// ---------------------------------------------------------------------------
static void setMode(BeaconMode newMode, bool tryWifiOnSos = true) {
  currentMode = newMode;
  currentSlot = SLOT_GOOGLE;
  lastSlotSwitch = millis();
  if (newMode == MODE_SOS) lastWifiSosTry = millis();
  setScreen(true);

#if HAS_WIFI_SECRETS
  if (newMode == MODE_SOS && tryWifiOnSos) {
    if (currentPage == PAGE_BEACON) drawUi("Checking Wi-Fi...");
    bool sent = sendInstantWifiSos();
    if (sent) logEvent("[WIFI] Instant SOS email SENT!");
    if (currentPage == PAGE_BEACON) drawUi(sent ? "Wi-Fi SOS SENT!" : nullptr);
    else if (currentPage == PAGE_LOCK) drawLockScreen();
  } else {
    if (currentPage == PAGE_BEACON) drawUi();
    else if (currentPage == PAGE_LOCK) drawLockScreen();
  }
#else
  (void)tryWifiOnSos;
  if (currentPage == PAGE_BEACON) drawUi();
  else if (currentPage == PAGE_LOCK) drawLockScreen();
#endif

  if (newMode == MODE_SOS) {
    logEvent("[MODE] SOS ON (20-30ms +20dBm Dual Google+Apple BLE)");
  } else if (newMode == MODE_OK) {
    logEvent("[MODE] OK MODE (100-200ms +9dBm Dual Google+Apple BLE)");
  } else if (newMode == MODE_TAG) {
    logEvent("[MODE] TAG KEYCHAIN (800-1000ms +6dBm 80MHz Dual BLE)");
  } else {
    logEvent("[MODE] IDLE / PAUSED (BLE stopped)");
  }

  startBleSlot(currentMode, currentSlot);
}

// ---------------------------------------------------------------------------
// On-Demand Wi-Fi NTP UTC Sync (Saved Wi-Fi + Open Wi-Fi Fallback, Auto-OFF)
// ---------------------------------------------------------------------------
static bool syncTimeViaWifiNtp() {
  auto showSyncStatus = [](const char *line1, const char *line2, uint16_t col) {
    tft.fillScreen(C_BG);
    drawStatusHeader();
    tft.fillRoundRect(14, 72, 212, 92, 18, C_CARD);
    drawCenteredText(line1, 120, 108, &FreeSansBold9pt7b, col);
    drawCenteredText(line2, 120, 138, &FreeSans9pt7b, C_TEXT_DIM);
    flushDisplay();
  };

  stopHelpAp();
  showSyncStatus("SYNCING UTC CLOCK", "Scanning Wi-Fi...", C_CYAN);

  WiFi.mode(WIFI_STA);
  WiFi.disconnect(true);
  delay(80);
  int n = WiFi.scanNetworks(false, false);

  String targetSsid = "";
  String targetPass = "";
  int bestRssi = -999;

  for (int i = 0; i < n; i++) {
    String scanned = WiFi.SSID(i);
    String foundPass;
    if (lookupSavedWifiPass(scanned, foundPass) && WiFi.RSSI(i) > bestRssi) {
      bestRssi = WiFi.RSSI(i);
      targetSsid = scanned;
      targetPass = foundPass;
    }
  }

  // Fallback to strongest open public Wi-Fi if no saved Wi-Fi is in range
  if (targetSsid.length() == 0) {
    for (int i = 0; i < n; i++) {
      if (WiFi.encryptionType(i) == WIFI_AUTH_OPEN && WiFi.SSID(i).length() > 0 && WiFi.RSSI(i) > bestRssi) {
        bestRssi = WiFi.RSSI(i);
        targetSsid = WiFi.SSID(i);
        targetPass = "";
      }
    }
  }
  WiFi.scanDelete();

  bool synced = false;
  if (targetSsid.length() > 0) {
    char msg[32];
    snprintf(msg, sizeof(msg), "Joining %.20s", targetSsid.c_str());
    showSyncStatus("SYNCING UTC CLOCK", msg, C_CYAN);
    if (targetPass.length() > 0) WiFi.begin(targetSsid.c_str(), targetPass.c_str());
    else WiFi.begin(targetSsid.c_str());

    unsigned long t = millis();
    while (WiFi.status() != WL_CONNECTED && millis() - t < 7000) delay(120);
    if (WiFi.status() == WL_CONNECTED) {
      showSyncStatus("SYNCING UTC CLOCK", "Querying NTP...", C_OK);
      configTime(0, 0, "pool.ntp.org", "time.google.com");
      unsigned long nt = millis();
      while (time(nullptr) < 1700000000 && millis() - nt < 5000) delay(150);
      synced = (time(nullptr) >= 1700000000);
    }
  }

  WiFi.disconnect(true);
  WiFi.mode(WIFI_OFF);

  if (synced) {
    logEvent("[TIME] Wi-Fi NTP synced UTC cleanly");
    showSyncStatus("CLOCK SYNCED!", "Wi-Fi turned OFF", C_OK);
  } else {
    showSyncStatus("NO WI-FI FOUND", "Use HELP AP or USB", C_IDLE);
  }
  delay(700);
  lastUiTouch = millis();
  return synced;
}

// ---------------------------------------------------------------------------
// 5% Battery Clock-Reserve Deep Sleep (keeps internal RTC ticking for weeks)
// ---------------------------------------------------------------------------
static void enterClockReserveDeepSleep() {
  logEvent("[BAT] <=5% Clock-Reserve Deep Sleep (keeping UTC RTC alive)");
  Serial.println("[BAT] <=5% detected! Entering Clock-Reserve Deep Sleep (press PWR to wake)...");
  stopHelpAp();
  BLE.stopAdvertising();

  if (screenOn) {
    tft.fillScreen(C_BG);
    drawCenteredText("LOW BATTERY (<=5%)", 120, 106, &FreeSansBold9pt7b, C_SOS);
    drawCenteredText("CLOCK RESERVE SLEEP", 120, 134, &FreeSansBold9pt7b, C_CYAN);
    drawCenteredText("RTC kept alive for 2FA", 120, 162, &FreeSans9pt7b, C_TEXT_DIM);
    flushDisplay();
    delay(1500);
  }
  applyBacklight(false);
  lcd.enableDisplay(false);

  // Latch BAT_EN (GPIO 2) HIGH in RTC domain so battery keeps powering the RTC in deep sleep
  rtcTagDutyActive = false;
  rtcResumeTagUi   = false;
  gpio_hold_en(static_cast<gpio_num_t>(PIN_BAT_EN));
  gpio_deep_sleep_hold_en();
  // Wake on Power button press (GPIO 5 active LOW)
  esp_sleep_enable_ext0_wakeup(static_cast<gpio_num_t>(PIN_KEY_PWR), 0);
  delay(100);
  esp_deep_sleep_start();
}

static void enterTagDutyDeepSleep(uint32_t sleepSec = 16) {
  rtcTagDutyActive = true;
  rtcResumeTagUi   = true;
  stopHelpAp();
  BLE.stopAdvertising();
  applyBacklight(false);
  lcd.enableSleep(true);

  gpio_hold_en(static_cast<gpio_num_t>(PIN_BAT_EN));
  gpio_deep_sleep_hold_en();
  esp_sleep_enable_ext0_wakeup(static_cast<gpio_num_t>(PIN_KEY_PWR), 0);
  esp_sleep_enable_timer_wakeup(static_cast<uint64_t>(sleepSec) * 1000000ULL);
  delay(40);
  esp_deep_sleep_start();
}

static bool runHeadlessTagDutyBurst() {
  // Fast headless Dual-BLE burst (~3.6s @ 80MHz, LCD OFF) -> returns true if user pressed PWR to wake UI!
  pinMode(PIN_LCD_BL, OUTPUT);
  digitalWrite(PIN_LCD_BL, LOW);
  pinMode(PIN_CHG_STAT, INPUT_PULLUP);
  pinMode(PIN_KEY_PWR, INPUT_PULLUP);
  analogReadResolution(12);
  analogSetAttenuation(ADC_11db);

  if (digitalRead(PIN_KEY_PWR) == LOW || digitalRead(PIN_CHG_STAT) == LOW) {
    rtcTagDutyActive = false;
    return true;  // Wake into normal UI immediately
  }

  int pct = readBatteryPercent();
  if (pct >= 0 && pct <= 5) {
    // Low battery reached during TAG duty cycle -> switch to indefinite Clock-Reserve Deep Sleep
    rtcTagDutyActive = false;
    rtcResumeTagUi   = false;
    gpio_hold_en(static_cast<gpio_num_t>(PIN_BAT_EN));
    gpio_deep_sleep_hold_en();
    esp_sleep_enable_ext0_wakeup(static_cast<gpio_num_t>(PIN_KEY_PWR), 0);
    delay(40);
    esp_deep_sleep_start();
  }

  setCpuFrequencyMhz(80);
  BLE.begin("");
  esp_ble_tx_power_set(ESP_BLE_PWR_TYPE_ADV, ESP_PWR_LVL_P6);

  // 1.8s Google Find Hub OK burst + 1.8s Apple Find My OK burst (polls PWR every 50ms for instant wake)
  startBleSlot(MODE_OK, SLOT_GOOGLE);
  for (int i = 0; i < 36; i++) {
    if (digitalRead(PIN_KEY_PWR) == LOW || digitalRead(PIN_CHG_STAT) == LOW) {
      BLE.stopAdvertising();
      rtcTagDutyActive = false;
      return true;
    }
    delay(50);
  }
  startBleSlot(MODE_OK, SLOT_APPLE);
  for (int i = 0; i < 36; i++) {
    if (digitalRead(PIN_KEY_PWR) == LOW || digitalRead(PIN_CHG_STAT) == LOW) {
      BLE.stopAdvertising();
      rtcTagDutyActive = false;
      return true;
    }
    delay(50);
  }
  BLE.stopAdvertising();
  rtcTagCycles++;

  // Log lightweight battery heartbeat to MicroSD every 30 cycles (~10 minutes)
  if (rtcTagCycles % 30 == 0) {
    SD_MMC.setPins(PIN_SD_CLK, PIN_SD_CMD, PIN_SD_D0, PIN_SD_D1, PIN_SD_D2, PIN_SD_D3);
    if (SD_MMC.begin("/sdcard", false, false, SDMMC_FREQ_DEFAULT)) {
      time_t nowUtc = time(nullptr);
      char utcBuf[24];
      if (nowUtc >= 1700000000) {
        struct tm tmUtc;
        gmtime_r(&nowUtc, &tmUtc);
        snprintf(utcBuf, sizeof(utcBuf), "%04d-%02d-%02dT%02d:%02d:%02dZ",
                 tmUtc.tm_year + 1900, tmUtc.tm_mon + 1, tmUtc.tm_mday,
                 tmUtc.tm_hour, tmUtc.tm_min, tmUtc.tm_sec);
      } else {
        snprintf(utcBuf, sizeof(utcBuf), "UNSYNCED");
      }
      File sf = SD_MMC.open("/deadphone_log.csv", FILE_APPEND);
      if (sf) {
        sf.printf("0,%s,%lu,%d,%lu,0,TAG,[TAG-DUTY] cycle=%lu\n",
                  utcBuf, static_cast<unsigned long>(rtcTagCycles * 20),
                  pct, static_cast<unsigned long>(readBatteryMv()),
                  static_cast<unsigned long>(rtcTagCycles));
        sf.flush();
        sf.close();
      }
      SD_MMC.end();
    }
  }

  // Back to 16s deep sleep (~30 uA) -> ~60-80h (2.5-3.5 days) battery life!
  gpio_hold_en(static_cast<gpio_num_t>(PIN_BAT_EN));
  gpio_deep_sleep_hold_en();
  esp_sleep_enable_ext0_wakeup(static_cast<gpio_num_t>(PIN_KEY_PWR), 0);
  esp_sleep_enable_timer_wakeup(16ULL * 1000000ULL);
  delay(30);
  esp_deep_sleep_start();
  return false;
}

// ---------------------------------------------------------------------------
// Setup & Loop
// ---------------------------------------------------------------------------
void setup() {
  // Release any RTC deep-sleep hold on BAT_EN so normal 3s power-off still works
  gpio_deep_sleep_hold_dis();
  gpio_hold_dis(static_cast<gpio_num_t>(PIN_BAT_EN));
  pinMode(PIN_BAT_EN, OUTPUT);
  digitalWrite(PIN_BAT_EN, HIGH);

  esp_sleep_wakeup_cause_t wakeCause = esp_sleep_get_wakeup_cause();
  if (wakeCause == ESP_SLEEP_WAKEUP_TIMER && rtcTagDutyActive) {
    if (!runHeadlessTagDutyBurst()) return;
  }
  bool resumedFromTagDuty = rtcResumeTagUi;
  rtcTagDutyActive = false;
  rtcResumeTagUi   = false;

  prefs.begin("deadphone", false);
  initWifiStore();
  lcdBrightnessPct = prefs.getUChar("bright", 35);
  spkVolumePct     = prefs.getUChar("spkvol", 80);
  screenTimeoutMs  = prefs.getULong("timeout", 8000);
  slideLockEnabled = prefs.getBool("slidelock", true);
  bootId           = prefs.getULong("boot_id", 0) + 1;
  prefs.putULong("boot_id", bootId);

  pinMode(PIN_LCD_BL, OUTPUT);
  applyBacklight(true);

  pinMode(PIN_CHG_STAT, INPUT_PULLUP);
  pinMode(PIN_KEY_OK, INPUT_PULLUP);
  pinMode(PIN_KEY_SOS, INPUT_PULLUP);
  pinMode(PIN_KEY_PWR, INPUT_PULLUP);
  lastBatMvSample = readBatteryMv();

  initUsbHid();
  Serial.begin(115200);
  delay(400);
  Serial.println("\n=== deadphone-sos v2 (Dual Google+Apple BLE + Tactical UI + Slide-Lock + IDLE) ===");

  setCpuFrequencyMhz(160);

  // Reset & Init CST816 Touch (SDA=42, SCL=41, RST=47, INT=48)
  pinMode(PIN_TP_INT, INPUT_PULLUP);
  pinMode(PIN_TP_RST, OUTPUT);
  digitalWrite(PIN_TP_RST, LOW);
  delay(20);
  digitalWrite(PIN_TP_RST, HIGH);
  delay(100);
  Wire.begin(PIN_TP_SDA, PIN_TP_SCL);
  Wire.setClock(400000);
  Wire.beginTransmission(CST816_ADDR);
  uint8_t tpErr = Wire.endTransmission();
  Serial.printf("[TOUCH] CST816 (0x15) init err=%u (%s)\n",
                tpErr, tpErr == 0 ? "DETECTED!" : "NOT FOUND");

  // Init ST7789 240x240 IPS LCD @ 80MHz SPI + PSRAM double-buffers for 60FPS One UI animations
  spiLcd.begin(PIN_LCD_SCLK, -1, PIN_LCD_MOSI, PIN_LCD_CS);
  lcd.init(240, 240);
  lcd.setRotation(1);  // Rotated 90° clockwise (to the right) for desk stand orientation
  lcd.setSPISpeed(80000000);
  fb = new GFXcanvas16(240, 240);
  if (fb) fb->fillScreen(C_BG);
  prevFrame = static_cast<uint16_t *>(ps_malloc(240 * 240 * sizeof(uint16_t)));
  compFrame = static_cast<uint16_t *>(ps_malloc(240 * 240 * sizeof(uint16_t)));
  Serial.printf("[UI] PSRAM slide buffers: %s (Free PSRAM: %lu KB)\n",
                (prevFrame && compFrame) ? "ACTIVE (60FPS)" : "FALLBACK",
                static_cast<unsigned long>(ESP.getFreePsram() / 1024));

  LittleFS.begin(true);
  initSdLogger();
  char bootMsg[128];
  snprintf(bootMsg, sizeof(bootMsg),
           "[BOOT] reason=%s heap=%luKB psram=%luKB touch=%s",
           resetReasonStr(esp_reset_reason()),
           static_cast<unsigned long>(ESP.getFreeHeap() / 1024),
           static_cast<unsigned long>(ESP.getFreePsram() / 1024),
           tpErr == 0 ? "OK" : "ERR");
  if (wakeCause == ESP_SLEEP_WAKEUP_EXT0 && !resumedFromTagDuty) {
    wokeFromLowBat = true;
    logEvent("[WAKE] Resumed from 5% Clock-Reserve Deep Sleep (RTC preserved)");
  } else if (resumedFromTagDuty) {
    logEvent("[WAKE] Resumed from TAG Deep-Sleep Duty Cycle");
  }
  logEvent(bootMsg);

  BLE.begin("");
  delay(200);
  esp_ble_tx_power_set(ESP_BLE_PWR_TYPE_ADV, ESP_PWR_LVL_P9);

  // Boot unlocked into dashboard (preserving TAG mode if waking from TAG duty sleep)
  currentPage = PAGE_BEACON;
  setMode(resumedFromTagDuty ? MODE_TAG : MODE_OK, false);
}

void loop() {
  static unsigned long pwrPressStart = 0;

  // Serial commands: L=dump log, C=clear, B=raw BAT, R=radar, T=I2C scan
  if (Serial.available()) {
    char cmd = static_cast<char>(Serial.read());
    if (cmd == 'L' || cmd == 'l') {
      dumpEventLog();
    } else if (cmd == 'S' || cmd == 's') {
      dumpSdLog();
    } else if (cmd == 'C' || cmd == 'c') {
      LittleFS.remove("/events.log");
      Serial.println("[LOG] Cleared.");
    } else if (cmd == 'B' || cmd == 'b') {
      uint32_t rawMv = analogReadMilliVolts(PIN_BAT_ADC);
      Serial.printf("[BAT] raw_gpio1_mv=%lu pct=%d%% chg_gpio3=%d usb=%d charging=%d\n",
                    static_cast<unsigned long>(rawMv), readBatteryPercent(),
                    digitalRead(PIN_CHG_STAT), Serial ? 1 : 0, isCharging() ? 1 : 0);
    } else if (cmd == 'R' || cmd == 'r') {
      runSignalRadar();
    } else if (cmd == 'U' || cmd == 'u') {
      // Sync UTC Unix timestamp over USB Serial: e.g. "U1798028400"
      long long ts = Serial.parseInt();
      if (ts >= 1700000000LL) {
        struct timeval tv;
        tv.tv_sec = static_cast<time_t>(ts);
        tv.tv_usec = 0;
        settimeofday(&tv, nullptr);
        uint32_t sampleCode = computeTotp(TOTP_ACCOUNTS[0].base32Secret, tv.tv_sec);
        Serial.printf("[TIME] Synced UTC=%lld | TOTP[0](%s)=%06lu\n",
                      ts, TOTP_ACCOUNTS[0].name, static_cast<unsigned long>(sampleCode));
        if (screenOn && currentPage == PAGE_TOTP) drawTotpPage();
      } else {
        Serial.println("[TIME] Invalid timestamp (send U<unix_utc_seconds>)");
      }
    } else if (cmd == 'T' || cmd == 't') {
      Serial.println("[I2C] Scanning SDA=42 SCL=41...");
      for (uint8_t addr = 1; addr < 127; addr++) {
        Wire.beginTransmission(addr);
        if (Wire.endTransmission() == 0) {
          Serial.printf("  Found I2C device at 0x%02X\n", addr);
        }
      }
      Serial.println("[I2C] Scan done.");
    }
  }

#if ENABLE_APPLE_BEACON
  // 1. Alternate Google Find Hub <-> Apple Find My (5s in OK/SOS, 15s in TAG)
  unsigned long slotDur = (currentMode == MODE_TAG) ? TAG_SLOT_DURATION_MS : SLOT_DURATION_MS;
  if (currentMode != MODE_IDLE && (millis() - lastSlotSwitch >= slotDur)) {
    lastSlotSwitch = millis();
    currentSlot = (currentSlot == SLOT_GOOGLE) ? SLOT_APPLE : SLOT_GOOGLE;
    startBleSlot(currentMode, currentSlot);
    if (screenOn && currentPage == PAGE_BEACON) drawNetworkBadge(nullptr, true);
  }
#endif

#if HAS_WIFI_SECRETS
  // 1b. Periodic Open Wi-Fi Auto-Retry every 3 minutes while in SOS mode (skipped if HELP AP is active)
  if (!helpApActive && currentMode == MODE_SOS && (millis() - lastWifiSosTry >= WIFI_SOS_RETRY_MS)) {
    lastWifiSosTry = millis();
    bool sent = sendInstantWifiSos();
    if (sent) {
      logEvent("[WIFI] Periodic SOS email SENT!");
      if (screenOn && currentPage == PAGE_BEACON) drawNetworkBadge("Wi-Fi SOS SENT!", true);
    }
    startBleSlot(currentMode, currentSlot);
  }
#endif

  // 1c. Service Captive Portal DNS + HTTP when HELP AP, Wi-Fi Setup AP, or SD File Server AP is active
  if (helpApActive || wifiSetupApActive || sdFilesApActive) {
    dnsServer.processNextRequest();
    helpWebServer.handleClient();
  }
  if (wifiSavePending) {
    wifiSavePending = false;
    String s = wifiPendingSsid;
    String p = wifiPendingPass;
    delay(400);  // Let phone receive HTTP 200 response
    stopWifiSetupAp();
    saveWifiToNvs(s, p);
    connectAndTestWifi(s, p);
    scanNearbyWifis();
    if (screenOn && currentPage == PAGE_WIFI) drawWifiPage();
  }

  // 1d. Stream I2S mic audio to MicroSD WAV when recording voice memo
  if (voiceRecActive) {
    serviceVoiceRecording();
    static unsigned long lastVoiceUiMs = 0;
    if (screenOn && currentPage == PAGE_VOICE && millis() - lastVoiceUiMs >= 1000) {
      lastVoiceUiMs = millis();
      drawVoicePage();
    }
  }

  // 1e. Always-On Desk Companion AI Chat (blinking eyes + adaptive far-field VAD loop)
  if (screenOn && currentPage == PAGE_AI) {
    serviceAiDeskCompanion();
  }

  // Periodic battery + memory health heartbeat log every 10 minutes
  static unsigned long lastLogBeat = 0;
  if (millis() - lastLogBeat >= 600000) {
    lastLogBeat = millis();
    char beatMsg[80];
    snprintf(beatMsg, sizeof(beatMsg), "[ALIVE] mode=%s heap=%luKB psram=%luKB",
             modeNameStr(currentMode),
             static_cast<unsigned long>(ESP.getFreeHeap() / 1024),
             static_cast<unsigned long>(ESP.getFreePsram() / 1024));
    logEvent(beatMsg);
  }

  // 2. Refresh top header battery & charging trend every 15s (+ 5% Clock-Reserve Deep Sleep)
  if (millis() - lastBatDraw >= 15000) {
    lastBatDraw = millis();
    uint32_t curMv = readBatteryMv();
    if (curMv > 0 && lastBatMvSample > 0) {
      if (curMv >= lastBatMvSample + 15) batRisingFlag = true;
      else if (curMv + 15 <= lastBatMvSample) batRisingFlag = false;
    }
    if (curMv > 0) lastBatMvSample = curMv;
    if (screenOn) drawStatusHeader(true);

    // Debounced 5% low-battery guard (2 consecutive 15s checks while NOT charging)
    // Gives a 2-minute grace window after waking from low-bat deep sleep (unless <= 2% critical)
    static uint8_t lowBatStrikes = 0;
    int pct = readBatteryPercent();
    bool inGrace = wokeFromLowBat && (millis() < 120000UL);
    bool shouldReserve = (pct >= 0 && !isCharging()) && (pct <= 2 || (pct <= 5 && !inGrace));
    if (shouldReserve) {
      lowBatStrikes++;
      if (lowBatStrikes >= 2) {
        enterClockReserveDeepSleep();
      }
    } else {
      lowBatStrikes = 0;
    }
  }

  // 2b. Live 1-second refresh on unlocked 2FA / TOTP screen
  if (screenOn && currentPage == PAGE_TOTP && totpUnlocked && (millis() - lastTotpDraw >= 1000)) {
    lastTotpDraw = millis();
    drawTotpPage();
  }

  // 2c. Live 5-second Now Playing refresh on Spotify Remote
  if (screenOn && currentPage == PAGE_SPOTIFY && spView == SP_NOW_PLAYING &&
      spWifiReady && (millis() - spLastPollMs >= 5000)) {
    spLastPollMs = millis();
    spFetchNowPlaying();
    drawSpotifyPage();
  }

  // 2d. Subtle One UI breathing pulse animation on Beacon Home & Lock Screen (every 550ms)
  static unsigned long lastPulseMs = 0;
  if (screenOn && !sliderDragging && (currentPage == PAGE_BEACON) && currentMode != MODE_IDLE &&
      (millis() - lastPulseMs >= 550)) {
    lastPulseMs = millis();
    pulsePhase = (pulsePhase + 1) % 4;
    // Redraw just the radio icon inside the Hero Card and flush cleanly
    tft.fillCircle(38, 65, 20, C_CARD);
    drawRadioIcon(38, 65, currentMode, modePrimaryColor(currentMode));
    flushDisplay();
  }

  // 3. Auto-dim screen (PAUSED on PAGE_AI so it acts as an Always-On Desk Companion!)
  unsigned long timeout = (currentPage == PAGE_BEACON || currentPage == PAGE_LOCK)
                              ? screenTimeoutMs
                              : ((currentPage == PAGE_SPOTIFY || currentPage == PAGE_WIFI) ? 90000UL : RADAR_TIMEOUT_MS);
  if (screenOn && (millis() - lastUiTouch >= timeout) &&
      currentPage != PAGE_AI && !voiceRecActive && !sdFilesApActive) {
    if (currentPage == PAGE_SPOTIFY) closeSpotifyRemote();
    if (currentPage == PAGE_WIFI) stopWifiSetupAp();
    totpUnlocked = false;
    currentPage = slideLockEnabled ? PAGE_LOCK : PAGE_BEACON;
    if (!slideLockEnabled) tileIndex = 0;
    sliderDragging = false;
    setScreen(false);
  }

  // 3b. True 2-3 Day TAG Mode Deep-Sleep Duty Cycle (3.6s Dual-BLE burst / 16s ~30uA deep sleep)
  // Skips deep sleep while charging or connected over USB Serial so flashing/charging stay uninterrupted!
  if (!screenOn && currentMode == MODE_TAG && !isCharging() &&
      !helpApActive && !wifiSetupApActive && !sdFilesApActive && !voiceRecActive &&
      (millis() - screenOffMs >= 1500)) {
    rtcTagCycles = 0;
    logEvent("[TAG] Entering 2-3 day Deep-Sleep Duty Cycle (3.6s BLE / 16s sleep)");
    enterTagDutyDeepSleep(16);
  }

  // 4. Touch Input: Slide-to-Unlock + Swipe Left/Right Carousel + Clean Tap-on-Release
  int16_t tx = 0, ty = 0;
  bool touching = screenOn && readTouch(tx, ty);
  static bool    gestActive = false;
  static bool    gestSwiped = false;
  static int16_t gestStartX = 0, gestStartY = 0;
  static int16_t gestLastX  = 0, gestLastY  = 0;

  if (touching) {
    lastUiTouch = millis();

    if (currentPage == PAGE_LOCK) {
      if (!sliderDragging && tx >= 170 && ty >= 32 && ty <= 72) {
        Serial.println("[TOUCH] ICE (from Lock Screen)");
        iceReturnPage = PAGE_LOCK;
        iceTab = 0;
        currentPage = PAGE_ICE;
        drawIcePage();
        delay(280);
      } else if (ty >= SLIDE_Y - 14 && ty <= SLIDE_Y + SLIDE_H + 14) {
        if (!sliderDragging && tx <= sliderKnobX + KNOB_SIZE + 20) {
          sliderDragging = true;
        }
        if (sliderDragging) {
          int targetX = tx - KNOB_SIZE / 2;
          if (targetX < KNOB_MIN_X) targetX = KNOB_MIN_X;
          if (targetX > KNOB_MAX_X) targetX = KNOB_MAX_X;
          if (abs(targetX - sliderKnobX) >= 4) {
            sliderKnobX = targetX;
            drawSliderTrack(sliderKnobX);
          }
          if (sliderKnobX >= KNOB_MAX_X - 24) {
            Serial.println("[TOUCH] UNLOCKED via slide!");
            sliderDragging = false;
            tileIndex = 0;
            currentPage = PAGE_BEACON;
            drawUi();
            delay(260);
          }
        }
      }
    } else if (currentPage == PAGE_PIN) {
      if (ty >= 78 && ty <= 238) {
        int col = (tx < 82) ? 0 : (tx < 156 ? 1 : 2);
        int row = (ty - 80) / 39;
        if (row < 0) row = 0;
        if (row > 3) row = 3;
        int idx = row * 3 + col;
        pinErrorFlash = false;
        if (idx == 9) {
          pinLen = 0;
          pinEntry[0] = '\0';
          drawPinPage();
        } else if (idx == 11) {
          pinLen = 0;
          pinEntry[0] = '\0';
          tileIndex = 7;
          currentPage = PAGE_TOTP;
          drawTotpPage();
        } else {
          char digit = (idx == 10) ? '0' : static_cast<char>('1' + idx);
          if (pinLen < 4) {
            pinEntry[pinLen++] = digit;
            pinEntry[pinLen] = '\0';
          }
          if (pinLen == 4) {
            if (strcmp(pinEntry, TOTP_PIN) == 0) {
              pinLen = 0;
              pinEntry[0] = '\0';
              totpUnlocked = true;
              logEvent("[2FA] PIN unlocked");
              tileIndex = 7;
              currentPage = PAGE_TOTP;
              if (time(nullptr) < 1700000000) {
                syncTimeViaWifiNtp();
              }
              lastTotpDraw = millis();
              drawTotpPage();
            } else {
              logEvent("[2FA] Wrong PIN attempt");
              pinErrorFlash = true;
              pinLen = 0;
              pinEntry[0] = '\0';
              drawPinPage();
            }
          } else {
            drawPinPage();
          }
        }
        delay(220);
      }
    } else {
      // Carousel Tiles: track swipe gesture vs clean tap
      if (!gestActive) {
        gestActive = true;
        gestSwiped = false;
        gestStartX = gestLastX = tx;
        gestStartY = gestLastY = ty;
      } else {
        gestLastX = tx;
        gestLastY = ty;
        int16_t dx = gestLastX - gestStartX;
        int16_t dy = gestLastY - gestStartY;
        bool canSwipe = !(currentPage == PAGE_ICE && iceReturnPage == PAGE_LOCK) &&
                        (currentPage != PAGE_WIFI);
        if (canSwipe && !gestSwiped && abs(dx) >= 55 && abs(dx) > abs(dy) * 1.4f) {
          gestSwiped = true;
          switchTile(dx < 0 ? +1 : -1);
          delay(180);
        }
      }
    }
  } else {
    if (sliderDragging && currentPage == PAGE_LOCK) {
      sliderDragging = false;
      sliderKnobX = KNOB_MIN_X;
      drawSliderTrack(sliderKnobX);
    }
    if (gestActive) {
      int16_t tapX = gestStartX;
      int16_t tapY = gestStartY;
      bool wasSwipe = gestSwiped;
      gestActive = false;
      gestSwiped = false;

      if (!wasSwipe) {
        // Clean tap-on-release on active Tile!
        if (currentPage == PAGE_BEACON) {
          if (tapY >= 102 && tapY <= 162) {
            if (tapX < 120) { Serial.println("[TOUCH] OK");  setMode(MODE_OK, false); }
            else            { Serial.println("[TOUCH] TAG"); setMode(MODE_TAG, false); }
          } else if (tapY >= 164 && tapY <= 226) {
            if (tapX < 120) { Serial.println("[TOUCH] IDLE"); setMode(MODE_IDLE, false); }
            else            { Serial.println("[TOUCH] SOS");  setMode(MODE_SOS, true); }
          }
        } else if (currentPage == PAGE_AI) {
          handleAiTouch(tapX, tapY);
        } else if (currentPage == PAGE_SPOTIFY) {
          handleSpotifyTouch(tapX, tapY);
        } else if (currentPage == PAGE_VOICE) {
          handleVoiceTouch(tapX, tapY);
        } else if (currentPage == PAGE_MACROS) {
          handleMacrosTouch(tapX, tapY);
        } else if (currentPage == PAGE_ICE) {
          if (tapY >= 184) {
            if (tapX < 120) {
              iceTab = (iceTab == 0) ? 1 : 0;
              drawIcePage();
            } else if (iceReturnPage == PAGE_LOCK) {
              currentPage = PAGE_LOCK;
              drawLockScreen();
            } else {
              if (helpApActive) stopHelpAp();
              else startHelpAp();
              drawIcePage();
            }
          }
        } else if (currentPage == PAGE_RADAR) {
          if (tapY >= 182) {
            Serial.println("[TOUCH] RADAR RESCAN");
            runSignalRadar();
          }
        } else if (currentPage == PAGE_TOTP) {
          if (!totpUnlocked) {
            if (tapY >= 148 && tapY <= 222) {
              pinLen = 0;
              pinEntry[0] = '\0';
              pinErrorFlash = false;
              currentPage = PAGE_PIN;
              drawPinPage();
            }
          } else if (tapY >= 68 && tapY <= 148) {
            // 1-tap YubiKey-style USB-C HID Auto-Type (6-digit code + Enter)!
            time_t nowUtc = time(nullptr);
            if (nowUtc >= 1700000000) {
              uint32_t code = computeTotp(TOTP_ACCOUNTS[totpIdx].base32Secret, nowUtc);
              typeTotpOverUsb(code);
              logEvent(("[2FA] USB HID typed: " + String(TOTP_ACCOUNTS[totpIdx].name)).c_str());
              tft.fillRoundRect(12, 68, 216, 80, 12, C_OK_DIM);
              tft.drawRoundRect(12, 68, 216, 80, 12, C_OK);
              drawCenteredText("TYPED OVER USB!", 120, 114, &FreeSansBold9pt7b, C_OK);
              flushDisplay();
              delay(550);
              drawTotpPage();
            }
          } else if (tapY >= 150 && tapY < 180) {
            syncTimeViaWifiNtp();
            lastTotpDraw = millis();
            drawTotpPage();
          } else if (tapY >= 180) {
            if (tapX < 120) totpIdx = (totpIdx == 0) ? (TOTP_COUNT - 1) : (totpIdx - 1);
            else            totpIdx = (totpIdx + 1) % TOTP_COUNT;
            drawTotpPage();
          }
        } else if (currentPage == PAGE_SETTINGS) {
          if (tapY >= 76 && tapY <= 118) {
            if (tapX < 120) lcdBrightnessPct = (lcdBrightnessPct > 15) ? (lcdBrightnessPct - 15) : 10;
            else            lcdBrightnessPct = (lcdBrightnessPct < 85) ? (lcdBrightnessPct + 15) : 100;
            prefs.putUChar("bright", lcdBrightnessPct);
            applyBacklight(true);
            drawSettingsPage();
          } else if (tapY >= 120 && tapY <= 166) {
            if (tapX < 120) {
              if (screenTimeoutMs == 5000) screenTimeoutMs = 8000;
              else if (screenTimeoutMs == 8000) screenTimeoutMs = 15000;
              else screenTimeoutMs = 5000;
              prefs.putULong("timeout", screenTimeoutMs);
            } else {
              slideLockEnabled = !slideLockEnabled;
              prefs.putBool("slidelock", slideLockEnabled);
            }
            drawSettingsPage();
          } else if (tapY >= 170 && tapY <= 226) {
            currentPage = PAGE_WIFI;
            scanNearbyWifis();
            drawWifiPage();
          }
        } else if (currentPage == PAGE_WIFI) {
          if (handleWifiTouch(tapX, tapY)) {
            tileIndex = 8;
            currentPage = PAGE_SETTINGS;
            drawSettingsPage();
          }
        }
      }
    }
  }

  // 5. Physical Side Buttons:
  //    Left  (GPIO 0): Short-press = Prev Tile | Hold 600ms = Instant OK
  //    Right (GPIO 4): Short-press = Next Tile | Hold 600ms = Instant SOS
  //    Mid   (GPIO 5): Short-press = Wake/Sleep | Hold 3s = Power Off
  static unsigned long okHoldStart = 0;
  static bool okLongFired = false;
  static unsigned long sosHoldStart = 0;
  static bool sosLongFired = false;

  if (digitalRead(PIN_KEY_OK) == LOW) {
    if (okHoldStart == 0) { okHoldStart = millis(); okLongFired = false; }
    else if (!okLongFired && millis() - okHoldStart >= 600) {
      okLongFired = true;
      logEvent("[BTN] Left held 600ms -> OK");
      setMode(MODE_OK, false);
    }
  } else if (okHoldStart != 0) {
    if (!okLongFired && millis() - okHoldStart >= 40) {
      if (!screenOn) {
        logEvent("[BTN] Left wake");
        currentPage = slideLockEnabled ? PAGE_LOCK : TILE_PAGES[tileIndex];
        setScreen(true);
        drawCurrentTile();
      } else if (currentPage != PAGE_LOCK && currentPage != PAGE_PIN) {
        switchTile(-1);
      }
    }
    okHoldStart = 0;
    okLongFired = false;
  }

  if (digitalRead(PIN_KEY_SOS) == LOW) {
    if (sosHoldStart == 0) { sosHoldStart = millis(); sosLongFired = false; }
    else if (!sosLongFired && millis() - sosHoldStart >= 600) {
      sosLongFired = true;
      logEvent("[BTN] Right held 600ms -> SOS");
      setMode(MODE_SOS, true);
    }
  } else if (sosHoldStart != 0) {
    if (!sosLongFired && millis() - sosHoldStart >= 40) {
      if (!screenOn) {
        logEvent("[BTN] Right wake");
        currentPage = slideLockEnabled ? PAGE_LOCK : TILE_PAGES[tileIndex];
        setScreen(true);
        drawCurrentTile();
      } else if (currentPage != PAGE_LOCK && currentPage != PAGE_PIN) {
        switchTile(+1);
      }
    }
    sosHoldStart = 0;
    sosLongFired = false;
  }

  if (digitalRead(PIN_KEY_PWR) == LOW) {
    if (pwrPressStart == 0) {
      pwrPressStart = millis();
    } else if (millis() - pwrPressStart >= 3000) {
      logEvent("[BTN] Power held 3s -> POWERING OFF");
      tft.fillScreen(C_BG);
      drawCenteredText("POWERING OFF", 120, 126, &FreeSansBold12pt7b, C_WHITE);
      flushDisplay();
      delay(600);
      applyBacklight(false);
      digitalWrite(PIN_BAT_EN, LOW);
      delay(400);
      esp_deep_sleep_start();
    }
  } else if (pwrPressStart != 0) {
    if (millis() - pwrPressStart > 50 && millis() - pwrPressStart < 1500) {
      if (screenOn) {
        if (currentPage == PAGE_AI) stopAiChat();
        if (currentPage == PAGE_SPOTIFY) closeSpotifyRemote();
        totpUnlocked = false;
        currentPage = slideLockEnabled ? PAGE_LOCK : PAGE_BEACON;
        setScreen(false);
      } else {
        currentPage = slideLockEnabled ? PAGE_LOCK : TILE_PAGES[tileIndex];
        setScreen(true);
        drawCurrentTile();
      }
    }
    pwrPressStart = 0;
  }

  if (!voiceRecActive && !(currentPage == PAGE_AI && (aiState == AI_LISTENING || aiState == AI_RECORDING))) {
    delay(20);
  }
}
