# deadphone-sos

Pocketable, zero-SIM, dead-phone SOS & status beacon built on the **Waveshare ESP32-S3-Touch-LCD-1.54** (16MB Flash, 8MB PSRAM, Touch + Battery).

## Architecture

```text
[Waveshare ESP32-S3-Touch-LCD-1.54]
   │  (BLE Find My beacons: Key A = OK / Key B = SOS)
   ▼
[Nearby iPhone / Android*]  ──►  [Apple Find My Network*]
                                         │
                                         ▼
                        [Cloud Watcher (Python + FindMy.py)]
                        (GitHub Actions / Oracle Free / Local)
                                         │
                                         ▼
                     [Gmail SMTP Alert + Google Maps Link]
                        (Zero extra apps needed for family!)
```

*\*Layer 2 adds Google Find Hub alternating BLE beacons; Layer 3 adds Wi-Fi fallback & Touch UI.*

## Repository Layout

```text
deadphone-sos/
├── firmware/           # ESP32-S3-Touch-LCD-1.54 firmware (BLE + UI + Wi-Fi)
├── cloud-watcher/      # Key generator + FindMy.py poller + Gmail SMTP notifier
├── .github/workflows/  # Scheduled cloud cron workflow (optional)
├── keys/               # LOCAL ONLY (gitignored!) — private keys & session tokens
├── backups/            # LOCAL ONLY (gitignored!) — stock 16MB flash dump
├── .env.example        # Template for SMTP & key paths
└── .gitignore          # Protects all keys, backups, tokens, and binaries
```

## Quick Start (Layer 1 — Apple Find My + Gmail SMTP)

1. Activate `.venv` and install dependencies:
   ```powershell
   .\.venv\Scripts\Activate.ps1
   pip install -r cloud-watcher/requirements.txt
   ```
2. Generate `OK` and `SOS` key pairs (saved inside gitignored `keys/`):
   ```powershell
   python cloud-watcher/generate_keys.py
   ```
3. Copy `.env.example` to `.env` and fill in your Gmail App Password + recipients.
4. *(One-time)* Log in to your **burner Apple ID** to save `keys/account.json`:
   ```powershell
   python cloud-watcher/watcher.py --login
   ```
5. Run the watcher:
   ```powershell
   python cloud-watcher/watcher.py
   ```

## Roadmap (Pending)

- **Oracle Always Free VPS Hosting** (1-minute 24/7 polling with zero GitHub Actions minute limits)
- **Auto Fall / Impact SOS** (`QMI8658` 6-axis IMU @ `0x6B`) with 15s cancel countdown + motion-adaptive BLE interval
- **Emergency Info / ICE Screen** (name, blood type, allergies, emergency contact + QR code)
- **Wi-Fi Voice Memo SOS** (`ES7210` dual mic @ `0x40`) — email short `.wav` note over Wi-Fi
- **USB MicroSD Card Reader Mode** (native USB-OTG Mass Storage)
- **Periodic Open Wi-Fi Auto-Retry in `SOS` mode** (auto-sends direct email when walking into range)
- **Apple Find My Dual-Network Slot** (already coded; flip `ENABLE_APPLE_BEACON 1` once `keys/account.json` is generated)

## Security Notice

Never commit anything from `keys/`, `backups/`, `.env`, or `*.bin` files. Always keep this repository **private** if you store deployment configs or run GitHub Actions.
