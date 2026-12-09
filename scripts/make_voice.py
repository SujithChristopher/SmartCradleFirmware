"""Generate the cradle's voice prompts with ElevenLabs and build them into the firmware.

    uv run --no-project python scripts/make_voice.py --env-file <path to a .env with ELEVENLABS_API_KEY>

The key can also come from the ELEVENLABS_API_KEY environment variable. It is never printed.
Writes scripts/voice/<name>.wav (16 kHz 16-bit mono, for listening) and
firmware/Cradle/voice_clips.cpp (8-bit mu-law at 16 kHz, played by speaker.cpp).
Use --reuse to rebuild voice_clips.cpp from the WAVs without calling ElevenLabs.
"""

import argparse
import json
import os
import struct
import urllib.request
import wave
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
WAV_DIR = ROOT / "scripts" / "voice"
OUT_CPP = ROOT / "firmware" / "Cradle" / "voice_clips.cpp"

VOICE_ID = "EXAVITQu4vr4xnSDxMaL"  # "Sarah - Mature, Reassuring, Confident" (female)
MODEL = "eleven_multilingual_v2"
RATE = 16000

# name -> text. The names are the firmware's Voice enum (voice_clips.h), in the same order.
CLIPS = {
    "welcome": "Welcome to Hope House's Smart Cradle. Please open the door, and keep the baby safely inside.",
    "baby_detected": "Baby detected. Please close the door gently.",
}


def api_key(env_file: str | None) -> str:
    if os.environ.get("ELEVENLABS_API_KEY"):
        return os.environ["ELEVENLABS_API_KEY"]
    if env_file:
        for line in open(env_file, encoding="utf-8"):
            if line.startswith("ELEVENLABS_API_KEY="):
                return line.split("=", 1)[1].strip().strip("\"'")
    raise SystemExit("ELEVENLABS_API_KEY not set and not found in --env-file")


def tts(key: str, text: str) -> bytes:
    req = urllib.request.Request(
        f"https://api.elevenlabs.io/v1/text-to-speech/{VOICE_ID}?output_format=pcm_{RATE}",
        data=json.dumps(
            {
                "text": text,
                "model_id": MODEL,
                "voice_settings": {"stability": 0.6, "similarity_boost": 0.8, "style": 0.0, "speed": 0.95},
            }
        ).encode(),
        headers={"xi-api-key": key, "Content-Type": "application/json"},
    )
    return urllib.request.urlopen(req, timeout=60).read()  # raw s16le mono


def trim(samples: list[int], thresh: int = 300, pad: int = RATE // 20) -> list[int]:
    """Drop leading/trailing silence, keeping 50 ms either side."""
    idx = [i for i, s in enumerate(samples) if abs(s) > thresh]
    if not idx:
        return samples
    return samples[max(0, idx[0] - pad) : idx[-1] + pad]


def loud(samples: list[int], cut_hz: float = 250.0, thresh_db: float = -34.0, ratio: float = 8.0) -> list[int]:
    """Make speech louder on a small speaker: cut the bass it can't reproduce (first-order
    high-pass), compress (5 ms attack, 80 ms release) so quiet syllables come up, then raise the
    gain until the peaks reach full scale, with a soft (tanh) limit on the few that overshoot."""
    import math

    a = 1.0 / (1.0 + 2 * math.pi * cut_hz / RATE)
    x = [v / 32768.0 for v in samples]
    hp, prev_in, prev_out = [], 0.0, 0.0
    for v in x:
        prev_out = a * (prev_out + v - prev_in)
        prev_in = v
        hp.append(prev_out)
    att, rel = math.exp(-1 / (0.005 * RATE)), math.exp(-1 / (0.080 * RATE))
    env, out = 0.0, []
    for v in hp:
        lvl = abs(v)
        env = att * env + (1 - att) * lvl if lvl > env else rel * env + (1 - rel) * lvl
        db = 20 * math.log10(max(env, 1e-6))
        gain_db = (thresh_db - db) * (1 - 1 / ratio) if db > thresh_db else 0.0
        out.append(v * 10 ** (gain_db / 20))
    peak = sorted(abs(v) for v in out)[int(len(out) * 0.995)]  # the top 0.5 % go into the soft limit
    g = 0.95 / max(peak, 1e-6)
    return [int(32767 * math.tanh(v * g)) for v in out]


def mulaw(s: int) -> int:
    """G.711 mu-law encode one 16-bit sample."""
    BIAS, CLIP = 0x84, 32635
    sign = 0x80 if s < 0 else 0
    s = min(abs(s), CLIP) + BIAS
    exp = 7
    while exp > 0 and not (s & (0x4000 >> (7 - exp))):
        exp -= 1
    mant = (s >> (exp + 3)) & 0x0F
    return ~(sign | (exp << 4) | mant) & 0xFF


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("--env-file")
    ap.add_argument("--reuse", action="store_true", help="use existing WAVs, no API call")
    args = ap.parse_args()
    WAV_DIR.mkdir(parents=True, exist_ok=True)

    clips: dict[str, list[int]] = {}
    key = None if args.reuse else api_key(args.env_file)
    for name, text in CLIPS.items():
        path = WAV_DIR / f"{name}.wav"
        if args.reuse:
            with wave.open(str(path)) as w:
                raw = w.readframes(w.getnframes())
        else:
            assert key is not None
            raw = tts(key, text)
        samples = trim(list(struct.unpack(f"<{len(raw) // 2}h", raw)))
        if not args.reuse:
            with wave.open(str(path), "wb") as w:
                w.setnchannels(1)
                w.setsampwidth(2)
                w.setframerate(RATE)
                w.writeframes(struct.pack(f"<{len(samples)}h", *samples))
        clips[name] = samples
        print(f"{name}: {len(samples) / RATE:.2f} s")

    out = [
        "// GENERATED by scripts/make_voice.py - do not edit. Voice prompts as 8-bit mu-law, 16 kHz mono.",
        f"// ElevenLabs voice {VOICE_ID}, model {MODEL}.",
        '#include "voice_clips.h"',
        "",
    ]
    for name, samples in clips.items():
        data = bytes(mulaw(s) for s in loud(samples))  # the WAVs stay untouched (natural level)
        out.append(f"// {CLIPS[name]}")
        out.append(f"static const uint8_t k_{name}[{len(data)}] = {{")
        for i in range(0, len(data), 24):
            out.append("  " + ",".join(str(b) for b in data[i : i + 24]) + ",")
        out.append("};")
        out.append("")
    out.append("const VoiceClip kVoiceClips[] = {")
    for name in clips:
        out.append(f'  {{"{name}", k_{name}, sizeof(k_{name})}},')
    out.append("};")
    out.append(f"const size_t kVoiceClipCount = {len(clips)};")
    OUT_CPP.write_text("\n".join(out) + "\n", encoding="utf-8")
    print(f"wrote {OUT_CPP.relative_to(ROOT)}")


if __name__ == "__main__":
    main()
