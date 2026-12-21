#include <Arduino.h>
#include <BLE.h>
#include <Preferences.h>
#include <SPI.h>
#include <Wire.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <Adafruit_GFX.h>
#include <Adafruit_ST7789.h>
#include <esp_bt.h>
#include <esp_sleep.h>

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

// ---------------------------------------------------------------------------
// Waveshare ESP32-S3-Touch-LCD-1.54 Pinout
// ---------------------------------------------------------------------------
static constexpr int PIN_BAT_ADC   = 1;
static constexpr int PIN_BAT_EN    = 2;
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

// Colors (RGB565)
static constexpr uint16_t C_BG       = 0x0841;  // Dark charcoal
static constexpr uint16_t C_HEADER   = 0x18E3;
static constexpr uint16_t C_OK       = 0x1D66;  // Bright green
static constexpr uint16_t C_OK_DARK  = 0x0B23;
static constexpr uint16_t C_SOS      = 0xE8E4;  // Bright red
static constexpr uint16_t C_SOS_DARK = 0x5800;
static constexpr uint16_t C_WHITE    = 0xFFFF;
static constexpr uint16_t C_GRAY     = 0x8C71;
static constexpr uint16_t C_GOOGLE   = 0x4C7F;  // Blue
static constexpr uint16_t C_APPLE    = 0xD6BA;  // Silver
static constexpr uint16_t C_CYAN     = 0x07FF;
static constexpr uint16_t C_YELLOW   = 0xFFE0;
static constexpr uint16_t C_BTN_NAV  = 0x2965;

enum BeaconMode : uint8_t { MODE_OK = 0, MODE_SOS = 1 };
enum NetworkSlot : uint8_t { SLOT_GOOGLE = 0, SLOT_APPLE = 1 };
enum UiPage : uint8_t { PAGE_BEACON = 0, PAGE_RADAR = 1, PAGE_SETTINGS = 2 };

static BeaconMode  currentMode = MODE_OK;
static NetworkSlot currentSlot = SLOT_GOOGLE;
static UiPage      currentPage = PAGE_BEACON;
static bool        screenOn    = true;
static unsigned long lastUiTouch = 0;
static unsigned long lastSlotSwitch = 0;
static unsigned long lastBatDraw = 0;
static const unsigned long RADAR_TIMEOUT_MS  = 25000;
static const unsigned long SLOT_DURATION_MS  = 5000;

// Persistent user settings (saved in NVS via Preferences)
static Preferences prefs;
static uint8_t lcdBrightnessPct = 35;        // Default 35% (comfortable at night!)
static unsigned long screenTimeoutMs = 8000; // 5s / 8s / 15s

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
static Adafruit_ST7789 tft(&spiLcd, PIN_LCD_CS, PIN_LCD_DC, PIN_LCD_RST);

// Distinct LSB-first static random MACs for Google Find Hub
static const uint8_t GOOGLE_MAC_OK[6]  = {0x01, 0x00, 0x00, 0xE2, 0xD1, 0xC2};
static const uint8_t GOOGLE_MAC_SOS[6] = {0x02, 0x00, 0x00, 0xE2, 0xD1, 0xC2};

// ---------------------------------------------------------------------------
// Battery Helper (Waveshare 1.54" uses a 1:2 or 1:3 voltage divider on GPIO 1)
// ---------------------------------------------------------------------------
static int readBatteryPercent() {
  uint32_t rawMv = analogReadMilliVolts(PIN_BAT_ADC);
  // 1:2 divider gives ~1200-1400mV; 1:1 divider gives ~1650-2100mV
  uint32_t batMv = (rawMv < 1500) ? (rawMv * 3) : (rawMv * 2);
  if (rawMv < 500) return -1;  // USB-only / floating
  int pct = map(static_cast<int>(batMv), 3500, 4180, 0, 100);
  if (pct < 0) pct = 0;
  if (pct > 100) pct = 100;
  return pct;
}

