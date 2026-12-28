# deadphone-sos

Pocketable, zero-SIM, dead-phone SOS & everyday-carry (EDC) personal beacon built on the **Waveshare ESP32-S3-Touch-LCD-1.54** (16MB Flash, 8MB PSRAM, 240×240 IPS Touch, 6-axis IMU, Dual Mic + Speaker, MicroSD, Battery).

When your phone dies or has no service, turn on the box, tap **`OK`** or **`SOS`**, and nearby Android phones (plus any open/saved Wi-Fi) silently relay your live status + Google Maps location to your family's email—with **zero SIM card, zero monthly fees, and zero apps for your family to install**.

---

## Architecture

```text
[Waveshare ESP32-S3-Touch-LCD-1.54]
   ├── (Instant ~2s path)  Saved / Open Public Wi-Fi ──► Direct Gmail SMTP Alert
   └── (Zero-Wi-Fi path)   Google Find Hub FMDN BLE (20-30ms SOS / 100-200ms OK)
                              │  (+ Apple Find My slot ready via ENABLE_APPLE_BEACON)
                              ▼
                   [Nearby Android Phones] ──► [Google Find Hub Network]
                                                        │
                                                        ▼
                                       [24/7 Cloud Watcher (Azure for Students VM)]
                                          (cloud-watcher/google_watcher.py)
                                                        │
                                                        ▼
                                     [Gmail SMTP Alert + Google Maps Link]
                                        (Zero extra apps needed for family!)
```

---

## Implemented Features

- **Dual-Network BLE Beacon (Google Find Hub + Apple Find My, 50/50 5s time-slicing):**
  - Alternates every 5 seconds between **Google Find Hub (`0xFEAA`)** (`OK` `C2:D1:E2:00:00:01` / `SOS` `C2:D1:E2:00:00:02`) and **Apple Find My (`0x004C`)** (`OK` / `SOS` OpenHaystack keys), catching both passing Android phones and every nearby iPhone/iPad/Mac.
  - Dynamic TX power scaling: **`OK`** runs at `+9 dBm` (`100–200ms`) for all-day battery life; **`SOS`** boosts to max ESP32-S3 **`+20 dBm` (100 mW)** (`20–30ms`) for ~3× range and strong pocket/wall penetration.
  - Field-tested with **39s–2.5 min** end-to-end crowdsourced `SOS` email delivery.
- **Instant + Periodic Open Public Wi-Fi SMTP Fallback:**
  - When **`SOS`** is triggered (and automatically every **3 minutes** while in `SOS`), checks any saved Wi-Fi networks in gitignored `keys/wifi_secrets.h` and up to 3 strongest open public Wi-Fis, verifying real SMTP delivery per network before resuming Dual BLE.
