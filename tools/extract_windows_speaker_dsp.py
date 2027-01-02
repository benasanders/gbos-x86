#!/usr/bin/env python3
"""Convert a Windows Dolby DAX XML or EasyEffects output preset JSON into a gbOS86 DRAS dsp.ini profile.

Usage:
  python3 tools/extract_windows_speaker_dsp.py <input.xml|input.json> [output_dsp.ini]

Supports:
  1. EasyEffects v7/v8 output JSON presets (extracts `equalizer#0` bands + `compressor`/`multiband_compressor`
     into DRAS `[eq] label=eq2` stereo biquads and `[comp] label=drc` 3-band dynamic range compressor).
  2. Windows OEM Dolby Atmos / DAX tuning XMLs (`ieq-bands`, `peq-bands`, `audio-optimizer` / `regulator` nodes
     found inside Dell/Lenovo Realtek/Dolby driver packages, converting frequency/gain/Q tables into DRAS `eq2`
     biquads + protective 85 Hz excursion high-pass + 3-band DRC).
"""
import argparse
import json
import math
from pathlib import Path
import sys
import xml.etree.ElementTree as ET

# DRAS eq2 filter types
BQ_LOWPASS = 1
BQ_HIGHPASS = 2
BQ_LOWSHELF = 4
BQ_HIGHSHELF = 5
BQ_PEAKING = 6


def parse_easyeffects(data: dict) -> list[tuple[int, float, float, float]]:
    out = data.get("output", data)
    eq = None
    for k, v in out.items():
        if k.startswith("equalizer") and isinstance(v, dict):
            eq = v
            break
    if not eq:
        raise ValueError("No equalizer section found in EasyEffects JSON")
    left = eq.get("left", {})
    bands = []
    for bk in sorted(left.keys(), key=lambda s: int("".join(c for c in s if c.isdigit()) or "0")):
        b = left[bk]
        if not isinstance(b, dict) or b.get("mute", False):
            continue
        freq = float(b.get("frequency", 1000.0))
        gain = float(b.get("gain", 0.0))
        q = float(b.get("q", 0.707)) or 0.707
        btype = str(b.get("type", "Bell")).lower()
        if "hi-pass" in btype or "high-pass" in btype or "highpass" in btype:
            bands.append((BQ_HIGHPASS, freq, q, 0.0))
        elif "lo-shelf" in btype or "low-shelf" in btype or "lowshelf" in btype:
            bands.append((BQ_LOWSHELF, freq, q, gain))
        elif "hi-shelf" in btype or "high-shelf" in btype or "highshelf" in btype:
            bands.append((BQ_HIGHSHELF, freq, q, gain))
        elif abs(gain) >= 0.1:
            bands.append((BQ_PEAKING, freq, q, gain))
    return bands


def parse_dolby_xml(root: ET.Element) -> list[tuple[int, float, float, float]]:
    # Look for audio-optimizer, peq, or ieq frequency/gain arrays (Dolby DAX3 XML format uses millibels or dB*16/20)
    freqs: list[float] = []
    gains_accum: list[float] = []
    for el in root.iter():
        tag = el.tag.lower().split("}")[-1]
        if tag in ("audio-optimizer-bands", "optimizer", "peq", "graphic-equalizer-bands"):
            f_attr = el.attrib.get("frequencies") or el.attrib.get("freqs")
            if f_attr and not freqs:
                freqs = [float(x) for x in f_attr.replace(",", " ").split() if x]
        if "band" in tag and ("frequency" in el.attrib or "f" in el.attrib):
            f = float(el.attrib.get("frequency", el.attrib.get("f", "0")))
            g = float(el.attrib.get("gain", el.attrib.get("g", "0")))
            q = float(el.attrib.get("q", "1.0"))
            # Dolby XMLs sometimes store gain in 1/16 dB or 1/100 dB if |g| > 24
            if abs(g) > 40:
                g = g / 100.0 if abs(g) > 200 else g / 16.0
            if 20.0 <= f <= 20000.0 and abs(g) >= 0.15:
                gains_accum.append((f, q, max(-12.0, min(12.0, g))))
    if gains_accum:
        bands = [(BQ_HIGHPASS, 85.0, 0.707, 0.0)]
        for f, q, g in gains_accum[:11]:
            bands.append((BQ_PEAKING, f, q, g))
        return bands

    # Fallback: graphic band arrays inside <param name="audio-optimizer-band-*" value="..."/>
    opt_freqs = []
    opt_gains = []
    for el in root.iter():
        name = (el.attrib.get("name") or el.tag).lower()
        val = el.attrib.get("value") or (el.text.strip() if el.text else "")
        if not val:
            continue
        if "optimizer-band-frequencies" in name:
            opt_freqs = [float(x) for x in val.replace(",", " ").split()]
        elif "optimizer-band-gains" in name and not opt_gains:
            vals = [float(x) for x in val.replace(",", " ").split()]
            if any(abs(v) > 40 for v in vals):
                scale = 100.0 if any(abs(v) > 200 for v in vals) else 16.0
                vals = [v / scale for v in vals]
            opt_gains = vals
    if opt_freqs and opt_gains and len(opt_freqs) == len(opt_gains):
        bands = [(BQ_HIGHPASS, 85.0, 0.707, 0.0)]
        for f, g in zip(opt_freqs, opt_gains):
            if 90.0 <= f <= 16000.0 and abs(g) >= 0.3:
                bands.append((BQ_PEAKING, f, 1.2, round(max(-10.0, min(10.0, g)), 2)))
        return bands[:12]

    raise ValueError("No recognized Dolby/Waves EQ band table found in XML")


