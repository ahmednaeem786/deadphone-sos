"""deadphone-sos Layer 1 Watcher: Google Find Hub -> Gmail SMTP Alert.

Uses `vendor/GoogleFindMyTools` (already logged in via Auth/secrets.json) to:
  1. Refresh custom tracker announcements (prevents the 3-4 day expiry!)
  2. Poll both OK and SOS trackers
  3. Send a Gmail SMTP alert whenever a new location report arrives

Usage:
  1. Single poll check (great for testing or cron):
       python cloud-watcher/google_watcher.py --once

  2. Continuous polling loop (default, every POLL_INTERVAL_SECONDS):
       python cloud-watcher/google_watcher.py
"""

from __future__ import annotations

import argparse
import base64
import hashlib
import json
import os
import smtplib
import ssl
import sys
import threading
import time
from datetime import datetime, timezone
from email.message import EmailMessage
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

import requests
from dotenv import load_dotenv

try:
    from findmy import KeyPair as AppleKeyPair
    from findmy.reports import LocationReport as AppleLocationReport
except ImportError:
    AppleKeyPair = None
    AppleLocationReport = None

REPO_ROOT = Path(__file__).resolve().parent.parent
GFMT_DIR = REPO_ROOT / "vendor" / "GoogleFindMyTools"

if not GFMT_DIR.exists():
    raise RuntimeError(f"Missing {GFMT_DIR}. Clone leonboe1/GoogleFindMyTools there first.")

load_dotenv(REPO_ROOT / ".env")

# Allow cloud hosts (e.g. Render.com) to inject secrets.json via environment variable
_env_secrets = os.getenv("GOOGLE_SECRETS_JSON", "").strip()
if _env_secrets:
    _secrets_file = GFMT_DIR / "Auth" / "secrets.json"
    _secrets_file.parent.mkdir(parents=True, exist_ok=True)
    _secrets_file.write_text(_env_secrets, encoding="utf-8")

# GoogleFindMyTools expects CWD to be its own root for Auth/secrets.json
sys.path.insert(0, str(GFMT_DIR))
os.chdir(GFMT_DIR)

from Auth.fcm_receiver import FcmReceiver  # noqa: E402
from FMDNCrypto.foreign_tracker_cryptor import decrypt  # noqa: E402
from KeyBackup.cloud_key_decryptor import decrypt_aes_gcm  # noqa: E402
from NovaApi.ExecuteAction.LocateTracker.decrypt_locations import (  # noqa: E402
    create_google_maps_link,
    is_mcu_tracker,
    retrieve_identity_key,
)
from NovaApi.ExecuteAction.LocateTracker.location_request import (  # noqa: E402
    create_location_request,
)
from NovaApi.ListDevices.nbe_list_devices import request_device_list  # noqa: E402
from NovaApi.nova_request import nova_request  # noqa: E402
from NovaApi.scopes import NOVA_ACTION_API_SCOPE  # noqa: E402
from NovaApi.util import generate_random_uuid  # noqa: E402
from ProtoDecoders import Common_pb2, DeviceUpdate_pb2  # noqa: E402
from ProtoDecoders.decoder import (  # noqa: E402
    parse_device_list_protobuf,
    parse_device_update_protobuf,
)
from SpotApi.UploadPrecomputedPublicKeyIds.upload_precomputed_public_key_ids import (  # noqa: E402
    refresh_custom_trackers,
)

# Default tracker mapping (override via .env if needed)
TRACKERS = [
    (
        "OK",
        "Phone dead, I'm OK",
        os.getenv("GOOGLE_OK_CANONIC_ID", "6b2344f6-0000-21d7-8999-441030409d53"),
    ),
    (
        "SOS",
        "EMERGENCY - NEED HELP",
        os.getenv("GOOGLE_SOS_CANONIC_ID", "6b23a9ac-0000-26ca-b68f-3c286d440bc2"),
    ),
]