// ---------------------------------------------------------------------------
// CST816 Touch Helper (I2C polling, zero extra libraries)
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
  x = 239 - (((xh & 0x0F) << 8) | xl);  // Waveshare 1.54" CST816 180° rotation fix
  y = 239 - (((yh & 0x0F) << 8) | yl);
  return true;
}

// ---------------------------------------------------------------------------
// Display UI & PWM Backlight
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
  applyBacklight(on);
  if (on) lastUiTouch = millis();
}

static void drawStatusHeader() {
  tft.fillRect(0, 0, 240, 32, C_HEADER);
  tft.setTextSize(2);
  tft.setTextColor(C_WHITE);
  tft.setCursor(10, 9);
  tft.print("deadphone");

  int pct = readBatteryPercent();
  tft.setTextSize(1);
  tft.setCursor(178, 12);
  if (pct >= 0) {
    tft.setTextColor(pct <= 20 ? C_SOS : C_OK);
    tft.printf("BAT %d%%", pct);
  } else {
    tft.setTextColor(C_GRAY);
    tft.print("USB PWR");
  }
}

static void drawNetworkBadge() {
  tft.fillRect(0, 96, 240, 24, C_BG);
  tft.setTextSize(2);
#if ENABLE_APPLE_BEACON
  if (currentSlot == SLOT_GOOGLE) {
    tft.setTextColor(C_GOOGLE);
    tft.setCursor(28, 99);
    tft.print("NET: GOOGLE BLE");
  } else {
    tft.setTextColor(C_APPLE);
    tft.setCursor(34, 99);
    tft.print("NET: APPLE BLE");
  }
#else
  tft.setTextColor(C_GOOGLE);
  tft.setCursor(18, 99);
  tft.print("NET: GOOGLE 100%");
#endif
}

static void drawUi(const char *toast = nullptr) {
  tft.fillScreen(C_BG);
  drawStatusHeader();

  // Active Mode Banner
  uint16_t modeColor = (currentMode == MODE_SOS) ? C_SOS : C_OK;
  tft.fillRoundRect(16, 42, 208, 46, 10, modeColor);
  tft.setTextColor(C_WHITE);
  tft.setTextSize(3);
  if (currentMode == MODE_SOS) {
    tft.setCursor(62, 54);
    tft.print("SOS ON");
  } else {
    tft.setCursor(52, 54);
    tft.print("OK MODE");
  }

  drawNetworkBadge();

  // Big Touch Buttons (y = 126..190)
  tft.fillRoundRect(12, 126, 104, 64, 12, currentMode == MODE_OK ? C_OK : C_OK_DARK);
  tft.fillRoundRect(124, 126, 104, 64, 12, currentMode == MODE_SOS ? C_SOS : C_SOS_DARK);

  tft.setTextColor(C_WHITE);
  tft.setTextSize(3);
  tft.setCursor(44, 148);
  tft.print("OK");
  tft.setCursor(148, 148);
  tft.print("SOS");

  // Bottom Navigation Bar: RADAR (left) | SETUP (right)
  tft.fillRoundRect(12, 198, 104, 34, 10, C_BTN_NAV);
  tft.drawRoundRect(12, 198, 104, 34, 10, C_CYAN);
  tft.setTextColor(C_CYAN);
  tft.setTextSize(2);
  tft.setCursor(34, 208);
  tft.print("RADAR");

  tft.fillRoundRect(124, 198, 104, 34, 10, C_BTN_NAV);
  tft.drawRoundRect(124, 198, 104, 34, 10, C_GRAY);
  tft.setTextColor(C_WHITE);
  tft.setCursor(146, 208);
  tft.print("SETUP");

  if (toast) {
    tft.fillRect(0, 114, 240, 11, C_BG);
    tft.setTextSize(1);
    tft.setTextColor(C_WHITE);
    tft.setCursor(18, 115);
    tft.print(toast);
  }
}

