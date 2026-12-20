"""deadphone-sos Layer 2 Unified Watcher: Google Find Hub + Apple Find My -> Gmail SMTP.

Polls:
  - Google Find Hub (OK + SOS) every POLL_INTERVAL_SECONDS (default 120s),
    re-announcing static keys every 6 hours.
  - Apple Find My   (OK + SOS) every APPLE_POLL_INTERVAL_SECONDS (default 600s = 10 min)
    ONLY if keys/account.json exists (run `python cloud-watcher/watcher.py --login` once).

Usage:
  python cloud-watcher/omni_watcher.py          # Continuous dual-network loop
  python cloud-watcher/omni_watcher.py --once   # Single poll across active networks
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import smtplib
import ssl
import sys
import time
from datetime import datetime, timezone
from email.message import EmailMessage
from pathlib import Path

from dotenv import load_dotenv

REPO_ROOT = Path(__file__).resolve().parent.parent
GFMT_DIR = REPO_ROOT / "vendor" / "GoogleFindMyTools"
load_dotenv(REPO_ROOT / ".env")

STATE_PATH = REPO_ROOT / os.getenv("OMNI_STATE_FILE", "keys/omni_state.json")
APPLE_ACCOUNT_PATH = REPO_ROOT / os.getenv("APPLE_ACCOUNT_JSON", "keys/account.json")

GOOGLE_TRACKERS = [
    ("OK",  "Phone dead, I'm OK",      os.getenv("GOOGLE_OK_CANONIC_ID", "6b2344f6-0000-21d7-8999-441030409d53")),
    ("SOS", "EMERGENCY - NEED HELP",   os.getenv("GOOGLE_SOS_CANONIC_ID", "6b23a9ac-0000-26ca-b68f-3c286d440bc2")),
]

APPLE_KEYS_FILES = [
    ("OK",  REPO_ROOT / os.getenv("OK_KEY_JSON", "keys/OK_devices.json")),
    ("SOS", REPO_ROOT / os.getenv("SOS_KEY_JSON", "keys/SOS_devices.json")),
]

REFRESH_INTERVAL_SECONDS = 6 * 3600
APPLE_POLL_INTERVAL_SECONDS = int(os.getenv("APPLE_POLL_INTERVAL_SECONDS", "600"))
GOOGLE_POLL_INTERVAL_SECONDS = int(os.getenv("POLL_INTERVAL_SECONDS", "120"))


def load_state() -> dict:
    if STATE_PATH.exists():
        try:
            return json.loads(STATE_PATH.read_text(encoding="utf-8"))
        except json.JSONDecodeError:
            return {}
    return {}


def save_state(state: dict) -> None:
    STATE_PATH.parent.mkdir(parents=True, exist_ok=True)
    STATE_PATH.write_text(json.dumps(state, indent=2), encoding="utf-8")


def send_email(subject: str, body: str) -> None:
    host = os.getenv("SMTP_HOST", "smtp.gmail.com")
    port = int(os.getenv("SMTP_PORT", "465"))
    user = os.getenv("SMTP_USER", "").strip()
    password = os.getenv("SMTP_APP_PASSWORD", "").replace(" ", "").strip()
    recipients = [r.strip() for r in os.getenv("ALERT_RECIPIENTS", "").split(",") if r.strip()]

    if not user or not password or not recipients:
        raise RuntimeError("Missing SMTP_USER, SMTP_APP_PASSWORD, or ALERT_RECIPIENTS in .env")

    msg = EmailMessage()
    msg["From"] = user
    msg["To"] = ", ".join(recipients)
    msg["Subject"] = subject
    msg.set_content(body)

    context = ssl.create_default_context()
    with smtplib.SMTP_SSL(host, port, context=context, timeout=20) as server:
        server.login(user, password)
        server.send_message(msg)

    print(f"[EMAIL] Sent '{subject}' to {', '.join(recipients)}")


def notify_ping(network: str, label: str, description: str, ts_epoch: float, lat: float, lon: float, acc: float | None, extra: str = "") -> None:
    ts = datetime.fromtimestamp(ts_epoch, tz=timezone.utc).astimezone()
    ts_str = ts.strftime("%Y-%m-%d %H:%M:%S %Z")
    maps_url = f"https://www.google.com/maps/search/?api=1&query={lat},{lon}"
    acc_str = f"±{acc:.0f}m" if isinstance(acc, (int, float)) else "unknown"

    subject = (
        f"🚨 SOS ALERT — NEED HELP [{network}] ({ts_str})"
        if label == "SOS"
        else f"🟢 Status Check-In: {label} [{network}] ({ts_str})"
    )
    body = (
        f"Status:  {label} — {description}\n"
        f"Network: {network}{extra}\n"
        f"Time:    {ts_str}\n"
        f"Coords:  {lat:.6f}, {lon:.6f} (accuracy: {acc_str})\n"
        f"Map:     {maps_url}\n\n"
        f"Sent automatically by deadphone-sos."
    )
    send_email(subject, body)


# ---------------------------------------------------------------------------
# Google Find Hub Poller
# ---------------------------------------------------------------------------
_gfmt_loaded = False
_last_google_refresh = 0.0


def _ensure_gfmt():
    global _gfmt_loaded
    if _gfmt_loaded:
        return
    if not GFMT_DIR.exists():
        raise RuntimeError(f"Missing {GFMT_DIR}")
    sys.path.insert(0, str(GFMT_DIR))
    os.chdir(GFMT_DIR)
    _gfmt_loaded = True


def poll_google(state: dict) -> None:
    global _last_google_refresh
    _ensure_gfmt()

    from Auth.fcm_receiver import FcmReceiver
    from FMDNCrypto.foreign_tracker_cryptor import decrypt
    from KeyBackup.cloud_key_decryptor import decrypt_aes_gcm
    from NovaApi.ExecuteAction.LocateTracker.decrypt_locations import is_mcu_tracker, retrieve_identity_key
    from NovaApi.ExecuteAction.LocateTracker.location_request import create_location_request
    from NovaApi.ListDevices.nbe_list_devices import request_device_list
    from NovaApi.nova_request import nova_request
    from NovaApi.scopes import NOVA_ACTION_API_SCOPE
    from NovaApi.util import generate_random_uuid
    from ProtoDecoders import Common_pb2, DeviceUpdate_pb2
    from ProtoDecoders.decoder import parse_device_list_protobuf, parse_device_update_protobuf
    from SpotApi.UploadPrecomputedPublicKeyIds.upload_precomputed_public_key_ids import refresh_custom_trackers

    now_str = datetime.now().strftime("%H:%M:%S")
    print(f"[{now_str}] [Google] Polling Find Hub...")

    if time.time() - _last_google_refresh >= REFRESH_INTERVAL_SECONDS:
        try:
            dl = parse_device_list_protobuf(request_device_list())
            refresh_custom_trackers(dl)
            _last_google_refresh = time.time()
        except Exception as exc:
            print(f"  [Google][WARN] Refresh failed: {exc}")

    for label, desc, cid in GOOGLE_TRACKERS:
        try:
            result = None
            req_uuid = generate_random_uuid()

            def _cb(resp):
                nonlocal result
                upd = parse_device_update_protobuf(resp)
                if upd.fcmMetadata.requestUuid == req_uuid:
                    result = upd

            token = FcmReceiver().register_for_location_updates(_cb)
            nova_request(NOVA_ACTION_API_SCOPE, create_location_request(cid, token, req_uuid))

            waited = 0.0
            while result is None and waited < 25:
                time.sleep(0.2)
                waited += 0.2

            if result is None:
                print(f"  [Google][{label}] Timed out waiting for FCM response.")
                continue

            dev_reg = result.deviceMetadata.information.deviceRegistration
            eik = retrieve_identity_key(dev_reg)
            is_mcu = is_mcu_tracker(dev_reg)
            rep = result.deviceMetadata.information.locationInformation.reports.recentLocationAndNetworkLocations
            locs = list(rep.networkLocations)
            times = list(rep.networkLocationTimestamps)
            if rep.HasField("recentLocation"):
                locs.append(rep.recentLocation)
                times.append(rep.recentLocationTimestamp)

            best = None
            for loc, ts in zip(locs, times):
                if loc.status == Common_pb2.Status.SEMANTIC:
                    continue
                enc = loc.geoLocation.encryptedReport.encryptedLocation
                pub_rand = loc.geoLocation.encryptedReport.publicKeyRandom
                if pub_rand == b"":
                    dec = decrypt_aes_gcm(hashlib.sha256(eik).digest(), enc)
                else:
                    offset = 0 if is_mcu else loc.geoLocation.deviceTimeOffset
                    dec = decrypt(eik, enc, pub_rand, offset)
                p = DeviceUpdate_pb2.Location()
                p.ParseFromString(dec)
                cand = (int(ts.seconds), p.latitude / 1e7, p.longitude / 1e7, loc.geoLocation.accuracy, bool(loc.geoLocation.encryptedReport.isOwnReport))
                if best is None or cand[0] > best[0]:
                    best = cand

            if best is None:
                print(f"  [Google][{label}] No location reports yet.")
                continue

            key = f"google_{label}"
            last_ts = int(state.get(key, 0))
            if best[0] <= last_ts:
                dt = datetime.fromtimestamp(best[0]).strftime("%Y-%m-%d %H:%M:%S")
                print(f"  [Google][{label}] Same report ({dt}).")
                continue

            print(f"  [Google][{label}] NEW PING -> sending email!")
            src = " (own phone)" if best[4] else " (crowdsourced)"
            notify_ping("Google Find Hub", label, desc, best[0], best[1], best[2], best[3], src)
            state[key] = best[0]
            save_state(state)
        except Exception as exc:
            print(f"  [Google][{label}] Error: {exc}")


# ---------------------------------------------------------------------------
# Apple Find My Poller (optional, activates automatically once account.json exists)
# ---------------------------------------------------------------------------
def poll_apple(state: dict) -> None:
    if not APPLE_ACCOUNT_PATH.exists():
        print("[Apple] Skipping (no keys/account.json yet — run `python cloud-watcher/watcher.py --login` when ready).")
        return

    from findmy import AppleAccount, KeyPair

    now_str = datetime.now().strftime("%H:%M:%S")
    print(f"[{now_str}] [Apple] Polling Find My (gentle {APPLE_POLL_INTERVAL_SECONDS // 60}m interval)...")

    try:
        acc = AppleAccount.from_json(APPLE_ACCOUNT_PATH)
    except Exception as exc:
        print(f"  [Apple][ERROR] Could not load account.json: {exc}")
        return

    for label, path in APPLE_KEYS_FILES:
        if not path.exists():
            continue
        try:
            raw = json.loads(path.read_text(encoding="utf-8"))
            kp = KeyPair.from_json(raw)
            report = acc.fetch_location(kp)
            if report is None:
                print(f"  [Apple][{label}] No location reports yet.")
                continue
            ts = report.timestamp
            if ts.tzinfo is None:
                ts = ts.replace(tzinfo=timezone.utc)
            ts_epoch = int(ts.timestamp())
            key = f"apple_{label}"
            if ts_epoch <= int(state.get(key, 0)):
                print(f"  [Apple][{label}] Same report ({ts.astimezone().strftime('%Y-%m-%d %H:%M:%S')}).")
                continue

            print(f"  [Apple][{label}] NEW PING -> sending email!")
            acc_m = getattr(report, "horizontal_accuracy", None)
            notify_ping("Apple Find My", label, raw.get("description", label), ts_epoch, report.latitude, report.longitude, acc_m, " (crowdsourced)")
            state[key] = ts_epoch
            save_state(state)
        except Exception as exc:
            print(f"  [Apple][{label}] Error: {exc}")


def main() -> None:
    parser = argparse.ArgumentParser(description="deadphone-sos dual-network watcher.")
    parser.add_argument("--once", action="store_true", help="Poll once and exit.")
    args = parser.parse_args()

    state = load_state()

    if args.once:
        poll_google(state)
        poll_apple(state)
        return

    print(f"=== deadphone-sos Omni Watcher ===")
    print(f"  Google Find Hub : every {GOOGLE_POLL_INTERVAL_SECONDS}s (6h key refresh)")
    print(f"  Apple Find My   : every {APPLE_POLL_INTERVAL_SECONDS}s ({'ACTIVE' if APPLE_ACCOUNT_PATH.exists() else 'waiting for keys/account.json'})")

    last_google = 0.0
    last_apple = 0.0
    while True:
        now = time.time()
        if now - last_google >= GOOGLE_POLL_INTERVAL_SECONDS:
            poll_google(state)
            last_google = time.time()
        if now - last_apple >= APPLE_POLL_INTERVAL_SECONDS:
            poll_apple(state)
            last_apple = time.time()
        time.sleep(5)


if __name__ == "__main__":
    main()
