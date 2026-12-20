#include <Arduino.h>
#include <BLE.h>
#include <esp_bt.h>
#include <esp_sleep.h>

// Auto-generated local keys (gitignored in keys/google_eids.h)
#include "google_eids.h"

// ---------------------------------------------------------------------------
// Waveshare ESP32-S3-Touch-LCD-1.54 Pinout
// ---------------------------------------------------------------------------
static constexpr int PIN_BAT_ADC  = 1;   // Battery voltage divider ADC
static constexpr int PIN_BAT_EN   = 2;   // Hold HIGH to keep battery power ON
static constexpr int PIN_KEY_OK   = 0;   // KEY_MINUS / BOOT -> OK mode
static constexpr int PIN_KEY_SOS  = 4;   // KEY_PLUS         -> SOS mode
static constexpr int PIN_KEY_PWR  = 5;   // KEY_PWR          -> Hold 3s power off
static constexpr int PIN_LCD_BL   = 46;  // LCD Backlight (status blinker)

enum BeaconMode : uint8_t {
  MODE_OK  = 0,
  MODE_SOS = 1,
};

static BeaconMode currentMode = MODE_OK;
static bool isAdvertising = false;

static void blinkBacklight(uint8_t count, uint16_t onMs, uint16_t offMs) {
  for (uint8_t i = 0; i < count; i++) {
    digitalWrite(PIN_LCD_BL, HIGH);
    delay(onMs);
    digitalWrite(PIN_LCD_BL, LOW);
    if (i + 1 < count) delay(offMs);
  }
}

// Distinct static random BLE MACs (LSB-first for BTAddress -> OTA C2:D1:E2:00:00:01 / 02)
// MSB byte 0xC2 has top bits 11xxxxxx per BLE Core Spec so Android always accepts them!
static const uint8_t MAC_OK[6]  = {0x01, 0x00, 0x00, 0xE2, 0xD1, 0xC2};
static const uint8_t MAC_SOS[6] = {0x02, 0x00, 0x00, 0xE2, 0xD1, 0xC2};

// Broadcast the exact 29-byte Google Find My Device Network (FMDN) BLE packet
static void startGoogleFmdnBeacon(BeaconMode mode) {
  const uint8_t *eid = (mode == MODE_SOS) ? GOOGLE_SOS_EID : GOOGLE_OK_EID;
  const uint8_t *mac = (mode == MODE_SOS) ? MAC_SOS : MAC_OK;

  // Service data for UUID 0xFEAA:
  //   [0]     = 0x41 (FMDN frame type)
  //   [1..20] = 20-byte Ephemeral Identifier (EID)
  //   [21]    = 0x00 (Hashed flags)
  uint8_t svcData[22];
  svcData[0] = 0x41;
  memcpy(&svcData[1], eid, 20);
  svcData[21] = 0x00;

  BLEAdvertisementData advData;
  advData.setFlags(BLEAdvFlag::GeneralDisc | BLEAdvFlag::BrEdrNotSupported);
  advData.setServiceData(BLEUUID(static_cast<uint16_t>(0xFEAA)), svcData, sizeof(svcData));

  BLEAdvertising adv = BLE.getAdvertising();
  adv.stop();
  delay(50);

  // Set distinct random static address for OK vs SOS
  BLE.setOwnAddressType(BTAddress::Type::Random);
  BTAddress customAddr(mac, BTAddress::Type::Random);
  BTStatus addrSt = BLE.setOwnAddress(customAddr);

  adv.reset();
  adv.setScanResponse(false);
  adv.setType(BLEAdvType::NonConnectable);
  if (mode == MODE_SOS) {
    adv.setInterval(40, 60);    // Faster burst for SOS pickup!
  } else {
    adv.setInterval(100, 200);  // Battery-friendly for OK
  }
  adv.setAdvertisementData(advData);

  BTStatus st = adv.start(0);
  isAdvertising = (st == BTStatus::OK);

  Serial.printf("[BEACON] Mode=%s | addr_st=%d start_st=%d | MAC=%02X:%02X:%02X:%02X:%02X:%02X | Advertising=%s\n",
                mode == MODE_SOS ? "SOS (EMERGENCY, 40-60ms)" : "OK (Phone Dead, 100-200ms)",
                static_cast<int>(addrSt),
                static_cast<int>(st),
                mac[5], mac[4], mac[3], mac[2], mac[1], mac[0],
                isAdvertising ? "YES" : "NO");
}

