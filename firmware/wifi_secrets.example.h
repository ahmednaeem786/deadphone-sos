#pragma once
// Copy this file to `keys/wifi_secrets.h` (gitignored!) to enable
// instant 1-2s Wi-Fi SOS alerts directly from the Waveshare ESP32-S3.

struct WifiCred {
  const char *ssid;
  const char *password;
};

static const WifiCred SAVED_WIFIS[] = {
    {"YOUR_HOME_WIFI", "YOUR_WIFI_PASSWORD"},
    // {"YOUR_HOTSPOT", "YOUR_HOTSPOT_PASSWORD"},
};

// Optional: Gmail SMTP credentials (or leave blank to skip direct SMTP)
#define WIFI_SMTP_HOST     "smtp.gmail.com"
#define WIFI_SMTP_PORT     465
#define WIFI_SMTP_USER     "your_sender_gmail@gmail.com"
#define WIFI_SMTP_PASS     "xxxx xxxx xxxx xxxx"
#define WIFI_ALERT_TO      "family@gmail.com"
