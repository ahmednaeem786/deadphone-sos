"""100% offline Google Authenticator QR importer for deadphone-sos.

Scans all images in `keys/qr_import/`, decodes `otpauth-migration://` (Google
Authenticator Export) and standard `otpauth://totp/` QR codes locally using
zxing-cpp, and writes gitignored `keys/totp_secrets.h` without printing secrets.
"""

import base64
import re
import sys
import urllib.parse
from pathlib import Path

from PIL import Image, ImageOps
import zxingcpp

REPO_ROOT = Path(__file__).resolve().parent.parent
QR_DIR = REPO_ROOT / "keys" / "qr_import"
OUT_PATH = REPO_ROOT / "keys" / "totp_secrets.h"


def _read_varint(buf: bytes, idx: int):
    val = 0
    shift = 0
    while idx < len(buf):
        b = buf[idx]
        idx += 1
        val |= (b & 0x7F) << shift
        if not (b & 0x80):
            return val, idx
        shift += 7
    return val, idx


def _parse_proto_fields(buf: bytes):
    idx = 0
    fields = []
    while idx < len(buf):
        tag, idx = _read_varint(buf, idx)
        field_num = tag >> 3
        wire_type = tag & 0x07
        if wire_type == 0:  # varint
            val, idx = _read_varint(buf, idx)
            fields.append((field_num, val))
        elif wire_type == 2:  # length-delimited
            length, idx = _read_varint(buf, idx)
            data = buf[idx : idx + length]
            idx += length
            fields.append((field_num, data))
        elif wire_type == 5:  # 32-bit
            idx += 4
        elif wire_type == 1:  # 64-bit
            idx += 8
        else:
            break
    return fields


def decode_migration_uri(uri: str):
    parsed = urllib.parse.urlparse(uri)
    qs = urllib.parse.parse_qs(parsed.query)
    if "data" not in qs:
        return []
    raw_b64 = qs["data"][0].replace(" ", "+")
    pad = "=" * ((4 - len(raw_b64) % 4) % 4)
    payload = base64.b64decode(raw_b64 + pad)

    accounts = []
    for fnum, fval in _parse_proto_fields(payload):
        if fnum != 1 or not isinstance(fval, bytes):
            continue
        secret_bytes = b""
        name = ""
        issuer = ""
        otp_type = 2  # TOTP default
        for pfnum, pfval in _parse_proto_fields(fval):
            if pfnum == 1 and isinstance(pfval, bytes):
                secret_bytes = pfval
            elif pfnum == 2 and isinstance(pfval, bytes):
                name = pfval.decode("utf-8", errors="replace")
            elif pfnum == 3 and isinstance(pfval, bytes):
                issuer = pfval.decode("utf-8", errors="replace")
            elif pfnum == 6 and isinstance(pfval, int):
                otp_type = pfval
        if not secret_bytes or otp_type == 1:  # skip HOTP
            continue
        b32 = base64.b32encode(secret_bytes).decode("ascii").rstrip("=")
        label = issuer.strip() if issuer.strip() else name.strip()
        if ":" in label and not issuer.strip():
            label = label.split(":", 1)[0].strip()
        accounts.append((label or "Account", b32))
    return accounts


def decode_standard_totp_uri(uri: str):
    parsed = urllib.parse.urlparse(uri)
    qs = urllib.parse.parse_qs(parsed.query)
    secret = qs.get("secret", [""])[0].strip().upper()
    if not secret:
        return []
    issuer = qs.get("issuer", [""])[0].strip()
    path_label = urllib.parse.unquote(parsed.path.lstrip("/"))
    label = issuer or (path_label.split(":", 1)[0].strip() if ":" in path_label else path_label)
    return [(label or "Account", secret)]


def decode_qr_from_image(img_path: Path):
    img = Image.open(img_path)
    img = ImageOps.exif_transpose(img)
    variants = [
        img,
        img.convert("L"),
        ImageOps.autocontrast(img.convert("L")),
    ]
    # Also try downscaled copy if high-res phone photo
    if max(img.size) > 1400:
        scale = 1200 / max(img.size)
        small = img.resize((int(img.width * scale), int(img.height * scale)))
        variants.append(small)
        variants.append(ImageOps.autocontrast(small.convert("L")))

    for v in variants:
        results = zxingcpp.read_barcodes(v)
        if results:
            return [r.text for r in results if r.text]
    return []


def main():
    pin = "1234"
    if OUT_PATH.exists():
        m = re.search(r'#define\s+TOTP_PIN\s+"(\d{4})"', OUT_PATH.read_text(encoding="utf-8"))
        if m:
            pin = m.group(1)
    if len(sys.argv) >= 3 and sys.argv[1] == "--pin":
        pin = sys.argv[2].strip()

    if not QR_DIR.exists():
        print(f"[ERROR] Folder not found: {QR_DIR}")
        sys.exit(1)

    images = sorted(
        p for p in QR_DIR.iterdir()
        if p.suffix.lower() in {".png", ".jpg", ".jpeg", ".webp", ".bmp"}
    )
    if not images:
        print(f"[ERROR] No image files found in {QR_DIR}")
        sys.exit(1)

    accounts = []
    seen_secrets = set()
    for img_path in images:
        texts = decode_qr_from_image(img_path)
        if not texts:
            print(f"[WARN] Could not detect QR code in {img_path.name}")
            continue
        for text in texts:
            if text.startswith("otpauth-migration://"):
                extracted = decode_migration_uri(text)
            elif text.startswith("otpauth://totp/"):
                extracted = decode_standard_totp_uri(text)
            else:
                print(f"[WARN] Unsupported QR content in {img_path.name}")
                extracted = []
            for label, b32 in extracted:
                if b32 not in seen_secrets:
                    seen_secrets.add(b32)
                    accounts.append((label, b32))

    if not accounts:
        print("[ERROR] No TOTP accounts decoded from QR images.")
        sys.exit(1)

    # Disambiguate duplicate issuer names cleanly (e.g. "Google 1", "Google 2")
    counts = {}
    for lbl, _ in accounts:
        counts[lbl] = counts.get(lbl, 0) + 1
    seen_lbl = {}
    final_accounts = []
    for lbl, b32 in accounts:
        if counts[lbl] > 1:
            seen_lbl[lbl] = seen_lbl.get(lbl, 0) + 1
            disp = f"{lbl[:14]} {seen_lbl[lbl]}"
        else:
            disp = lbl[:18]
        final_accounts.append((disp, b32))

    lines = [
        "#pragma once",
        "// LOCAL ONLY (gitignored!) - Imported offline from Google Authenticator QR",
        "",
        f'#define TOTP_PIN "{pin}"',
        "",
        "struct TotpAccount {",
        "  const char *name;",
        "  const char *base32Secret;",
        "};",
        "",
        "static const TotpAccount TOTP_ACCOUNTS[] = {",
    ]
    for disp, b32 in final_accounts:
        esc = disp.replace("\\", "\\\\").replace('"', '\\"')
        lines.append(f'    {{ "{esc}", "{b32}" }},')
    lines.append("};")
    lines.append("")

    OUT_PATH.write_text("\n".join(lines), encoding="utf-8")
    print(f"[OK] Imported {len(final_accounts)} TOTP account(s) into {OUT_PATH} (PIN preserved)")
    for i, (disp, _) in enumerate(final_accounts, 1):
        print(f"  {i}. {disp}")


if __name__ == "__main__":
    main()
