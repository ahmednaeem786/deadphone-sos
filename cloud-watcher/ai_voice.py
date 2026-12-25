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
import struct
import subprocess
import time
import wave

import edge_tts
import requests

GEMINI_MODEL = os.getenv("GEMINI_MODEL", "gemini-2.5-flash-lite").strip()
AI_USE_SEARCH = os.getenv("AI_USE_SEARCH", "0").strip().lower() in ("1", "true", "yes")
TTS_VOICE = os.getenv("AI_TTS_VOICE", "en-US-AndrewMultilingualNeural").strip()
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


def reset_chat() -> None:
    global _HISTORY, _LAST_TURN_TS
    _HISTORY = []
    _LAST_TURN_TS = 0.0


def normalize_far_field_wav(wav_bytes: bytes) -> bytes:
    """Strip DC offset and normalize quiet far-field mic audio to ~80% peak."""
    try:
        with wave.open(io.BytesIO(wav_bytes), "rb") as wf:
            params = wf.getparams()
            raw = wf.readframes(wf.getnframes())
        if len(raw) < 64 or params.sampwidth != 2:
            return wav_bytes
        samples = array.array("h")
        samples.frombytes(raw)
        n = len(samples)
        if n == 0:
            return wav_bytes
        mean = sum(samples) // n
        peak = max(abs(s - mean) for s in samples)
        if peak < 40:
            return wav_bytes
        gain = min(14.0, 26000.0 / peak)
        out = array.array("h", (max(-32767, min(32767, int((s - mean) * gain))) for s in samples))
        buf = io.BytesIO()
        with wave.open(buf, "wb") as wf_out:
            wf_out.setparams(params)
            wf_out.writeframes(out.tobytes())
        return buf.getvalue()
    except Exception:
        return wav_bytes


def _call_gemini_audio(wav_bytes: bytes) -> str:
    global _HISTORY, _LAST_TURN_TS
    api_key = os.getenv("GEMINI_API_KEY", "").strip()
    if not api_key:
        raise RuntimeError("GEMINI_API_KEY not set in .env on Azure VM")

    now = time.time()
    if _LAST_TURN_TS > 0 and (now - _LAST_TURN_TS) > SESSION_TTL_SECONDS:
        _HISTORY = []
    _LAST_TURN_TS = now

    norm_wav = normalize_far_field_wav(wav_bytes)
    b64_audio = base64.b64encode(norm_wav).decode("ascii")

    user_turn = {
        "role": "user",
        "parts": [
            {"inline_data": {"mime_type": "audio/wav", "data": b64_audio}},
            {"text": "Respond naturally to what I just said."},
        ],
    }

    # Keep only text-only past turns in memory + current audio turn to stay fast & light
    contents = list(_HISTORY[-(MAX_TURNS * 2) :]) + [user_turn]

    payload = {
        "system_instruction": {"parts": [{"text": SYSTEM_PROMPT}]},
        "contents": contents,
        "generationConfig": {
            "temperature": 0.7,
            "maxOutputTokens": 180,
        },
    }
    if AI_USE_SEARCH:
        payload["tools"] = [{"google_search": {}}]

    # Try primary model first, then fall back cleanly on rate-limit / overload
    candidate_models = list(dict.fromkeys([GEMINI_MODEL, "gemini-2.5-flash-lite", "gemini-2.5-flash"]))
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

    # Store compact text turn in conversation history
    _HISTORY.append({"role": "user", "parts": [{"text": "(spoken voice turn)"}]})
    _HISTORY.append({"role": "model", "parts": [{"text": reply_text}]})
    if len(_HISTORY) > MAX_TURNS * 2:
        _HISTORY = _HISTORY[-(MAX_TURNS * 2) :]
    return reply_text


async def _synth_mp3(text: str) -> bytes:
    comm = edge_tts.Communicate(text, TTS_VOICE, rate="+0%")
    chunks = []
    async for chunk in comm.stream():
        if chunk["type"] == "audio":
            chunks.append(chunk["data"])
    return b"".join(chunks)


def synthesize_pcm_16k(text: str) -> bytes:
    """Convert reply text to crisp 16 kHz 16-bit mono PCM tuned for micro-speakers."""
    mp3_bytes = asyncio.run(_synth_mp3(text))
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


def handle_voice_turn(wav_bytes: bytes) -> bytes:
    """Process one voice turn and return [4B LE text_len][UTF-8 text][16kHz mono PCM]."""
    t0 = time.time()
    reply_text = _call_gemini_audio(wav_bytes)
    t1 = time.time()
    pcm_bytes = synthesize_pcm_16k(reply_text)
    t2 = time.time()
    print(
        f"  [AI-VOICE] Gemini={t1 - t0:.2f}s TTS={t2 - t1:.2f}s "
        f"pcm={len(pcm_bytes) // 1024}KB reply={reply_text[:80]!r}"
    )
    text_bytes = reply_text.encode("utf-8")
    return struct.pack("<I", len(text_bytes)) + text_bytes + pcm_bytes
