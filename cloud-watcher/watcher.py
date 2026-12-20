"""deadphone-sos Layer 1 Watcher: Apple Find My -> Gmail SMTP Alert.

Usage:
  1. Test Gmail SMTP only (no Apple ID needed yet):
       python cloud-watcher/watcher.py --test-email

  2. One-time interactive login to your BURNER Apple ID (saves keys/account.json):
       python cloud-watcher/watcher.py --login

  3. Run a single poll check (ideal for GitHub Actions cron):
       python cloud-watcher/watcher.py --once

  4. Run continuous polling loop (default, for local PC / VPS / Realme 9):
       python cloud-watcher/watcher.py
"""

from __future__ import annotations

import argparse
import getpass
import json
import os
import smtplib
import ssl
import time
from datetime import datetime, timezone
from email.message import EmailMessage
from pathlib import Path

from dotenv import load_dotenv
from findmy import (
    AppleAccount,
    KeyPair,
    LocalAnisetteProvider,
    LoginState,
    RemoteAnisetteProvider,
)

REPO_ROOT = Path(__file__).resolve().parent.parent
load_dotenv(REPO_ROOT / ".env")


def _env_path(var_name: str, default_rel: str) -> Path:
    val = os.getenv(var_name, default_rel)
    p = Path(val)
    return p if p.is_absolute() else REPO_ROOT / p


def load_state(path: Path) -> dict:
    if path.exists():
        try:
            return json.loads(path.read_text(encoding="utf-8"))
        except json.JSONDecodeError:
            return {}
    return {}


def save_state(path: Path, state: dict) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(state, indent=2), encoding="utf-8")


def send_email(subject: str, body: str) -> None:
    host = os.getenv("SMTP_HOST", "smtp.gmail.com")
    port = int(os.getenv("SMTP_PORT", "465"))
    user = os.getenv("SMTP_USER", "").strip()
    password = os.getenv("SMTP_APP_PASSWORD", "").replace(" ", "").strip()
    recipients_raw = os.getenv("ALERT_RECIPIENTS", "").strip()

    if not user or not password or not recipients_raw:
        raise RuntimeError(
            "Missing SMTP_USER, SMTP_APP_PASSWORD, or ALERT_RECIPIENTS in .env"
        )

    recipients = [r.strip() for r in recipients_raw.split(",") if r.strip()]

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


def format_alert(label: str, description: str, report) -> tuple[str, str]:
    lat = report.latitude
    lon = report.longitude
    ts = report.timestamp
    if ts.tzinfo is None:
        ts = ts.replace(tzinfo=timezone.utc)
    ts_str = ts.astimezone().strftime("%Y-%m-%d %H:%M:%S %Z")
    maps_url = f"https://maps.google.com/?q={lat},{lon}"
    acc = getattr(report, "horizontal_accuracy", None)
    acc_str = f"±{acc:.0f}m" if isinstance(acc, (int, float)) else "unknown"

    if label == "SOS":
        subject = f"🚨 SOS ALERT — NEED HELP ({ts_str})"
    else:
        subject = f"🟢 Status Check-In: {label} ({ts_str})"

    body = (
        f"Status: {label} — {description}\n"
        f"Time:   {ts_str}\n"
        f"Coords: {lat:.6f}, {lon:.6f} (accuracy: {acc_str})\n"
        f"Map:    {maps_url}\n\n"
        f"Sent automatically by deadphone-sos."
    )
    return subject, body


