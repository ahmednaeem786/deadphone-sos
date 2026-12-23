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
// Tactical Dark-Obsidian Color System (RGB565)
// ---------------------------------------------------------------------------
static constexpr uint16_t C_BG         = 0x0021;  // Pitch obsidian (#05070A)
static constexpr uint16_t C_CARD       = 0x10A4;  // Elevated slate (#121720)
static constexpr uint16_t C_CARD_DARK  = 0x0862;  // Deep recessed track
static constexpr uint16_t C_BORDER     = 0x2988;  // Subtle crisp card border
static constexpr uint16_t C_HEADER     = 0x0883;  // Top status strip
static constexpr uint16_t C_WHITE      = 0xFFFF;
static constexpr uint16_t C_TEXT_DIM   = 0x9CD3;  // Muted cool gray
static constexpr uint16_t C_OK         = 0x16CF;  // Emerald (#10D97C)
static constexpr uint16_t C_OK_DIM     = 0x09A4;  // Deep emerald tint
static constexpr uint16_t C_SOS        = 0xF949;  // Crimson (#FF2A4B)
static constexpr uint16_t C_SOS_DIM    = 0x4863;  // Deep crimson tint
static constexpr uint16_t C_IDLE       = 0xF4E1;  // Amber (#F59E0B)
static constexpr uint16_t C_IDLE_DIM   = 0x39A0;  // Deep amber tint
static constexpr uint16_t C_GOOGLE     = 0x4D1F;  // Google Blue (#4DA3FF)
static constexpr uint16_t C_APPLE      = 0xE73D;  // Apple Ice Silver (#E2E8F0)
static constexpr uint16_t C_CYAN       = 0x269D;  // Cyber Cyan (#22D3EE)
static constexpr uint16_t C_CYAN_DIM   = 0x09E7;  // Deep cyan tint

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
  PAGE_SPOTIFY = 7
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
static unsigned long lastTotpDraw    = 0;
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
static GFXcanvas16 *fb = nullptr;
#define tft (*fb)

