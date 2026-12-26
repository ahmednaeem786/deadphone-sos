#pragma once
// Offline Pocket Voice Recorder (ES7210 Dual Mic -> 16KB PSRAM Buffer -> MicroSD .WAV)
// + ES8311 Speaker Playback & Loud SOS Siren + 1-Tap Wireless SD File Browser
// Official Waveshare ESP32-S3-Touch-LCD-1.54 Audio Pinout:
// PA_CTRL=7, MCLK=8, BCLK=9, WS=10, DIN(Mic)=11, DOUT(Spk)=12, I2C(SDA=42, SCL=41)

#include <ESP_I2S.h>
#include <math.h>

static constexpr int     PIN_PA_CTRL   = 7;
static constexpr int     PIN_I2S_MCLK  = 8;
static constexpr int     PIN_I2S_BCLK  = 9;
static constexpr int     PIN_I2S_WS    = 10;
static constexpr int     PIN_I2S_DIN   = 11;  // From ES7210 mic ADC
static constexpr int     PIN_I2S_DOUT  = 12;  // To ES8311 speaker DAC
static constexpr uint8_t ES8311_ADDR   = 0x18;
static constexpr uint8_t ES7210_ADDR   = 0x40;

static constexpr size_t  VOICE_STAGE_CAP = 16384;  // 16KB PSRAM staging buffer (~0.5s @ 16kHz mono)

static I2SClass      audioI2s;
static bool          audioReady      = false;
static bool          audioSleeping   = false;
static bool          voiceRecActive  = false;
static File          voiceFile;
static uint8_t      *voiceStageBuf   = nullptr;
static size_t        voiceStageLen   = 0;
static uint32_t      voiceDataBytes  = 0;
static unsigned long voiceStartMs    = 0;
static String        lastVoicePath   = "";
static String        voiceStatusMsg  = "Ready (32GB SD)";

static void codecWriteReg(uint8_t addr, uint8_t reg, uint8_t val) {
  Wire.beginTransmission(addr);
  Wire.write(reg);
  Wire.write(val);
  Wire.endTransmission();
}

static void applySpeakerVolume(uint8_t pct) {
  if (!audioReady) return;
  if (pct < 20) pct = 20;
  if (pct > 100) pct = 100;
  // ES8311 DAC_REG32: 0xBF = 0dB clean unity! 0x84 (-29.5dB) .. 0xC4 (+2.5dB) prevents clipping!
  uint8_t regVal = static_cast<uint8_t>(map(pct, 20, 100, 0x84, 0xC4));
  codecWriteReg(ES8311_ADDR, 0x32, regVal);
}

static void initEs8311Speaker() {
  // Clean 16kHz 16-bit I2S slave setup for ES8311 (MCLK = 256 * Fs = 4.096 MHz)
  codecWriteReg(ES8311_ADDR, 0x00, 0x1F);  // Reset
  delay(10);
  codecWriteReg(ES8311_ADDR, 0x00, 0x80);  // Power up
  codecWriteReg(ES8311_ADDR, 0x01, 0x3F);  // Enable clocks from MCLK pin
  codecWriteReg(ES8311_ADDR, 0x02, 0x00);  // Pre-div = 1
  codecWriteReg(ES8311_ADDR, 0x03, 0x10);  // ADC OSR
  codecWriteReg(ES8311_ADDR, 0x04, 0x10);  // DAC OSR
  codecWriteReg(ES8311_ADDR, 0x05, 0x00);  // Clock div = 1
  codecWriteReg(ES8311_ADDR, 0x06, 0x03);  // BCLK div
  codecWriteReg(ES8311_ADDR, 0x07, 0x00);
  codecWriteReg(ES8311_ADDR, 0x08, 0xFF);  // LRCK div = 256
  codecWriteReg(ES8311_ADDR, 0x09, 0x0C);  // SDP IN: 16-bit I2S
  codecWriteReg(ES8311_ADDR, 0x0A, 0x0C);  // SDP OUT: 16-bit I2S
  codecWriteReg(ES8311_ADDR, 0x0D, 0x01);  // Power up analog
  codecWriteReg(ES8311_ADDR, 0x0E, 0x02);  // Enable analog
  codecWriteReg(ES8311_ADDR, 0x12, 0x00);  // Power up DAC
  codecWriteReg(ES8311_ADDR, 0x13, 0x10);  // Enable speaker output
  codecWriteReg(ES8311_ADDR, 0x1C, 0x6A);  // Clean DC-block HPF
  codecWriteReg(ES8311_ADDR, 0x31, 0x00);  // Unmute DAC
  codecWriteReg(ES8311_ADDR, 0x32, static_cast<uint8_t>(map(spkVolumePct, 20, 100, 0x84, 0xC4)));
  codecWriteReg(ES8311_ADDR, 0x37, 0x08);  // DAC ramp
}

