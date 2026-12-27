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
import hmac
import json
import logging
from logging.handlers import RotatingFileHandler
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
from urllib.parse import parse_qs, urlparse

import requests
try:
    import ai_voice
except Exception:
    ai_voice = None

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

# Default tracker mapping (configure GOOGLE_OK_CANONIC_ID & GOOGLE_SOS_CANONIC_ID in .env)
TRACKERS = [
    (
        "OK",
        "Phone dead, I'm OK",
        os.getenv("GOOGLE_OK_CANONIC_ID", "").strip(),
    ),
    (
        "SOS",
        "EMERGENCY - NEED HELP",
        os.getenv("GOOGLE_SOS_CANONIC_ID", "").strip(),
    ),
]

STATE_PATH = REPO_ROOT / os.getenv("GOOGLE_STATE_FILE", "keys/google_state.json")
HISTORY_PATH = REPO_ROOT / os.getenv("LOCATION_HISTORY_FILE", "keys/location_history.json")
AZURE_LOG_PATH = REPO_ROOT / os.getenv("AZURE_LOG_FILE", "keys/azure_events.log")
MAP_TOKEN = os.getenv("MAP_TOKEN", "").strip()
_HISTORY_LOCK = threading.Lock()


def _install_persistent_log() -> None:
    """Tee stdout/stderr with UTC timestamps into a persistent 25 MB rotating log file."""
    AZURE_LOG_PATH.parent.mkdir(parents=True, exist_ok=True)
    logger = logging.getLogger("deadphone_azure")
    logger.setLevel(logging.INFO)
    if not logger.handlers:
        handler = RotatingFileHandler(
            str(AZURE_LOG_PATH), maxBytes=5 * 1024 * 1024, backupCount=5, encoding="utf-8"
        )
        handler.setFormatter(logging.Formatter("%(asctime)sZ %(message)s", "%Y-%m-%dT%H:%M:%S"))
        logging.Formatter.converter = time.gmtime
        logger.addHandler(handler)

    class _TeeStream:
        def __init__(self, orig, prefix: str = "") -> None:
            self._orig = orig
            self._prefix = prefix
            self._buf = ""

        def write(self, data: str) -> int:
            if self._orig:
                self._orig.write(data)
            self._buf += data
            while "\n" in self._buf:
                line, self._buf = self._buf.split("\n", 1)
                stripped = line.rstrip("\r")
                if stripped:
                    logger.info("%s%s", self._prefix, stripped)
            return len(data)

        def flush(self) -> None:
            if self._orig:
                self._orig.flush()

    sys.stdout = _TeeStream(sys.stdout)
    sys.stderr = _TeeStream(sys.stderr, "[STDERR] ")


def load_history() -> list[dict]:
    with _HISTORY_LOCK:
        if HISTORY_PATH.exists():
            try:
                data = json.loads(HISTORY_PATH.read_text(encoding="utf-8"))
                if isinstance(data, list):
                    return data
            except json.JSONDecodeError:
                pass
    return []