static void switchMode(BeaconMode newMode) {
  currentMode = newMode;
  startGoogleFmdnBeacon(currentMode);

  if (newMode == MODE_SOS) {
    blinkBacklight(3, 120, 100);  // 3 quick flashes = SOS
  } else {
    blinkBacklight(1, 350, 0);    // 1 long flash = OK
  }
}

void setup() {
  // 1. Latch battery power ON immediately so board stays alive without USB
  pinMode(PIN_BAT_EN, OUTPUT);
  digitalWrite(PIN_BAT_EN, HIGH);

  // 2. Backlight OFF by default (low power!)
  pinMode(PIN_LCD_BL, OUTPUT);
  digitalWrite(PIN_LCD_BL, LOW);

  // 3. Configure physical side buttons (active LOW)
  pinMode(PIN_KEY_OK, INPUT_PULLUP);
  pinMode(PIN_KEY_SOS, INPUT_PULLUP);
  pinMode(PIN_KEY_PWR, INPUT_PULLUP);

  Serial.begin(115200);
  delay(800);
  Serial.println("\n=== deadphone-sos (Layer 1: Google Find Hub Beacon) ===");
  Serial.println("Controls:");
  Serial.println("  KEY_MINUS (GPIO 0) : OK mode  (1 long flash)");
  Serial.println("  KEY_PLUS  (GPIO 4) : SOS mode (3 quick flashes)");
  Serial.println("  KEY_PWR   (GPIO 5) : Hold 3s to power off");

  // 4. Lower CPU clock to 80MHz to save battery (plenty for BLE)
  setCpuFrequencyMhz(80);

  // 5. Init Arduino-ESP32 4.x built-in BLE stack
  BTStatus st = BLE.begin("");
  Serial.printf("[BLE] BLE.begin status=%d\n", static_cast<int>(st));
  delay(200);
  esp_ble_tx_power_set(ESP_BLE_PWR_TYPE_ADV, ESP_PWR_LVL_P9);

  switchMode(MODE_OK);
}

void loop() {
  static unsigned long pwrPressStart = 0;

  if (digitalRead(PIN_KEY_OK) == LOW) {
    delay(40);
    if (digitalRead(PIN_KEY_OK) == LOW) {
      Serial.println("[BTN] OK pressed");
      switchMode(MODE_OK);
      while (digitalRead(PIN_KEY_OK) == LOW) delay(20);
    }
  }

  if (digitalRead(PIN_KEY_SOS) == LOW) {
    delay(40);
    if (digitalRead(PIN_KEY_SOS) == LOW) {
      Serial.println("[BTN] SOS pressed");
      switchMode(MODE_SOS);
      while (digitalRead(PIN_KEY_SOS) == LOW) delay(20);
    }
  }

  if (digitalRead(PIN_KEY_PWR) == LOW) {
    if (pwrPressStart == 0) {
      pwrPressStart = millis();
    } else if (millis() - pwrPressStart >= 3000) {
      Serial.println("[BTN] Powering off...");
      blinkBacklight(2, 200, 150);
      digitalWrite(PIN_BAT_EN, LOW);
      delay(500);
      esp_deep_sleep_start();
    }
  } else if (pwrPressStart != 0) {
    if (millis() - pwrPressStart > 50 && millis() - pwrPressStart < 1500) {
      Serial.printf("[STATUS] Mode=%s | Advertising=%s\n",
                    currentMode == MODE_SOS ? "SOS" : "OK",
                    isAdvertising ? "YES" : "NO");
      blinkBacklight(currentMode == MODE_SOS ? 3 : 1, 100, 80);
    }
    pwrPressStart = 0;
  }

  static unsigned long lastLog = 0;
  if (millis() - lastLog >= 30000) {
    lastLog = millis();
    Serial.printf("[ALIVE] Mode=%s | Uptime=%lus\n",
                  currentMode == MODE_SOS ? "SOS" : "OK",
                  millis() / 1000);
  }

  delay(25);
}