static void initEs7210Mic() {
  // Clean 16kHz 16-bit I2S slave setup for ES7210 dual-mic ADC (+24dB anti-clipping gain)
  codecWriteReg(ES7210_ADDR, 0x00, 0xFF);  // Reset
  delay(10);
  codecWriteReg(ES7210_ADDR, 0x00, 0x41);  // Release reset
  codecWriteReg(ES7210_ADDR, 0x01, 0x3F);  // Clock off while configuring
  codecWriteReg(ES7210_ADDR, 0x06, 0x00);  // Enable digital/analog clocks
  codecWriteReg(ES7210_ADDR, 0x07, 0x20);  // OSR = 64
  codecWriteReg(ES7210_ADDR, 0x02, 0xC1);  // DLL bypass, ADC_DIV=1 (MCLK/LRCK=256)
  codecWriteReg(ES7210_ADDR, 0x03, 0x04);  // MCLK/LRCK ratio
  codecWriteReg(ES7210_ADDR, 0x04, 0x01);  // LRCK_DIVH = 1
  codecWriteReg(ES7210_ADDR, 0x05, 0x00);  // LRCK_DIVL = 0 (256)
  codecWriteReg(ES7210_ADDR, 0x08, 0x14);  // Slave I2S
  codecWriteReg(ES7210_ADDR, 0x11, 0x60);  // 16-bit standard Philips I2S
  codecWriteReg(ES7210_ADDR, 0x12, 0x00);  // Standard 2-ch stereo I2S (not TDM)
  codecWriteReg(ES7210_ADDR, 0x40, 0x42);  // Analog power up
  codecWriteReg(ES7210_ADDR, 0x41, 0x70);  // Mic1/2 bias 2.87V
  codecWriteReg(ES7210_ADDR, 0x42, 0x70);
  codecWriteReg(ES7210_ADDR, 0x43, 0x16);  // Mic1 gain +24dB (clean, avoids clipping!)
  codecWriteReg(ES7210_ADDR, 0x44, 0x16);  // Mic2 gain +24dB
  codecWriteReg(ES7210_ADDR, 0x47, 0x08);  // Power up Mic1/2 PGA
  codecWriteReg(ES7210_ADDR, 0x48, 0x08);
  codecWriteReg(ES7210_ADDR, 0x4B, 0x0F);  // Power up ADC1/2
  codecWriteReg(ES7210_ADDR, 0x4C, 0x0F);
  codecWriteReg(ES7210_ADDR, 0x01, 0x00);  // Start clocks
}

static void sleepAudioCodecs() {
  if (!audioReady || audioSleeping) return;
  digitalWrite(PIN_PA_CTRL, LOW);
  // Power down ES8311 DAC/output/analog
  codecWriteReg(ES8311_ADDR, 0x13, 0x00);
  codecWriteReg(ES8311_ADDR, 0x12, 0x02);
  codecWriteReg(ES8311_ADDR, 0x0D, 0xFC);
  codecWriteReg(ES8311_ADDR, 0x00, 0x00);
  // Power down ES7210 mic PGA/ADC/clocks
  codecWriteReg(ES7210_ADDR, 0x47, 0x00);
  codecWriteReg(ES7210_ADDR, 0x48, 0x00);
  codecWriteReg(ES7210_ADDR, 0x40, 0xC0);
  codecWriteReg(ES7210_ADDR, 0x01, 0x3F);
  audioSleeping = true;
}

static bool ensureAudioInit() {
  if (audioReady) {
    if (audioSleeping) {
      initEs8311Speaker();
      initEs7210Mic();
      audioSleeping = false;
    }
    return true;
  }
  pinMode(PIN_PA_CTRL, OUTPUT);
  digitalWrite(PIN_PA_CTRL, LOW);

  if (!voiceStageBuf) {
    voiceStageBuf = static_cast<uint8_t *>(ps_malloc(VOICE_STAGE_CAP));
  }

  audioI2s.setPins(PIN_I2S_BCLK, PIN_I2S_WS, PIN_I2S_DOUT, PIN_I2S_DIN, PIN_I2S_MCLK);
  if (!audioI2s.begin(I2S_MODE_STD, 16000, I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO)) {
    logEvent("[AUDIO] ERR I2S begin failed");
    return false;
  }
  initEs8311Speaker();
  initEs7210Mic();
  audioReady = true;
  audioSleeping = false;
  Serial.println("[AUDIO] ES8311 + ES7210 + I2S 16kHz ready!");
  return true;
}