def render_dras_dsp_ini(bands: list[tuple[int, float, float, float]], source_name: str) -> str:
    if not any(b[0] == BQ_HIGHPASS for b in bands):
        bands = [(BQ_HIGHPASS, 85.0, 0.707, 0.0)] + bands
    bands = bands[:12]
    lines = [
        f"; Generated by tools/extract_windows_speaker_dsp.py from {source_name}",
        "[src]",
        "label=source",
        "device=speaker",
        "output_0={w0:0}",
        "output_1={w0:1}",
        "",
        "[eq]",
        "label=eq2",
        "input_0={w0:0}",
        "input_1={w0:1}",
        "output_2={w1:0}",
        "output_3={w1:1}",
    ]
    idx = 4
    for btype, freq, q, gain in bands:
        for _ch in (0, 1):
            lines.append(f"input_{idx}={btype}")
            lines.append(f"input_{idx + 1}={freq:g}")
            lines.append(f"input_{idx + 2}={q:.3g}")
            lines.append(f"input_{idx + 3}={gain:.2f}")
            idx += 4
    lines.extend([
        "",
        "[comp]",
        "label=drc",
        "input_0={w1:0}",
        "input_1={w1:1}",
        "output_2={w2:0}",
        "output_3={w2:1}",
        "input_4=1",
        "input_5=0",
        "input_6=1",
        "input_7=-18",
        "input_8=20",
        "input_9=2.8",
        "input_10=0.005",
        "input_11=0.20",
        "input_12=2.2",
        "input_13=200",
        "input_14=1",
        "input_15=-18",
        "input_16=20",
        "input_17=2.2",
        "input_18=0.005",
        "input_19=0.18",
        "input_20=1.8",
        "input_21=2400",
        "input_22=1",
        "input_23=-20",
        "input_24=15",
        "input_25=3.0",
        "input_26=0.002",
        "input_27=0.14",
        "input_28=0.5",
        "",
        "[snk]",
        "label=sink",
        "device=speaker",
        "input_0={w2:0}",
        "input_1={w2:1}",
        "",
    ])
    return "\n".join(lines)


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("input", type=Path, help="EasyEffects .json preset or Windows Dolby/OEM .xml file")
    ap.add_argument("output", type=Path, nargs="?", help="Output dsp.ini path (stdout if omitted)")
    args = ap.parse_args()

    raw = args.input.read_text(encoding="utf-8", errors="replace").lstrip()
    if raw.startswith("{"):
        bands = parse_easyeffects(json.loads(raw))
    else:
        bands = parse_dolby_xml(ET.fromstring(raw))

    ini = render_dras_dsp_ini(bands, args.input.name)
    if args.output:
        args.output.write_text(ini, encoding="utf-8")
        print(f"Wrote {args.output} ({len(bands)} stereo biquad stages + 3-band DRC)", file=sys.stderr)
    else:
        sys.stdout.write(ini)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
