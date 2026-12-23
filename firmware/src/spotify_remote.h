#pragma once
// Pocket Wi-Fi Spotify Remote for Waveshare ESP32-S3-Touch-LCD-1.54
// Included by main.cpp after UI/Wi-Fi/Logger globals & flushDisplay().

#include <ArduinoJson.h>
#include <HTTPClient.h>

#if __has_include("spotify_secrets.h")
  #include "spotify_secrets.h"
  #define HAS_SPOTIFY_SECRETS 1
#else
  #define HAS_SPOTIFY_SECRETS 0
#endif

enum SpotifyView : uint8_t {
  SP_NOW_PLAYING = 0,
  SP_DEVICES     = 1,
  SP_LIBRARY     = 2,
  SP_TRACKS      = 3
};

struct SpDevice {
  String id;
  String name;
  String type;
  bool   active = false;
  int    volume = 50;
};

struct SpPlaylist {
  String id;
  String uri;
  String name;
};

struct SpTrack {
  String uri;
  String name;
  String artist;
};

static constexpr uint16_t C_SPOTIFY     = 0x1DC9;  // Spotify Green (#1DB954)
static constexpr uint16_t C_SPOTIFY_DIM = 0x0963;  // Deep Spotify green tint

static SpotifyView spView         = SP_NOW_PLAYING;
static bool   spWifiReady         = false;
static String spAccessToken       = "";
static unsigned long spTokenExpMs = 0;
static unsigned long spLastPollMs = 0;

// Now Playing state
static String spTrackTitle        = "Nothing Playing";
static String spTrackArtist       = "Tap LIB or DEV to start";
static String spActiveDevId       = "";
static String spActiveDevName     = "No Device";
static bool   spIsPlaying         = false;
static int    spVolumePct         = 50;
static long   spProgressMs        = 0;
static long   spDurationMs        = 0;

// Lists
static SpDevice   spDevices[6];
static int        spDeviceCount   = 0;
static SpPlaylist spPlaylists[16];
static int        spPlaylistCount = 0;
static int        spLibOffset     = 0;   // 0 = Liked Songs + first 2 playlists
static SpTrack    spTracks[16];
static int        spTrackCount    = 0;
static int        spTrackOffset   = 0;
static String     spCurListName   = "";
static String     spCurListUri    = "";  // empty for Liked Songs

static String spTrunc(const String &s, size_t maxLen) {
  if (s.length() <= maxLen) return s;
  return s.substring(0, maxLen - 2) + "..";
}

static String spFmtTime(long ms) {
  if (ms < 0) ms = 0;
  long s = ms / 1000;
  char buf[12];
  snprintf(buf, sizeof(buf), "%ld:%02ld", s / 60, s % 60);
  return String(buf);
}

static String spBase64(const String &s) {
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
}

static void drawSpotifyLoading(const char *msg) {
  tft.fillScreen(C_BG);
  drawStatusHeader();
  tft.fillCircle(120, 96, 26, C_SPOTIFY_DIM);
  tft.drawCircle(120, 96, 26, C_SPOTIFY);
  tft.fillCircle(120, 96, 16, C_SPOTIFY);
  // Mini play triangle inside emblem
  tft.fillTriangle(116, 88, 116, 104, 129, 96, C_BG);
  drawCenteredText("SPOTIFY REMOTE", 120, 146, &FreeSansBold9pt7b, C_SPOTIFY);
  drawCenteredText(msg, 120, 172, &FreeSans9pt7b, C_TEXT_DIM);
  flushDisplay();
}

