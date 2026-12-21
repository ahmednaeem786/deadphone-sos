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
                                       [24/7 Cloud Watcher (Render.com Free)]
                                          (cloud-watcher/google_watcher.py)
                                                        │
                                                        ▼
                                     [Gmail SMTP Alert + Google Maps Link]
                                        (Zero extra apps needed for family!)
```

---

## Implemented Features

- **Google Find Hub (FMDN) BLE Beacon (`100%` airtime):**
  - Distinct spec-compliant static random BLE MACs and dynamic TX power for **`OK`** (`C2:D1:E2:00:00:01`, `100–200ms`, `+9 dBm`) and **`SOS`** (`C2:D1:E2:00:00:02`, `20–30ms`, max ESP32-S3 TX **`+20 dBm` / 100 mW**) so Android never caches `OK` over `SOS` and `SOS` reaches ~3× farther.
  - Field-tested with **1–2.5 min** end-to-end crowdsourced `SOS` email delivery.
- **Instant Saved + Open Public Wi-Fi SMTP Fallback:**
  - When **`SOS`** is triggered, checks any saved Wi-Fi networks in gitignored `keys/wifi_secrets.h` and up to 3 strongest open public Wi-Fis, verifying real SMTP delivery per network before falling back to BLE.
- **1.54" 240×240 Color Touch UI (`ST7789` + `CST816`):**
  - Big green **`OK`** and red **`SOS`** touch buttons, live active mode banner, calibrated **Battery %** header (`1:2` divider on `GPIO 1`), **PWM Brightness + Auto-Off Settings page (`SETUP`)** persisted in NVS (defaults to comfortable 35%), and **Power-button-only wake** so keys/pocket fabric never trigger accidental touches.
  - **600ms hold-to-switch** on physical `OK` / `SOS` side buttons to prevent accidental pocket bumps.
- **Live Signal Radar Screen:**
  - 1-tap **`SIGNAL RADAR`** page showing nearby **BLE Total**, **Android/Samsung**, **Apple/iOS**, **Open / Total Wi-Fi APs**, **Best RSSI**, and a **Relay Coverage rating (`STRONG` / `FAIR` / `LOW`)**.
  - Automatically pauses & resumes BLE advertising around scans and logs snapshots.
- **Persistent LittleFS Event Log (`/events.log`):**
  - Records every boot, mode change, radar snapshot, and 10-minute battery heartbeat across reboots/unplugs.
- **24/7 Cloud Hosting (Render.com Free Tier + `cron-job.org` Keep-Alive):**
  - Root `Dockerfile` deploys `google_watcher.py` on Render.com (zero credit card) polling every **60 seconds**, with a built-in `/health` HTTP endpoint (kept awake 24/7 by a free 10-min `cron-job.org` ping), `GOOGLE_SECRETS_JSON` env-var injection, and a 15-minute fresh-boot stale-alert guard so container restarts never re-email old pings.
  - `.github/workflows/google-watcher.yml` remains available for manual `workflow_dispatch` runs (cron disabled to avoid FCM collisions).
- **Apple Find My Dual-Network Support (Ready):**
  - Full Apple Offline Finding (`0x004C`) advertising slot + `omni_watcher.py` implemented and verified over BLE (`ENABLE_APPLE_BEACON 0` until upstream Anisette patches Apple's `-29003` provisioning check).

---

## Hardware Pinout (`Waveshare ESP32-S3-Touch-LCD-1.54`)

| Function | GPIO / I2C | Notes |
| :--- | :--- | :--- |
| **Battery Latch (`BAT_EN`)** | `GPIO 2` | Held `HIGH` on boot so box stays alive on battery; set `LOW` on 3s Power hold |
| **Battery ADC (`BAT_ADC`)** | `GPIO 1` | 1:2 voltage divider (`raw_mV * 3` → `3300–4180mV` = `0–100%`) |
| **Side Buttons** | `GPIO 0` (`OK`), `GPIO 4` (`SOS`), `GPIO 5` (`PWR`) | Active `LOW`; `OK`/`SOS` require `600ms` hold; `PWR` hold `3s` powers off |
| **ST7789 LCD (SPI)** | `SCLK=38`, `MOSI=39`, `RST=40`, `DC=45`, `CS=21`, `BL=46` | 240×240 IPS, backlight auto-dims to save battery |
| **CST816 Touch (I2C)** | `SDA=42`, `SCL=41`, `RST=47`, `INT=48` (`0x15`) | 180° rotated (`239 - x`, `239 - y`) |
| **Other I2C Peripherals** | `0x18` (`ES8311`), `0x40` (`ES7210`), `0x6B` (`QMI8658`) | Speaker, dual mic, and 6-axis IMU on shared `SDA=42 / SCL=41` bus |

---

## Controls & Serial Debug Commands (`115200` baud)

- **Touchscreen:** Tap **`OK`**, **`SOS`**, or **`SIGNAL RADAR`** (`SCAN` / `BACK`).
- **Physical Buttons:** Hold **`OK` (left)** or **`SOS` (right)** for `0.6s`; short-press **`PWR`** to toggle screen; hold **`PWR` 3s** to power off completely.
- **USB Serial Commands:**
  - `L` — Dump persistent LittleFS event log (`/events.log`)
  - `C` — Clear event log
  - `B` — Print live raw `BAT_ADC` millivolts & calibrated percentage
  - `R` — Run Live Signal Radar scan
  - `T` — Scan I2C bus (`SDA=42, SCL=41`)

---

## Repository Layout

```text
deadphone-sos/
├── firmware/
│   ├── platformio.ini             # ESP32-S3 PlatformIO config (Arduino 4.x + Adafruit GFX/ST7789)
│   ├── src/main.cpp               # Dual-network BLE, Wi-Fi SMTP fallback, Touch UI, Radar, LittleFS log
│   └── wifi_secrets.example.h     # Template for optional keys/wifi_secrets.h
├── cloud-watcher/
│   ├── google_watcher.py          # Google Find Hub -> Gmail SMTP watcher (6h persisted key refresh)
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