- **One UI 8 Watch–Inspired 9-Tile Carousel UI (`ST7789` @ 80 MHz SPI + 8 MB PSRAM 60 FPS Slide Engine + `CST816`):**
  - True pitch-black AMOLED theme with soft charcoal squircle cards (`18–26 px` radius), live digital watch clock in the top bar, subtle breathing radio pulse animation, and **60 FPS ease-out horizontal slide transitions** powered by PSRAM double-buffering across 9 human-finger-sized Tiles:
    `Beacon` ↔ `Desk AI` ↔ `Spotify` ↔ `Voice` ↔ `Macros` ↔ `ICE` ↔ `Radar` ↔ `2FA` ↔ `Settings`.
  - **One-handed navigation:** Swipe Left/Right anywhere on screen **OR** short-press the physical **Left (`GPIO 0`) / Right (`GPIO 4`)** side buttons to glide between Tiles! Holding Left/Right `0.6s` still triggers instant `OK` / `SOS` from any screen (even locked).
  - **4-Mode Control (`OK` / `TAG` / `IDLE` / `SOS`):**
    - **`OK`** (`100–200ms`, `+9 dBm`), **`SOS`** (`20–30ms`, `+20 dBm` max range), **`TAG`** (true **2–3+ day Deep-Sleep Duty-Cycled Keychain Tracker**: when unplugged & screen sleeps, runs headless `3.6s` Google + Apple BLE bursts at `80 MHz` followed by `16s` `~30 µA` deep sleep, waking instantly on `PWR` and logging battery heartbeats every ~10 min), and **`IDLE`** (stops BLE completely without powering off).
  - **Emergency Info (ICE) Card + `SOS` Captive Portal Wi-Fi Beacon:**
    - Zero-PIN 1-tap **`ICE`** button right on the Lock Screen (accessible even while locked!) and Dashboard showing **ICE Contacts** (Tab 1) and **Blood Type / Medical Conditions / Allergies / Full Address** (Tab 2), loaded from local gitignored `keys/ice_secrets.h` (template in `firmware/ice_secrets.example.h`).
    - 1-tap **`HELP AP`** toggle spins up an open `+20 dBm` Wi-Fi Captive Portal (`SOS-NEED-HELP-OPEN-ME`, ~100m range) that auto-opens a mobile emergency webpage on any passerby's phone with clickable `tel:` Call buttons for your family.
  - **PIN-Locked Offline 2FA / TOTP Authenticator (RFC 6238):**
    - Accessible via **`SETUP → 2FA`** behind a 4-digit touchscreen PIN keypad (`PAGE_PIN`).
    - Pure-C HMAC-SHA1 (`mbedtls`) TOTP generator displays live 6-digit codes + 30-second countdown bar + `PREV` / `NEXT` account switcher, 100% compatible with Google Authenticator Base32 secrets stored in local gitignored `keys/totp_secrets.h` (template in `firmware/totp_secrets.example.h`).
    - **Zero-Internet Universal Auto-Sync + 5% Clock-Reserve Deep Sleep:** Opening `HELP AP` (`SOS-NEED-HELP-OPEN-ME`) from *any* phone, iPad, or laptop silently beams exact UTC via `/sync?t=...` with zero apps or internet (USB `python tools/sync_time.py` also supported). If battery drains to `≤ 5%` while unplugged, the ESP32-S3 automatically stops BLE/LCD and enters **`~15–20 µA` Deep Sleep** (latching `BAT_EN` HIGH via RTC GPIO hold) to keep the UTC clock alive for weeks until recharged.
  - **Pocket Wi-Fi Spotify Remote (`SETUP → MUSIC`):**
    - Connects on-demand to the strongest saved 2.4 GHz Wi-Fi in gitignored `keys/wifi_secrets.h` (and turns Wi-Fi back off automatically on `BACK` or screen sleep to preserve battery).
    - **Now Playing:** Live track title, artist, progress bar, active device name, `<<` / `PLAY-PAUSE` / `>>`, and `V-` / `V+` volume controls.
    - **Device Switcher (`DEV`):** Lists active Spotify Connect devices (phone, laptop, iPad) and transfers/starts playback with 1 tap.
    - **Library & Playlists (`LIB`):** Browse **Liked Songs** or your **Playlists**, tap `PLAY ALL` or scroll and tap any individual track to start playing it straight on your phone or laptop. OAuth credentials stored locally in gitignored `keys/spotify_secrets.h` (generated via `python tools/spotify_auth.py`).
  - **Always-On Desk Companion Continuous Voice AI (`Groq Whisper` + `Gemini 2.5 Flash` + Live GPS Weather + Neural TTS, Tile 2):**
    - Expressive animated One UI glowing eyes that blink and react live to your voice; **auto-sleep & auto-lock pause automatically** while on the AI Tile (resuming immediately when you switch to any other tile).
    - **Pinpoint Hands-Free Vocal VAD:** `ES7210` dual-mic array (`+27 dB` clean headroom) with an on-device ~380 Hz vocal high-pass filter (strips AC/PC fan hum), asymmetric anti-runaway noise floor, and a **0.6s PSRAM pre-roll ring buffer** so the first syllable is never cut off.
    - **Edge-to-Cloud Audio Pipeline (`/ai_chat`):** Streams 16 kHz WAV to the Azure VM → `ffmpeg` spectral denoise (`afftdn`) + dynamic leveling (`dynaudnorm`) → **Groq `whisper-large-v3-turbo` STT** (with exact multi-turn transcript memory) → **Gemini 2.5 Flash** (auto-injected with live beacon GPS area via OpenStreetMap Nominatim + real-time weather/rain forecast via Open-Meteo + local time) → **Microsoft Neural TTS** (`edge-tts`) with micro-speaker vocal EQ (`280 Hz` HPF + `2.8 kHz` clarity boost).
    - **Distance-Adaptive Speaker Volume:** Measures your average speech RMS per turn and automatically scales ES8311 DAC output inversely (`45%` when close up → `100%` when across the room), with clean unity-centered DAC gain (`0x84–0xC4`) for zero clipping.
  - **Pocket Offline Voice Recorder + Loud SOS Siren + Wireless SD File Browser (`ES7210` + `ES8311` + `DEADPHONE-FILES`, Tile 4):**
    - 1-tap **`RECORD MEMO`** streams 16 kHz 16-bit dual-mic mono `.wav` voice memos via a 16 KB PSRAM buffer (zero dropped samples!) directly to `/voice/rec_XXX.wav` on your 32 GB MicroSD card, with **`PLAY`** speaker playback and a loud **`SIREN`** emergency burst.
    - 1-tap **`FILES`** spins up **`DEADPHONE-FILES`** (`192.168.4.1`) so you can play `.wav` recordings in your browser, download `/deadphone_log.csv` or voice memos, or delete files wirelessly from any phone, iPad, or laptop.
  - **USB-C 2FA Auto-Typer + PC Macro Pad (`USBHIDKeyboard` + `USBHIDConsumerControl`, Tile 4 & Tile 7):**
    - Tap the big 6-digit code card on your **2FA Tile** while plugged into any laptop over USB-C to auto-type the 6-digit TOTP code + Enter like a hardware YubiKey.
    - Dedicated **USB-C Macro Pad Tile** with big One UI squircle buttons for **Play/Pause, Next Track, Mute, Lock PC (`Win+L`), and Vol-/Vol+**.
  - **Nearby Wi-Fi Selector + Phone-Assisted Setup Portal (`Settings → WI-FI NETWORKS`):**
    - Scans nearby 2.4 GHz networks (`SSID`, RSSI, `OPEN`/`SAVED`/`LOCK` badges) — tap any Open or Saved network to connect & NTP-sync immediately.
    - Tap **`+PHONE`** (or tap any locked network) to spin up `DEADPHONE-WIFI-SETUP` (`192.168.4.1` captive portal) so you can type any Wi-Fi password on your phone's full keyboard and persist up to 10 custom networks permanently in NVS (automatically shared across Spotify Remote, 2FA NTP Sync, and Instant Wi-Fi SOS).
  - **Charging Detection & Vector Lightning Bolt:** Combines ETA6098 `CHG_STAT` (`GPIO 3`), USB CDC, and voltage-rise detection to display an amber ⚡ lightning bolt in the header and `CHARGING` badge on the Lock Screen.
  - **Interactive Slide-to-Unlock Lock Screen:** Drag the glowing thumb knob across the bottom track to unlock after waking with `PWR` (toggleable in `SETUP` & persisted in NVS alongside PWM brightness and Auto-Off timer); physical `OK` / `SOS` side buttons still work with a `600ms` hold even while locked.