static bool spConnectWifi() {
  if (WiFi.status() == WL_CONNECTED) {
    spWifiReady = true;
    return true;
  }
#if HAS_WIFI_SECRETS
  stopHelpAp();
  drawSpotifyLoading("Scanning Wi-Fi...");
  WiFi.mode(WIFI_STA);
  WiFi.disconnect(true);
  delay(80);

  int n = WiFi.scanNetworks(false, false);
  int bestIdx = -1;
  int bestRssi = -999;
  size_t savedCount = sizeof(SAVED_WIFIS) / sizeof(SAVED_WIFIS[0]);
  for (int i = 0; i < n; i++) {
    String scanned = WiFi.SSID(i);
    for (size_t j = 0; j < savedCount; j++) {
      if (scanned == SAVED_WIFIS[j].ssid && WiFi.RSSI(i) > bestRssi) {
        bestRssi = WiFi.RSSI(i);
        bestIdx = static_cast<int>(j);
      }
    }
  }
  WiFi.scanDelete();

  if (bestIdx >= 0) {
    char msg[40];
    snprintf(msg, sizeof(msg), "Joining %.22s", SAVED_WIFIS[bestIdx].ssid);
    drawSpotifyLoading(msg);
    WiFi.begin(SAVED_WIFIS[bestIdx].ssid, SAVED_WIFIS[bestIdx].password);
    unsigned long t = millis();
    while (WiFi.status() != WL_CONNECTED && millis() - t < 8000) delay(120);
    if (WiFi.status() == WL_CONNECTED) {
      spWifiReady = true;
      Serial.printf("[SPOTIFY] Wi-Fi connected: %s (%s)\n",
                    SAVED_WIFIS[bestIdx].ssid, WiFi.localIP().toString().c_str());
      if (time(nullptr) < 1700000000) {
        configTime(0, 0, "pool.ntp.org", "time.google.com");
      }
      return true;
    }
  }
#endif
  spWifiReady = false;
  return false;
}

static bool spRefreshAccessToken(bool force = false) {
#if HAS_SPOTIFY_SECRETS
  if (!force && spAccessToken.length() > 0 && millis() < spTokenExpMs) return true;
  if (!spConnectWifi()) return false;

  drawSpotifyLoading("Authorizing...");
  WiFiClientSecure client;
  client.setInsecure();
  HTTPClient http;
  if (!http.begin(client, "https://accounts.spotify.com/api/token")) return false;

  String auth = "Basic " + spBase64(String(SPOTIFY_CLIENT_ID) + ":" + String(SPOTIFY_CLIENT_SECRET));
  http.addHeader("Authorization", auth);
  http.addHeader("Content-Type", "application/x-www-form-urlencoded");
  String body = "grant_type=refresh_token&refresh_token=" + String(SPOTIFY_REFRESH_TOKEN);

  int code = http.POST(body);
  String payload = http.getString();
  http.end();

  if (code != 200) {
    Serial.printf("[SPOTIFY] Token refresh HTTP %d: %s\n", code, payload.c_str());
    return false;
  }

  JsonDocument filter;
  filter["access_token"] = true;
  filter["expires_in"] = true;
  JsonDocument doc;
  if (deserializeJson(doc, payload, DeserializationOption::Filter(filter)) != DeserializationError::Ok) {
    return false;
  }
  spAccessToken = doc["access_token"].as<String>();
  int expSec = doc["expires_in"] | 3600;
  spTokenExpMs = millis() + static_cast<unsigned long>(expSec > 180 ? expSec - 180 : 300) * 1000UL;
  Serial.println("[SPOTIFY] Access token refreshed!");
  return spAccessToken.length() > 0;
#else
  (void)force;
  return false;
#endif
}

static int spApiRequest(const char *method, const String &path, const String &body, String &outPayload, bool retry401 = true) {
  if (!spRefreshAccessToken(false)) return -1;
  WiFiClientSecure client;
  client.setInsecure();
  HTTPClient http;
  http.setTimeout(7000);
  if (!http.begin(client, "https://api.spotify.com/v1" + path)) return -2;

  http.addHeader("Authorization", "Bearer " + spAccessToken);
  bool isWrite = (strcmp(method, "PUT") == 0 || strcmp(method, "POST") == 0);
  if (body.length() > 0) {
    http.addHeader("Content-Type", "application/json");
  } else if (isWrite) {
    // Spotify returns HTTP 411 Length Required if PUT/POST omits Content-Length: 0
    http.addHeader("Content-Length", "0");
  }

  int code = -1;
  if (strcmp(method, "GET") == 0)       code = http.GET();
  else if (strcmp(method, "POST") == 0) code = http.POST(body);
  else if (strcmp(method, "PUT") == 0)  code = http.PUT(body);

  if (code > 0) outPayload = http.getString();
  http.end();

  if (code == 401 && retry401) {
    spAccessToken = "";
    if (spRefreshAccessToken(true)) {
      return spApiRequest(method, path, body, outPayload, false);
    }
  }
  if (isWrite) {
    Serial.printf("[SPOTIFY] %s %s -> HTTP %d\n", method, path.c_str(), code);
  }
  return code;
}

