#pragma once
// Nearby 2.4 GHz Wi-Fi Scanner + Phone-Assisted Setup Portal (NVS-persisted)
// Included by main.cpp after UI, Preferences, DNSServer, WebServer, and Logger.

static constexpr int MAX_NVS_WIFIS   = 10;
static constexpr int MAX_SCAN_WIFIS  = 15;

struct ScannedWifi {
  String ssid;
  int    rssi  = -100;
  bool   open  = false;
  bool   saved = false;
};

static Preferences  wifiPrefs;
static ScannedWifi  scannedWifis[MAX_SCAN_WIFIS];
static int          scannedWifiCount = 0;
static int          wifiListOffset   = 0;
static bool         wifiSetupApActive = false;
static String       wifiPreselectSsid = "";
static bool         wifiSavePending   = false;
static String       wifiPendingSsid   = "";
static String       wifiPendingPass   = "";

static String wmTrunc(const String &s, size_t maxLen) {
  if (s.length() <= maxLen) return s;
  return s.substring(0, maxLen - 2) + "..";
}

static void initWifiStore() {
  wifiPrefs.begin("wificfg", false);
}

static int getNvsWifiCount() {
  int cnt = wifiPrefs.getInt("cnt", 0);
  if (cnt < 0) cnt = 0;
  if (cnt > MAX_NVS_WIFIS) cnt = MAX_NVS_WIFIS;
  return cnt;
}

static bool saveWifiToNvs(const String &ssid, const String &pass) {
  if (ssid.length() == 0) return false;
  int cnt = getNvsWifiCount();
  // Update existing entry if SSID already stored
  for (int i = 0; i < cnt; i++) {
    String kS = "s" + String(i);
    if (wifiPrefs.getString(kS.c_str(), "") == ssid) {
      String kP = "p" + String(i);
      wifiPrefs.putString(kP.c_str(), pass);
      Serial.printf("[WIFI-NVS] Updated saved Wi-Fi: %s\n", ssid.c_str());
      return true;
    }
  }
  int slot = (cnt < MAX_NVS_WIFIS) ? cnt : (MAX_NVS_WIFIS - 1);
  wifiPrefs.putString(("s" + String(slot)).c_str(), ssid);
  wifiPrefs.putString(("p" + String(slot)).c_str(), pass);
  if (cnt < MAX_NVS_WIFIS) wifiPrefs.putInt("cnt", cnt + 1);
  Serial.printf("[WIFI-NVS] Saved new Wi-Fi #%d: %s\n", slot + 1, ssid.c_str());
  return true;
}

static bool lookupSavedWifiPass(const String &ssid, String &outPass) {
  // 1. Check NVS custom Wi-Fi store first (added via phone setup portal)
  int cnt = getNvsWifiCount();
  for (int i = 0; i < cnt; i++) {
    if (wifiPrefs.getString(("s" + String(i)).c_str(), "") == ssid) {
      outPass = wifiPrefs.getString(("p" + String(i)).c_str(), "");
      return true;
    }
  }
  // 2. Check compiled keys/wifi_secrets.h networks
#if HAS_WIFI_SECRETS
  size_t savedCount = sizeof(SAVED_WIFIS) / sizeof(SAVED_WIFIS[0]);
  for (size_t j = 0; j < savedCount; j++) {
    if (ssid == SAVED_WIFIS[j].ssid) {
      outPass = SAVED_WIFIS[j].password;
      return true;
    }
  }
#endif
  return false;
}

static void drawWifiToast(const char *line1, const char *line2, uint16_t col) {
  tft.fillScreen(C_BG);
  drawStatusHeader();
  tft.fillRoundRect(14, 70, 212, 96, 18, C_CARD);
  drawCenteredText(line1, 120, 108, &FreeSansBold9pt7b, col);
  drawCenteredText(line2, 120, 138, &FreeSans9pt7b, C_TEXT_DIM);
  flushDisplay();
}