static void writeWavHeader(File &f, uint32_t dataSize, uint32_t sampleRate = 16000) {
  uint8_t hdr[44];
  uint32_t fileSize = dataSize + 36;
  uint16_t channels = 1;
  uint16_t bits = 16;
  uint32_t byteRate = sampleRate * channels * (bits / 8);
  uint16_t blockAlign = channels * (bits / 8);

  memcpy(hdr + 0,  "RIFF", 4);
  memcpy(hdr + 4,  &fileSize, 4);
  memcpy(hdr + 8,  "WAVE", 4);
  memcpy(hdr + 12, "fmt ", 4);
  uint32_t fmtSize = 16;
  uint16_t pcmFmt = 1;
  memcpy(hdr + 16, &fmtSize, 4);
  memcpy(hdr + 20, &pcmFmt, 2);
  memcpy(hdr + 22, &channels, 2);
  memcpy(hdr + 24, &sampleRate, 4);
  memcpy(hdr + 28, &byteRate, 4);
  memcpy(hdr + 32, &blockAlign, 2);
  memcpy(hdr + 34, &bits, 2);
  memcpy(hdr + 36, "data", 4);
  memcpy(hdr + 40, &dataSize, 4);
  f.seek(0);
  f.write(hdr, 44);
}

static void flushVoiceStageToSd() {
  if (!voiceFile || !voiceStageBuf || voiceStageLen == 0) return;
  size_t written = voiceFile.write(voiceStageBuf, voiceStageLen);
  voiceDataBytes += written;
  voiceStageLen = 0;
}

static void startVoiceRecording() {
  stopSdFilesAp();
  if (!sdMounted) {
    voiceStatusMsg = "No MicroSD card!";
    return;
  }
  if (!ensureAudioInit()) {
    voiceStatusMsg = "Audio init failed";
    return;
  }
  if (!SD_MMC.exists("/voice")) SD_MMC.mkdir("/voice");

  char path[32];
  int idx = 1;
  while (idx < 999) {
    snprintf(path, sizeof(path), "/voice/rec_%03d.wav", idx);
    if (!SD_MMC.exists(path)) break;
    idx++;
  }
  voiceFile = SD_MMC.open(path, FILE_WRITE);
  if (!voiceFile) {
    logEvent(("[VOICE] ERR SD open failed: " + String(path)).c_str());
    voiceStatusMsg = "SD write error";
    return;
  }
  writeWavHeader(voiceFile, 0, 16000);
  voiceDataBytes = 0;
  voiceStageLen  = 0;
  voiceStartMs   = millis();
  lastVoicePath  = path;
  voiceRecActive = true;
  voiceStatusMsg = String("REC ") + path;
  logEvent(("[VOICE] Recording started: " + lastVoicePath).c_str());
}

static void stopVoiceRecording() {
  if (!voiceRecActive) return;
  voiceRecActive = false;
  flushVoiceStageToSd();
  if (voiceFile) {
    writeWavHeader(voiceFile, voiceDataBytes, 16000);
    voiceFile.flush();
    voiceFile.close();
  }
  unsigned long secs = (millis() - voiceStartMs) / 1000;
  char msg[32];
  snprintf(msg, sizeof(msg), "Saved %lus (%luKB)", secs, static_cast<unsigned long>(voiceDataBytes / 1024));
  voiceStatusMsg = msg;
  logEvent(("[VOICE] Saved " + lastVoicePath + " (" + String(secs) + "s)").c_str());
  sleepAudioCodecs();
}

static void serviceVoiceRecording() {
  if (!voiceRecActive || !voiceFile) return;
  // Read 2KB stereo I2S DMA block (1024 mono bytes = 32ms) with ZERO loop delay!
  static int16_t rawStereo[1024];
  size_t got = audioI2s.readBytes(reinterpret_cast<char *>(rawStereo), sizeof(rawStereo));
  size_t frames = got / 4;
  if (frames == 0) return;

  if (voiceStageBuf) {
    if (voiceStageLen + frames * 2 > VOICE_STAGE_CAP) {
      flushVoiceStageToSd();
    }
    int16_t *dst = reinterpret_cast<int16_t *>(voiceStageBuf + voiceStageLen);
    for (size_t i = 0; i < frames; i++) {
      // Average L+R dual-mic channels for cleaner signal & lower noise floor
      int32_t mix = (static_cast<int32_t>(rawStereo[i * 2]) + static_cast<int32_t>(rawStereo[i * 2 + 1])) / 2;
      dst[i] = static_cast<int16_t>(mix);
    }
    voiceStageLen += frames * 2;
    if (voiceStageLen >= VOICE_STAGE_CAP - 1024) {
      flushVoiceStageToSd();
    }
  } else {
    static int16_t monoOut[512];
    for (size_t i = 0; i < frames; i++) {
      monoOut[i] = rawStereo[i * 2];
    }
    voiceDataBytes += voiceFile.write(reinterpret_cast<uint8_t *>(monoOut), frames * 2);
  }
}

