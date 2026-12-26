#pragma once
// Continuous Hands-Free Desk Companion Voice AI
// Powered by Espressif ESP-SR AFE (Dual-Mic Beamforming + Noise Suppression + WebRTC Spectral VAD + AGC)
// + Groq Whisper Large v3 Turbo + Gemini 2.5 Flash + Streaming Neural TTS on Azure VM

#include <esp_afe_sr_models.h>

#if __has_include("ai_secrets.h")
  #include "ai_secrets.h"
  #define HAS_AI_SECRETS 1
#else
  #define HAS_AI_SECRETS 0
  #define AI_SERVER_URL ""
  #define AI_API_TOKEN  ""
#endif

enum AiState : uint8_t {
  AI_IDLE      = 0,
  AI_LISTENING = 1,
  AI_RECORDING = 2,
  AI_THINKING  = 3,
  AI_SPEAKING  = 4
};

static constexpr size_t AI_PREROLL_BYTES = 19200;   // 0.6s @ 16kHz mono 16-bit (never clips 1st word)
static constexpr size_t AI_MAX_PCM_BYTES = 960000;  // 30.0s max spoken turn (PSRAM)
static constexpr size_t AI_MAX_RX_BYTES  = 800000;  // ~25s Neural TTS reply PCM

static volatile AiState aiState        = AI_IDLE;
static bool             aiWifiReady    = false;
static volatile bool    aiTaskStop     = false;
static volatile bool    aiAbortPlayback = false;
static volatile bool    aiForceSend    = false;
static volatile bool    aiUiDirty      = false;
static TaskHandle_t     aiTaskHandle   = nullptr;
static TaskHandle_t     aiFeedHandle   = nullptr;
static const esp_afe_sr_iface_t *aiAfeIface = nullptr;
static esp_afe_sr_data_t        *aiAfeData  = nullptr;
static int              aiAfeFeedChunk = 0;
static float            aiTurnDbfsSum  = 0.0f;
static uint32_t         aiTurnDbfsCnt  = 0;
static char             aiPendingLog[128] = {0};
static volatile bool    aiHasPendingLog = false;
static uint8_t         *aiPreRollBuf   = nullptr;
static size_t           aiPreRollPos   = 0;
static bool             aiPreRollFull  = false;
static uint8_t         *aiWavBuf       = nullptr;
static size_t           aiRecBytes     = 0;
static uint8_t         *aiRxBuf        = nullptr;

static float            aiNoiseFloor   = 90.0f;
static float            aiVadHpPrevIn  = 0.0f;
static float            aiVadHpPrevOut = 0.0f;
static volatile uint16_t aiLiveRms     = 0;
static uint64_t         aiTurnRmsSum   = 0;
static uint32_t         aiTurnRmsCount = 0;
static volatile uint8_t aiAutoVolPct   = 70;
static uint8_t          aiVoiceHits    = 0;
static unsigned long    aiRecStartMs   = 0;
static unsigned long    aiLastSpeechMs = 0;
static unsigned long    aiAnimMs       = 0;
static unsigned long    aiNextBlinkMs  = 0;
static bool             aiBlinking     = false;
static uint8_t          aiThinkFrame   = 0;
static String           aiStageText    = "SENDING AUDIO...";
static String           aiHeardText    = "";
static String           aiLastReply    = "Tap START to wake me up!";

static void aiQueueLog(const char *msg) {
  strncpy(aiPendingLog, msg, sizeof(aiPendingLog) - 1);
  aiPendingLog[sizeof(aiPendingLog) - 1] = '\0';
  aiHasPendingLog = true;
}

static void setAiFarFieldMic(bool farField) {
  if (!audioReady) return;
  // +30dB (0x1B) sweet-spot far-field AI pickup (clear across-the-room reach, no close clipping)
  uint8_t gainReg = farField ? 0x1B : 0x16;
  codecWriteReg(ES7210_ADDR, 0x43, gainReg);
  codecWriteReg(ES7210_ADDR, 0x44, gainReg);
}

static bool ensureAiBuffers() {
  if (!aiPreRollBuf) aiPreRollBuf = static_cast<uint8_t *>(ps_malloc(AI_PREROLL_BYTES));
  if (!aiWavBuf)     aiWavBuf     = static_cast<uint8_t *>(ps_malloc(44 + AI_MAX_PCM_BYTES));
  if (!aiRxBuf)      aiRxBuf      = static_cast<uint8_t *>(ps_malloc(AI_MAX_RX_BYTES));
  return (aiPreRollBuf && aiWavBuf && aiRxBuf);
}

static void writeAiWavHeader(uint8_t *hdr, uint32_t dataSize) {
  uint32_t fileSize = dataSize + 36;
  uint32_t sampleRate = 16000;
  uint16_t channels = 1;
  uint16_t bits = 16;
  uint32_t byteRate = sampleRate * 2;
  uint16_t blockAlign = 2;
  uint32_t fmtSize = 16;
  uint16_t pcmFmt = 1;
  memcpy(hdr + 0,  "RIFF", 4);
  memcpy(hdr + 4,  &fileSize, 4);
  memcpy(hdr + 8,  "WAVE", 4);
  memcpy(hdr + 12, "fmt ", 4);
  memcpy(hdr + 16, &fmtSize, 4);
  memcpy(hdr + 20, &pcmFmt, 2);
  memcpy(hdr + 22, &channels, 2);
  memcpy(hdr + 24, &sampleRate, 4);
  memcpy(hdr + 28, &byteRate, 4);
  memcpy(hdr + 32, &blockAlign, 2);
  memcpy(hdr + 34, &bits, 2);
  memcpy(hdr + 36, "data", 4);
  memcpy(hdr + 40, &dataSize, 4);
}