static void scanNearbyWifis() {
  stopHelpAp();
  drawWifiToast("WI-FI SCANNER", "Scanning 2.4 GHz...", C_CYAN);

  WiFi.mode(WIFI_STA);
  WiFi.disconnect(true);
  delay(80);
  int n = WiFi.scanNetworks(false, false);

  scannedWifiCount = 0;
  wifiListOffset = 0;

  for (int i = 0; i < n && scannedWifiCount < MAX_SCAN_WIFIS; i++) {
    String ssid = WiFi.SSID(i);
    if (ssid.length() == 0) continue;
    int rssi = WiFi.RSSI(i);
    // Deduplicate same SSID (keep strongest RSSI)
    bool dup = false;
    for (int k = 0; k < scannedWifiCount; k++) {
      if (scannedWifis[k].ssid == ssid) {
        if (rssi > scannedWifis[k].rssi) scannedWifis[k].rssi = rssi;
        dup = true;
        break;
      }
    }
    if (dup) continue;

    String dummyPass;
    scannedWifis[scannedWifiCount].ssid  = ssid;
    scannedWifis[scannedWifiCount].rssi  = rssi;
    scannedWifis[scannedWifiCount].open  = (WiFi.encryptionType(i) == WIFI_AUTH_OPEN);
    scannedWifis[scannedWifiCount].saved = lookupSavedWifiPass(ssid, dummyPass);
    scannedWifiCount++;
  }
  WiFi.scanDelete();
  WiFi.mode(WIFI_OFF);

  // Simple sort by RSSI descending
  for (int i = 0; i < scannedWifiCount - 1; i++) {
    for (int j = i + 1; j < scannedWifiCount; j++) {
      if (scannedWifis[j].rssi > scannedWifis[i].rssi) {
        ScannedWifi tmp = scannedWifis[i];
        scannedWifis[i] = scannedWifis[j];
        scannedWifis[j] = tmp;
      }
    }
  }
}

static bool connectAndTestWifi(const String &ssid, const String &pass) {
  char msg[32];
  snprintf(msg, sizeof(msg), "Joining %.18s", ssid.c_str());
  drawWifiToast("CONNECTING...", msg, C_CYAN);

  WiFi.mode(WIFI_STA);
  WiFi.disconnect(true);
  delay(80);
  if (pass.length() > 0) WiFi.begin(ssid.c_str(), pass.c_str());
  else WiFi.begin(ssid.c_str());

  unsigned long t = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - t < 8000) delay(120);
  bool ok = (WiFi.status() == WL_CONNECTED);

  if (ok) {
    // Bonus: auto-sync UTC via NTP while connected!
    configTime(0, 0, "pool.ntp.org", "time.google.com");
    unsigned long nt = millis();
    while (time(nullptr) < 1700000000 && millis() - nt < 3500) delay(120);
    String ip = WiFi.localIP().toString();
    logEvent(("[WIFI] Connected & verified: " + ssid).c_str());
    drawWifiToast("WI-FI SAVED & OK!", ip.c_str(), C_OK);
    delay(1100);
  } else {
    logEvent(("[WIFI] ERR Connect failed: " + ssid).c_str());
    drawWifiToast("CONNECT FAILED", "Check password / 2.4G", C_SOS);
    delay(1200);
  }

  WiFi.disconnect(true);
  WiFi.mode(WIFI_OFF);
  lastUiTouch = millis();
  return ok;
}

static String buildWifiSetupHtml() {
  String opts;
  for (int i = 0; i < scannedWifiCount; i++) {
    String s = scannedWifis[i].ssid;
    String esc = s;
    esc.replace("&", "&amp;");
    esc.replace("<", "&lt;");
    esc.replace("\"", "&quot;");
    String sel = (s == wifiPreselectSsid) ? " selected" : "";
    opts += "<option value=\"" + esc + "\"" + sel + ">" + esc +
            " (" + String(scannedWifis[i].rssi) + " dBm" +
            (scannedWifis[i].open ? ", Open" : (scannedWifis[i].saved ? ", Saved" : "")) +
            ")</option>";
  }
  String h = "<!doctype html><html><head><meta charset='utf-8'>"
             "<meta name='viewport' content='width=device-width,initial-scale=1'>"
             "<title>deadphone-sos Wi-Fi Setup</title><style>"
             "body{background:#000;color:#f8fafc;font-family:-apple-system,sans-serif;margin:0;padding:18px}"
             ".hdr{background:#2563eb;padding:14px;border-radius:16px;text-align:center;font-weight:800;font-size:19px}"
             ".card{background:#181b22;border-radius:18px;padding:16px;margin-top:14px}"
             "label{display:block;color:#94a3b8;font-size:13px;margin:10px 0 6px}"
             "select,input{width:100%;box-sizing:border-box;padding:12px;border-radius:12px;border:1px solid #334155;"
             "background:#0f1218;color:#fff;font-size:16px}"
             "button{width:100%;margin-top:16px;padding:14px;border:0;border-radius:14px;background:#22c55e;"
             "color:#000;font-weight:800;font-size:16px;cursor:pointer}"
             ".sub{color:#94a3b8;font-size:12px;text-align:center;margin-top:10px}"
             "</style></head><body>"
             "<div class='hdr'>DEADPHONE WI-FI SETUP</div>"
             "<div class='card'><form method='POST' action='/save'>"
             "<label>Select Nearby 2.4 GHz Network</label>"
             "<select name='ssid' id='ssid'>" + opts + "<option value='__custom__'>-- Type Hidden SSID --</option></select>"
             "<label>Or Type SSID Manually (optional)</label>"
             "<input name='custom_ssid' placeholder='Leave blank if chosen above'>"
             "<label>Wi-Fi Password (leave blank for Open)</label>"
             "<input name='pass' type='password' placeholder='Enter Wi-Fi password'>"
             "<button type='submit'>Save &amp; Connect</button>"
             "</form><div class='sub'>Saved permanently in ESP32 NVS for Spotify, 2FA Sync &amp; SOS.</div></div>"
             "<script>(function(){var t=Math.floor(Date.now()/1000);if(t>1700000000)fetch('/sync?t='+t).catch(function(){});})();</script>"
             "</body></html>";
  return h;
}