static void flushDisplay() {
  if (!fb) return;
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

static uint32_t readBatteryMv() {
  uint32_t rawMv = analogReadMilliVolts(PIN_BAT_ADC);
  if (rawMv < 500) return 0;
  return (rawMv < 1500) ? (rawMv * 3) : (rawMv * 2);
}

static int readBatteryPercent() {
  uint32_t batMv = readBatteryMv();
  if (batMv == 0) return -1;
  int pct = map(static_cast<int>(batMv), 3500, 4180, 0, 100);
  if (pct < 0) pct = 0;
  if (pct > 100) pct = 100;
  return pct;
}

static bool isCharging() {
  // 1. Hardware ETA6098 CHG_STAT pin (active LOW while charging)
  if (digitalRead(PIN_CHG_STAT) == LOW) return true;
  // 2. USB CDC data connection (laptop/PC USB port)
  if (Serial) return true;
  // 3. Voltage-rise / float-charge heuristic (wall adapter with no USB data)
  uint32_t mv = readBatteryMv();
  if (mv >= 4195 || batRisingFlag) return true;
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
  x = 239 - (((xh & 0x0F) << 8) | xl);
  y = 239 - (((yh & 0x0F) << 8) | yl);
  return true;
}

// ---------------------------------------------------------------------------
// Backlight & Typography Helpers
// ---------------------------------------------------------------------------
static void applyBacklight(bool on) {
  if (!on) {
    analogWrite(PIN_LCD_BL, 0);
  } else {
    uint8_t pwm = static_cast<uint8_t>(map(lcdBrightnessPct, 0, 100, 0, 255));
    if (pwm < 15) pwm = 15;
    analogWrite(PIN_LCD_BL, pwm);
  }
}

static void setScreen(bool on) {
  screenOn = on;
  if (on) {
    setCpuFrequencyMhz(160);
    applyBacklight(true);
    lastUiTouch = millis();
  } else {
    applyBacklight(false);
    if (currentMode == MODE_TAG || currentMode == MODE_IDLE) {
      setCpuFrequencyMhz(80);  // Half clock for multi-day TAG / IDLE battery life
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
  tft.drawFastHLine(0, 30, 240, C_BORDER);

  // Left: live mode status dot + brand title
  tft.fillCircle(14, 15, 4, modePrimaryColor(currentMode));
  tft.setFont(&FreeSansBold9pt7b);
  tft.setTextSize(1);
  tft.setTextColor(C_WHITE);
  tft.setCursor(24, 20);
  tft.print("DEADPHONE");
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
    // Pause icon (two vertical rounded bars)
    tft.fillRoundRect(cx - 10, cy - 12, 7, 24, 2, col);
    tft.fillRoundRect(cx + 3,  cy - 12, 7, 24, 2, col);
    return;
  }
  // Concentric broadcast rings + core dot
  tft.drawCircle(cx, cy, 18, modeDimColor(mode));
  tft.drawCircle(cx, cy, 12, col);
  tft.fillCircle(cx, cy, 5, col);
}

// ---------------------------------------------------------------------------
// Hero Network Pill (updated every 5s when Google <-> Apple switches)
// ---------------------------------------------------------------------------
static void drawNetworkBadge(const char *toast = nullptr, bool flush = false) {
  // Clears & redraws the subtitle strip inside the Hero Card (y = 86..112)
  tft.fillRect(68, 86, 154, 24, C_CARD);

  if (toast) {
    tft.setFont(&FreeSans9pt7b);
    tft.setTextColor(C_CYAN);
    tft.setCursor(70, 103);
    tft.print(toast);
    tft.setFont(nullptr);
    if (flush) flushDisplay();
    return;
  }

  if (currentMode == MODE_IDLE) {
    tft.fillRoundRect(70, 88, 92, 20, 6, C_IDLE_DIM);
    tft.setFont(&FreeSansBold9pt7b);
    tft.setTextColor(C_IDLE);
    tft.setCursor(78, 103);
    tft.print("BLE OFF");
    tft.setFont(nullptr);
    if (flush) flushDisplay();
    return;
  }

  // Network pill (left) + TX power pill (right)
  bool isGoogle = (currentSlot == SLOT_GOOGLE);
  uint16_t netCol = isGoogle ? C_GOOGLE : C_APPLE;
  const char *netTxt = isGoogle ? "GOOGLE" : "APPLE";

  tft.fillRoundRect(70, 88, 82, 20, 6, C_CARD_DARK);
  tft.drawRoundRect(70, 88, 82, 20, 6, netCol);
  drawCenteredText(netTxt, 111, 103, &FreeSansBold9pt7b, netCol);

  const char *pwrTxt = (currentMode == MODE_SOS) ? "+20dB" : (currentMode == MODE_TAG ? "+6dB" : "+9dB");
  uint16_t pwrCol = (currentMode == MODE_SOS) ? C_SOS : (currentMode == MODE_TAG ? C_CYAN : C_TEXT_DIM);
  tft.fillRoundRect(158, 88, 60, 20, 6, C_CARD_DARK);
  drawCenteredText(pwrTxt, 188, 103, &FreeSans9pt7b, pwrCol);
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
// Screen 2: Main Beacon Dashboard (Tactical 240x240 Watch Face)
// ---------------------------------------------------------------------------
static void drawUi(const char *toast = nullptr) {
  tft.fillScreen(C_BG);
  drawStatusHeader();

  uint16_t col = modePrimaryColor(currentMode);

  // Hero Status Card (y = 38..118)
  tft.fillRoundRect(12, 38, 216, 80, 14, C_CARD);
  tft.drawRoundRect(12, 38, 216, 80, 14, col);
  tft.drawRoundRect(13, 39, 214, 78, 13, col);

  drawRadioIcon(42, 78, currentMode, col);

  tft.setFont(&FreeSansBold18pt7b);
  tft.setTextSize(1);
  tft.setTextColor(C_WHITE);
  tft.setCursor(70, 74);
  if (currentMode == MODE_SOS) tft.print("SOS ON");
  else if (currentMode == MODE_OK) tft.print("OK ON");
  else if (currentMode == MODE_TAG) tft.print("TAG ON");
  else tft.print("PAUSED");
  tft.setFont(nullptr);

  drawNetworkBadge(toast);

  // 4-Mode Action Row: [ OK ] [ TAG ] [ IDLE ] [ SOS ] (y = 126..184)
  struct ModeBtn { int x; int w; const char *lbl; BeaconMode m; uint16_t activeCol; };
  ModeBtn btns[4] = {
    {  8, 52, "OK",   MODE_OK,   C_OK   },
    { 65, 52, "TAG",  MODE_TAG,  C_CYAN },
    {122, 52, "IDLE", MODE_IDLE, C_IDLE },
    {179, 53, "SOS",  MODE_SOS,  C_SOS  },
  };

  for (int i = 0; i < 4; i++) {
    bool active = (currentMode == btns[i].m);
    uint16_t bg  = active ? btns[i].activeCol : C_CARD;
    uint16_t brd = active ? C_WHITE : btns[i].activeCol;
    uint16_t txt = active ? C_BG : btns[i].activeCol;

    tft.fillRoundRect(btns[i].x, 126, btns[i].w, 58, 10, bg);
    tft.drawRoundRect(btns[i].x, 126, btns[i].w, 58, 10, brd);
    drawCenteredText(btns[i].lbl, btns[i].x + btns[i].w / 2, 160, &FreeSansBold9pt7b, txt);
  }

  // Bottom Navigation Dock: [ RADAR ] [ ICE ] [ SETUP ] (y = 192..232)
  tft.fillRoundRect(8, 192, 70, 40, 10, C_CARD);
  tft.drawRoundRect(8, 192, 70, 40, 10, C_CYAN);
  drawCenteredText("RADAR", 43, 218, &FreeSansBold9pt7b, C_CYAN);

  tft.fillRoundRect(84, 192, 72, 40, 10, helpApActive ? C_SOS : C_SOS_DIM);
  tft.drawRoundRect(84, 192, 72, 40, 10, C_SOS);
  drawCenteredText("ICE", 120, 218, &FreeSansBold9pt7b, C_WHITE);

  tft.fillRoundRect(162, 192, 70, 40, 10, C_CARD);
  tft.drawRoundRect(162, 192, 70, 40, 10, C_BORDER);
  drawCenteredText("SETUP", 197, 218, &FreeSansBold9pt7b, C_WHITE);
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

  // Bottom 3-button dock: [ MED/CALL ] [ AP:OFF/ON ] [ BACK ] (y = 192..232)
  tft.fillRoundRect(8, 192, 68, 40, 10, C_CARD);
  tft.drawRoundRect(8, 192, 68, 40, 10, C_CYAN);
  drawCenteredText(iceTab == 0 ? "MED" : "CALL", 42, 218, &FreeSansBold9pt7b, C_CYAN);

  tft.fillRoundRect(82, 192, 82, 40, 10, helpApActive ? C_SOS : C_CARD);
  tft.drawRoundRect(82, 192, 82, 40, 10, helpApActive ? C_WHITE : C_IDLE);
  drawCenteredText(helpApActive ? "AP:ON" : "HELP AP", 123, 218, &FreeSansBold9pt7b, helpApActive ? C_WHITE : C_IDLE);

  tft.fillRoundRect(170, 192, 62, 40, 10, C_CARD);
  tft.drawRoundRect(170, 192, 62, 40, 10, C_WHITE);
  drawCenteredText("BACK", 201, 218, &FreeSansBold9pt7b, C_WHITE);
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

  // Bottom dock: SCAN | BACK
  tft.fillRoundRect(12, 192, 104, 40, 10, C_CARD);
  tft.drawRoundRect(12, 192, 104, 40, 10, C_CYAN);
  drawCenteredText("RESCAN", 64, 218, &FreeSansBold9pt7b, C_CYAN);

  tft.fillRoundRect(124, 192, 104, 40, 10, C_CARD);
  tft.drawRoundRect(124, 192, 104, 40, 10, C_WHITE);
  drawCenteredText("BACK", 176, 218, &FreeSansBold9pt7b, C_WHITE);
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

  // Auto-Off toggle pill (y = 124..154)
  char tLbl[28];
  snprintf(tLbl, sizeof(tLbl), "Auto-Off: %lus", screenTimeoutMs / 1000);
  tft.fillRoundRect(12, 124, 216, 30, 8, C_CARD);
  tft.drawRoundRect(12, 124, 216, 30, 8, C_CYAN);
  drawCenteredText(tLbl, 120, 145, &FreeSansBold9pt7b, C_CYAN);

  // Slide-Lock toggle pill (y = 160..190)
  char lLbl[28];
  snprintf(lLbl, sizeof(lLbl), "Slide Lock: %s", slideLockEnabled ? "ON" : "OFF");
  uint16_t lCol = slideLockEnabled ? C_OK : C_TEXT_DIM;
  tft.fillRoundRect(12, 160, 216, 30, 8, C_CARD);
  tft.drawRoundRect(12, 160, 216, 30, 8, lCol);
  drawCenteredText(lLbl, 120, 181, &FreeSansBold9pt7b, lCol);

  // Bottom dock: [ 2FA ] | [ MUSIC ] | [ BACK ] (y = 198..234)
  tft.fillRoundRect(10, 198, 68, 36, 10, C_CARD);
  tft.drawRoundRect(10, 198, 68, 36, 10, C_OK);
  drawCenteredText("2FA", 44, 222, &FreeSansBold9pt7b, C_OK);

  tft.fillRoundRect(86, 198, 68, 36, 10, C_CARD);
  tft.drawRoundRect(86, 198, 68, 36, 10, C_CYAN);
  drawCenteredText("MUSIC", 120, 222, &FreeSansBold9pt7b, C_CYAN);

  tft.fillRoundRect(162, 198, 68, 36, 10, C_CARD);
  tft.drawRoundRect(162, 198, 68, 36, 10, C_WHITE);
  drawCenteredText("BACK", 196, 222, &FreeSansBold9pt7b, C_WHITE);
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

  const TotpAccount &acc = TOTP_ACCOUNTS[totpIdx];
  time_t nowUtc = time(nullptr);
  bool timeValid = (nowUtc >= 1700000000);

  // Account header pill (y = 38..66)
  tft.fillRoundRect(12, 38, 216, 28, 8, C_CARD);
  tft.drawRoundRect(12, 38, 216, 28, 8, C_OK);
  char hdr[40];
  snprintf(hdr, sizeof(hdr), "%s (%u/%u)", acc.name,
           static_cast<unsigned>(totpIdx + 1), static_cast<unsigned>(TOTP_COUNT));
  drawCenteredText(hdr, 120, 58, &FreeSansBold9pt7b, C_OK);

  // Big 6-digit code card (y = 74..152)
  tft.fillRoundRect(12, 74, 216, 78, 12, C_CARD);
  tft.drawRoundRect(12, 74, 216, 78, 12, timeValid ? C_CYAN : C_IDLE);

  if (timeValid) {
    uint32_t code = computeTotp(acc.base32Secret, nowUtc);
    int secsLeft = 30 - static_cast<int>(nowUtc % 30);
    char codeBuf[12];
    snprintf(codeBuf, sizeof(codeBuf), "%03lu %03lu",
             static_cast<unsigned long>(code / 1000),
             static_cast<unsigned long>(code % 1000));
    drawCenteredText(codeBuf, 120, 118, &FreeSansBold18pt7b, C_WHITE);

    // 30-second countdown bar
    uint16_t barCol = (secsLeft <= 5) ? C_SOS : (secsLeft <= 10 ? C_IDLE : C_OK);
    tft.fillRoundRect(24, 132, 160, 10, 4, C_CARD_DARK);
    int w = map(secsLeft, 0, 30, 4, 160);
    tft.fillRoundRect(24, 132, w, 10, 4, barCol);

    char sBuf[8];
    snprintf(sBuf, sizeof(sBuf), "%ds", secsLeft);
    drawCenteredText(sBuf, 204, 142, &FreeSansBold9pt7b, barCol);
  } else {
    drawCenteredText("SYNC TIME", 120, 112, &FreeSansBold12pt7b, C_IDLE);
    drawCenteredText("Run sync_time.py on USB", 120, 136, &FreeSans9pt7b, C_TEXT_DIM);
  }

  // UTC status line (y = 160..182)
  if (timeValid) {
    struct tm tmUtc;
    gmtime_r(&nowUtc, &tmUtc);
    char tBuf[28];
    snprintf(tBuf, sizeof(tBuf), "UTC %02d:%02d:%02d  (Offline)",
             tmUtc.tm_hour, tmUtc.tm_min, tmUtc.tm_sec);
    drawCenteredText(tBuf, 120, 176, &FreeSans9pt7b, C_TEXT_DIM);
  } else {
    drawCenteredText("Or connect Wi-Fi + NTP", 120, 176, &FreeSans9pt7b, C_TEXT_DIM);
  }

  // Bottom 3-button dock: [ PREV ] [ NEXT ] [ BACK ] (y = 192..232)
  tft.fillRoundRect(8, 192, 68, 40, 10, C_CARD);
  tft.drawRoundRect(8, 192, 68, 40, 10, C_CYAN);
  drawCenteredText("PREV", 42, 218, &FreeSansBold9pt7b, C_CYAN);

  tft.fillRoundRect(84, 192, 72, 40, 10, C_CARD);
  tft.drawRoundRect(84, 192, 72, 40, 10, C_CYAN);
  drawCenteredText("NEXT", 120, 218, &FreeSansBold9pt7b, C_CYAN);

  tft.fillRoundRect(162, 192, 70, 40, 10, C_CARD);
  tft.drawRoundRect(162, 192, 70, 40, 10, C_WHITE);
  drawCenteredText("BACK", 197, 218, &FreeSansBold9pt7b, C_WHITE);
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

#include "spotify_remote.h"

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
  gpio_hold_en(static_cast<gpio_num_t>(PIN_BAT_EN));
  gpio_deep_sleep_hold_en();
  // Wake on Power button press (GPIO 5 active LOW)
  esp_sleep_enable_ext0_wakeup(static_cast<gpio_num_t>(PIN_KEY_PWR), 0);
  delay(100);
  esp_deep_sleep_start();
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

  prefs.begin("deadphone", false);
  lcdBrightnessPct = prefs.getUChar("bright", 35);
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

  // Init ST7789 240x240 IPS LCD @ 80MHz SPI + 115KB off-screen double-buffer (zero flicker!)
  spiLcd.begin(PIN_LCD_SCLK, -1, PIN_LCD_MOSI, PIN_LCD_CS);
  lcd.init(240, 240);
  lcd.setRotation(0);
  lcd.setSPISpeed(80000000);
  fb = new GFXcanvas16(240, 240);
  if (fb) fb->fillScreen(C_BG);

  LittleFS.begin(true);
  initSdLogger();
  if (esp_sleep_get_wakeup_cause() == ESP_SLEEP_WAKEUP_EXT0) {
    logEvent("[WAKE] Resumed from 5% Clock-Reserve Deep Sleep (RTC preserved)");
  } else {
    logEvent("[BOOT] deadphone-sos v2 started (Dual Google+Apple BLE)");
  }

  BLE.begin("");
  delay(200);
  esp_ble_tx_power_set(ESP_BLE_PWR_TYPE_ADV, ESP_PWR_LVL_P9);

  // Boot unlocked into dashboard so user can immediately interact
  currentPage = PAGE_BEACON;
  setMode(MODE_OK, false);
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

  // 1c. Service Captive Portal DNS + HTTP when HELP AP is active
  if (helpApActive) {
    dnsServer.processNextRequest();
    helpWebServer.handleClient();
  }

  // Periodic battery heartbeat log every 10 minutes
  static unsigned long lastLogBeat = 0;
  if (millis() - lastLogBeat >= 600000) {
    lastLogBeat = millis();
    if (currentMode == MODE_SOS) logEvent("[ALIVE] SOS broadcasting");
    else if (currentMode == MODE_OK) logEvent("[ALIVE] OK broadcasting");
    else if (currentMode == MODE_TAG) logEvent("[ALIVE] TAG keychain tracking");
    else logEvent("[ALIVE] IDLE / paused");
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
    static uint8_t lowBatStrikes = 0;
    int pct = readBatteryPercent();
    if (pct >= 0 && pct <= 5 && !isCharging()) {
      lowBatStrikes++;
      if (lowBatStrikes >= 2) {
        enterClockReserveDeepSleep();
      }
    } else {
      lowBatStrikes = 0;
    }
  }

  // 2b. Live 1-second refresh on 2FA / TOTP screen
  if (screenOn && currentPage == PAGE_TOTP && (millis() - lastTotpDraw >= 1000)) {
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

  // 3. Auto-dim screen (locks automatically when sleeping if slideLockEnabled)
  unsigned long timeout = (currentPage == PAGE_BEACON || currentPage == PAGE_LOCK)
                              ? screenTimeoutMs
                              : (currentPage == PAGE_SPOTIFY ? 60000UL : RADAR_TIMEOUT_MS);
  if (screenOn && (millis() - lastUiTouch >= timeout)) {
    if (currentPage == PAGE_SPOTIFY) closeSpotifyRemote();
    currentPage = slideLockEnabled ? PAGE_LOCK : PAGE_BEACON;
    sliderDragging = false;
    setScreen(false);
  }

  // 4. Touch Input (ONLY active while screen is awake — Power button wakes!)
  int16_t tx = 0, ty = 0;
  bool touching = screenOn && readTouch(tx, ty);

  if (touching) {
    lastUiTouch = millis();

    if (currentPage == PAGE_LOCK) {
      // 1-tap public ICE button on Lock Screen (top-right)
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
          // Unlock threshold (75% across track)
          if (sliderKnobX >= KNOB_MAX_X - 24) {
            Serial.println("[TOUCH] UNLOCKED via slide!");
            sliderDragging = false;
            currentPage = PAGE_BEACON;
            drawUi();
            delay(260);
          }
        }
      }
    } else if (currentPage == PAGE_BEACON) {
      if (ty >= 122 && ty <= 188) {
        if (tx < 62) {
          Serial.println("[TOUCH] OK");
          setMode(MODE_OK, false);
        } else if (tx < 120) {
          Serial.println("[TOUCH] TAG");
          setMode(MODE_TAG, false);
        } else if (tx < 177) {
          Serial.println("[TOUCH] IDLE");
          setMode(MODE_IDLE, false);
        } else {
          Serial.println("[TOUCH] SOS");
          setMode(MODE_SOS, true);
        }
        delay(280);
      } else if (ty > 188) {
        if (tx < 80) {
          Serial.println("[TOUCH] SIGNAL RADAR");
          runSignalRadar();
        } else if (tx < 160) {
          Serial.println("[TOUCH] ICE");
          iceReturnPage = PAGE_BEACON;
          iceTab = 0;
          currentPage = PAGE_ICE;
          drawIcePage();
        } else {
          Serial.println("[TOUCH] SETTINGS");
          currentPage = PAGE_SETTINGS;
          drawSettingsPage();
        }
        delay(280);
      }
    } else if (currentPage == PAGE_ICE) {
      if (ty >= 188) {
        if (tx < 78) {
          iceTab = (iceTab == 0) ? 1 : 0;
          drawIcePage();
        } else if (tx < 166) {
          if (helpApActive) stopHelpAp();
          else startHelpAp();
          drawIcePage();
        } else {
          currentPage = iceReturnPage;
          if (currentPage == PAGE_LOCK) drawLockScreen();
          else drawUi();
        }
        delay(280);
      }
    } else if (currentPage == PAGE_RADAR) {
      if (ty >= 188) {
        if (tx < 120) {
          Serial.println("[TOUCH] RADAR RESCAN");
          runSignalRadar();
        } else {
          Serial.println("[TOUCH] RADAR BACK");
          currentPage = PAGE_BEACON;
          drawUi();
        }
        delay(280);
      }
    } else if (currentPage == PAGE_SETTINGS) {
      if (ty >= 76 && ty <= 116) {
        if (tx < 120) {
          lcdBrightnessPct = (lcdBrightnessPct > 15) ? (lcdBrightnessPct - 15) : 10;
        } else {
          lcdBrightnessPct = (lcdBrightnessPct < 85) ? (lcdBrightnessPct + 15) : 100;
        }
        prefs.putUChar("bright", lcdBrightnessPct);
        applyBacklight(true);
        drawSettingsPage();
        delay(220);
      } else if (ty >= 122 && ty <= 156) {
        if (screenTimeoutMs == 5000) screenTimeoutMs = 8000;
        else if (screenTimeoutMs == 8000) screenTimeoutMs = 15000;
        else screenTimeoutMs = 5000;
        prefs.putULong("timeout", screenTimeoutMs);
        drawSettingsPage();
        delay(260);
      } else if (ty >= 158 && ty <= 192) {
        slideLockEnabled = !slideLockEnabled;
        prefs.putBool("slidelock", slideLockEnabled);
        drawSettingsPage();
        delay(260);
      } else if (ty > 194) {
        if (tx < 82) {
          pinLen = 0;
          pinEntry[0] = '\0';
          pinErrorFlash = false;
          currentPage = PAGE_PIN;
          drawPinPage();
        } else if (tx < 158) {
          currentPage = PAGE_SPOTIFY;
          openSpotifyRemote();
        } else {
          currentPage = PAGE_BEACON;
          drawUi();
        }
        delay(260);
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
          // CLR
          pinLen = 0;
          pinEntry[0] = '\0';
          drawPinPage();
        } else if (idx == 11) {
          // BACK
          pinLen = 0;
          pinEntry[0] = '\0';
          currentPage = PAGE_SETTINGS;
          drawSettingsPage();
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
              currentPage = PAGE_TOTP;
              lastTotpDraw = millis();
              drawTotpPage();
            } else {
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
    } else if (currentPage == PAGE_TOTP) {
      if (ty >= 188) {
        if (tx < 80) {
          totpIdx = (totpIdx == 0) ? (TOTP_COUNT - 1) : (totpIdx - 1);
          drawTotpPage();
        } else if (tx < 160) {
          totpIdx = (totpIdx + 1) % TOTP_COUNT;
          drawTotpPage();
        } else {
          currentPage = PAGE_BEACON;
          drawUi();
        }
        delay(240);
      }
    } else if (currentPage == PAGE_SPOTIFY) {
      if (handleSpotifyTouch(tx, ty)) {
        currentPage = PAGE_BEACON;
        drawUi();
      }
      delay(240);
    }
  } else if (sliderDragging && currentPage == PAGE_LOCK) {
    // Finger lifted before threshold -> snap knob back cleanly
    sliderDragging = false;
    sliderKnobX = KNOB_MIN_X;
    drawSliderTrack(sliderKnobX);
  }

  // 5. Physical Side Buttons (600ms hold prevents pocket bumps; works even while locked!)
  static unsigned long okHoldStart = 0;
  static unsigned long sosHoldStart = 0;

  if (digitalRead(PIN_KEY_OK) == LOW) {
    if (okHoldStart == 0) okHoldStart = millis();
    else if (millis() - okHoldStart >= 600) {
      Serial.println("[BTN] OK (held 600ms)");
      setMode(MODE_OK, false);
      while (digitalRead(PIN_KEY_OK) == LOW) delay(20);
      okHoldStart = 0;
    }
  } else {
    okHoldStart = 0;
  }

  if (digitalRead(PIN_KEY_SOS) == LOW) {
    if (sosHoldStart == 0) sosHoldStart = millis();
    else if (millis() - sosHoldStart >= 600) {
      Serial.println("[BTN] SOS (held 600ms)");
      setMode(MODE_SOS, true);
      while (digitalRead(PIN_KEY_SOS) == LOW) delay(20);
      sosHoldStart = 0;
    }
  } else {
    sosHoldStart = 0;
  }

  if (digitalRead(PIN_KEY_PWR) == LOW) {
    if (pwrPressStart == 0) {
      pwrPressStart = millis();
    } else if (millis() - pwrPressStart >= 3000) {
      Serial.println("[BTN] Powering off...");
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
        if (currentPage == PAGE_SPOTIFY) closeSpotifyRemote();
        currentPage = slideLockEnabled ? PAGE_LOCK : PAGE_BEACON;
        setScreen(false);
      } else {
        currentPage = slideLockEnabled ? PAGE_LOCK : PAGE_BEACON;
        setScreen(true);
        if (currentPage == PAGE_LOCK) drawLockScreen();
        else drawUi();
      }
    }
    pwrPressStart = 0;
  }

  delay(20);
}