def record_location(network: str, label: str, report: dict) -> None:
    if "latitude" not in report or "longitude" not in report:
        return
    entry = {
        "network": network,
        "label": label,
        "timestamp": int(report["timestamp"]),
        "latitude": round(float(report["latitude"]), 7),
        "longitude": round(float(report["longitude"]), 7),
        "accuracy": int(round(float(report.get("accuracy", 0)))),
        "is_own": bool(report.get("is_own", False)),
    }
    with _HISTORY_LOCK:
        hist: list[dict] = []
        if HISTORY_PATH.exists():
            try:
                raw = json.loads(HISTORY_PATH.read_text(encoding="utf-8"))
                if isinstance(raw, list):
                    hist = raw
            except json.JSONDecodeError:
                hist = []
        key = (entry["network"], entry["label"], entry["timestamp"])
        if any((h.get("network"), h.get("label"), h.get("timestamp")) == key for h in hist):
            return
        hist.sort(key=lambda r: r.get("timestamp", 0), reverse=True)
        # Collapse stationary repeats (~16m) of the same label so sitting at a desk never erases travel trails
        if (
            hist
            and hist[0].get("label") == entry["label"]
            and entry["timestamp"] >= hist[0].get("timestamp", 0)
            and abs(float(hist[0].get("latitude", 0)) - entry["latitude"]) < 0.00015
            and abs(float(hist[0].get("longitude", 0)) - entry["longitude"]) < 0.00015
        ):
            hist[0] = entry
        else:
            hist.insert(0, entry)
        hist = hist[:500]
        HISTORY_PATH.parent.mkdir(parents=True, exist_ok=True)
        HISTORY_PATH.write_text(json.dumps(hist, indent=2), encoding="utf-8")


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
OK_SEND_EMAIL = os.getenv("OK_SEND_EMAIL", "0").strip().lower() in ("1", "true", "yes")  # OK/TAG = Map-only by default; SOS always emails!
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

        record_location("Apple Find My", label, latest)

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

        if label == "SOS" or OK_SEND_EMAIL:
            print(f"  [APPLE/{label}] NEW PING! Sending email alert...")
            format_and_send(label, desc, latest, source_label="Apple Find My (crowdsourced)")
        else:
            print(f"  [APPLE/{label}] NEW PING updated on Live Map (email silenced for OK/TAG).")
        state[state_key] = latest["timestamp"]
        save_state(state)