static void drawAiWrappedText(const String &txt, int x, int y, int maxCharsPerLine, int maxLines, uint16_t col) {
  tft.setFont(nullptr);
  tft.setTextSize(1);
  tft.setTextColor(col);
  int line = 0;
  int pos = 0;
  int len = txt.length();
  while (pos < len && line < maxLines) {
    while (pos < len && txt[pos] == ' ') pos++;
    if (pos >= len) break;
    int end = pos + maxCharsPerLine;
    if (end >= len) {
      end = len;
    } else {
      int sp = txt.lastIndexOf(' ', end);
      if (sp > pos) end = sp;
    }
    tft.setCursor(x, y + line * 13);
    tft.print(txt.substring(pos, end));
    pos = end;
    line++;
  }
}

static void drawAiBarsFast(uint16_t eyeCol) {
  // Fast partial SPI update (<1ms) of ONLY the 7-bar audio meter so touch & swipes stay silky-smooth!
  lcd.fillRect(62, 120, 116, 28, C_BG);
  int level = map(min<int>(aiLiveRms, 2200), 80, 2200, 4, 24);
  if (level < 4) level = 4;
  for (int i = 0; i < 7; i++) {
    int h = level - abs(i - 3) * 4;
    if (h < 4) h = 4;
    int bx = 66 + i * 16;
    lcd.fillRoundRect(bx, 134 - h / 2, 8, h, 4, eyeCol);
  }
}

static void drawAiFace(uint16_t eyeCol, int eyeH, int lookX = 0, bool showBars = false) {
  // Cute expressive One UI glowing rounded eyes centered at y = 84
  int ey = 84 - eyeH / 2;
  tft.fillRoundRect(62 + lookX,  ey, 42, eyeH, eyeH / 2, eyeCol);
  tft.fillRoundRect(136 + lookX, ey, 42, eyeH, eyeH / 2, eyeCol);
  if (eyeH >= 20) {
    // Subtle glossy eye highlight
    tft.fillCircle(74 + lookX,  ey + 9, 4, C_WHITE);
    tft.fillCircle(148 + lookX, ey + 9, 4, C_WHITE);
  }
  if (showBars) {
    int level = map(min<int>(aiLiveRms, 3500), 100, 3500, 4, 24);
    for (int i = 0; i < 7; i++) {
      int h = level - abs(i - 3) * 4;
      if (h < 4) h = 4;
      int bx = 66 + i * 16;
      tft.fillRoundRect(bx, 134 - h / 2, 8, h, 4, eyeCol);
    }
  }
}

static void drawAiPage() {
  tft.fillScreen(C_BG);
  drawStatusHeader();

  if (aiState == AI_IDLE) {
    // Clean, minimal Always-On Desk Companion Face
    drawAiFace(C_CYAN, aiBlinking ? 6 : 38, 0, false);
    drawCenteredText("GEMINI DESK AI", 120, 132, &FreeSansBold9pt7b, C_WHITE);
    drawCenteredText("Always-on · Hands-free", 120, 150, &FreeSans9pt7b, C_TEXT_DIM);

    tft.fillRoundRect(20, 162, 200, 56, 26, C_GOOGLE);
    drawCenteredText("START AI CHAT", 120, 196, &FreeSansBold9pt7b, C_WHITE);
    drawTileDots(1, C_CYAN);
    flushDisplay();
    return;
  }

  if (aiState == AI_LISTENING) {
    drawAiFace(C_CYAN, aiBlinking ? 6 : 38, 0, true);
    drawCenteredText("SPEAK NOW", 120, 166, &FreeSansBold9pt7b, C_CYAN);
  } else if (aiState == AI_RECORDING) {
    drawAiFace(C_OK, 42, 0, true);
    float recSec = (millis() - aiRecStartMs) / 1000.0f;
    char rBuf[24];
    snprintf(rBuf, sizeof(rBuf), "REC %.1fs", recSec);
    drawCenteredText(rBuf, 120, 166, &FreeSansBold9pt7b, C_OK);
  } else if (aiState == AI_THINKING) {
    static const int lx[4] = { -8, 0, 8, 0 };
    drawAiFace(C_GOOGLE, 28, lx[aiThinkFrame % 4], false);
    drawCenteredText(aiStageText.c_str(), 120, 130, &FreeSansBold9pt7b, C_GOOGLE);
    if (aiHeardText.length() > 0) {
      drawAiWrappedText("You: " + aiHeardText, 16, 142, 34, 2, C_TEXT_DIM);
    } else {
      drawCenteredText("Live backend sync", 120, 152, &FreeSans9pt7b, C_TEXT_DIM);
    }
  } else if (aiState == AI_SPEAKING) {
    // Mini glowing eyes strip + auto-volume badge + readable word-wrapped reply card!
    tft.fillRoundRect(58,  36, 24, 14, 7, C_OK);
    tft.fillRoundRect(158, 36, 24, 14, 7, C_OK);
    char vTag[14];
    snprintf(vTag, sizeof(vTag), "VOL %u%%", aiAutoVolPct);
    drawCenteredText(vTag, 120, 48, &FreeSansBold9pt7b, C_CYAN);
    tft.fillRoundRect(10, 56, 220, 122, 16, C_CARD);
    drawAiWrappedText(aiLastReply, 18, 66, 33, 8, C_WHITE);
  }

  // Bottom 2 One UI Pills while active: [ NEW ] | [ END ] (y = 184..224)
  tft.fillRoundRect(10, 184, 106, 40, 20, C_CARD);
  tft.drawRoundRect(10, 184, 106, 40, 20, C_CYAN_DIM);
  drawCenteredText("NEW", 63, 210, &FreeSansBold9pt7b, C_CYAN);

  tft.fillRoundRect(124, 184, 106, 40, 20, C_SOS_DIM);
  tft.drawRoundRect(124, 184, 106, 40, 20, C_SOS);
  drawCenteredText("END", 177, 210, &FreeSansBold9pt7b, C_WHITE);

  drawTileDots(1, C_CYAN);
  flushDisplay();
}