STATE_PATH = REPO_ROOT / os.getenv("GOOGLE_STATE_FILE", "keys/google_state.json")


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
    recipients_raw = os.getenv("ALERT_RECIPIENTS", "").strip()
    if not recipients_raw:
        raise RuntimeError("Missing ALERT_RECIPIENTS in environment")
    recipients = [r.strip() for r in recipients_raw.split(",") if r.strip()]

    # HTTPS Webhook relay (e.g. Google Apps Script) — bypasses Render Free Tier SMTP port block
    webhook_url = os.getenv("EMAIL_WEBHOOK_URL", "").strip()
    if webhook_url:
        payload = {
            "secret": os.getenv("EMAIL_WEBHOOK_SECRET", "").strip(),
            "to": ", ".join(recipients),
            "subject": subject,
            "body": body,
        }
        resp = requests.post(webhook_url, json=payload, timeout=20)
        resp.raise_for_status()
        print(f"[EMAIL/HTTPS] Sent '{subject}' to {', '.join(recipients)} (HTTP {resp.status_code})")
        return

    host = os.getenv("SMTP_HOST", "smtp.gmail.com")
    port = int(os.getenv("SMTP_PORT", "465"))
    user = os.getenv("SMTP_USER", "").strip()
    password = os.getenv("SMTP_APP_PASSWORD", "").replace(" ", "").strip()

    if not user or not password:
        raise RuntimeError(
            "Missing SMTP_USER / SMTP_APP_PASSWORD (or set EMAIL_WEBHOOK_URL for HTTPS relay)"
        )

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


def fetch_latest_locations(canonic_id: str, timeout_s: int = 25) -> list[dict]:
    result = None
    request_uuid = generate_random_uuid()

    def handle_response(response):
        nonlocal result
        update = parse_device_update_protobuf(response)
        if update.fcmMetadata.requestUuid == request_uuid:
            result = update

    fcm_token = FcmReceiver().register_for_location_updates(handle_response)
    hex_payload = create_location_request(canonic_id, fcm_token, request_uuid)
    nova_request(NOVA_ACTION_API_SCOPE, hex_payload)

    waited = 0.0
    while result is None and waited < timeout_s:
        time.sleep(0.2)
        waited += 0.2

    if result is None:
        raise TimeoutError(f"Timed out waiting for location response ({timeout_s}s)")

    device_reg = result.deviceMetadata.information.deviceRegistration
    identity_key = retrieve_identity_key(device_reg)
    is_mcu = is_mcu_tracker(device_reg)

    proto_reports = (
        result.deviceMetadata.information.locationInformation.reports
        .recentLocationAndNetworkLocations
    )
    locs = list(proto_reports.networkLocations)
    times = list(proto_reports.networkLocationTimestamps)
    if proto_reports.HasField("recentLocation"):
        locs.append(proto_reports.recentLocation)
        times.append(proto_reports.recentLocationTimestamp)

    parsed = []
    for loc, ts in zip(locs, times):
        if loc.status == Common_pb2.Status.SEMANTIC:
            parsed.append({
                "timestamp": int(ts.seconds),
                "semantic": loc.semanticLocation.locationName,
                "is_own": True,
            })
            continue

        enc = loc.geoLocation.encryptedReport.encryptedLocation
        pub_rand = loc.geoLocation.encryptedReport.publicKeyRandom
        if pub_rand == b"":
            dec = decrypt_aes_gcm(hashlib.sha256(identity_key).digest(), enc)
        else:
            offset = 0 if is_mcu else loc.geoLocation.deviceTimeOffset
            dec = decrypt(identity_key, enc, pub_rand, offset)

        proto_loc = DeviceUpdate_pb2.Location()
        proto_loc.ParseFromString(dec)
        parsed.append({
            "timestamp": int(ts.seconds),
            "latitude": proto_loc.latitude / 1e7,
            "longitude": proto_loc.longitude / 1e7,
            "accuracy": loc.geoLocation.accuracy,
            "is_own": bool(loc.geoLocation.encryptedReport.isOwnReport),
        })

    parsed.sort(key=lambda r: r["timestamp"], reverse=True)
    return parsed


def format_and_send(
    label: str,
    description: str,
    report: dict,
    source_label: str | None = None,
) -> None:
    ts = datetime.fromtimestamp(report["timestamp"], tz=timezone.utc).astimezone()
    ts_str = ts.strftime("%Y-%m-%d %H:%M:%S %Z")

    if "semantic" in report:
        loc_block = f"Place:  {report['semantic']}"
    else:
        lat = report["latitude"]
        lon = report["longitude"]
        acc = report.get("accuracy", 0)
        maps_url = create_google_maps_link(lat, lon)
        loc_block = (
            f"Coords: {lat:.6f}, {lon:.6f} (accuracy: ±{acc:.0f}m)\n"
            f"Map:    {maps_url}"
        )

    subject = (
        f"🚨 SOS ALERT — NEED HELP ({ts_str})"
        if label == "SOS"
        else f"🟢 Status Check-In: {label} ({ts_str})"
    )
    src = source_label or (
        f"Google Find Hub ({'own phone' if report['is_own'] else 'crowdsourced'})"
    )
    body = (
        f"Status: {label} — {description}\n"
        f"Time:   {ts_str}\n"
        f"{loc_block}\n"
        f"Source: {src}\n\n"
        f"Sent automatically by deadphone-sos."
    )
    send_email(subject, body)


