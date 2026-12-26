"""Continuous Voice AI backend for deadphone-sos Desk Companion.

Receives 16 kHz 16-bit mono WAV from the ESP32-S3, normalizes far-field mic
audio, calls Gemini 2.5 Flash (with Google Search grounding + multi-turn
memory), synthesizes a crisp Microsoft Neural Voice reply via edge-tts +
ffmpeg (16 kHz 16-bit mono PCM), and returns a compact binary envelope:
  [4-byte LE text_len][UTF-8 reply text][raw 16kHz 16-bit mono PCM]
"""

import array
import asyncio
import base64
import io
import os
import re
import struct
import subprocess
import time
import wave
from datetime import datetime, timedelta, timezone

import edge_tts
import requests

GEMINI_MODEL = os.getenv("GEMINI_MODEL", "gemini-2.5-flash").strip()
AI_USE_SEARCH = os.getenv("AI_USE_SEARCH", "0").strip().lower() in ("1", "true", "yes")
GROQ_STT_MODEL = os.getenv("GROQ_STT_MODEL", "whisper-large-v3-turbo").strip()
TTS_VOICE = os.getenv("AI_TTS_VOICE", "en-US-ChristopherNeural").strip()
MAX_TURNS = 10
SESSION_TTL_SECONDS = 1800  # Auto-reset conversation after 30 min idle

SYSTEM_PROMPT = (
    "You are a sharp, friendly, natural-sounding voice AI desk companion living "
    "inside a pocket 1.54-inch smartwatch next to the user's PC. "
    "Keep every answer concise: 1 to 3 short spoken sentences (under 40 words) "
    "unless the user asks for details. "
    "Reply in plain text only — no markdown, no asterisks, no bullet points, no emojis."
)

_HISTORY: list[dict] = []
_LAST_TURN_TS: float = 0.0

_GEO_CACHE: dict = {"lat": None, "lon": None, "place": ""}
_WEATHER_CACHE: dict = {"lat": None, "lon": None, "ts": 0.0, "summary": "", "tz_name": "Asia/Kuala_Lumpur", "utc_offset": 8 * 3600}

_WMO_CODES = {
    0: "Clear sky",
    1: "Mainly clear",
    2: "Partly cloudy",
    3: "Overcast",
    45: "Foggy",
    48: "Depositing rime fog",
    51: "Light drizzle",
    53: "Moderate drizzle",
    55: "Dense drizzle",
    61: "Slight rain",
    63: "Moderate rain",
    65: "Heavy rain",
    80: "Light rain showers",
    81: "Moderate rain showers",
    82: "Heavy rain showers",
    95: "Thunderstorm",
    96: "Thunderstorm with slight hail",
    99: "Thunderstorm with heavy hail",
}


