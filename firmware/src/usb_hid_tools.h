#pragma once
// Native USB-C Composite HID Keyboard (2FA Auto-Typer) + Media/PC Macro Pad
// Requires -DARDUINO_USB_MODE=0 (USB-OTG TinyUSB) in platformio.ini.

#include <USB.h>
#include <USBHIDKeyboard.h>
#include <USBHIDConsumerControl.h>

static USBHIDKeyboard        usbKeyboard;
static USBHIDConsumerControl usbMedia;
static bool                  usbHidStarted = false;
static String                macroToast    = "";
static unsigned long         macroToastEnd = 0;

static void initUsbHid() {
  if (usbHidStarted) return;
  usbKeyboard.begin();
  usbMedia.begin();
  USB.begin();
  usbHidStarted = true;
}

static void typeTotpOverUsb(uint32_t code) {
  if (!usbHidStarted) initUsbHid();
  char buf[8];
  snprintf(buf, sizeof(buf), "%06lu", static_cast<unsigned long>(code));
  usbKeyboard.print(buf);
  delay(40);
  usbKeyboard.write(KEY_RETURN);
  Serial.printf("[USB-HID] Auto-typed 6-digit 2FA code + Enter!\n");
}

static void showMacroFeedback(const char *msg) {
  macroToast = msg;
  macroToastEnd = millis() + 900;
}

static void drawMacrosPage() {
  tft.fillScreen(C_BG);
  drawStatusHeader();

  // Header pill (y = 33..55)
  tft.fillRoundRect(10, 33, 220, 22, 11, C_CARD);
  if (macroToast.length() > 0 && millis() < macroToastEnd) {
    drawCenteredText(macroToast.c_str(), 120, 49, &FreeSansBold9pt7b, C_OK);
  } else {
    drawCenteredText("USB-C MACRO PAD", 120, 49, &FreeSansBold9pt7b, C_GOOGLE);
  }

  // 2x2 BIG One UI Squircle Macro Buttons (106x58px, r = 18)
  struct MacroBtn { int x; int y; const char *lbl; const char *sub; uint16_t col; uint16_t dim; };
  MacroBtn btns[4] = {
    {  10,  62, "PLAY",  "PAUSE",   C_OK,     C_OK_DIM   },
    { 124,  62, "NEXT",  "TRACK",   C_CYAN,   C_CYAN_DIM },
    {  10, 126, "MUTE",  "AUDIO",   C_IDLE,   C_IDLE_DIM },
    { 124, 126, "LOCK",  "WIN + L", C_SOS,    C_SOS_DIM  },
  };
  for (int i = 0; i < 4; i++) {
    tft.fillRoundRect(btns[i].x, btns[i].y, 106, 58, 18, C_CARD);
    tft.drawRoundRect(btns[i].x, btns[i].y, 106, 58, 18, btns[i].dim);
    drawCenteredText(btns[i].lbl, btns[i].x + 53, btns[i].y + 29, &FreeSansBold12pt7b, btns[i].col);
    drawCenteredText(btns[i].sub, btns[i].x + 53, btns[i].y + 48, &FreeSans9pt7b, C_TEXT_DIM);
  }

  // Bottom Volume Pill Row: [ VOL - ] | [ VOL + ] (y = 190..224)
  tft.fillRoundRect(10, 190, 106, 34, 17, C_CARD);
  tft.drawRoundRect(10, 190, 106, 34, 17, C_BORDER);
  drawCenteredText("VOL -", 63, 213, &FreeSansBold9pt7b, C_WHITE);

  tft.fillRoundRect(124, 190, 106, 34, 17, C_CARD);
  tft.drawRoundRect(124, 190, 106, 34, 17, C_BORDER);
  drawCenteredText("VOL +", 177, 213, &FreeSansBold9pt7b, C_WHITE);

  drawTileDots(4, C_GOOGLE);
  flushDisplay();
}

static void handleMacrosTouch(int16_t tx, int16_t ty) {
  if (!usbHidStarted) initUsbHid();
  if (ty >= 60 && ty <= 122) {
    if (tx < 120) {
      usbMedia.press(CONSUMER_CONTROL_PLAY_PAUSE);
      delay(40);
      usbMedia.release();
      showMacroFeedback("PLAY / PAUSE SENT");
    } else {
      usbMedia.press(CONSUMER_CONTROL_SCAN_NEXT);
      delay(40);
      usbMedia.release();
      showMacroFeedback("NEXT TRACK SENT");
    }
  } else if (ty >= 124 && ty <= 186) {
    if (tx < 120) {
      usbMedia.press(CONSUMER_CONTROL_MUTE);
      delay(40);
      usbMedia.release();
      showMacroFeedback("MUTE TOGGLED");
    } else {
      usbKeyboard.press(KEY_LEFT_GUI);
      usbKeyboard.press('l');
      delay(80);
      usbKeyboard.releaseAll();
      showMacroFeedback("PC LOCKED (WIN+L)");
    }
  } else if (ty >= 188 && ty <= 228) {
    if (tx < 120) {
      usbMedia.press(CONSUMER_CONTROL_VOLUME_DECREMENT);
      delay(40);
      usbMedia.release();
      showMacroFeedback("VOLUME DOWN");
    } else {
      usbMedia.press(CONSUMER_CONTROL_VOLUME_INCREMENT);
      delay(40);
      usbMedia.release();
      showMacroFeedback("VOLUME UP");
    }
  }
  drawMacrosPage();
}