static String spWithDevice(const String &basePath) {
  if (spActiveDevId.length() == 0) return basePath;
  return basePath + (basePath.indexOf('?') >= 0 ? "&device_id=" : "?device_id=") + spActiveDevId;
}

static void spFetchDevices(bool showLoader = true) {
  if (showLoader) drawSpotifyLoading("Loading devices...");
  String resp;
  int code = spApiRequest("GET", "/me/player/devices", "", resp);
  spDeviceCount = 0;
  if (code != 200) return;

  JsonDocument filter;
  filter["devices"][0]["id"] = true;
  filter["devices"][0]["name"] = true;
  filter["devices"][0]["type"] = true;
  filter["devices"][0]["is_active"] = true;
  filter["devices"][0]["volume_percent"] = true;

  JsonDocument doc;
  if (deserializeJson(doc, resp, DeserializationOption::Filter(filter)) != DeserializationError::Ok) return;

  JsonArray arr = doc["devices"].as<JsonArray>();
  for (JsonObject d : arr) {
    if (spDeviceCount >= 6) break;
    spDevices[spDeviceCount].id     = d["id"] | "";
    spDevices[spDeviceCount].name   = d["name"] | "Device";
    spDevices[spDeviceCount].type   = d["type"] | "";
    spDevices[spDeviceCount].active = d["is_active"] | false;
    spDevices[spDeviceCount].volume = d["volume_percent"] | 50;
    if (spDevices[spDeviceCount].active) {
      spActiveDevId   = spDevices[spDeviceCount].id;
      spActiveDevName = spDevices[spDeviceCount].name;
      spVolumePct     = spDevices[spDeviceCount].volume;
    }
    spDeviceCount++;
  }
  if (spActiveDevId.length() == 0 && spDeviceCount > 0) {
    spActiveDevId   = spDevices[0].id;
    spActiveDevName = spDevices[0].name;
    spVolumePct     = spDevices[0].volume;
  }
}

static void spFetchNowPlaying() {
  String resp;
  int code = spApiRequest("GET", "/me/player", "", resp);
  if (code == 204) {
    spIsPlaying = false;
    spTrackTitle = "Nothing Playing";
    spTrackArtist = "Tap LIB or DEV to start";
    spProgressMs = 0;
    spDurationMs = 0;
    if (spActiveDevId.length() == 0) spFetchDevices(false);
    return;
  }
  if (code != 200) return;

  JsonDocument filter;
  filter["is_playing"] = true;
  filter["progress_ms"] = true;
  filter["device"]["id"] = true;
  filter["device"]["name"] = true;
  filter["device"]["volume_percent"] = true;
  filter["item"]["name"] = true;
  filter["item"]["duration_ms"] = true;
  filter["item"]["artists"][0]["name"] = true;

  JsonDocument doc;
  if (deserializeJson(doc, resp, DeserializationOption::Filter(filter)) != DeserializationError::Ok) return;

  spIsPlaying     = doc["is_playing"] | false;
  spProgressMs    = doc["progress_ms"] | 0;
  spDurationMs    = doc["item"]["duration_ms"] | 0;
  spTrackTitle    = doc["item"]["name"] | "Unknown Track";
  spTrackArtist   = doc["item"]["artists"][0]["name"] | "Unknown Artist";
  if (!doc["device"]["id"].isNull()) {
    spActiveDevId   = doc["device"]["id"].as<String>();
    spActiveDevName = doc["device"]["name"] | "Device";
    spVolumePct     = doc["device"]["volume_percent"] | spVolumePct;
  }
}