LIVE_MAP_HTML = """<!doctype html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1,maximum-scale=1,user-scalable=no">
<meta name="apple-mobile-web-app-capable" content="yes">
<meta name="theme-color" content="#05070a">
<title>deadphone-sos Live Keychain Map</title>
<link rel="stylesheet" href="https://unpkg.com/leaflet@1.9.4/dist/leaflet.css"/>
<style>
  * { box-sizing: border-box; margin: 0; padding: 0; font-family: -apple-system, BlinkMacSystemFont, "Segoe UI", Roboto, sans-serif; }
  body { background: #05070a; color: #f8fafc; height: 100dvh; display: flex; flex-direction: column; overflow: hidden; }
  header { background: #0d121b; border-bottom: 1px solid #1e293b; padding: 12px 16px; display: flex; justify-content: space-between; align-items: center; }
  .brand { font-weight: 700; font-size: 16px; letter-spacing: .5px; display: flex; align-items: center; gap: 8px; }
  .dot { width: 10px; height: 10px; border-radius: 50%; background: #10d97c; box-shadow: 0 0 8px #10d97c; }
  .dot.sos { background: #ff2a4b; box-shadow: 0 0 10px #ff2a4b; }
  #refreshBtn { background: #1e293b; color: #22d3ee; border: 1px solid #22d3ee; border-radius: 8px; padding: 6px 12px; font-weight: 600; font-size: 13px; cursor: pointer; }
  #map { flex: 1; width: 100%; background: #0b1017; }
  .leaflet-tile-pane { filter: invert(100%) hue-rotate(180deg) brightness(92%) contrast(92%); }
  .panel { background: #0d121b; border-top: 1px solid #1e293b; padding: 14px 16px; display: flex; flex-direction: column; gap: 8px; }
  .row { display: flex; justify-content: space-between; align-items: center; font-size: 13px; color: #94a3b8; }
  .val { color: #f8fafc; font-weight: 600; }
  .badge { padding: 2px 8px; border-radius: 6px; font-size: 12px; font-weight: 700; }
  .b-ok { background: #093624; color: #10d97c; }
  .b-sos { background: #4a0d18; color: #ff2a4b; }
  .b-net { background: #1e293b; color: #38bdf8; }
  .gmaps { display: block; text-align: center; background: #10d97c; color: #05070a; text-decoration: none; font-weight: 700; padding: 11px; border-radius: 10px; font-size: 14px; margin-top: 4px; }
  .gmaps.sos { background: #ff2a4b; color: #fff; }
</style>
</head>
<body>
<header>
  <div class="brand"><span id="statusDot" class="dot"></span>DEADPHONE KEYCHAIN</div>
  <button id="refreshBtn" onclick="loadData()">Refresh</button>
</header>
<div id="map"></div>
<div class="panel" id="panel">
  <div class="row"><span>Loading latest Google + Apple pins...</span></div>
</div>
<script src="https://unpkg.com/leaflet@1.9.4/dist/leaflet.js"></script>
<script>
const token = new URLSearchParams(location.search).get("token") || "";
const map = L.map("map", { zoomControl: false }).setView([0, 0], 2);
L.tileLayer("https://tile.openstreetmap.org/{z}/{x}/{y}.png", {
  attribution: "&copy; OpenStreetMap contributors", maxZoom: 19
}).addTo(map);
let layerGroup = L.layerGroup().addTo(map);
let centeredOnce = false;

function relTime(ts) {
  const s = Math.max(0, Math.floor(Date.now()/1000 - ts));
  if (s < 60) return s + "s ago";
  if (s < 3600) return Math.floor(s/60) + "m ago";
  if (s < 86400) return Math.floor(s/3600) + "h " + Math.floor((s%3600)/60) + "m ago";
  return Math.floor(s/86400) + "d ago";
}

async function loadData() {
  try {
    const r = await fetch("/api/locations?token=" + encodeURIComponent(token));
    if (!r.ok) { document.getElementById("panel").innerHTML = "<div class='row'>Unauthorized (check token)</div>"; return; }
    const data = await r.json();
    const list = data.locations || [];
    layerGroup.clearLayers();
    if (!list.length) {
      document.getElementById("panel").innerHTML = "<div class='row'>No GPS reports recorded yet. Waiting for next Google/Apple ping...</div>";
      return;
    }
    const pts = [];
    list.slice(0, 100).forEach((p, idx) => {
      pts.push([p.latitude, p.longitude]);
      const isSos = p.label === "SOS";
      const isApple = (p.network || "").toLowerCase().includes("apple");
      const col = isSos ? "#ff2a4b" : (isApple ? "#e2e8f0" : "#38bdf8");
      if (idx === 0 && p.accuracy > 0) {
        L.circle([p.latitude, p.longitude], { radius: p.accuracy, color: col, fillOpacity: 0.14, weight: 1 }).addTo(layerGroup);
      }
      L.circleMarker([p.latitude, p.longitude], {
        radius: idx === 0 ? 9 : 5, color: "#fff", weight: idx === 0 ? 2 : 1,
        fillColor: col, fillOpacity: idx === 0 ? 1 : 0.65
      }).bindPopup(`<b>${p.label}</b> (${p.network})<br>${new Date(p.timestamp*1000).toLocaleString()}<br>±${p.accuracy}m`).addTo(layerGroup);
    });
    if (pts.length > 1) L.polyline(pts, { color: "#22d3ee", weight: 2, opacity: 0.55, dashArray: "5,6" }).addTo(layerGroup);
    const latest = list[0];
    if (!centeredOnce) { map.setView([latest.latitude, latest.longitude], 16); centeredOnce = true; }
    const isSos = latest.label === "SOS";
    document.getElementById("statusDot").className = "dot" + (isSos ? " sos" : "");
    const gUrl = `https://www.google.com/maps/search/?api=1&query=${latest.latitude},${latest.longitude}`;
    document.getElementById("panel").innerHTML = `
      <div class="row">
        <span><span class="badge ${isSos ? 'b-sos' : 'b-ok'}">${latest.label}</span> <span class="badge b-net">${latest.network}</span></span>
        <span class="val">${relTime(latest.timestamp)}</span>
      </div>
      <div class="row"><span>Updated</span><span class="val">${new Date(latest.timestamp*1000).toLocaleString()}</span></div>
      <div class="row"><span>Coords / Acc</span><span class="val">${latest.latitude.toFixed(5)}, ${latest.longitude.toFixed(5)} (±${latest.accuracy}m)</span></div>
      <a class="gmaps ${isSos ? 'sos' : ''}" href="${gUrl}" target="_blank" rel="noopener">Open in Google Maps</a>`;
  } catch (e) { console.error(e); }
}
loadData();
setInterval(loadData, 60000);
</script>
</body>
</html>
"""