- **Live Signal Radar Screen (2×2 Metric Cards):**
  - 1-tap **`RADAR`** dashboard showing **BLE Total**, **Best RSSI**, **Android / iOS counts**, **Open / Total Wi-Fi APs**, and a **Relay Coverage badge (`STRONG` / `FAIR` / `LOW`)**; automatically pauses & resumes BLE around scans.
- **End-to-End Soak-Test Telemetry (Crash-Safe MicroSD CSV + 25 MB Azure Rotating Log):**
  - **ESP32 MicroSD (`/deadphone_log.csv`):** Mounts the onboard 4-bit **SD_MMC slot** (`CLK=16, CMD=15, D0=17, D1=18, D2=13, D3=14`) on boot and records exact `esp_reset_reason()`, free heap/PSRAM KB, physical button presses, 2FA unlocks/HID auto-types, AI turn latencies/RMS/auto-vol/HTTP errors, Spotify/Wi-Fi/audio errors, and 10-minute battery & memory health heartbeats with immediate `flush()` + `close()` so logs survive 0% battery cutoffs and reboots.
  - **Azure VM Rotating Log + Live Viewer (`keys/azure_events.log` + `/logs?token=...`):** Persists all Google/Apple polls, SMTP alerts, Groq STT transcripts, Gemini timings, and exceptions across 5 × 5 MB rotating files with a token-protected auto-refreshing dark-mode web viewer and download button.