static void spFetchPlaylists() {
  drawSpotifyLoading("Loading library...");
  String resp;
  int code = spApiRequest("GET", "/me/playlists?limit=15", "", resp);
  spPlaylistCount = 0;
  spLibOffset = 0;
  if (code != 200) return;

  JsonDocument filter;
  filter["items"][0]["id"] = true;
  filter["items"][0]["uri"] = true;
  filter["items"][0]["name"] = true;

  JsonDocument doc;
  if (deserializeJson(doc, resp, DeserializationOption::Filter(filter)) != DeserializationError::Ok) return;

  JsonArray arr = doc["items"].as<JsonArray>();
  for (JsonObject p : arr) {
    if (spPlaylistCount >= 16) break;
    if (p["id"].isNull()) continue;
    spPlaylists[spPlaylistCount].id   = p["id"].as<String>();
    spPlaylists[spPlaylistCount].uri  = p["uri"] | "";
    spPlaylists[spPlaylistCount].name = p["name"] | "Playlist";
    spPlaylistCount++;
  }
}

static void spFetchTracks(bool likedSongs, const String &playlistId, const String &title, const String &uri) {
  drawSpotifyLoading(likedSongs ? "Loading Liked..." : "Loading tracks...");
  spCurListName = title;
  spCurListUri  = likedSongs ? "" : uri;
  spTrackCount  = 0;
  spTrackOffset = 0;

  String path = likedSongs
                    ? "/me/tracks?limit=15"
                    : ("/playlists/" + playlistId + "/tracks?limit=15&fields=items(track(uri,name,artists(name)))");
  String resp;
  int code = spApiRequest("GET", path, "", resp);
  if (code != 200) return;

  JsonDocument filter;
  filter["items"][0]["track"]["uri"] = true;
  filter["items"][0]["track"]["name"] = true;
  filter["items"][0]["track"]["artists"][0]["name"] = true;

  JsonDocument doc;
  if (deserializeJson(doc, resp, DeserializationOption::Filter(filter)) != DeserializationError::Ok) return;

  JsonArray arr = doc["items"].as<JsonArray>();
  for (JsonObject it : arr) {
    if (spTrackCount >= 16) break;
    JsonObject tr = it["track"];
    if (tr.isNull() || tr["uri"].isNull()) continue;
    spTracks[spTrackCount].uri    = tr["uri"].as<String>();
    spTracks[spTrackCount].name   = tr["name"] | "Track";
    spTracks[spTrackCount].artist = tr["artists"][0]["name"] | "";
    spTrackCount++;
  }
}

static void spPlayUri(const String &bodyJson) {
  if (spActiveDevId.length() == 0) spFetchDevices(false);
  String resp;
  spApiRequest("PUT", spWithDevice("/me/player/play"), bodyJson, resp);
  delay(220);
  spFetchNowPlaying();
}