static bool aiConnectWifi() {
  if (WiFi.status() == WL_CONNECTED) {
    aiWifiReady = true;
    return true;
  }
  stopHelpAp();
  stopWifiSetupAp();
  stopSdFilesAp();

  // Adaptive speaker volume: quiet/far mic input -> louder reply; close/loud mic input -> gentler reply
  uint32_t avgRms = 700;
  if (aiTurnDbfsCnt > 0) {
    // Pre-AGC dBFS from ESP-SR AFE: -46 dBFS (far across room) -> 100%, -20 dBFS (close) -> 45%
    float avgDb = aiTurnDbfsSum / static_cast<float>(aiTurnDbfsCnt);
    long clampedDb = constrain(static_cast<long>(avgDb), -46L, -20L);
    aiAutoVolPct = static_cast<uint8_t>(map(clampedDb, -46L, -20L, 100L, 45L));
    avgRms = static_cast<uint32_t>(constrain(static_cast<long>(avgDb + 60.0f), 0L, 60L));
    Serial.printf("[AI-AFE] Turn avg=%.1fdBFS -> AutoVol=%u%%\n", avgDb, aiAutoVolPct);
  } else {
    avgRms = (aiTurnRmsCount > 0)
                 ? static_cast<uint32_t>(aiTurnRmsSum / aiTurnRmsCount)
                 : 700;
    long clampedRms = constrain(static_cast<long>(avgRms), 140L, 1500L);
    aiAutoVolPct = static_cast<uint8_t>(map(clampedRms, 140L, 1500L, 100L, 45L));
    Serial.printf("[AI] Turn avgRMS=%lu -> AutoVol=%u%%\n",
                  static_cast<unsigned long>(avgRms), aiAutoVolPct);
  }

  aiState = AI_THINKING;
  aiLastReply = "Connecting Wi-Fi...";
  drawAiPage();

  WiFi.mode(WIFI_STA);
  WiFi.disconnect(true);
  delay(80);
  int n = WiFi.scanNetworks(false, false);
  String bestSsid = "";
  String bestPass = "";
  int bestRssi = -999;
  for (int i = 0; i < n; i++) {
    String scanned = WiFi.SSID(i);
    String pass;
    if (lookupSavedWifiPass(scanned, pass) && WiFi.RSSI(i) > bestRssi) {
      bestRssi = WiFi.RSSI(i);
      bestSsid = scanned;
      bestPass = pass;
    }
  }
  WiFi.scanDelete();

  if (bestSsid.length() > 0) {
    if (bestPass.length() > 0) WiFi.begin(bestSsid.c_str(), bestPass.c_str());
    else WiFi.begin(bestSsid.c_str());
    unsigned long t = millis();
    while (WiFi.status() != WL_CONNECTED && millis() - t < 8000) delay(120);
    if (WiFi.status() == WL_CONNECTED) {
      aiWifiReady = true;
      logEvent(("[AI] Wi-Fi connected: " + bestSsid).c_str());
      if (time(nullptr) < 1700000000) {
        configTime(0, 0, "pool.ntp.org", "time.google.com");
      }
      return true;
    }
    logEvent(("[AI] ERR Wi-Fi timeout: " + bestSsid).c_str());
  } else {
    logEvent("[AI] ERR No saved Wi-Fi found");
  }
  aiWifiReady = false;
  return false;
}

static void aiAudioTask(void *param);
static void aiFeedTask(void *param);