- **24/7 Dual-Network Cloud Hosting (Microsoft Azure for Students — True Always-On VM):**
  - Runs `google_watcher.py` as a `systemd` service (`deadphone-watcher.service`) on an Ubuntu 24.04 `Standard_B2ats_v2` VM (free tier eligible, zero credit card, never sleeps), polling **Google Find Hub every 60s** and **Apple Find My every 5 minutes** (single gentle batched request via local `christld/macless-haystack` CoreADI container on `127.0.0.1:6176` — no Mac required and Apple-account-safe).
  - **Private Live Keychain Map (`MAP_PORT=8080` + `MAP_TOKEN`):** Persists the last 40 decrypted Google + Apple GPS pings in `keys/location_history.json` and serves a token-protected dark-mode mobile Leaflet map (`/?token=...`) with accuracy circles, recent trail, auto-refresh, and 1-tap *Open in Google Maps* (installable to your phone Home Screen as a PWA).
  - Persistent `keys/google_state.json`, direct Gmail SMTP (plus optional `EMAIL_WEBHOOK_URL` HTTPS fallback), and `TZ=Asia/Kuala_Lumpur`.
  - Root `Dockerfile` and manual `.github/workflows/google-watcher.yml` remain available as portable backups.

---

## Hardware Pinout (`Waveshare ESP32-S3-Touch-LCD-1.54`)

| Function | GPIO / I2C | Notes |
| :--- | :--- | :--- |
| **Battery Latch (`BAT_EN`)** | `GPIO 2` | Held `HIGH` on boot so box stays alive on battery; set `LOW` on 3s Power hold |
| **Battery ADC (`BAT_ADC`)** | `GPIO 1` | 1:2 voltage divider (`raw_mV * 3` → `3500–4180mV` = `0–100%`) |
| **Side Buttons** | `GPIO 0` (`OK`), `GPIO 4` (`SOS`), `GPIO 5` (`PWR`) | Active `LOW`; `OK`/`SOS` require `600ms` hold; `PWR` hold `3s` powers off |
| **ST7789 LCD (SPI)** | `SCLK=38`, `MOSI=39`, `RST=40`, `DC=45`, `CS=21`, `BL=46` | 240×240 IPS, backlight auto-dims to save battery |
| **CST816 Touch (I2C)** | `SDA=42`, `SCL=41`, `RST=47`, `INT=48` (`0x15`) | 180° rotated (`239 - x`, `239 - y`) |
| **MicroSD (`SD_MMC` 4-bit)** | `CLK=16`, `CMD=15`, `D0=17`, `D1=18`, `D2=13`, `D3=14` | Full-time crash-safe `/deadphone_log.csv` append logging |
| **Other I2C Peripherals** | `0x18` (`ES8311`), `0x40` (`ES7210`), `0x6B` (`QMI8658`) | Speaker, dual mic, and 6-axis IMU on shared `SDA=42 / SCL=41` bus |