REFRESH_INTERVAL_SECONDS = 6 * 3600  # Only re-announce every 6 hours (persisted in state!)
APPLE_POLL_INTERVAL_SECONDS = int(os.getenv("APPLE_POLL_INTERVAL_SECONDS", "300"))  # Gentle 5m Apple poll!
APPLE_ENDPOINT_URL = os.getenv("APPLE_ENDPOINT_URL", "http://127.0.0.1:6176").strip()
STALE_STARTUP_SECONDS = int(os.getenv("STALE_STARTUP_SECONDS", "900"))  # Skip alerts >15m old on fresh boot
_HEALTH_STATE = {"started_at": int(time.time()), "last_poll_ts": 0, "polls": 0}


def load_apple_trackers() -> list[tuple[str, str, object]]:
    if AppleKeyPair is None or AppleLocationReport is None:
        return []
    trackers = []
    for label, desc, filename in (
        ("OK", "Phone dead, I'm OK", "keys/OK_devices.json"),
        ("SOS", "EMERGENCY - NEED HELP", "keys/SOS_devices.json"),
    ):
        path = REPO_ROOT / filename
        if path.exists():
            try:
                trackers.append((label, desc, AppleKeyPair.from_json(path)))
            except Exception as exc:
                print(f"  [APPLE] Failed loading {filename}: {exc}")
    return trackers


def poll_apple_once(state: dict) -> None:
    if not APPLE_ENDPOINT_URL:
        return
    apple_trackers = load_apple_trackers()
    if not apple_trackers:
        return

    now_ts = time.time()
    last_apple = float(state.get("last_apple_poll_ts", 0))
    if now_ts - last_apple < APPLE_POLL_INTERVAL_SECONDS:
        return

    # Record poll attempt immediately so transient errors never trigger rapid retries against Apple
    state["last_apple_poll_ts"] = int(now_ts)
    save_state(state)

    key_by_hash = {kp.hashed_adv_key_b64: (label, desc, kp) for label, desc, kp in apple_trackers}
    try:
        resp = requests.post(
            APPLE_ENDPOINT_URL.rstrip("/") + "/",
            json={"ids": list(key_by_hash.keys()), "days": 1},
            timeout=30,
        )
        resp.raise_for_status()
        results = resp.json().get("results", [])
    except Exception as exc:
        print(f"  [APPLE] Poll error (backing off {APPLE_POLL_INTERVAL_SECONDS}s): {exc}")
        return

    latest_by_label: dict[str, dict] = {}
    for entry in results:
        hid = entry.get("id")
        if hid not in key_by_hash:
            continue
        label, desc, kp = key_by_hash[hid]
        try:
            rep = AppleLocationReport(
                payload=base64.b64decode(entry["payload"]),
                hashed_adv_key=base64.b64decode(hid),
            )
            rep.decrypt(kp)
            ts_int = int(rep.timestamp.timestamp())
            cur = latest_by_label.get(label)
            if cur is None or ts_int > cur["timestamp"]:
                latest_by_label[label] = {
                    "label": label,
                    "description": desc,
                    "timestamp": ts_int,
                    "latitude": rep.latitude,
                    "longitude": rep.longitude,
                    "accuracy": rep.horizontal_accuracy,
                    "is_own": False,
                }
        except Exception as exc:
            print(f"  [APPLE/{label}] Decrypt warning: {exc}")

    for label, desc, _ in apple_trackers:
        latest = latest_by_label.get(label)
        if not latest:
            print(f"  [APPLE/{label}] No location reports yet.")
            continue

        state_key = f"APPLE_{label}"
        last_ts = int(state.get(state_key, 0))
        if latest["timestamp"] <= last_ts:
            dt = datetime.fromtimestamp(latest["timestamp"]).strftime("%Y-%m-%d %H:%M:%S")
            print(f"  [APPLE/{label}] Same report as before ({dt}).")
            continue

        age_s = time.time() - latest["timestamp"]
        if last_ts == 0 and STALE_STARTUP_SECONDS > 0 and age_s > STALE_STARTUP_SECONDS:
            dt = datetime.fromtimestamp(latest["timestamp"]).strftime("%Y-%m-%d %H:%M:%S")
            print(f"  [APPLE/{label}] Fresh boot baseline set ({dt}); skipping stale alert.")
            state[state_key] = latest["timestamp"]
            save_state(state)
            continue

        print(f"  [APPLE/{label}] NEW PING! Sending email alert...")
        format_and_send(label, desc, latest, source_label="Apple Find My (crowdsourced)")
        state[state_key] = latest["timestamp"]
        save_state(state)