static bool ensureAiAfeInit() {
  if (aiAfeData != nullptr) return true;
  afe_config_t *cfg = afe_config_init("MM", nullptr, AFE_TYPE_SR, AFE_MODE_LOW_COST);
  if (!cfg) return false;
  cfg->aec_init                = false;
  cfg->se_init                 = true;   // Dual-mic BSS beamforming (MIC1 + MIC2)
  cfg->ns_init                 = true;   // Hardware noise suppression
  cfg->afe_ns_mode             = AFE_NS_MODE_WEBRTC;
  cfg->vad_init                = true;   // Real WebRTC spectral human-speech VAD
  cfg->vad_mode                = VAD_MODE_2;
  cfg->vad_model_name          = nullptr;
  cfg->vad_min_speech_ms       = 96;
  cfg->vad_min_noise_ms        = 1350;
  cfg->vad_delay_ms            = 256;
  cfg->wakenet_init            = false;
  cfg->agc_init                = true;   // Far-field hardware AGC
  cfg->agc_mode                = AFE_AGC_MODE_WEBRTC;
  cfg->agc_compression_gain_db = 15;
  cfg->agc_target_level_dbfs   = 3;
  cfg->afe_perferred_core      = 0;
  cfg->afe_perferred_priority  = 2;
  cfg->memory_alloc_mode       = AFE_MEMORY_ALLOC_MORE_PSRAM;
  cfg = afe_config_check(cfg);

  aiAfeIface = esp_afe_handle_from_config(cfg);
  if (aiAfeIface) {
    aiAfeData = aiAfeIface->create_from_config(cfg);
  }
  afe_config_free(cfg);
  if (!aiAfeData) {
    Serial.println("[AI-AFE] Init failed -> falling back to HPF VAD");
    return false;
  }
  aiAfeFeedChunk = aiAfeIface->get_feed_chunksize(aiAfeData);
  Serial.printf("[AI-AFE] ESP-SR Dual-Mic Beamforming + WebRTC VAD + AGC READY (chunk=%d)\n",
                aiAfeFeedChunk);
  return true;
}

static void stopAiChat() {
  bool wasActive = (aiState != AI_IDLE || aiTaskHandle != nullptr || aiFeedHandle != nullptr);
  aiTaskStop = true;
  aiAbortPlayback = true;
  aiState = AI_IDLE;
  unsigned long t0 = millis();
  while ((aiTaskHandle != nullptr || aiFeedHandle != nullptr) && millis() - t0 < 1000) {
    delay(10);
  }
  if (wasActive) logEvent("[AI] Session ended");
  setAiFarFieldMic(false);
  sleepAudioCodecs();
  if (aiWifiReady) {
    WiFi.disconnect(true);
    WiFi.mode(WIFI_OFF);
    aiWifiReady = false;
    Serial.println("[AI] Chat ended -> Wi-Fi OFF");
  }
}

static void aiResetServerSession() {
  if (!aiWifiReady) return;
  HTTPClient http;
  http.setTimeout(4000);
  String url = String(AI_SERVER_URL) + "/ai_reset?token=" + String(AI_API_TOKEN);
  if (http.begin(url)) {
    http.POST("");
    http.end();
  }
  aiLastReply = "New chat started!";
}

static void startAiChat() {
  if (!HAS_AI_SECRETS || strlen(AI_SERVER_URL) == 0) {
    aiLastReply = "Set keys/ai_secrets.h";
    aiState = AI_IDLE;
    drawAiPage();
    return;
  }
  if (!ensureAiBuffers() || !ensureAudioInit()) {
    logEvent("[AI] ERR Audio/PSRAM init failed");
    aiLastReply = "Audio/PSRAM init error";
    aiState = AI_IDLE;
    drawAiPage();
    return;
  }
  if (!aiConnectWifi()) {
    aiLastReply = "No saved Wi-Fi found";
    aiState = AI_IDLE;
    drawAiPage();
    return;
  }
  bool afeOk = ensureAiAfeInit();
  logEvent(afeOk ? "[AI] Session started (ESP-SR AFE)" : "[AI] Session started");
  setAiFarFieldMic(true);
  aiPreRollPos    = 0;
  aiPreRollFull   = false;
  aiVoiceHits     = 0;
  aiNoiseFloor    = 90.0f;
  aiVadHpPrevIn   = 0.0f;
  aiVadHpPrevOut  = 0.0f;
  aiTurnDbfsSum   = 0.0f;
  aiTurnDbfsCnt   = 0;
  aiTaskStop      = false;
  aiAbortPlayback = false;
  aiForceSend     = false;
  aiStageText     = "SENDING AUDIO...";
  aiHeardText     = "";
  aiUiDirty       = false;
  aiState         = AI_LISTENING;
  aiNextBlinkMs   = millis() + 2800;
  drawAiPage();
  if (afeOk && aiFeedHandle == nullptr) {
    xTaskCreatePinnedToCore(aiFeedTask, "ai_feed", 4096, nullptr, 3, &aiFeedHandle, 0);
  }
  if (aiTaskHandle == nullptr) {
    xTaskCreatePinnedToCore(aiAudioTask, "ai_audio", 8192, nullptr, 2, &aiTaskHandle, 0);
  }
}

static bool aiReadExact(WiFiClient *stream, uint8_t *dst, size_t len, unsigned long timeoutMs) {
  size_t got = 0;
  unsigned long t0 = millis();
  while (got < len && !aiTaskStop && !aiAbortPlayback && (millis() - t0 < timeoutMs)) {
    int avail = stream->available();
    if (avail > 0) {
      int r = stream->readBytes(dst + got, min<size_t>(avail, len - got));
      if (r > 0) {
        got += r;
        t0 = millis();
      }
    } else if (!stream->connected()) {
      break;
    } else {
      vTaskDelay(pdMS_TO_TICKS(5));
    }
  }
  return (got == len);
}