static void drawSettingsPage() {
  tft.fillScreen(C_BG);
  drawStatusHeader();

  tft.setTextSize(2);
  tft.setTextColor(C_CYAN);
  tft.setCursor(68, 40);
  tft.print("SETTINGS");

  // Brightness bar + controls (y = 70..124)
  tft.setTextColor(C_WHITE);
  tft.setCursor(16, 68);
  tft.printf("Bright: %d%%", lcdBrightnessPct);

  // Progress bar
  tft.drawRoundRect(16, 90, 208, 14, 4, C_GRAY);
  int fillW = map(lcdBrightnessPct, 0, 100, 0, 204);
  tft.fillRoundRect(18, 92, fillW, 10, 3, C_YELLOW);

  // [-] and [+] buttons (y = 110..146)
  tft.fillRoundRect(16, 110, 96, 36, 8, C_BTN_NAV);
  tft.drawRoundRect(16, 110, 96, 36, 8, C_WHITE);
  tft.setTextSize(3);
  tft.setCursor(55, 117);
  tft.print("-");

  tft.fillRoundRect(128, 110, 96, 36, 8, C_BTN_NAV);
  tft.drawRoundRect(128, 110, 96, 36, 8, C_WHITE);
  tft.setCursor(167, 117);
  tft.print("+");

  // Screen Timeout cycle button (y = 154..186)
  tft.fillRoundRect(16, 154, 208, 32, 8, C_BTN_NAV);
  tft.drawRoundRect(16, 154, 208, 32, 8, C_CYAN);
  tft.setTextSize(2);
  tft.setTextColor(C_CYAN);
  tft.setCursor(30, 163);
  tft.printf("Auto-Off: %lus", screenTimeoutMs / 1000);

  // BACK button (y = 194..232)
  tft.fillRoundRect(16, 194, 208, 36, 10, C_BTN_NAV);
  tft.drawRoundRect(16, 194, 208, 36, 10, C_WHITE);
  tft.setTextColor(C_WHITE);
  tft.setCursor(96, 204);
  tft.print("BACK");
}

static void drawRadarPage(bool scanning) {
  tft.fillScreen(C_BG);
  drawStatusHeader();

  if (scanning) {
    // Minimal radar rings while scanning
    tft.drawCircle(120, 118, 62, C_OK_DARK);
    tft.drawCircle(120, 118, 42, C_OK_DARK);
    tft.drawCircle(120, 118, 22, C_OK);
    tft.drawLine(58, 118, 182, 118, C_OK_DARK);
    tft.drawLine(120, 56, 120, 180, C_OK_DARK);
    tft.fillCircle(120, 118, 4, C_CYAN);
    tft.setTextSize(2);
    tft.setTextColor(C_CYAN);
    tft.setCursor(44, 196);
    tft.print("SCANNING RF...");
    return;
  }

  // Coverage rating badge
  const char *rating = "LOW";
  uint16_t ratingColor = C_SOS;
  if (lastRadar.bleAndroid >= 3 || lastRadar.bleTotal >= 8 || lastRadar.wifiOpen > 0) {
    rating = "STRONG";
    ratingColor = C_OK;
  } else if (lastRadar.bleAndroid >= 1 || lastRadar.bleTotal >= 3) {
    rating = "FAIR";
    ratingColor = C_YELLOW;
  }

  tft.fillRoundRect(16, 38, 208, 30, 8, ratingColor);
  tft.setTextSize(2);
  tft.setTextColor(ratingColor == C_YELLOW ? C_BG : C_WHITE);
  tft.setCursor(32, 46);
  tft.printf("RELAY: %s", rating);

  // Clean stats rows
  tft.setTextSize(2);
  tft.setTextColor(C_CYAN);
  tft.setCursor(16, 78);
  tft.printf("BLE Total : %d", lastRadar.bleTotal);

  tft.setTextColor(C_GOOGLE);
  tft.setCursor(16, 100);
  tft.printf("Android/S : %d", lastRadar.bleAndroid);

  tft.setTextColor(C_APPLE);
  tft.setCursor(16, 122);
  tft.printf("Apple/iOS : %d", lastRadar.bleApple);

  tft.setTextColor(lastRadar.wifiOpen > 0 ? C_OK : C_GRAY);
  tft.setCursor(16, 144);
  tft.printf("WiFi Open : %d/%d", lastRadar.wifiOpen, lastRadar.wifiTotal);

  tft.setTextColor(C_GRAY);
  tft.setCursor(16, 166);
  if (lastRadar.bestRssi > -127) {
    tft.printf("Best RSSI : %ddB", lastRadar.bestRssi);
  } else {
    tft.print("Best RSSI : --");
  }

  // Bottom buttons: SCAN (left) | BACK (right)
  tft.fillRoundRect(12, 194, 104, 38, 10, C_BTN_NAV);
  tft.drawRoundRect(12, 194, 104, 38, 10, C_CYAN);
  tft.setTextColor(C_CYAN);
  tft.setTextSize(2);
  tft.setCursor(40, 206);
  tft.print("SCAN");

  tft.fillRoundRect(124, 194, 104, 38, 10, C_BTN_NAV);
  tft.drawRoundRect(124, 194, 104, 38, 10, C_WHITE);
  tft.setTextColor(C_WHITE);
  tft.setCursor(152, 206);
  tft.print("BACK");
}