def interactive_login(account_path: Path) -> None:
    print("=== One-Time Apple Find My Login ===")
    email = input("Apple ID email: ").strip()
    password = getpass.getpass("Password: ")

    ani_url = os.getenv("ANISETTE_URL", "https://ani.sidestore.io").strip()
    if ani_url.lower() == "local":
        print("[ANISETTE] Using LocalAnisetteProvider...")
        anisette = LocalAnisetteProvider()
    else:
        print(f"[ANISETTE] Using RemoteAnisetteProvider: {ani_url}")
        anisette = RemoteAnisetteProvider(ani_url)

    acc = AppleAccount(anisette)
    state = acc.login(email, password)

    if state == LoginState.REQUIRE_2FA:
        methods = acc.get_2fa_methods()
        for i, m in enumerate(methods):
            print(f"  [{i}] {m}")
        idx = int(input("Select 2FA method index: ").strip())
        method = methods[idx]
        method.request()
        code = input("Enter 6-digit 2FA code: ").strip()
        state = method.submit(code)

    if state != LoginState.LOGGED_IN:
        raise RuntimeError(f"Login failed, final state: {state}")

    account_path.parent.mkdir(parents=True, exist_ok=True)
    acc.to_json(account_path)
    print(f"[OK] Saved authenticated session to {account_path}")


def poll_once(acc: AppleAccount, keys: list[tuple[str, str, KeyPair]], state_path: Path) -> None:
    state = load_state(state_path)
    now_str = datetime.now().strftime("%H:%M:%S")
    print(f"[{now_str}] Polling Apple Find My for {len(keys)} key(s)...")

    for label, description, kp in keys:
        try:
            report = acc.fetch_location(kp)
        except Exception as exc:
            print(f"  [{label}] Error fetching location: {exc}")
            continue

        if report is None:
            print(f"  [{label}] No location report yet.")
            continue

        ts = report.timestamp
        if ts.tzinfo is None:
            ts = ts.replace(tzinfo=timezone.utc)
        ts_iso = ts.isoformat()

        last_seen = state.get(label)
        if ts_iso == last_seen:
            print(f"  [{label}] Same report as before ({ts_iso}).")
            continue

        print(f"  [{label}] NEW PING at {report.latitude:.6f}, {report.longitude:.6f} ({ts_iso})")
        subject, body = format_alert(label, description, report)
        send_email(subject, body)
        state[label] = ts_iso
        save_state(state_path, state)


def load_keys() -> list[tuple[str, str, KeyPair]]:
    entries = []
    for label, env_var, default_rel in [
        ("OK", "OK_KEY_JSON", "keys/OK_devices.json"),
        ("SOS", "SOS_KEY_JSON", "keys/SOS_devices.json"),
    ]:
        p = _env_path(env_var, default_rel)
        if not p.exists():
            print(f"[WARN] Key file not found: {p}")
            continue
        raw = json.loads(p.read_text(encoding="utf-8"))
        kp = KeyPair.from_json(raw)
        entries.append((label, raw.get("description", label), kp))
    if not entries:
        raise RuntimeError("No key files found. Run generate_keys.py first.")
    return entries


def main() -> None:
    parser = argparse.ArgumentParser(description="deadphone-sos Find My -> Gmail watcher.")
    parser.add_argument("--login", action="store_true", help="One-time Apple ID login.")
    parser.add_argument("--test-email", action="store_true", help="Send a test Gmail alert.")
    parser.add_argument("--once", action="store_true", help="Poll once and exit.")
    args = parser.parse_args()

    account_path = _env_path("APPLE_ACCOUNT_JSON", "keys/account.json")
    state_path = _env_path("STATE_FILE", "keys/state.json")

    if args.test_email:
        send_email(
            "🧪 deadphone-sos Test Alert",
            "Gmail SMTP is working!\n\nExample map link: https://maps.google.com/?q=3.1390,101.6869\n",
        )
        return

    if args.login:
        interactive_login(account_path)
        return

    if not account_path.exists():
        raise RuntimeError(
            f"Missing {account_path}. Run: python cloud-watcher/watcher.py --login"
        )

    keys = load_keys()
    acc = AppleAccount.from_json(account_path)
    interval = int(os.getenv("POLL_INTERVAL_SECONDS", "120"))

    if args.once:
        poll_once(acc, keys, state_path)
        return

    print(f"Watching Apple Find My every {interval}s. Press Ctrl+C to stop.")
    while True:
        poll_once(acc, keys, state_path)
        time.sleep(interval)


if __name__ == "__main__":
    main()