static void playLastVoiceMemo() {
  if (!sdMounted || lastVoicePath.length() == 0 || !SD_MMC.exists(lastVoicePath)) {
    voiceStatusMsg = "No recording yet";
    return;
  }
  if (!ensureAudioInit()) return;
  File f = SD_MMC.open(lastVoicePath, FILE_READ);
  if (!f) return;
  f.seek(44);

  applySpeakerVolume(spkVolumePct);
  digitalWrite(PIN_PA_CTRL, HIGH);
  delay(25);

  static int16_t monoBuf[256];
  static int16_t stereoBuf[512];
  while (f.available()) {
    size_t n = f.read(reinterpret_cast<uint8_t *>(monoBuf), sizeof(monoBuf));
    size_t samples = n / 2;
    for (size_t i = 0; i < samples; i++) {
      // 3.5x digital gain boost with clean clamp to +/-32000 for loud voice playback
      int32_t boosted = (static_cast<int32_t>(monoBuf[i]) * 7) / 2;
      if (boosted > 32000) boosted = 32000;
      else if (boosted < -32000) boosted = -32000;
      int16_t s = static_cast<int16_t>(boosted);
      stereoBuf[i * 2]     = s;
      stereoBuf[i * 2 + 1] = s;
    }
    audioI2s.write(reinterpret_cast<uint8_t *>(stereoBuf), samples * 4);
  }
  f.close();
  digitalWrite(PIN_PA_CTRL, LOW);
  sleepAudioCodecs();
  voiceStatusMsg = "Playback done";
}

static void playSosSirenBurst() {
  if (!ensureAudioInit()) return;
  logEvent("[AUDIO] SOS Siren burst triggered");
  codecWriteReg(ES8311_ADDR, 0x32, 0xCA);  // Emergency siren gets extra +5.5dB punch!
  digitalWrite(PIN_PA_CTRL, HIGH);
  delay(15);
  static int16_t buf[256];
  float phase = 0.0f;
  for (int sweep = 0; sweep < 5; sweep++) {
    float freq = (sweep % 2 == 0) ? 1850.0f : 1150.0f;
    float step = 2.0f * 3.1415926f * freq / 16000.0f;
    for (int blk = 0; blk < 60; blk++) {
      for (int i = 0; i < 128; i++) {
        int16_t s = static_cast<int16_t>(sinf(phase) * 31500.0f);
        buf[i * 2] = s;
        buf[i * 2 + 1] = s;
        phase += step;
      }
      audioI2s.write(reinterpret_cast<uint8_t *>(buf), sizeof(buf));
    }
  }
  digitalWrite(PIN_PA_CTRL, LOW);
  sleepAudioCodecs();
  voiceStatusMsg = "SOS Siren burst OK";
}