// ---------------------------------------------------------------------------
// Dual-Network BLE Advertising (Google Find Hub + Apple Find My)
// ---------------------------------------------------------------------------
static void startBleSlot(BeaconMode mode, NetworkSlot slot) {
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
    // Apple Offline Finding (Find My / OpenHaystack)
    // Adv key = 28 bytes:
    //   MAC = [adv_key[0] | 0xC0, adv_key[1..5]] (LSB-first for BTAddress)
    //   Mfg = 0x4C 0x00 0x12 0x19 0x00 [adv_key[6..27]] [adv_key[0] >> 6] 0x00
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

  esp_power_level_t targetPwr = (mode == MODE_SOS) ? ESP_PWR_LVL_P20 : ESP_PWR_LVL_P9;
  esp_err_t pwrErr = esp_ble_tx_power_set(ESP_BLE_PWR_TYPE_ADV, targetPwr);
  esp_ble_tx_power_set(ESP_BLE_PWR_TYPE_DEFAULT, targetPwr);
  esp_power_level_t actualPwr = esp_ble_tx_power_get(ESP_BLE_PWR_TYPE_ADV);
  int actualDbm = (actualPwr == ESP_PWR_LVL_P20) ? 20 : (-24 + static_cast<int>(actualPwr) * 3);

  adv.reset();
  adv.setScanResponse(false);
  adv.setType(BLEAdvType::NonConnectable);
  if (mode == MODE_SOS) {
    adv.setInterval(20, 30);    // BLE spec minimum for fastest passerby pickup!
  } else {
    adv.setInterval(100, 200);  // Battery-friendly for OK
  }
  adv.setAdvertisementData(advData);

  BTStatus st = adv.start(0);
  Serial.printf("[BLE] Mode=%s | Slot=%s | MAC=%02X:%02X:%02X:%02X:%02X:%02X | txPwr=%+ddBm (err=%d) | st=%d\n",
                mode == MODE_SOS ? "SOS" : "OK",
                slot == SLOT_GOOGLE ? "GOOGLE" : "APPLE",
                macLsb[5], macLsb[4], macLsb[3], macLsb[2], macLsb[1], macLsb[0],
                actualDbm, static_cast<int>(pwrErr), static_cast<int>(st));
}