static void drawSpotifyPage() {
  tft.fillScreen(C_BG);
  drawStatusHeader();

  if (spView == SP_NOW_PLAYING && !spWifiReady) {
    // Instant zero-lag Spotify Tile Splash (Wi-Fi stays off until tapped!)
    tft.fillCircle(120, 78, 28, C_SPOTIFY_DIM);
    tft.drawCircle(120, 78, 28, C_SPOTIFY);
    tft.fillCircle(120, 78, 17, C_SPOTIFY);
    tft.fillTriangle(116, 69, 116, 87, 130, 78, C_BG);
    drawCenteredText("SPOTIFY REMOTE", 120, 126, &FreeSansBold9pt7b, C_WHITE);
    drawCenteredText("Controls phone & laptop", 120, 144, &FreeSans9pt7b, C_TEXT_DIM);

    tft.fillRoundRect(20, 158, 200, 56, 12, C_SPOTIFY);
    drawCenteredText("CONNECT SPOTIFY", 120, 192, &FreeSansBold9pt7b, C_BG);
    drawTileDots(1, C_SPOTIFY);
    flushDisplay();
    return;
  }

  if (spView == SP_NOW_PLAYING) {
    // Active device pill (y = 33..53)
    tft.fillRoundRect(10, 33, 220, 20, 6, C_CARD);
    tft.drawRoundRect(10, 33, 220, 20, 6, spIsPlaying ? C_SPOTIFY_DIM : C_BORDER);
    tft.fillCircle(21, 43, 4, spIsPlaying ? C_SPOTIFY : C_IDLE);
    tft.setFont(&FreeSansBold9pt7b);
    tft.setTextColor(spIsPlaying ? C_SPOTIFY : C_TEXT_DIM);
    tft.setCursor(31, 48);
    tft.print(spTrunc(spActiveDevName, 18));
    tft.setFont(nullptr);

    // Track Hero Card (y = 57..119)
    tft.fillRoundRect(10, 57, 220, 62, 10, C_CARD);
    tft.drawRoundRect(10, 57, 220, 62, 10, spIsPlaying ? C_SPOTIFY : C_BORDER);
    drawCenteredText(spTrunc(spTrackTitle, 19).c_str(), 120, 77, &FreeSansBold9pt7b, C_WHITE);
    drawCenteredText(spTrunc(spTrackArtist, 22).c_str(), 120, 94, &FreeSans9pt7b, C_CYAN);

    // Progress bar + timestamps (y = 101..115)
    tft.fillRoundRect(20, 101, 200, 5, 2, C_CARD_DARK);
    if (spDurationMs > 0) {
      int pw = static_cast<int>((spProgressMs * 200LL) / spDurationMs);
      if (pw < 4) pw = 4;
      if (pw > 200) pw = 200;
      tft.fillRoundRect(20, 101, pw, 5, 2, C_SPOTIFY);
      tft.fillCircle(20 + pw, 103, 3, C_WHITE);
    }
    tft.setFont(nullptr);
    tft.setTextSize(1);
    tft.setTextColor(C_TEXT_DIM);
    tft.setCursor(20, 109);
    tft.print(spFmtTime(spProgressMs));
    String durStr = spFmtTime(spDurationMs);
    tft.setCursor(220 - static_cast<int>(durStr.length()) * 6, 109);
    tft.print(durStr);

    // BIG Vector Transport Controls: [ |< ] [ PLAY/PAUSE ] [ >| ] (y = 123..165, 42px tall!)
    tft.fillRoundRect(10, 123, 66, 42, 10, C_CARD);
    tft.drawRoundRect(10, 123, 66, 42, 10, C_BORDER);
    tft.fillRect(34, 136, 3, 16, C_WHITE);
    tft.fillTriangle(51, 136, 51, 152, 38, 144, C_WHITE);

    tft.fillRoundRect(80, 123, 80, 42, 10, spIsPlaying ? C_SPOTIFY : C_SPOTIFY_DIM);
    tft.drawRoundRect(80, 123, 80, 42, 10, C_SPOTIFY);
    if (spIsPlaying) {
      tft.fillRoundRect(111, 135, 6, 18, 2, C_BG);
      tft.fillRoundRect(123, 135, 6, 18, 2, C_BG);
    } else {
      tft.fillTriangle(113, 134, 113, 154, 131, 144, C_SPOTIFY);
    }

    tft.fillRoundRect(164, 123, 66, 42, 10, C_CARD);
    tft.drawRoundRect(164, 123, 66, 42, 10, C_BORDER);
    tft.fillTriangle(189, 136, 189, 152, 202, 144, C_WHITE);
    tft.fillRect(203, 136, 3, 16, C_WHITE);

    // Volume bar: [ - ]  [====   ]  [ + ] (y = 169..191)
    tft.fillRoundRect(10, 169, 48, 22, 6, C_CARD_DARK);
    tft.drawRoundRect(10, 169, 48, 22, 6, C_BORDER);
    drawCenteredText("-", 34, 185, &FreeSansBold12pt7b, C_WHITE);

    tft.fillRoundRect(64, 176, 112, 8, 4, C_CARD_DARK);
    int vw = map(spVolumePct, 0, 100, 4, 112);
    tft.fillRoundRect(64, 176, vw, 8, 4, C_CYAN);

    tft.fillRoundRect(182, 169, 48, 22, 6, C_CARD_DARK);
    tft.drawRoundRect(182, 169, 48, 22, 6, C_BORDER);
    drawCenteredText("+", 206, 185, &FreeSansBold12pt7b, C_WHITE);

    // 2 BIG Bottom Buttons: [ LIBRARY ] [ DEVICES ] (y = 195..225)
    tft.fillRoundRect(10, 195, 106, 30, 8, C_CARD);
    tft.drawRoundRect(10, 195, 106, 30, 8, C_SPOTIFY);
    drawCenteredText("LIBRARY", 63, 215, &FreeSansBold9pt7b, C_SPOTIFY);

    tft.fillRoundRect(124, 195, 106, 30, 8, C_CARD);
    tft.drawRoundRect(124, 195, 106, 30, 8, C_CYAN);
    drawCenteredText("DEVICES", 177, 215, &FreeSansBold9pt7b, C_CYAN);
    drawTileDots(1, C_SPOTIFY);
  } else if (spView == SP_DEVICES) {
    drawCenteredText("SPOTIFY DEVICES", 120, 50, &FreeSansBold9pt7b, C_CYAN);
    if (spDeviceCount == 0) {
      drawCenteredText("No active devices", 120, 112, &FreeSansBold9pt7b, C_IDLE);
      drawCenteredText("Open Spotify on phone", 120, 136, &FreeSans9pt7b, C_TEXT_DIM);
    } else {
      int shown = spDeviceCount < 4 ? spDeviceCount : 4;
      for (int i = 0; i < shown; i++) {
        int y = 58 + i * 34;
        bool act = spDevices[i].active || (spDevices[i].id == spActiveDevId);
        tft.fillRoundRect(10, y, 220, 30, 8, act ? C_SPOTIFY_DIM : C_CARD);
        tft.drawRoundRect(10, y, 220, 30, 8, act ? C_SPOTIFY : C_BORDER);
        tft.setFont(&FreeSansBold9pt7b);
        tft.setTextColor(act ? C_SPOTIFY : C_WHITE);
        tft.setCursor(18, y + 20);
        tft.print(spTrunc(spDevices[i].name, 19));
        tft.setFont(nullptr);
      }
    }
    tft.fillRoundRect(10, 200, 105, 34, 8, C_CARD);
    tft.drawRoundRect(10, 200, 105, 34, 8, C_CYAN);
    drawCenteredText("REFRESH", 62, 223, &FreeSansBold9pt7b, C_CYAN);

    tft.fillRoundRect(125, 200, 105, 34, 8, C_CARD);
    tft.drawRoundRect(125, 200, 105, 34, 8, C_WHITE);
    drawCenteredText("BACK", 177, 223, &FreeSansBold9pt7b, C_WHITE);
  } else if (spView == SP_LIBRARY) {
    drawCenteredText("LIBRARY & PLAYLISTS", 120, 50, &FreeSansBold9pt7b, C_SPOTIFY);
    int totalItems = spPlaylistCount + 1;
    for (int row = 0; row < 3; row++) {
      int idx = spLibOffset + row;
      if (idx >= totalItems) break;
      int y = 58 + row * 44;
      bool isLiked = (idx == 0);
      tft.fillRoundRect(10, y, 220, 38, 8, isLiked ? C_SPOTIFY_DIM : C_CARD);
      tft.drawRoundRect(10, y, 220, 38, 8, isLiked ? C_SPOTIFY : C_BORDER);
      tft.setFont(&FreeSansBold9pt7b);
      tft.setTextColor(isLiked ? C_SPOTIFY : C_WHITE);
      tft.setCursor(18, y + 24);
      tft.print(isLiked ? "* LIKED SONGS" : spTrunc(spPlaylists[idx - 1].name, 19));
      tft.setFont(nullptr);
    }
    tft.fillRoundRect(10, 200, 68, 34, 8, C_CARD);
    tft.drawRoundRect(10, 200, 68, 34, 8, C_CYAN);
    drawCenteredText("UP", 44, 223, &FreeSansBold9pt7b, C_CYAN);

    tft.fillRoundRect(86, 200, 68, 34, 8, C_CARD);
    tft.drawRoundRect(86, 200, 68, 34, 8, C_CYAN);
    drawCenteredText("DN", 120, 223, &FreeSansBold9pt7b, C_CYAN);

    tft.fillRoundRect(162, 200, 68, 34, 8, C_CARD);
    tft.drawRoundRect(162, 200, 68, 34, 8, C_WHITE);
    drawCenteredText("BACK", 196, 223, &FreeSansBold9pt7b, C_WHITE);
  } else if (spView == SP_TRACKS) {
    tft.setFont(&FreeSansBold9pt7b);
    tft.setTextColor(C_SPOTIFY);
    tft.setCursor(12, 50);
    tft.print(spTrunc(spCurListName, spCurListUri.length() > 0 ? 12 : 20));
    tft.setFont(nullptr);
    if (spCurListUri.length() > 0) {
      tft.fillRoundRect(156, 34, 74, 22, 6, C_SPOTIFY);
      drawCenteredText("PLAY ALL", 193, 49, nullptr, C_BG);
    }

    for (int row = 0; row < 3; row++) {
      int idx = spTrackOffset + row;
      if (idx >= spTrackCount) break;
      int y = 60 + row * 44;
      tft.fillRoundRect(10, y, 220, 38, 8, C_CARD);
      tft.drawRoundRect(10, y, 220, 38, 8, C_BORDER);
      tft.setFont(&FreeSansBold9pt7b);
      tft.setTextColor(C_WHITE);
      tft.setCursor(16, y + 18);
      tft.print(spTrunc(spTracks[idx].name, 19));
      tft.setFont(nullptr);
      tft.setTextSize(1);
      tft.setTextColor(C_TEXT_DIM);
      tft.setCursor(16, y + 26);
      tft.print(spTrunc(spTracks[idx].artist, 28));
    }

    tft.fillRoundRect(10, 200, 68, 34, 8, C_CARD);
    tft.drawRoundRect(10, 200, 68, 34, 8, C_CYAN);
    drawCenteredText("UP", 44, 223, &FreeSansBold9pt7b, C_CYAN);

    tft.fillRoundRect(86, 200, 68, 34, 8, C_CARD);
    tft.drawRoundRect(86, 200, 68, 34, 8, C_CYAN);
    drawCenteredText("DN", 120, 223, &FreeSansBold9pt7b, C_CYAN);

    tft.fillRoundRect(162, 200, 68, 34, 8, C_CARD);
    tft.drawRoundRect(162, 200, 68, 34, 8, C_WHITE);
    drawCenteredText("BACK", 196, 223, &FreeSansBold9pt7b, C_WHITE);
  }
  flushDisplay();
}