static void aiPlayReplyPcm(const uint8_t *pcmData, size_t pcmLen) {
  if (pcmLen == 0 || aiAbortPlayback || aiTaskStop) return;
  static int16_t stereoChunk[512];
  size_t totalSamples = pcmLen / 2;
  const int16_t *src = reinterpret_cast<const int16_t *>(pcmData);
  size_t idx = 0;
  while (idx < totalSamples && !aiAbortPlayback && !aiTaskStop) {
    size_t n = min<size_t>(256, totalSamples - idx);
    for (size_t i = 0; i < n; i++) {
      int16_t s = src[idx + i];
      stereoChunk[i * 2]     = s;
      stereoChunk[i * 2 + 1] = s;
    }
    audioI2s.write(reinterpret_cast<uint8_t *>(stereoChunk), n * 4);
    idx += n;
  }
}

static void aiSendRecordedTurn() {
  // Require at least ~100ms of speech frames (6 x 16ms) so single clicks don't hit the API
  if (aiRecBytes < 8000 || aiTurnRmsCount < 6) {
    aiPreRollPos   = 0;
    aiPreRollFull  = false;
    aiVoiceHits    = 0;
    aiState        = AI_LISTENING;
    aiUiDirty      = true;
    return;
  }
  // Adaptive speaker volume: quiet/far mic input -> louder reply; close/loud mic input -> gentler reply
  uint32_t avgRms = 700;
  if (aiTurnDbfsCnt > 0) {
    // Pre-AGC dBFS from ESP-SR AFE: -46 dBFS (far across room) -> 100%, -20 dBFS (close) -> 45%
    float avgDb = aiTurnDbfsSum / static_cast<float>(aiTurnDbfsCnt);
    long clampedDb = constrain(static_cast<long>(avgDb), -46L, -20L);
    aiAutoVolPct = static_cast<uint8_t>(map(clampedDb, -46L, -20L, 100L, 45L));
    avgRms = static_cast<uint32_t>(constrain(static_cast<long>(avgDb + 60.0f), 0L, 60L));
    Serial.printf("[AI-AFE] Turn avg=%.1fdBFS -> AutoVol=%u%%\n", avgDb, aiAutoVolPct);
  } else {
    avgRms = (aiTurnRmsCount > 0)
                 ? static_cast<uint32_t>(aiTurnRmsSum / aiTurnRmsCount)
                 : 700;
    long clampedRms = constrain(static_cast<long>(avgRms), 140L, 1500L);
    aiAutoVolPct = static_cast<uint8_t>(map(clampedRms, 140L, 1500L, 100L, 45L));
    Serial.printf("[AI] Turn avgRMS=%lu -> AutoVol=%u%%\n",
                  static_cast<unsigned long>(avgRms), aiAutoVolPct);
  }

  aiState = AI_THINKING;
  aiStageText = "SENDING AUDIO...";
  aiHeardText = "";
  aiThinkFrame = 0;
  aiAbortPlayback = false;
  aiForceSend = false;
  aiUiDirty = true;

  writeAiWavHeader(aiWavBuf, static_cast<uint32_t>(aiRecBytes));
  size_t totalWavLen = 44 + aiRecBytes;

  unsigned long reqStartMs = millis();
  HTTPClient http;
  http.setTimeout(28000);
  String url = String(AI_SERVER_URL) + "/ai_chat_stream?token=" + String(AI_API_TOKEN);
  if (!http.begin(url)) {
    aiQueueLog("[AI] ERR Server connect failed");
    aiLastReply = "Server connect failed";
    aiState = AI_SPEAKING;
    aiUiDirty = true;
    vTaskDelay(pdMS_TO_TICKS(1500));
    if (!aiTaskStop) {
      aiState = AI_LISTENING;
      aiUiDirty = true;
    }
    return;
  }
  http.addHeader("Content-Type", "audio/wav");
  int code = http.POST(aiWavBuf, totalWavLen);
  if (code == 200) {
    WiFiClient *stream = http.getStreamPtr();
    bool paEnabled = false;
    size_t totalPcmBytes = 0;
    unsigned long firstAudioMs = 0;

    while (!aiTaskStop && !aiAbortPlayback) {
      uint8_t ftype = 0;
      if (!aiReadExact(stream, &ftype, 1, 22000)) break;
      if (ftype == 0x00) break;  // Clean end-of-stream

      uint32_t flen = 0;
      if (!aiReadExact(stream, reinterpret_cast<uint8_t *>(&flen), 4, 15000)) break;
      if (flen > AI_MAX_RX_BYTES) flen = AI_MAX_RX_BYTES;
      if (flen > 0 && !aiReadExact(stream, aiRxBuf, flen, 15000)) break;

      if (ftype == 0x01) {
        // Live backend stage update (CLEANING AUDIO... / TRANSCRIBING... / THINKING... / GENERATING VOICE...)
        aiStageText = "";
        aiStageText.reserve(flen + 1);
        for (uint32_t i = 0; i < flen && i < 48; i++) aiStageText += static_cast<char>(aiRxBuf[i]);
        aiUiDirty = true;
      } else if (ftype == 0x02) {
        // Recognized user transcript from Groq Whisper!
        aiHeardText = "";
        aiHeardText.reserve(flen + 1);
        for (uint32_t i = 0; i < flen && i < 120; i++) aiHeardText += static_cast<char>(aiRxBuf[i]);
        aiUiDirty = true;
      } else if (ftype == 0x03) {
        // Final AI reply text -> show immediately!
        aiLastReply = "";
        aiLastReply.reserve(flen + 1);
        for (uint32_t i = 0; i < flen && i < 600; i++) aiLastReply += static_cast<char>(aiRxBuf[i]);
        aiState = AI_SPEAKING;
        aiUiDirty = true;
      } else if (ftype == 0x04 && flen > 0) {
        // Streaming sentence 16kHz PCM audio chunk -> play live!
        if (!paEnabled) {
          applySpeakerVolume(aiAutoVolPct);
          digitalWrite(PIN_PA_CTRL, HIGH);
          vTaskDelay(pdMS_TO_TICKS(20));
          paEnabled = true;
          firstAudioMs = millis() - reqStartMs;
        }
        totalPcmBytes += flen;
        aiPlayReplyPcm(aiRxBuf, flen);
      }
    }
    if (paEnabled) digitalWrite(PIN_PA_CTRL, LOW);
    http.end();

    char turnLog[112];
    snprintf(turnLog, sizeof(turnLog), "[AI] Stream %s 1st=%lums rms=%lu vol=%u%% pcm=%uKB",
             aiAbortPlayback ? "BARGE-IN" : "OK", firstAudioMs,
             static_cast<unsigned long>(avgRms), aiAutoVolPct,
             static_cast<unsigned>(totalPcmBytes / 1024));
    aiQueueLog(turnLog);

    vTaskDelay(pdMS_TO_TICKS(aiAbortPlayback ? 120 : 320));
    static char drain[1024];
    for (int d = 0; d < 4; d++) audioI2s.readBytes(drain, sizeof(drain));
  } else {
    String err = http.getString();
    http.end();
    char errLog[96];
    snprintf(errLog, sizeof(errLog), "[AI] ERR HTTP %d ms=%lu: %.40s",
             code, millis() - reqStartMs, err.c_str());
    aiQueueLog(errLog);
    aiLastReply = "AI Error HTTP " + String(code);
    aiState = AI_SPEAKING;
    aiUiDirty = true;
    vTaskDelay(pdMS_TO_TICKS(1600));
  }

  // Continuous Hands-Free Loop: immediately go back to LISTENING with clean noise floor!
  if (!aiTaskStop && aiState != AI_IDLE) {
    aiAbortPlayback = false;
    aiPreRollPos    = 0;
    aiPreRollFull   = false;
    aiVoiceHits     = 0;
    if (aiNoiseFloor > 120.0f) aiNoiseFloor = 120.0f;
    aiVadHpPrevIn   = 0.0f;
    aiVadHpPrevOut  = 0.0f;
    aiState         = AI_LISTENING;
    aiUiDirty       = true;
  }
}