// ---------------------------------------------------------------------------
// Optional Instant Wi-Fi SOS Fallback (active when keys/wifi_secrets.h exists)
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
             "Continuing Google Find Hub BLE beacon fallback now.\r\n.\r\n",
             WIFI_SMTP_USER, WIFI_ALERT_TO, ssidLabel, WiFi.RSSI(), readBatteryPercent());
  ok = ok && smtpReadLine(cli, "250");
  cli.println("QUIT");
  cli.stop();
  return ok;
}

static bool sendInstantWifiSos() {
  Serial.println("[WIFI] Trying saved & open Wi-Fi for instant SOS...");
  WiFi.mode(WIFI_STA);

  // 1. Try any saved Wi-Fi networks first (per-network SMTP verify + fallback)
  for (size_t i = 0; i < sizeof(SAVED_WIFIS) / sizeof(SAVED_WIFIS[0]); i++) {
    WiFi.begin(SAVED_WIFIS[i].ssid, SAVED_WIFIS[i].password);
    unsigned long t = millis();
    while (WiFi.status() != WL_CONNECTED && millis() - t < 4000) delay(100);
    if (WiFi.status() == WL_CONNECTED) {
      Serial.printf("[WIFI] Connected saved '%s', sending SMTP...\n", SAVED_WIFIS[i].ssid);
      bool sent = trySmtpOverCurrentWifi(SAVED_WIFIS[i].ssid);
      WiFi.disconnect(true);
      if (sent) { WiFi.mode(WIFI_OFF); return true; }
      Serial.printf("[WIFI] '%s' had no usable SMTP, trying next...\n", SAVED_WIFIS[i].ssid);
    } else {
      WiFi.disconnect(true);
    }
  }

  // 2. Scan and try up to 3 strongest OPEN public Wi-Fi networks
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
      Serial.printf("[WIFI] Open '%s' blocked SMTP / captive portal, trying next...\n", ssid.c_str());
    } else {
      WiFi.disconnect(true);
    }
  }

  WiFi.scanDelete();
  WiFi.mode(WIFI_OFF);
  return false;
}
#endif

#include <LittleFS.h>

// Persistent event logger (survives battery unplug/reboot; send 'L' on Serial to dump)
static void logEvent(const char *msg) {
  Serial.println(msg);
  File f = LittleFS.open("/events.log", FILE_APPEND);
  if (f) {
    f.printf("[%lus][BAT=%d%%] %s\n", millis() / 1000, readBatteryPercent(), msg);
    f.close();
  }
}

static void dumpEventLog() {
  Serial.println("=== EVENT LOG START ===");
  File f = LittleFS.open("/events.log", FILE_READ);
  if (!f) {
    Serial.println("(empty)");
  } else {
    while (f.available()) Serial.write(f.read());
    f.close();
  }
  Serial.println("=== EVENT LOG END ===");
}
static void runSignalRadar() {
  currentPage = PAGE_RADAR;
  setScreen(true);
  drawRadarPage(true);

  // Pause our beacon briefly so the radio can scan cleanly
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

  // Immediately resume our Google Find Hub beacon!
  startBleSlot(currentMode, currentSlot);

  // Quick Wi-Fi scan for total & open APs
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

  char summary[96];
  snprintf(summary, sizeof(summary),
           "[RADAR] BLE=%d (Android=%d Apple=%d) WiFi=%d/%d open Best=%ddBm",
           st.bleTotal, st.bleAndroid, st.bleApple,
           st.wifiOpen, st.wifiTotal, st.bestRssi);
  logEvent(summary);
}

static void setMode(BeaconMode newMode, bool tryWifiOnSos = true) {
  currentMode = newMode;
  currentSlot = SLOT_GOOGLE;
  lastSlotSwitch = millis();
  setScreen(true);

#if HAS_WIFI_SECRETS
  if (newMode == MODE_SOS && tryWifiOnSos) {
    drawUi("Trying Wi-Fi SOS...");
    bool sent = sendInstantWifiSos();
    drawUi(sent ? "Wi-Fi SOS SENT!" : "No Wi-Fi -> BLE active");
  } else {
    drawUi();
  }
#else
  (void)tryWifiOnSos;
  drawUi();
#endif

  logEvent(newMode == MODE_SOS ? "[MODE] SOS ON (20-30ms +20dBm Dual Google+Apple BLE)" : "[MODE] OK MODE (100-200ms +9dBm Dual Google+Apple BLE)");
  startBleSlot(currentMode, currentSlot);
}