---

## Controls & Serial Debug Commands (`115200` baud)

- **Touchscreen:** Tap **`OK`**, **`SOS`**, or **`SIGNAL RADAR`** (`SCAN` / `BACK`).
- **Physical Buttons:** Hold **`OK` (left)** or **`SOS` (right)** for `0.6s`; short-press **`PWR`** to toggle screen; hold **`PWR` 3s** to power off completely.
- **USB Serial Commands:**
  - `L` — Dump persistent internal LittleFS event log (`/events.log`)
  - `S` — Print MicroSD card status & tail of `/deadphone_log.csv`
  - `C` — Clear internal event log
  - `B` — Print live raw `BAT_ADC` millivolts & calibrated percentage
  - `R` — Run Live Signal Radar scan
  - `T` — Scan I2C bus (`SDA=42, SCL=41`)

---

## Repository Layout

```text
deadphone-sos/
├── firmware/
│   ├── platformio.ini             # ESP32-S3 PlatformIO config (Arduino 4.x + Adafruit GFX/ST7789)
│   ├── src/main.cpp               # Dual-network BLE, Wi-Fi SMTP fallback, Touch UI, Radar, SD/LittleFS log
│   ├── src/wifi_manager.h         # Nearby 2.4GHz Wi-Fi scanner + Phone Setup Portal (NVS-persisted)
│   ├── src/spotify_remote.h       # On-demand Wi-Fi Spotify Remote (Now Playing, Devices, Playlists, Liked Songs)
│   ├── src/usb_hid_tools.h        # Composite USB-C HID Keyboard (2FA Auto-Typer) & PC Macro Pad
│   ├── src/sd_file_server.h       # Wireless SD Card File Browser (DEADPHONE-FILES @ 192.168.4.1)
│   ├── src/voice_recorder.h       # ES7210 dual-mic WAV recorder (16KB PSRAM buffer) + ES8311 playback & siren
│   ├── src/voice_ai.h             # Always-on Desk Companion continuous hands-free Voice AI (far-field VAD)
│   ├── ai_secrets.example.h       # Template for optional keys/ai_secrets.h (Azure VM AI endpoint & token)
│   ├── wifi_secrets.example.h     # Template for optional keys/wifi_secrets.h
│   ├── ice_secrets.example.h      # Template for optional keys/ice_secrets.h (personal ICE card)
│   ├── totp_secrets.example.h     # Template for optional keys/totp_secrets.h (2FA PIN & Base32 keys)
│   └── spotify_secrets.example.h  # Template for optional keys/spotify_secrets.h (Spotify Web API OAuth)
├── tools/
│   ├── sync_time.py               # 1-second USB UTC clock sync for offline 2FA / TOTP
│   └── spotify_auth.py            # One-time local Spotify OAuth helper -> keys/spotify_secrets.h
├── cloud-watcher/
│   ├── google_watcher.py          # Google Find Hub + Apple Find My + Live Map + /ai_chat HTTP server
│   ├── ai_voice.py                # Gemini 2.5 Flash + Google Search + edge-tts 16kHz PCM voice backend
│   ├── watcher.py                 # Apple Find My (FindMy.py) -> Gmail SMTP watcher + --login / --test-email
│   ├── omni_watcher.py            # Unified Google + Apple watcher
│   ├── generate_keys.py           # OpenHaystack / FindMy.py OK & SOS key generator
│   └── requirements.txt           # Python dependencies
├── Dockerfile                     # Render.com 24/7 Free Tier container (Python 3.12 + GoogleFindMyTools)
├── .github/workflows/
│   └── google-watcher.yml         # Manual-trigger GitHub Actions cloud watcher backup
├── keys/                          # LOCAL ONLY (gitignored!) — EIDs, Wi-Fi creds, tokens, state
├── backups/                       # LOCAL ONLY (gitignored!) — stock 16MB flash dump
├── vendor/                        # LOCAL ONLY (gitignored!) — GoogleFindMyTools checkout
├── .env.example                   # Template for local SMTP & watcher settings
└── .gitignore                     # Protects all keys, backups, tokens, vendor, .pio, and binaries
```