static void aiFeedTask(void *param) {
  (void)param;
  int chunk = (aiAfeFeedChunk > 0 && aiAfeFeedChunk <= 1024) ? aiAfeFeedChunk : 512;
  int16_t *stereoBuf = static_cast<int16_t *>(ps_malloc(chunk * 2 * sizeof(int16_t)));
  if (!stereoBuf) {
    aiFeedHandle = nullptr;
    vTaskDelete(nullptr);
    return;
  }
  while (!aiTaskStop) {
    if ((aiState == AI_LISTENING || aiState == AI_RECORDING) && aiAfeData && aiAfeIface) {
      size_t need = static_cast<size_t>(chunk) * 4;
      size_t got = audioI2s.readBytes(reinterpret_cast<char *>(stereoBuf), need);
      if (got == need) {
        aiAfeIface->feed(aiAfeData, stereoBuf);
      } else {
        vTaskDelay(pdMS_TO_TICKS(5));
      }
    } else {
      vTaskDelay(pdMS_TO_TICKS(20));
    }
  }
  free(stereoBuf);
  aiFeedHandle = nullptr;
  vTaskDelete(nullptr);
}

static void aiAudioTask(void *param) {
  (void)param;
  if (aiAfeData && aiAfeIface) {
    aiAfeIface->reset_buffer(aiAfeData);
    while (!aiTaskStop) {
      if (aiState != AI_LISTENING && aiState != AI_RECORDING) {
        vTaskDelay(pdMS_TO_TICKS(20));
        continue;
      }
      afe_fetch_result_t *res = aiAfeIface->fetch_with_delay(aiAfeData, pdMS_TO_TICKS(80));
      if (!res || res->ret_value == ESP_FAIL || !res->data || res->data_size <= 0) {
        continue;
      }

      // Compute visual RMS for equalizer bars
      size_t nSamp = static_cast<size_t>(res->data_size) / 2;
      uint64_t sq = 0;
      for (size_t i = 0; i < nSamp; i++) {
        int32_t v = res->data[i];
        sq += static_cast<uint64_t>(v * v);
      }
      uint16_t rms = static_cast<uint16_t>(sqrtf(static_cast<float>(sq) / max<size_t>(1, nSamp)));
      aiLiveRms = rms;

      unsigned long now = millis();
      bool isSpeech = (res->vad_state == VAD_SPEECH);

      static unsigned long lastAfeDbgMs = 0;
      if (now - lastAfeDbgMs >= 2000) {
        lastAfeDbgMs = now;
        Serial.printf("[AI-AFE] st=%u vad=%d vol=%.1fdBFS rms=%u\n",
                      static_cast<unsigned>(aiState), isSpeech ? 1 : 0, res->data_volume, rms);
      }

      if (aiState == AI_LISTENING) {
        if (isSpeech) {
          aiRecBytes = 0;
          if (res->vad_cache && res->vad_cache_size > 0) {
            size_t cLen = min<size_t>(static_cast<size_t>(res->vad_cache_size), AI_MAX_PCM_BYTES);
            memcpy(aiWavBuf + 44, res->vad_cache, cLen);
            aiRecBytes = cLen;
          }
          size_t dLen = min<size_t>(static_cast<size_t>(res->data_size), AI_MAX_PCM_BYTES - aiRecBytes);
          memcpy(aiWavBuf + 44 + aiRecBytes, res->data, dLen);
          aiRecBytes += dLen;

          aiTurnRmsSum   = rms;
          aiTurnRmsCount = 1;
          aiTurnDbfsSum  = res->data_volume;
          aiTurnDbfsCnt  = 1;
          aiRecStartMs   = now;
          aiLastSpeechMs = now;
          aiForceSend    = false;
          aiState        = AI_RECORDING;
          aiUiDirty      = true;
        }
      } else if (aiState == AI_RECORDING) {
        size_t dLen = min<size_t>(static_cast<size_t>(res->data_size), AI_MAX_PCM_BYTES - aiRecBytes);
        if (dLen > 0) {
          memcpy(aiWavBuf + 44 + aiRecBytes, res->data, dLen);
          aiRecBytes += dLen;
        }
        if (isSpeech) {
          aiLastSpeechMs = now;
          aiTurnRmsSum  += rms;
          aiTurnRmsCount++;
          aiTurnDbfsSum += res->data_volume;
          aiTurnDbfsCnt++;
        }
        if (aiForceSend ||
            (!isSpeech && aiRecBytes >= 12000 && (now - aiLastSpeechMs >= 1350)) ||
            aiRecBytes >= AI_MAX_PCM_BYTES - 2048) {
          aiSendRecordedTurn();
          if (aiAfeData && aiAfeIface) aiAfeIface->reset_buffer(aiAfeData);
        }
      }
    }
    aiTaskHandle = nullptr;
    vTaskDelete(nullptr);
    return;
  }

  static int16_t rawStereo[512];
  static int16_t monoChunk[256];

  while (!aiTaskStop) {
    if (aiState != AI_LISTENING && aiState != AI_RECORDING) {
      vTaskDelay(pdMS_TO_TICKS(20));
      continue;
    }

    size_t got = audioI2s.readBytes(reinterpret_cast<char *>(rawStereo), sizeof(rawStereo));
    size_t frames = got / 4;
    if (frames == 0) {
      vTaskDelay(pdMS_TO_TICKS(5));
      continue;
    }

    int64_t sum = 0;
    for (size_t i = 0; i < frames; i++) {
      int32_t s = (static_cast<int32_t>(rawStereo[i * 2]) + static_cast<int32_t>(rawStereo[i * 2 + 1])) / 2;
      monoChunk[i] = static_cast<int16_t>(s);
      sum += s;
    }
    int32_t dc = static_cast<int32_t>(sum / static_cast<int64_t>(frames));
    double sqSum = 0.0;
    for (size_t i = 0; i < frames; i++) {
      int32_t v = static_cast<int32_t>(monoChunk[i]) - dc;
      monoChunk[i] = static_cast<int16_t>(max<int32_t>(-32767, min<int32_t>(32767, v)));
      float fv = static_cast<float>(monoChunk[i]);
      float hp = 0.85f * (aiVadHpPrevOut + fv - aiVadHpPrevIn);
      aiVadHpPrevIn  = fv;
      aiVadHpPrevOut = hp;
      sqSum += static_cast<double>(hp) * static_cast<double>(hp);
    }
    uint16_t rms = static_cast<uint16_t>(sqrt(sqSum / static_cast<double>(frames)));
    aiLiveRms = rms;

    unsigned long now = millis();
    float triggerThresh = max(aiNoiseFloor * 1.85f, 65.0f);
    float silenceThresh = max(aiNoiseFloor * 1.25f, 50.0f);

    static unsigned long lastVadDbgMs = 0;
    if (now - lastVadDbgMs >= 1500) {
      lastVadDbgMs = now;
      Serial.printf("[AI-VAD] st=%u rms=%u floor=%.0f trig=%.0f hits=%u\n",
                    static_cast<unsigned>(aiState), rms, aiNoiseFloor, triggerThresh, aiVoiceHits);
    }

    if (aiState == AI_LISTENING) {
      size_t chunkBytes = frames * 2;
      for (size_t b = 0; b < chunkBytes; b++) {
        aiPreRollBuf[aiPreRollPos++] = reinterpret_cast<uint8_t *>(monoChunk)[b];
        if (aiPreRollPos >= AI_PREROLL_BYTES) {
          aiPreRollPos = 0;
          aiPreRollFull = true;
        }
      }

      if (rms > triggerThresh) {
        aiVoiceHits++;
        if (aiVoiceHits >= 3) {  // 3 x 16ms = 48ms voice lock-on (survives consonant dips!)
          aiRecBytes = 0;
          if (aiPreRollFull) {
            size_t tail = AI_PREROLL_BYTES - aiPreRollPos;
            memcpy(aiWavBuf + 44, aiPreRollBuf + aiPreRollPos, tail);
            memcpy(aiWavBuf + 44 + tail, aiPreRollBuf, aiPreRollPos);
            aiRecBytes = AI_PREROLL_BYTES;
          } else if (aiPreRollPos > 0) {
            memcpy(aiWavBuf + 44, aiPreRollBuf, aiPreRollPos);
            aiRecBytes = aiPreRollPos;
          }
          aiTurnRmsSum   = rms;
          aiTurnRmsCount = 1;
          aiRecStartMs   = now;
          aiLastSpeechMs = now;
          aiForceSend    = false;
          aiState = AI_RECORDING;
          aiUiDirty = true;
        }
      } else {
        if (aiVoiceHits > 0) aiVoiceHits--;  // Leaky decay so syllable dips don't reset lock-on!
        if (static_cast<float>(rms) < aiNoiseFloor) {
          aiNoiseFloor = aiNoiseFloor * 0.85f + static_cast<float>(rms) * 0.15f;
        } else {
          float capped = min<float>(static_cast<float>(rms), aiNoiseFloor * 1.35f);
          aiNoiseFloor = aiNoiseFloor * 0.985f + capped * 0.015f;
        }
        if (aiNoiseFloor < 25.0f) aiNoiseFloor = 25.0f;
        if (aiNoiseFloor > 420.0f) aiNoiseFloor = 420.0f;
      }
    } else if (aiState == AI_RECORDING) {
      size_t chunkBytes = frames * 2;
      if (aiRecBytes + chunkBytes <= AI_MAX_PCM_BYTES) {
        memcpy(aiWavBuf + 44 + aiRecBytes, monoChunk, chunkBytes);
        aiRecBytes += chunkBytes;
      }
      if (rms > silenceThresh) {
        aiLastSpeechMs = now;
        aiTurnRmsSum += rms;
        aiTurnRmsCount++;
      }
      if (aiForceSend ||
          (aiRecBytes >= 16000 && (now - aiLastSpeechMs >= 1650)) ||
          aiRecBytes >= AI_MAX_PCM_BYTES - 2048) {
        aiSendRecordedTurn();
      }
    }
  }
  aiTaskHandle = nullptr;
  vTaskDelete(nullptr);
}

