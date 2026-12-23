"""One-time Spotify OAuth helper for deadphone-sos Pocket Spotify Remote.

Generates a full-scope Refresh Token and writes gitignored `keys/spotify_secrets.h`.
Make sure `http://127.0.0.1:8888/callback` is added under Redirect URIs in your
Spotify Developer Dashboard app settings.
"""

import base64
import http.server
import json
import os
import sys
import urllib.parse
import urllib.request
import webbrowser
from pathlib import Path

REDIRECT_URI = "http://127.0.0.1:8888/callback"
SCOPES = " ".join([
    "user-read-playback-state",
    "user-modify-playback-state",
    "user-read-currently-playing",
    "playlist-read-private",
    "playlist-read-collaborative",
    "user-library-read",
])

REPO_ROOT = Path(__file__).resolve().parent.parent
SECRETS_PATH = REPO_ROOT / "keys" / "spotify_secrets.h"


def exchange_code(client_id: str, client_secret: str, code: str) -> dict:
    auth_b64 = base64.b64encode(f"{client_id}:{client_secret}".encode()).decode()
    body = urllib.parse.urlencode({
        "grant_type": "authorization_code",
        "code": code,
        "redirect_uri": REDIRECT_URI,
    }).encode()
    req = urllib.request.Request(
        "https://accounts.spotify.com/api/token",
        data=body,
        headers={
            "Authorization": f"Basic {auth_b64}",
            "Content-Type": "application/x-www-form-urlencoded",
        },
        method="POST",
    )
    with urllib.request.urlopen(req, timeout=15) as resp:
        return json.loads(resp.read().decode())


def main():
    if len(sys.argv) >= 3:
        client_id, client_secret = sys.argv[1].strip(), sys.argv[2].strip()
    else:
        client_id = input("Spotify Client ID: ").strip()
        client_secret = input("Spotify Client Secret: ").strip()

    auth_url = "https://accounts.spotify.com/authorize?" + urllib.parse.urlencode({
        "client_id": client_id,
        "response_type": "code",
        "redirect_uri": REDIRECT_URI,
        "scope": SCOPES,
        "show_dialog": "true",
    })

    result = {"code": None, "error": None}

    class CallbackHandler(http.server.BaseHTTPRequestHandler):
        def do_GET(self):
            parsed = urllib.parse.urlparse(self.path)
            if parsed.path != "/callback":
                self.send_response(404)
                self.end_headers()
                return
            qs = urllib.parse.parse_qs(parsed.query)
            if "code" in qs:
                result["code"] = qs["code"][0]
                self.send_response(200)
                self.send_header("Content-Type", "text/html")
                self.end_headers()
                self.wfile.write(b"<h2>Spotify linked to deadphone-sos! You can close this tab.</h2>")
            else:
                result["error"] = qs.get("error", ["unknown"])[0]
                self.send_response(400)
                self.send_header("Content-Type", "text/html")
                self.end_headers()
                self.wfile.write(f"<h2>Spotify auth error: {result['error']}</h2>".encode())

        def log_message(self, format, *args):
            pass

    server = http.server.HTTPServer(("127.0.0.1", 8888), CallbackHandler)
    print("\nOpening Spotify authorization in your browser...")
    print(f"If it doesn't open automatically, visit:\n{auth_url}\n")
    webbrowser.open(auth_url)

    while result["code"] is None and result["error"] is None:
        server.handle_request()
    server.server_close()

    if result["error"]:
        print(f"[ERROR] Spotify authorization failed: {result['error']}")
        sys.exit(1)

    tokens = exchange_code(client_id, client_secret, result["code"])
    refresh_token = tokens.get("refresh_token", "")
    access_token = tokens.get("access_token", "")
    if not refresh_token:
        print("[ERROR] No refresh_token returned:", tokens)
        sys.exit(1)

    SECRETS_PATH.parent.mkdir(parents=True, exist_ok=True)
    SECRETS_PATH.write_text(
        "#pragma once\n"
        "// LOCAL ONLY (gitignored!) - Spotify Web API credentials for Pocket Spotify Remote\n\n"
        f'#define SPOTIFY_CLIENT_ID     "{client_id}"\n'
        f'#define SPOTIFY_CLIENT_SECRET "{client_secret}"\n'
        f'#define SPOTIFY_REFRESH_TOKEN "{refresh_token}"\n',
        encoding="utf-8",
    )
    print(f"[OK] Saved Refresh Token to {SECRETS_PATH}")

    # Quick live sanity test of devices + playlists
    for ep in ("me/player/devices", "me/playlists?limit=3"):
        try:
            req = urllib.request.Request(
                f"https://api.spotify.com/v1/{ep}",
                headers={"Authorization": f"Bearer {access_token}"},
            )
            with urllib.request.urlopen(req, timeout=10) as r:
                data = json.loads(r.read().decode())
                if "devices" in data:
                    names = [f"{d['name']} ({d['type']})" for d in data["devices"]]
                    print(f"[TEST] Active Spotify devices: {names or 'None active right now'}")
                elif "items" in data:
                    names = [p["name"] for p in data["items"] if p]
                    print(f"[TEST] Top playlists: {names}")
        except Exception as exc:
            print(f"[WARN] Test {ep}: {exc}")


if __name__ == "__main__":
    main()