def start_health_server(port: int) -> None:
    """HTTP server for /health plus token-protected Live Keychain Map (/ & /api/locations)."""

    class HealthHandler(BaseHTTPRequestHandler):
        def _send_bytes(self, code: int, ctype: str, data: bytes, send_body: bool = True) -> None:
            self.send_response(code)
            self.send_header("Content-Type", ctype)
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            if send_body:
                self.wfile.write(data)

        def _check_token(self, query: dict) -> bool:
            if not MAP_TOKEN:
                return False
            supplied = (query.get("token") or [""])[0]
            return hmac.compare_digest(supplied, MAP_TOKEN)

        def do_GET(self) -> None:  # noqa: N802
            parsed = urlparse(self.path)
            path = parsed.path
            query = parse_qs(parsed.query)

            if path == "/health":
                payload = json.dumps({"status": "ok", **_HEALTH_STATE}).encode("utf-8")
                self._send_bytes(200, "application/json", payload, True)
                return

            if path == "/api/locations":
                if not self._check_token(query):
                    self._send_bytes(403, "application/json", b'{"error":"forbidden"}', True)
                    return
                payload = json.dumps({"locations": load_history()}).encode("utf-8")
                self._send_bytes(200, "application/json", payload, True)
                return

            if path == "/api/logs":
                if not self._check_token(query):
                    self._send_bytes(403, "text/plain", b"Forbidden", True)
                    return
                try:
                    n_lines = min(5000, max(20, int((query.get("lines") or ["400"])[0])))
                except ValueError:
                    n_lines = 400
                text = ""
                if AZURE_LOG_PATH.exists():
                    all_lines = AZURE_LOG_PATH.read_text(encoding="utf-8", errors="replace").splitlines()
                    text = "\n".join(all_lines[-n_lines:]) + "\n"
                else:
                    text = "(No Azure log entries yet)\n"
                self._send_bytes(200, "text/plain; charset=utf-8", text.encode("utf-8"), True)
                return

            if path == "/logs" and MAP_TOKEN:
                if not self._check_token(query):
                    self._send_bytes(403, "text/plain; charset=utf-8", b"403 Forbidden\n", True)
                    return
                tok = (query.get("token") or [""])[0]
                html = (
                    "<!doctype html><html><head><meta charset='utf-8'>"
                    "<meta name='viewport' content='width=device-width,initial-scale=1'>"
                    "<title>deadphone-sos Azure Logs</title><style>"
                    "body{margin:0;background:#090d16;color:#e2e8f0;font-family:ui-monospace,monospace}"
                    ".top{position:sticky;top:0;background:#0f172a;padding:12px 16px;border-bottom:1px solid #1e293b;"
                    "display:flex;justify-content:space-between;align-items:center;font-family:system-ui,sans-serif}"
                    "a,button{background:#1d4ed8;color:#fff;border:0;border-radius:8px;padding:7px 12px;"
                    "text-decoration:none;font-weight:700;font-size:13px;cursor:pointer;margin-left:8px}"
                    "pre{margin:0;padding:14px;font-size:12px;line-height:1.45;white-space:pre-wrap;word-break:break-word}"
                    "</style></head><body><div class='top'><b>DEADPHONE AZURE LOGS (25MB Rotating)</b>"
                    f"<div><button onclick='load()'>Refresh</button>"
                    f"<a href='/api/logs?token={tok}&lines=5000' download='azure_events.log'>Download</a></div></div>"
                    "<pre id='out'>Loading...</pre><script>"
                    f"async function load(){{const r=await fetch('/api/logs?token={tok}&lines=400');"
                    "document.getElementById('out').textContent=await r.text();window.scrollTo(0,document.body.scrollHeight);}"
                    "load();setInterval(load,10000);</script></body></html>"
                )
                self._send_bytes(200, "text/html; charset=utf-8", html.encode("utf-8"), True)
                return

            if path == "/" and MAP_TOKEN:
                if not self._check_token(query):
                    self._send_bytes(403, "text/plain; charset=utf-8", b"403 Forbidden (missing or invalid token)\n", True)
                    return
                self._send_bytes(200, "text/html; charset=utf-8", LIVE_MAP_HTML.encode("utf-8"), True)
                return

            payload = json.dumps({"status": "ok", **_HEALTH_STATE}).encode("utf-8")
            self._send_bytes(200, "application/json", payload, True)

        def do_HEAD(self) -> None:  # noqa: N802
            payload = json.dumps({"status": "ok", **_HEALTH_STATE}).encode("utf-8")
            self._send_bytes(200, "application/json", payload, False)

        def do_POST(self) -> None:  # noqa: N802
            parsed = urlparse(self.path)
            path = parsed.path
            query = parse_qs(parsed.query)
            if not self._check_token(query):
                self._send_bytes(403, "text/plain", b"Forbidden", True)
                return

            if path == "/ai_reset":
                if ai_voice is not None:
                    ai_voice.reset_chat()
                self._send_bytes(200, "text/plain", b"OK", True)
                return

            if path == "/ai_chat":
                if ai_voice is None:
                    self._send_bytes(503, "text/plain", b"ai_voice module unavailable", True)
                    return
                try:
                    length = int(self.headers.get("Content-Length", "0"))
                    wav_bytes = self.rfile.read(length) if length > 0 else b""
                    if len(wav_bytes) < 100:
                        self._send_bytes(400, "text/plain", b"Audio too short", True)
                        return
                    history = load_history()
                    latest_loc = history[0] if history else None
                    envelope = ai_voice.handle_voice_turn(wav_bytes, latest_loc=latest_loc)
                    self._send_bytes(200, "application/octet-stream", envelope, True)
                except Exception as exc:
                    print(f"  [AI-VOICE] Error: {exc}")
                    self._send_bytes(500, "text/plain", str(exc).encode("utf-8"), True)
                return

            if path == "/ai_chat_stream":
                if ai_voice is None:
                    self._send_bytes(503, "text/plain", b"ai_voice module unavailable", True)
                    return
                try:
                    length = int(self.headers.get("Content-Length", "0"))
                    wav_bytes = self.rfile.read(length) if length > 0 else b""
                    if len(wav_bytes) < 100:
                        self._send_bytes(400, "text/plain", b"Audio too short", True)
                        return
                    history = load_history()
                    latest_loc = history[0] if history else None
                    self.send_response(200)
                    self.send_header("Content-Type", "application/octet-stream")
                    self.send_header("Connection", "close")
                    self.end_headers()
                    for frame in ai_voice.stream_voice_turn(wav_bytes, latest_loc=latest_loc):
                        self.wfile.write(frame)
                        self.wfile.flush()
                except BrokenPipeError:
                    print("  [AI-VOICE] Stream interrupted (barge-in)")
                except Exception as exc:
                    print(f"  [AI-VOICE] Stream error: {exc}")
                return

            self._send_bytes(404, "text/plain", b"Not found", True)

        def log_message(self, format: str, *args) -> None:  # noqa: A002
            return

    server = ThreadingHTTPServer(("0.0.0.0", port), HealthHandler)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    print(f"[WEB] Health & Live Map server listening on 0.0.0.0:{port} (map_enabled={bool(MAP_TOKEN)})")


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
        record_location("Google Find Hub", label, latest)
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

        if label == "SOS" or OK_SEND_EMAIL:
            print(f"  [{label}] NEW PING! Sending email alert...")
            format_and_send(label, description, latest)
        else:
            print(f"  [{label}] NEW PING updated on Live Map (email silenced for OK/TAG).")
        state[label] = latest["timestamp"]
        save_state(state)

    # Gentle batched Apple Find My poll (every APPLE_POLL_INTERVAL_SECONDS, default 5 min)
    poll_apple_once(state)


def main() -> None:
    _install_persistent_log()
    parser = argparse.ArgumentParser(description="deadphone-sos Google Find Hub watcher.")
    parser.add_argument("--once", action="store_true", help="Poll once and exit.")
    args = parser.parse_args()

    interval = int(os.getenv("POLL_INTERVAL_SECONDS", "60"))
    if args.once:
        poll_once()
        return

    web_port = (os.getenv("MAP_PORT", "") or os.getenv("PORT", "")).strip()
    if web_port.isdigit():
        start_health_server(int(web_port))

    print(f"Watching Google Find Hub every {interval}s. Press Ctrl+C to stop.")
    while True:
        try:
            poll_once()
        except Exception as exc:
            print(f"[ERROR] Poll loop exception: {exc}")
        time.sleep(interval)


if __name__ == "__main__":
    main()