static void serviceAiDeskCompanion() {
  unsigned long now = millis();

  // Flush any queued Core-0 log safely on Core 1 (SD_MMC is owned by Core 1)
  if (aiHasPendingLog) {
    aiHasPendingLog = false;
    logEvent(aiPendingLog);
  }

  if (aiUiDirty) {
    aiUiDirty = false;
    drawAiPage();
  }

  // Gentle blinking animation even when IDLE on the AI Tile (Desk Piece!)
  if (aiState == AI_IDLE || aiState == AI_LISTENING) {
    if (!aiBlinking && now >= aiNextBlinkMs) {
      aiBlinking = true;
      aiNextBlinkMs = now + 130;
      drawAiPage();
    } else if (aiBlinking && now >= aiNextBlinkMs) {
      aiBlinking = false;
      aiNextBlinkMs = now + 3200;
      drawAiPage();
    }
  }

  // Smooth non-blocking visualizer bar + timer updates on Core 1 (0ms audio blocking!)
  if (aiState == AI_LISTENING && now - aiAnimMs >= 90) {
    aiAnimMs = now;
    drawAiBarsFast(C_CYAN);
  } else if (aiState == AI_RECORDING && now - aiAnimMs >= 180) {
    aiAnimMs = now;
    drawAiPage();
  } else if (aiState == AI_THINKING && now - aiAnimMs >= 260) {
    aiAnimMs = now;
    aiThinkFrame++;
    drawAiPage();
  }
}

static void handleAiTouch(int16_t tx, int16_t ty) {
  if (aiState == AI_IDLE) {
    if (ty >= 152 && ty <= 224) {
      startAiChat();
    }
    return;
  }
  // Tap face during RECORDING to send immediately; tap reply during SPEAKING to interrupt!
  if (aiState == AI_RECORDING && ty >= 30 && ty < 180) {
    aiForceSend = true;
    return;
  }
  if (aiState == AI_SPEAKING && ty >= 30 && ty < 180) {
    aiAbortPlayback = true;
    return;
  }
  if (ty >= 180) {
    if (tx < 120) {
      aiAbortPlayback = true;
      aiResetServerSession();
      drawAiPage();
    } else {
      stopAiChat();
      drawAiPage();
    }
  }
}