def _get_live_context(latest_loc: dict | None = None) -> str:
    """Build live local time, beacon GPS city/area, and Open-Meteo weather context."""
    lat = float(os.getenv("DEFAULT_LAT", "0.0") or "0.0")
    lon = float(os.getenv("DEFAULT_LON", "0.0") or "0.0")
    has_coords = (lat != 0.0 or lon != 0.0)
    if isinstance(latest_loc, dict) and "latitude" in latest_loc and "longitude" in latest_loc:
        try:
            lat = float(latest_loc["latitude"])
            lon = float(latest_loc["longitude"])
            has_coords = True
        except (TypeError, ValueError):
            pass

    now = time.time()

    # 1) Reverse-geocode area when beacon moves > ~500m (cached)
    moved_geo = (
        _GEO_CACHE["lat"] is None
        or abs(lat - _GEO_CACHE["lat"]) > 0.005
        or abs(lon - _GEO_CACHE["lon"]) > 0.005
    )
    if has_coords and (moved_geo or not _GEO_CACHE["place"]):
        try:
            r = requests.get(
                "https://nominatim.openstreetmap.org/reverse",
                params={"format": "jsonv2", "lat": f"{lat:.5f}", "lon": f"{lon:.5f}", "zoom": 14},
                headers={"User-Agent": "deadphone-sos-companion/1.0"},
                timeout=4,
            )
            if r.status_code == 200:
                addr = r.json().get("address", {})
                parts = []
                for k in ("suburb", "neighbourhood", "town", "city", "state", "country"):
                    val = addr.get(k)
                    if val and val not in parts:
                        parts.append(val)
                if parts:
                    _GEO_CACHE["place"] = ", ".join(parts[:4])
                    _GEO_CACHE["lat"] = lat
                    _GEO_CACHE["lon"] = lon
        except Exception:
            pass

    # 2) Fetch live Open-Meteo weather + local timezone (10-min TTL)
    moved_wx = (
        _WEATHER_CACHE["lat"] is None
        or abs(lat - _WEATHER_CACHE["lat"]) > 0.01
        or abs(lon - _WEATHER_CACHE["lon"]) > 0.01
    )
    if has_coords and (moved_wx or (now - _WEATHER_CACHE["ts"]) > 600 or not _WEATHER_CACHE["summary"]):
        try:
            r = requests.get(
                "https://api.open-meteo.com/v1/forecast",
                params={
                    "latitude": f"{lat:.4f}",
                    "longitude": f"{lon:.4f}",
                    "current": "temperature_2m,relative_humidity_2m,apparent_temperature,weather_code,wind_speed_10m",
                    "daily": "temperature_2m_max,temperature_2m_min,precipitation_probability_max",
                    "timezone": "auto",
                    "forecast_days": 1,
                },
                timeout=4,
            )
            if r.status_code == 200:
                d = r.json()
                cur = d.get("current", {})
                daily = d.get("daily", {})
                code = int(cur.get("weather_code", -1))
                cond = _WMO_CODES.get(code, "Mixed conditions")
                temp = cur.get("temperature_2m")
                feels = cur.get("apparent_temperature")
                hum = cur.get("relative_humidity_2m")
                wind = cur.get("wind_speed_10m")
                hi = (daily.get("temperature_2m_max") or [None])[0]
                lo = (daily.get("temperature_2m_min") or [None])[0]
                rain = (daily.get("precipitation_probability_max") or [None])[0]
                _WEATHER_CACHE["summary"] = (
                    f"{temp}°C (feels like {feels}°C), {cond}, humidity {hum}%, wind {wind} km/h. "
                    f"Today's high {hi}°C, low {lo}°C, rain chance {rain}%."
                )
                _WEATHER_CACHE["tz_name"] = d.get("timezone") or _WEATHER_CACHE["tz_name"]
                _WEATHER_CACHE["utc_offset"] = int(d.get("utc_offset_seconds", _WEATHER_CACHE["utc_offset"]))
                _WEATHER_CACHE["lat"] = lat
                _WEATHER_CACHE["lon"] = lon
                _WEATHER_CACHE["ts"] = now
        except Exception:
            pass

    tz = timezone(timedelta(seconds=_WEATHER_CACHE["utc_offset"]))
    local_dt = datetime.now(tz).strftime("%A, %b %d, %Y, %I:%M %p")
    lines = [
        "\n\nLive context right now (use directly if the user asks about time, location, or weather):",
        f"- Local date and time: {local_dt} ({_WEATHER_CACHE['tz_name']})",
    ]
    if _GEO_CACHE["place"]:
        lines.append(f"- User's current location (live beacon GPS): {_GEO_CACHE['place']}")
    if _WEATHER_CACHE["summary"]:
        lines.append(f"- Live weather there: {_WEATHER_CACHE['summary']}")
    return "\n".join(lines)


def reset_chat() -> None:
    global _HISTORY, _LAST_TURN_TS
    _HISTORY = []
    _LAST_TURN_TS = 0.0


def enhance_mic_wav(wav_bytes: bytes) -> bytes:
    """Denoise and dynamically level far-field mic WAV via ffmpeg before STT/Gemini."""
    try:
        proc = subprocess.run(
            [
                "ffmpeg",
                "-hide_banner",
                "-loglevel",
                "error",
                "-f",
                "wav",
                "-i",
                "pipe:0",
                "-af",
                "highpass=f=120,lowpass=f=7200,afftdn=nf=-25,dynaudnorm=f=150:g=15:p=0.9",
                "-ar",
                "16000",
                "-ac",
                "1",
                "-f",
                "wav",
                "pipe:1",
            ],
            input=wav_bytes,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            timeout=10,
            check=False,
        )
        if proc.returncode == 0 and len(proc.stdout) > 44:
            return proc.stdout
    except Exception:
        pass
    return wav_bytes