static void drawVoicePage() {
  tft.fillScreen(C_BG);
  drawStatusHeader();

  if (sdFilesApActive) {
    tft.fillRoundRect(10, 36, 220, 140, 18, C_CARD);
    drawCenteredText("SD WIRELESS DRIVE", 120, 62, &FreeSansBold9pt7b, C_GOOGLE);
    drawCenteredText("Join Wi-Fi on phone/PC:", 120, 88, &FreeSans9pt7b, C_TEXT_DIM);
    drawCenteredText("DEADPHONE-FILES", 120, 116, &FreeSansBold9pt7b, C_OK);
    drawCenteredText("Open 192.168.4.1", 120, 144, &FreeSans9pt7b, C_CYAN);
    drawCenteredText("Play/Download WAV & CSV", 120, 166, &FreeSans9pt7b, C_TEXT_DIM);

    tft.fillRoundRect(20, 184, 200, 40, 20, C_SOS_DIM);
    tft.drawRoundRect(20, 184, 200, 40, 20, C_SOS);
    drawCenteredText("STOP FILE SERVER", 120, 210, &FreeSansBold9pt7b, C_WHITE);
    drawTileDots(3, C_GOOGLE);
    flushDisplay();
    return;
  }

  // Status Card (y = 33..91, One UI Squircle r = 16)
  tft.fillRoundRect(10, 33, 220, 58, 16, C_CARD);
  tft.drawRoundRect(10, 33, 220, 58, 16, voiceRecActive ? C_SOS : C_BORDER);
  if (voiceRecActive) {
    unsigned long secs = (millis() - voiceStartMs) / 1000;
    char tBuf[20];
    snprintf(tBuf, sizeof(tBuf), "REC  %02lu:%02lu", secs / 60, secs % 60);
    tft.fillCircle(42, 56, 7, C_SOS);
    drawCenteredText(tBuf, 130, 62, &FreeSansBold12pt7b, C_SOS);
    drawCenteredText("16kHz PSRAM -> SD WAV", 120, 82, &FreeSans9pt7b, C_TEXT_DIM);
  } else {
    drawCenteredText("VOICE MEMOS", 120, 57, &FreeSansBold12pt7b, C_WHITE);
    drawCenteredText(voiceStatusMsg.c_str(), 120, 80, &FreeSans9pt7b, C_CYAN);
  }

  // Primary Action Pill: [ RECORD MEMO ] / [ STOP & SAVE ] (y = 97..147, 220x50px)
  tft.fillRoundRect(10, 97, 220, 50, 24, voiceRecActive ? C_SOS : C_SOS_DIM);
  tft.drawRoundRect(10, 97, 220, 50, 24, C_SOS);
  drawCenteredText(voiceRecActive ? "STOP & SAVE" : "RECORD MEMO", 120, 128, &FreeSansBold12pt7b, C_WHITE);

  // Speaker Volume Pill Strip: [ - ]  VOL XX%  [ + ] (y = 153..177)
  tft.fillRoundRect(10, 153, 52, 24, 12, C_CARD);
  drawCenteredText("-", 36, 170, &FreeSansBold12pt7b, C_WHITE);

  char vBuf[16];
  snprintf(vBuf, sizeof(vBuf), "VOL %u%%", spkVolumePct);
  drawCenteredText(vBuf, 120, 170, &FreeSansBold9pt7b, C_CYAN);

  tft.fillRoundRect(178, 153, 52, 24, 12, C_CARD);
  drawCenteredText("+", 204, 170, &FreeSansBold12pt7b, C_WHITE);

  // Bottom 3 Crisp One UI Pills: [ PLAY ] [ SIREN ] [ FILES ] (y = 183..225)
  tft.fillRoundRect(10, 183, 68, 42, 18, C_CARD);
  tft.drawRoundRect(10, 183, 68, 42, 18, C_OK_DIM);
  drawCenteredText("PLAY", 44, 210, &FreeSansBold9pt7b, C_OK);

  tft.fillRoundRect(86, 183, 68, 42, 18, C_CARD);
  tft.drawRoundRect(86, 183, 68, 42, 18, C_IDLE_DIM);
  drawCenteredText("SIREN", 120, 210, &FreeSansBold9pt7b, C_IDLE);

  tft.fillRoundRect(162, 183, 68, 42, 18, C_GOOGLE);
  drawCenteredText("FILES", 196, 210, &FreeSansBold9pt7b, C_WHITE);

  drawTileDots(3, C_SOS);
  flushDisplay();
}

static void handleVoiceTouch(int16_t tx, int16_t ty) {
  if (sdFilesApActive) {
    if (ty >= 180) {
      stopSdFilesAp();
      drawVoicePage();
    }
    return;
  }

  if (ty >= 95 && ty <= 149) {
    if (voiceRecActive) stopVoiceRecording();
    else startVoiceRecording();
    drawVoicePage();
  } else if (ty >= 151 && ty <= 179 && !voiceRecActive) {
    if (tx < 80) {
      spkVolumePct = (spkVolumePct > 30) ? (spkVolumePct - 10) : 20;
    } else if (tx > 160) {
      spkVolumePct = (spkVolumePct < 90) ? (spkVolumePct + 10) : 100;
    } else {
      return;
    }
    prefs.putUChar("spkvol", spkVolumePct);
    applySpeakerVolume(spkVolumePct);
    drawVoicePage();
  } else if (ty >= 181 && ty <= 228 && !voiceRecActive) {
    if (tx < 82) {
      voiceStatusMsg = "Playing...";
      drawVoicePage();
      playLastVoiceMemo();
      drawVoicePage();
    } else if (tx < 158) {
      voiceStatusMsg = "SOS SIREN!";
      drawVoicePage();
      playSosSirenBurst();
      drawVoicePage();
    } else {
      startSdFilesAp();
      drawVoicePage();
    }
  }
}