static void stopWifiSetupAp() {
  if (!wifiSetupApActive) return;
  helpWebServer.stop();
  dnsServer.stop();
  WiFi.softAPdisconnect(true);
  WiFi.mode(WIFI_OFF);
  wifiSetupApActive = false;
  Serial.println("[WIFI-SETUP] Setup AP OFF");
}

static void startWifiSetupAp(const String &preselect = "") {
  stopHelpAp();
  stopWifiSetupAp();
  wifiPreselectSsid = preselect;

  WiFi.mode(WIFI_AP);
  WiFi.softAP("DEADPHONE-WIFI-SETUP");
  WiFi.setTxPower(WIFI_POWER_19_5dBm);
  delay(100);
  dnsServer.setErrorReplyCode(DNSReplyCode::NoError);
  dnsServer.start(53, "*", WiFi.softAPIP());

  auto redirectSetup = []() {
    helpWebServer.sendHeader("Location", String("http://") + WiFi.softAPIP().toString() + "/", true);
    helpWebServer.sendHeader("Cache-Control", "no-cache, no-store, must-revalidate");
    helpWebServer.send(302, "text/plain", "");
  };

  helpWebServer.on("/", HTTP_GET, [redirectSetup]() {
    String ipStr = WiFi.softAPIP().toString();
    if (helpWebServer.hostHeader().length() > 0 && helpWebServer.hostHeader() != ipStr) {
      redirectSetup();
      return;
    }
    helpWebServer.sendHeader("Cache-Control", "no-cache, no-store, must-revalidate");
    helpWebServer.send(200, "text/html", buildWifiSetupHtml());
  });
  helpWebServer.on("/save", HTTP_POST, []() {
    String ssid = helpWebServer.arg("custom_ssid");
    ssid.trim();
    if (ssid.length() == 0) ssid = helpWebServer.arg("ssid");
    if (ssid == "__custom__") ssid = "";
    String pass = helpWebServer.arg("pass");
    if (ssid.length() > 0) {
      wifiPendingSsid = ssid;
      wifiPendingPass = pass;
      wifiSavePending = true;
      helpWebServer.send(200, "text/html",
                         "<html><body style='background:#000;color:#22c55e;font-family:sans-serif;text-align:center;padding:40px'>"
                         "<h2>Saved '" + ssid + "'!</h2><p style='color:#94a3b8'>Your ESP32 is now testing the connection. You can close this tab.</p></body></html>");
    } else {
      helpWebServer.send(400, "text/plain", "Missing SSID");
    }
  });
  helpWebServer.on("/sync", []() {
    long long ts = strtoll(helpWebServer.arg("t").c_str(), nullptr, 10);
    if (ts >= 1700000000LL) {
      struct timeval tv { static_cast<time_t>(ts), 0 };
      settimeofday(&tv, nullptr);
    }
    helpWebServer.send(200, "text/plain", "OK");
  });
  helpWebServer.on("/generate_204", redirectSetup);
  helpWebServer.on("/gen_204", redirectSetup);
  helpWebServer.on("/hotspot-detect.html", redirectSetup);
  helpWebServer.on("/connecttest.txt", redirectSetup);
  helpWebServer.on("/ncsi.txt", redirectSetup);
  helpWebServer.on("/redirect", redirectSetup);
  helpWebServer.on("/fwlink", redirectSetup);
  helpWebServer.onNotFound(redirectSetup);

  helpWebServer.begin();
  wifiSetupApActive = true;
  Serial.println("[WIFI-SETUP] AP ON: DEADPHONE-WIFI-SETUP (192.168.4.1)");
}