def _transcribe_groq_whisper(wav_bytes: bytes) -> str:
    """Optional ultra-accurate STT via Groq Whisper (used automatically if GROQ_API_KEY is set)."""
    groq_key = os.getenv("GROQ_API_KEY", "").strip()
    if not groq_key:
        return ""
    try:
        r = requests.post(
            "https://api.groq.com/openai/v1/audio/transcriptions",
            headers={"Authorization": f"Bearer {groq_key}"},
            files={"file": ("turn.wav", wav_bytes, "audio/wav")},
            data={"model": GROQ_STT_MODEL, "response_format": "json"},
            timeout=12,
        )
        if r.status_code == 200:
            text = (r.json().get("text") or "").strip()
            if text:
                return text
        else:
            print(f"  [AI-VOICE] Groq Whisper HTTP {r.status_code}: {r.text[:120]}")
    except Exception as exc:
        print(f"  [AI-VOICE] Groq Whisper fallback: {exc}")
    return ""


def _call_gemini_text_or_audio(
    clean_wav: bytes,
    transcript: str,
    latest_loc: dict | None = None,
) -> str:
    global _HISTORY, _LAST_TURN_TS
    api_key = os.getenv("GEMINI_API_KEY", "").strip()
    if not api_key:
        raise RuntimeError("GEMINI_API_KEY not set in .env on Azure VM")

    now = time.time()
    if _LAST_TURN_TS > 0 and (now - _LAST_TURN_TS) > SESSION_TTL_SECONDS:
        _HISTORY = []
    _LAST_TURN_TS = now

    if transcript:
        user_turn = {"role": "user", "parts": [{"text": transcript}]}
    else:
        b64_audio = base64.b64encode(clean_wav).decode("ascii")
        user_turn = {
            "role": "user",
            "parts": [
                {"inline_data": {"mime_type": "audio/wav", "data": b64_audio}},
                {"text": "Respond naturally to what I just said."},
            ],
        }

    # Keep only text-only past turns in memory + current turn to stay fast & light
    contents = list(_HISTORY[-(MAX_TURNS * 2) :]) + [user_turn]

    live_ctx = _get_live_context(latest_loc)
    payload = {
        "system_instruction": {"parts": [{"text": SYSTEM_PROMPT + live_ctx}]},
        "contents": contents,
        "generationConfig": {
            "temperature": 0.7,
            "maxOutputTokens": 180,
        },
    }
    if AI_USE_SEARCH:
        payload["tools"] = [{"google_search": {}}]

    # Try primary model first, then fall back cleanly on rate-limit / overload
    candidate_models = list(dict.fromkeys([GEMINI_MODEL, "gemini-2.5-flash", "gemini-2.5-flash-lite"]))
    resp = None
    last_err = ""
    for model_name in candidate_models:
        url = (
            f"https://generativelanguage.googleapis.com/v1beta/models/"
            f"{model_name}:generateContent?key={api_key}"
        )
        resp = requests.post(url, json=payload, timeout=25)
        if resp.status_code == 200:
            break
        last_err = f"Gemini ({model_name}) HTTP {resp.status_code}: {resp.text[:160]}"
        if resp.status_code not in (429, 500, 503):
            break
    if resp is None or resp.status_code != 200:
        raise RuntimeError(last_err or "Gemini request failed")

    data = resp.json()
    parts = (
        data.get("candidates", [{}])[0]
        .get("content", {})
        .get("parts", [])
    )
    reply_text = " ".join(p.get("text", "").strip() for p in parts if p.get("text")).strip()
    if not reply_text:
        reply_text = "Sorry, I didn't quite catch that. Could you repeat?"

    # Clean stray markdown just in case
    reply_text = reply_text.replace("**", "").replace("*", "").replace("#", "").strip()

    # Store compact text turn in conversation history (uses exact Groq transcript when available!)
    _HISTORY.append({"role": "user", "parts": [{"text": transcript or "(spoken voice turn)"}]})
    _HISTORY.append({"role": "model", "parts": [{"text": reply_text}]})
    if len(_HISTORY) > MAX_TURNS * 2:
        _HISTORY = _HISTORY[-(MAX_TURNS * 2) :]
    if transcript:
        print(f"  [AI-VOICE] Groq STT: {transcript[:80]!r}")
    return reply_text


def _call_gemini_audio(wav_bytes: bytes, latest_loc: dict | None = None) -> str:
    clean_wav = enhance_mic_wav(wav_bytes)
    transcript = _transcribe_groq_whisper(clean_wav)
    return _call_gemini_text_or_audio(clean_wav, transcript, latest_loc=latest_loc)


async def _synth_mp3(text: str, voice: str) -> bytes:
    comm = edge_tts.Communicate(text, voice, rate="+0%")
    chunks = []
    async for chunk in comm.stream():
        if chunk["type"] == "audio":
            chunks.append(chunk["data"])
    return b"".join(chunks)