### 3. 24/7 Cloud Hosting (Render.com Free Tier — Zero Credit Card)
1. Create a **New → Web Service** on [render.com](https://render.com), connect this GitHub repo (`main`), pick **Docker** runtime + **Free** instance type (**Singapore** region).
2. Add Environment Variables:
   - `GOOGLE_SECRETS_JSON` — contents of `vendor/GoogleFindMyTools/Auth/secrets.json`
   - `EMAIL_WEBHOOK_URL` — Google Apps Script Web App URL (HTTPS port 443; Render Free Tier blocks outbound SMTP ports 25/465/587)
   - `EMAIL_WEBHOOK_SECRET` — shared secret token checked by the Apps Script
   - `ALERT_RECIPIENTS` — comma-separated family email addresses
   - `POLL_INTERVAL_SECONDS` — `60`
3. Deploy, then add a free 10-minute ping to `https://<your-service>.onrender.com/health` on [cron-job.org](https://cron-job.org) so Render never sleeps.

---

## Roadmap (Prioritized Build Order)

1. **Idle / Stop Broadcasting Toggle + Slide-to-Unlock + Periodic Open Wi-Fi Auto-Retry in `SOS`** — pause BLE from touchscreen without powering off, add a smooth slide-to-unlock lock screen, plus auto-retry open Wi-Fi every 2–3 min while in `SOS`
2. **Lost Keychain Tracker Mode + Native Android Find Hub App (`esptag` Fast Pair port)** — ultra-low-power multi-day tracking mode + optional native Fast Pair so the white box appears directly inside Google's official Android Find Hub app with "Play Sound"
3. **Emergency Info (ICE) Screen + PIN-Locked Dead-Phone Survival Card** — public emergency contact/QR screen + PIN-locked family numbers, addresses, & critical refs
4. **Offline 2FA / TOTP Authenticator + USB Auto-Typer** — PIN-locked 6-digit TOTP codes + native USB-OTG keyboard auto-type
5. **Auto Fall / Impact SOS (`QMI8658` 6-axis IMU @ `0x6B`)** — 15s cancel countdown on hard impact + motion-adaptive BLE interval
6. **Pocket USB / BLE Macro & Media Controller** — native USB-OTG / BLE HID Stream Deck & Spotify controls
7. **USB MicroSD Card Reader Mode + Pocket Offline Voice Notes (`ES7210` @ `0x40`)** — mount TF slot over USB-C + record `.wav` voice memos / Wi-Fi Voice Memo SOS
8. **Always-On Cloud Hosting Fallbacks (ClawCloud Run / Azure for Students / Oracle Always Free)** — true never-sleep 24/7 backups with persistent disk if Render.com + `cron-job.org` (`HEAD`) ever proves unreliable (ClawCloud Run $5/mo free with 180d+ GitHub, Azure for Students $100/yr no card, or Oracle Always Free VPS)
9. **Apple Find My Dual-Network Slot** — already coded; flip `ENABLE_APPLE_BEACON 1` once `keys/account.json` is generated / upstream Anisette patches `-29003`

---

## Security Notice

Never commit anything from `keys/`, `backups/`, `vendor/`, `.env`, or `*.bin` files. Always keep this repository **private** if you store deployment configs or run GitHub Actions.