// ---------------------------------------------------------------------------
// Setup & Loop
// ---------------------------------------------------------------------------
void setup() {
  pinMode(PIN_BAT_EN, OUTPUT);
  digitalWrite(PIN_BAT_EN, HIGH);

  // Load saved brightness & screen timeout from NVS
  prefs.begin("deadphone", false);
  lcdBrightnessPct = prefs.getUChar("bright", 35);
  screenTimeoutMs  = prefs.getULong("timeout", 8000);

  pinMode(PIN_LCD_BL, OUTPUT);
  applyBacklight(true);

  pinMode(PIN_KEY_OK, INPUT_PULLUP);
  pinMode(PIN_KEY_SOS, INPUT_PULLUP);
  pinMode(PIN_KEY_PWR, INPUT_PULLUP);

  Serial.begin(115200);
  delay(400);
  Serial.println("\n=== deadphone-sos Layer 2 (Dual Google+Apple BLE + Touch UI) ===");

  // Lower CPU clock slightly (160MHz keeps ST7789 + Touch snappy & saves power)
  setCpuFrequencyMhz(160);

  // Reset & Init CST816 Touch over I2C (SDA=42, SCL=41, RST=47, INT=48)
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

  // Init ST7789 240x240 IPS LCD
  spiLcd.begin(PIN_LCD_SCLK, -1, PIN_LCD_MOSI, PIN_LCD_CS);
  tft.init(240, 240);
  tft.setRotation(0);

  // Init internal LittleFS event log (no external SD needed!)
  if (LittleFS.begin(true)) {
    logEvent("[BOOT] deadphone-sos started (Dual Google+Apple BLE)");
  }

  // Init built-in BLE stack
  BLE.begin("");
  delay(200);
  esp_ble_tx_power_set(ESP_BLE_PWR_TYPE_ADV, ESP_PWR_LVL_P9);

  setMode(MODE_OK, false);
}