---

## Quick Start

### 1. Local Python Watcher (Google Find Hub + Gmail SMTP)
```powershell
python -m venv .venv
.\.venv\Scripts\Activate.ps1
pip install -r cloud-watcher/requirements.txt

# Clone GoogleFindMyTools (with FCM base64 padding fix) into gitignored vendor/
git clone --depth 1 --branch fix/fcm-b64-padding https://github.com/ahmednaeem786/GoogleFindMyTools.git vendor/GoogleFindMyTools
pip install -r vendor/GoogleFindMyTools/requirements.txt

# Configure .env (copy .env.example -> .env) and verify Gmail SMTP
python cloud-watcher/watcher.py --test-email

# Register OK & SOS trackers once, save EIDs into keys/google_eids.h, then run:
python cloud-watcher/google_watcher.py
```

### 2. Flash Firmware (`PlatformIO`)
```powershell
pio run -d firmware -t upload --upload-port COM8
```

### 3. 24/7 Cloud Hosting (Microsoft Azure for Students — Zero Credit Card, Never Sleeps)
1. Provision an **Ubuntu 24.04 LTS** `Standard_B2ats_v2` VM (750 hrs/mo free eligible) in an allowed Asia-Pacific region (`Indonesia Central` / `East Asia`).
2. Upload `cloud-watcher/`, `.env`, and `vendor/GoogleFindMyTools/Auth/secrets.json` via `scp`, clone `ahmednaeem786/GoogleFindMyTools` (`fix/fcm-b64-padding`), install requirements in `.venv`, and run `cloud-watcher/google_watcher.py` under `systemd` (`Restart=always`, `TZ=Asia/Kuala_Lumpur`).
3. *(Optional Docker backup)* Root `Dockerfile` also supports deploying on any container host using `GOOGLE_SECRETS_JSON`, `EMAIL_WEBHOOK_URL`, `EMAIL_WEBHOOK_SECRET`, `ALERT_RECIPIENTS`, and `POLL_INTERVAL_SECONDS=60`.

---

## Roadmap

- [x] **Pocket USB-C Composite HID** — YubiKey-style 2FA Auto-Typer + PC Macro Pad
- [x] **Offline Voice Recorder + Wireless SD File Browser** — `ES7210`/`ES8311` WAV memos + `DEADPHONE-FILES` web drive
- [x] **Always-On Desk Companion Continuous Voice AI** — Groq Whisper + Gemini 2.5 Flash + live GPS weather + distance-adaptive speaker volume
- [x] **End-to-End Soak-Test Telemetry** — crash-safe MicroSD CSV + 25 MB Azure rotating log viewer
- [x] **Smart Power Management & Software BMS** — power down `ES8311`/`ES7210` codecs when idle, 80 MHz CPU scaling + `ST7789` `SLPIN` across all screen-off modes, 2-min low-bat wake grace window, and `8×` smoothed battery ADC
- [x] **ESP-SR Dual-Mic Beamforming + WebRTC Spectral VAD + Hardware AGC** — runs Espressif's `esp_afe_sr` audio front-end (`MM` dual-mic BSS, noise suppression, spectral human-speech VAD with built-in pre-roll cache, and +15 dB far-field AGC) on Core 0 alongside live-synced streaming TTS & tap-to-interrupt

---

## Security Notice

All sensitive credentials (`keys/`, `backups/`, `vendor/`, `.env`, `*.bin`) are strictly gitignored and never committed. Copy the provided `*.example.h` and `.env.example` templates locally when deploying your own instance.