def start_health_server(port: int) -> None:
    """Lightweight HTTP health endpoint so Render.com + cron-job.org keep the container awake 24/7."""

    class HealthHandler(BaseHTTPRequestHandler):
        def _send_ok(self, send_body: bool) -> None:
            payload = json.dumps({"status": "ok", **_HEALTH_STATE}).encode("utf-8")
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(payload)))
            self.end_headers()
            if send_body:
                self.wfile.write(payload)

        def do_GET(self) -> None:  # noqa: N802
            self._send_ok(True)

        def do_HEAD(self) -> None:  # noqa: N802
            self._send_ok(False)

        def log_message(self, format: str, *args) -> None:  # noqa: A002
            return  # Keep Render logs clean

    server = ThreadingHTTPServer(("0.0.0.0", port), HealthHandler)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    print(f"[HEALTH] HTTP health server listening on 0.0.0.0:{port}")


def poll_once() -> None:
    state = load_state()
    now_str = datetime.now().strftime("%H:%M:%S")
    print(f"[{now_str}] Polling Google Find Hub...")
    _HEALTH_STATE["last_poll_ts"] = int(time.time())
    _HEALTH_STATE["polls"] += 1

    last_refresh = float(state.get("last_refresh_ts", 0))
    if time.time() - last_refresh >= REFRESH_INTERVAL_SECONDS:
        try:
            device_list = parse_device_list_protobuf(request_device_list())
            refresh_custom_trackers(device_list)
            state["last_refresh_ts"] = int(time.time())
            save_state(state)
        except Exception as exc:
            print(f"  [WARN] Refresh step failed: {exc}")

    for label, description, canonic_id in TRACKERS:
        try:
            reports = fetch_latest_locations(canonic_id)
        except Exception as exc:
            print(f"  [{label}] Error: {exc}")
            continue

        if not reports:
            print(f"  [{label}] No location reports yet.")
            continue

        latest = reports[0]
        last_ts = int(state.get(label, 0))
        if latest["timestamp"] <= last_ts:
            dt = datetime.fromtimestamp(latest["timestamp"]).strftime("%Y-%m-%d %H:%M:%S")
            print(f"  [{label}] Same report as before ({dt}).")
            continue

        # On a fresh ephemeral container boot (e.g. Render restart), avoid re-emailing old reports
        age_s = time.time() - latest["timestamp"]
        if last_ts == 0 and STALE_STARTUP_SECONDS > 0 and age_s > STALE_STARTUP_SECONDS:
            dt = datetime.fromtimestamp(latest["timestamp"]).strftime("%Y-%m-%d %H:%M:%S")
            print(f"  [{label}] Fresh boot baseline set to existing report ({dt}); skipping stale alert.")
            state[label] = latest["timestamp"]
            save_state(state)
            continue

        print(f"  [{label}] NEW PING! Sending email alert...")
        format_and_send(label, description, latest)
        state[label] = latest["timestamp"]
        save_state(state)

    # Gentle batched Apple Find My poll (every APPLE_POLL_INTERVAL_SECONDS, default 5 min)
    poll_apple_once(state)


def main() -> None:
    parser = argparse.ArgumentParser(description="deadphone-sos Google Find Hub watcher.")
    parser.add_argument("--once", action="store_true", help="Poll once and exit.")
    args = parser.parse_args()

    interval = int(os.getenv("POLL_INTERVAL_SECONDS", "60"))
    if args.once:
        poll_once()
        return

    health_port = os.getenv("PORT", "").strip()
    if health_port.isdigit():
        start_health_server(int(health_port))

    print(f"Watching Google Find Hub every {interval}s. Press Ctrl+C to stop.")
    while True:
        try:
            poll_once()
        except Exception as exc:
            print(f"[ERROR] Poll loop exception: {exc}")
        time.sleep(interval)


if __name__ == "__main__":
    main()