def synthesize_pcm_16k(text: str) -> bytes:
    """Convert reply text to crisp 16 kHz 16-bit mono PCM tuned for micro-speakers."""
    mp3_bytes = b""
    voices = list(dict.fromkeys([TTS_VOICE, "en-US-GuyNeural", "en-US-AriaNeural"]))
    for v in voices:
        try:
            mp3_bytes = asyncio.run(_synth_mp3(text, v))
            if mp3_bytes:
                break
        except Exception as exc:
            print(f"  [AI-VOICE] TTS retry ({v}): {str(exc)[:90]}")
    if not mp3_bytes:
        return b""
    proc = subprocess.run(
        [
            "ffmpeg",
            "-hide_banner",
            "-loglevel",
            "error",
            "-f",
            "mp3",
            "-i",
            "pipe:0",
            "-af",
            "highpass=f=280,equalizer=f=2800:t=q:w=1.2:g=3.5,lowpass=f=7000,volume=0.85",
            "-ar",
            "16000",
            "-ac",
            "1",
            "-f",
            "s16le",
            "pipe:1",
        ],
        input=mp3_bytes,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        timeout=20,
        check=False,
    )
    return proc.stdout if proc.returncode == 0 else b""


def handle_voice_turn(wav_bytes: bytes, latest_loc: dict | None = None) -> bytes:
    """Process one voice turn and return [4B LE text_len][UTF-8 text][16kHz mono PCM]."""
    t0 = time.time()
    reply_text = _call_gemini_audio(wav_bytes, latest_loc=latest_loc)
    t1 = time.time()
    pcm_bytes = synthesize_pcm_16k(reply_text)
    t2 = time.time()
    print(
        f"  [AI-VOICE] Gemini={t1 - t0:.2f}s TTS={t2 - t1:.2f}s "
        f"pcm={len(pcm_bytes) // 1024}KB reply={reply_text[:80]!r}"
    )
    text_bytes = reply_text.encode("utf-8")
    return struct.pack("<I", len(text_bytes)) + text_bytes + pcm_bytes


def _pack_frame(ftype: int, payload: bytes = b"") -> bytes:
    """Typed stream packet: [1B type][4B LE len][payload].
      0x01 = Live backend stage text (e.g. TRANSCRIBING..., THINKING...)
      0x02 = Recognized user transcript (You: ...)
      0x03 = Final AI reply text
      0x04 = 16 kHz mono PCM sentence audio chunk
      0x00 = End of stream
    """
    if ftype == 0:
        return b"\x00"
    return struct.pack("<BI", ftype, len(payload)) + payload


def stream_voice_turn(wav_bytes: bytes, latest_loc: dict | None = None):
    """Stream real-time backend stages, transcript, reply text, and sentence PCM chunks."""
    t0 = time.time()
    yield _pack_frame(0x01, b"CLEANING AUDIO...")
    clean_wav = enhance_mic_wav(wav_bytes)

    yield _pack_frame(0x01, b"TRANSCRIBING...")
    transcript = _transcribe_groq_whisper(clean_wav)
    if transcript:
        yield _pack_frame(0x02, transcript.encode("utf-8"))

    yield _pack_frame(0x01, b"THINKING...")
    reply_text = _call_gemini_text_or_audio(clean_wav, transcript, latest_loc=latest_loc)
    t1 = time.time()

    yield _pack_frame(0x03, reply_text.encode("utf-8"))

    sentences = [s.strip() for s in re.split(r"(?<=[.!?])\s+", reply_text) if s.strip()]
    if not sentences:
        sentences = [reply_text]

    total_kb = 0
    for idx, sent in enumerate(sentences):
        if idx == 0:
            yield _pack_frame(0x01, b"GENERATING VOICE...")
        pcm = synthesize_pcm_16k(sent)
        if pcm:
            total_kb += len(pcm) // 1024
            yield _pack_frame(0x04, pcm)
            if idx == 0:
                print(
                    f"  [AI-VOICE] Stream 1st-chunk={time.time() - t0:.2f}s "
                    f"(LLM={t1 - t0:.2f}s) chunks={len(sentences)} reply={reply_text[:70]!r}"
                )
    yield _pack_frame(0x00)
    print(f"  [AI-VOICE] Stream complete total={time.time() - t0:.2f}s pcm={total_kb}KB")