static void openSpotifyRemote() {
  spView = SP_NOW_PLAYING;
  if (spConnectWifi() && spRefreshAccessToken(false)) {
    spFetchNowPlaying();
    spLastPollMs = millis();
  } else {
    spTrackTitle = "Wi-Fi / Auth Error";
    spTrackArtist = "Check saved Wi-Fi";
  }
  drawSpotifyPage();
}

static void closeSpotifyRemote() {
  if (spWifiReady) {
    WiFi.disconnect(true);
    WiFi.mode(WIFI_OFF);
    spWifiReady = false;
    Serial.println("[SPOTIFY] Closed -> Wi-Fi OFF to save battery");
  }
}

static bool handleSpotifyTouch(int16_t tx, int16_t ty) {
  if (spView == SP_NOW_PLAYING && !spWifiReady) {
    if (ty >= 148 && ty <= 220) {
      openSpotifyRemote();
    }
    return false;
  }
  if (spView == SP_NOW_PLAYING) {
    if (ty >= 120 && ty <= 166) {
      String resp;
      if (spActiveDevId.length() == 0) spFetchDevices(false);
      if (tx < 78) {
        spApiRequest("POST", spWithDevice("/me/player/previous"), "", resp);
      } else if (tx < 162) {
        bool wantPlay = !spIsPlaying;
        spIsPlaying = wantPlay;
        drawSpotifyPage();
        if (wantPlay) {
          spApiRequest("PUT", spWithDevice("/me/player/play"), "{}", resp);
        } else {
          spApiRequest("PUT", spWithDevice("/me/player/pause"), "", resp);
        }
      } else {
        spApiRequest("POST", spWithDevice("/me/player/next"), "", resp);
      }
      delay(220);
      spFetchNowPlaying();
      spLastPollMs = millis();
      drawSpotifyPage();
    } else if (ty >= 167 && ty <= 193) {
      if (tx < 70) spVolumePct = (spVolumePct >= 10) ? (spVolumePct - 10) : 0;
      else if (tx > 170) spVolumePct = (spVolumePct <= 90) ? (spVolumePct + 10) : 100;
      else return false;
      drawSpotifyPage();
      String resp;
      spApiRequest("PUT", spWithDevice("/me/player/volume?volume_percent=" + String(spVolumePct)), "", resp);
    } else if (ty >= 194) {
      if (tx < 120) {
        spView = SP_LIBRARY;
        if (spPlaylistCount == 0) spFetchPlaylists();
        drawSpotifyPage();
      } else {
        spView = SP_DEVICES;
        spFetchDevices(true);
        drawSpotifyPage();
      }
    }
  } else if (spView == SP_DEVICES) {
    if (ty >= 58 && ty <= 194) {
      int row = (ty - 58) / 34;
      if (row >= 0 && row < spDeviceCount) {
        spActiveDevId   = spDevices[row].id;
        spActiveDevName = spDevices[row].name;
        spVolumePct     = spDevices[row].volume;
        String resp;
        spApiRequest("PUT", "/me/player",
                     "{\"device_ids\":[\"" + spActiveDevId + "\"],\"play\":true}", resp);
        spView = SP_NOW_PLAYING;
        delay(280);
        spFetchNowPlaying();
        spLastPollMs = millis();
        drawSpotifyPage();
      }
    } else if (ty >= 198) {
      if (tx < 120) {
        spFetchDevices(true);
        drawSpotifyPage();
      } else {
        spView = SP_NOW_PLAYING;
        drawSpotifyPage();
      }
    }
  } else if (spView == SP_LIBRARY) {
    int totalItems = spPlaylistCount + 1;
    if (ty >= 58 && ty <= 190) {
      int row = (ty - 58) / 44;
      int idx = spLibOffset + row;
      if (row >= 0 && row < 3 && idx < totalItems) {
        spView = SP_TRACKS;
        if (idx == 0) {
          spFetchTracks(true, "", "Liked Songs", "");
        } else {
          spFetchTracks(false, spPlaylists[idx - 1].id,
                        spPlaylists[idx - 1].name, spPlaylists[idx - 1].uri);
        }
        drawSpotifyPage();
      }
    } else if (ty >= 198) {
      if (tx < 82) {
        if (spLibOffset >= 3) spLibOffset -= 3;
        drawSpotifyPage();
      } else if (tx < 158) {
        if (spLibOffset + 3 < totalItems) spLibOffset += 3;
        drawSpotifyPage();
      } else {
        spView = SP_NOW_PLAYING;
        drawSpotifyPage();
      }
    }
  } else if (spView == SP_TRACKS) {
    if (ty >= 32 && ty <= 58 && tx >= 150 && spCurListUri.length() > 0) {
      spPlayUri("{\"context_uri\":\"" + spCurListUri + "\"}");
      spView = SP_NOW_PLAYING;
      spLastPollMs = millis();
      drawSpotifyPage();
    } else if (ty >= 60 && ty <= 192) {
      int row = (ty - 60) / 44;
      int idx = spTrackOffset + row;
      if (row >= 0 && row < 3 && idx < spTrackCount) {
        spPlayUri("{\"uris\":[\"" + spTracks[idx].uri + "\"]}");
        spView = SP_NOW_PLAYING;
        spLastPollMs = millis();
        drawSpotifyPage();
      }
    } else if (ty >= 198) {
      if (tx < 82) {
        if (spTrackOffset >= 3) spTrackOffset -= 3;
        drawSpotifyPage();
      } else if (tx < 158) {
        if (spTrackOffset + 3 < spTrackCount) spTrackOffset += 3;
        drawSpotifyPage();
      } else {
        spView = SP_LIBRARY;
        drawSpotifyPage();
      }
    }
  }
  return false;
}