void loop() {
  static unsigned long pwrPressStart = 0;

  // Serial commands: 'L' = dump log, 'C' = clear, 'B' = raw battery, 'R' = run radar
  if (Serial.available()) {
    char cmd = static_cast<char>(Serial.read());
    if (cmd == 'L' || cmd == 'l') {
      dumpEventLog();
    } else if (cmd == 'C' || cmd == 'c') {
      LittleFS.remove("/events.log");
      Serial.println("[LOG] Cleared.");
    } else if (cmd == 'B' || cmd == 'b') {
      uint32_t rawMv = analogReadMilliVolts(PIN_BAT_ADC);
      Serial.printf("[BAT] raw_gpio1_mv=%lu pct=%d%%\n",
                    static_cast<unsigned long>(rawMv), readBatteryPercent());
    } else if (cmd == 'R' || cmd == 'r') {
      runSignalRadar();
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
  // 1. Alternate Google Find Hub <-> Apple Find My every SLOT_DURATION_MS
  if (millis() - lastSlotSwitch >= SLOT_DURATION_MS) {
    lastSlotSwitch = millis();
    currentSlot = (currentSlot == SLOT_GOOGLE) ? SLOT_APPLE : SLOT_GOOGLE;
    startBleSlot(currentMode, currentSlot);
    if (screenOn && currentPage == PAGE_BEACON) drawNetworkBadge();
  }
#endif

  // Periodic battery log every 10 minutes
  static unsigned long lastLogBeat = 0;
  if (millis() - lastLogBeat >= 600000) {
    lastLogBeat = millis();
    logEvent(currentMode == MODE_SOS ? "[ALIVE] SOS broadcasting" : "[ALIVE] OK broadcasting");
  }

  // 2. Refresh battery indicator every 15s while screen is awake
  if (screenOn && (millis() - lastBatDraw >= 15000)) {
    lastBatDraw = millis();
    drawStatusHeader();
  }

  // 3. Auto-dim screen to save battery (longer timeout on Radar/Settings pages)
  unsigned long timeout = (currentPage == PAGE_BEACON) ? screenTimeoutMs : RADAR_TIMEOUT_MS;
  if (screenOn && (millis() - lastUiTouch >= timeout)) {
    currentPage = PAGE_BEACON;
    setScreen(false);
  }

  // 4. Touch input (CST816) — ONLY active while screen is awake (Power button wakes!)
  // Prevents accidental pocket / keychain wakes and taps completely.
  int16_t tx = 0, ty = 0;
  if (screenOn && readTouch(tx, ty)) {
    if (currentPage == PAGE_BEACON) {
      lastUiTouch = millis();
      if (ty >= 122 && ty <= 192) {
        if (tx < 120) {
          Serial.println("[TOUCH] OK");
          setMode(MODE_OK, false);
        } else {
          Serial.println("[TOUCH] SOS");
          setMode(MODE_SOS, true);
        }
        delay(300);
      } else if (ty > 192) {
        if (tx < 120) {
          Serial.println("[TOUCH] SIGNAL RADAR");
          runSignalRadar();
        } else {
          Serial.println("[TOUCH] SETTINGS");
          currentPage = PAGE_SETTINGS;
          drawSettingsPage();
        }
        delay(300);
      }
    } else if (currentPage == PAGE_RADAR) {
      lastUiTouch = millis();
      if (ty >= 190) {
        if (tx < 120) {
          Serial.println("[TOUCH] RADAR RESCAN");
          runSignalRadar();
        } else {
          Serial.println("[TOUCH] RADAR BACK");
          currentPage = PAGE_BEACON;
          drawUi();
        }
        delay(300);
      }
    } else if (currentPage == PAGE_SETTINGS) {
      lastUiTouch = millis();
      if (ty >= 106 && ty <= 150) {
        if (tx < 120) {
          lcdBrightnessPct = (lcdBrightnessPct > 15) ? (lcdBrightnessPct - 15) : 10;
        } else {
          lcdBrightnessPct = (lcdBrightnessPct < 85) ? (lcdBrightnessPct + 15) : 100;
        }
        prefs.putUChar("bright", lcdBrightnessPct);
        applyBacklight(true);
        drawSettingsPage();
        delay(220);
      } else if (ty >= 152 && ty <= 188) {
        if (screenTimeoutMs == 5000) screenTimeoutMs = 8000;
        else if (screenTimeoutMs == 8000) screenTimeoutMs = 15000;
        else screenTimeoutMs = 5000;
        prefs.putULong("timeout", screenTimeoutMs);
        drawSettingsPage();
        delay(260);
      } else if (ty > 190) {
        currentPage = PAGE_BEACON;
        drawUi();
        delay(260);
      }
    }
  }

  // 5. Physical Side Buttons (require 600ms hold to prevent accidental pocket bumps!)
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
      tft.setTextColor(C_WHITE);
      tft.setTextSize(2);
      tft.setCursor(45, 110);
      tft.print("POWERING OFF");
      delay(600);
      applyBacklight(false);
      digitalWrite(PIN_BAT_EN, LOW);
      delay(400);
      esp_deep_sleep_start();
    }
  } else if (pwrPressStart != 0) {
    if (millis() - pwrPressStart > 50 && millis() - pwrPressStart < 1500) {
      setScreen(!screenOn);
      if (screenOn) drawUi();
    }
    pwrPressStart = 0;
  }

  delay(20);
}