static void drawWifiPage() {
  tft.fillScreen(C_BG);
  drawStatusHeader();

  if (wifiSetupApActive) {
    tft.fillRoundRect(10, 36, 220, 148, 18, C_CARD);
    drawCenteredText("ADD WI-FI VIA PHONE", 120, 62, &FreeSansBold9pt7b, C_GOOGLE);
    drawCenteredText("Join Wi-Fi on phone:", 120, 88, &FreeSans9pt7b, C_TEXT_DIM);
    drawCenteredText("DEADPHONE-WIFI-SETUP", 120, 114, &FreeSansBold9pt7b, C_OK);
    drawCenteredText("Open 192.168.4.1", 120, 142, &FreeSans9pt7b, C_CYAN);
    if (wifiPreselectSsid.length() > 0) {
      String ps = "For: " + wmTrunc(wifiPreselectSsid, 16);
      drawCenteredText(ps.c_str(), 120, 168, &FreeSans9pt7b, C_IDLE);
    }
    tft.fillRoundRect(20, 194, 200, 38, 19, C_SOS_DIM);
    tft.drawRoundRect(20, 194, 200, 38, 19, C_SOS);
    drawCenteredText("CANCEL SETUP", 120, 219, &FreeSansBold9pt7b, C_WHITE);
    flushDisplay();
    return;
  }

  // Header: NEARBY WI-FI + Rescan badge
  tft.setFont(&FreeSansBold9pt7b);
  tft.setTextColor(C_GOOGLE);
  tft.setCursor(12, 49);
  tft.print("NEARBY WI-FI");
  tft.setFont(nullptr);
  tft.fillRoundRect(160, 32, 70, 22, 11, C_CARD);
  drawCenteredText("SCAN", 195, 48, &FreeSansBold9pt7b, C_CYAN);

  if (scannedWifiCount == 0) {
    drawCenteredText("No 2.4GHz Wi-Fi found", 120, 120, &FreeSansBold9pt7b, C_IDLE);
  } else {
    for (int row = 0; row < 3; row++) {
      int idx = wifiListOffset + row;
      if (idx >= scannedWifiCount) break;
      int y = 60 + row * 44;
      const ScannedWifi &w = scannedWifis[idx];
      uint16_t badgeCol = w.open ? C_OK : (w.saved ? C_GOOGLE : C_IDLE);
      const char *badgeTxt = w.open ? "OPEN" : (w.saved ? "SAVED" : "LOCK");

      tft.fillRoundRect(10, y, 220, 38, 14, C_CARD);
      tft.setFont(&FreeSansBold9pt7b);
      tft.setTextColor(C_WHITE);
      tft.setCursor(18, y + 20);
      tft.print(wmTrunc(w.ssid, 13));
      tft.setFont(nullptr);
      tft.setTextSize(1);
      tft.setTextColor(C_TEXT_DIM);
      tft.setCursor(18, y + 27);
      tft.printf("%d dBm", w.rssi);

      tft.fillRoundRect(168, y + 8, 54, 22, 10, C_CARD_DARK);
      tft.setTextColor(badgeCol);
      tft.setCursor(176, y + 15);
      tft.print(badgeTxt);
    }
  }

  // Bottom 3 One UI Pill Buttons: [ NEXT ] [ +PHONE ] [ BACK ]
  tft.fillRoundRect(10, 198, 66, 34, 17, C_CARD);
  drawCenteredText("MORE", 43, 221, &FreeSansBold9pt7b, C_CYAN);

  tft.fillRoundRect(82, 198, 76, 34, 17, C_GOOGLE);
  drawCenteredText("+PHONE", 120, 221, &FreeSansBold9pt7b, C_WHITE);

  tft.fillRoundRect(164, 198, 66, 34, 17, C_CARD);
  drawCenteredText("BACK", 197, 221, &FreeSansBold9pt7b, C_WHITE);
  flushDisplay();
}

static bool handleWifiTouch(int16_t tx, int16_t ty) {
  // Returns true if user pressed BACK to return to Settings
  if (wifiSetupApActive) {
    if (ty >= 190) {
      stopWifiSetupAp();
      drawWifiPage();
    }
    return false;
  }

  if (ty >= 30 && ty <= 56 && tx >= 152) {
    scanNearbyWifis();
    drawWifiPage();
  } else if (ty >= 60 && ty <= 192) {
    int row = (ty - 60) / 44;
    int idx = wifiListOffset + row;
    if (row >= 0 && row < 3 && idx < scannedWifiCount) {
      const ScannedWifi &w = scannedWifis[idx];
      String pass;
      if (w.open) {
        connectAndTestWifi(w.ssid, "");
        drawWifiPage();
      } else if (lookupSavedWifiPass(w.ssid, pass)) {
        connectAndTestWifi(w.ssid, pass);
        drawWifiPage();
      } else {
        // Locked unknown Wi-Fi -> launch Phone Setup Portal pre-selected to this SSID!
        startWifiSetupAp(w.ssid);
        drawWifiPage();
      }
    }
  } else if (ty >= 194) {
    if (tx < 80) {
      wifiListOffset += 3;
      if (wifiListOffset >= scannedWifiCount) wifiListOffset = 0;
      drawWifiPage();
    } else if (tx < 160) {
      startWifiSetupAp("");
      drawWifiPage();
    } else {
      stopWifiSetupAp();
      return true;
    }
  }
  return false;
}
