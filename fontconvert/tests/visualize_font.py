#!/usr/bin/env python3
"""
Visualize and validate a fontconvert-generated GFX .h file.

Each glyph is rendered to a white-background PNG (1 bit per pixel, upscaled
for readability).  A contact-sheet of all glyphs is also saved.  Structural
assertions are printed and, if --strict is given, cause a non-zero exit code.

Requires: pypng   (pip install pypng)   — no PIL/Pillow dependency.

Usage examples
--------------
  # Show all glyphs from an existing header; write PNGs to ./out/
  python visualize_font.py path/to/FontName.h --out-dir out/

  # Generate a test header from DejaVuSans then visualize it
  python visualize_font.py --generate-from /usr/share/fonts/truetype/dejavu/DejaVuSans.ttf \\
      --fontconvert ../cmake-build-debug/fontconvert --size 14 --range 0x41 0x7e --out-dir out/

  # Test a sequence-mode header (-S flag output)
  python visualize_font.py flag_de.h --check-nonblank 1 --strict

  # Same but treat assertion failures as errors (for CI)
  python visualize_font.py path/to/FontName.h --strict
"""

import argparse
import re
import struct
import subprocess
import sys
import tempfile
import zlib
from pathlib import Path

try:
    import png
except ImportError:
    sys.exit("pypng is required:  pip install pypng")


# ---------------------------------------------------------------------------
# PNG writer (thin wrapper so callers never touch the png module directly)
# ---------------------------------------------------------------------------

def _write_png(path: str, rows, width: int, height: int) -> None:
    """Write a grayscale 8-bit PNG.  rows is a list of lists (one per scanline)."""
    w = png.Writer(width=width, height=height, greyscale=True, bitdepth=8)
    with open(path, 'wb') as f:
        w.write(f, rows)


# ---------------------------------------------------------------------------
# Parser
# ---------------------------------------------------------------------------

def glyph_size(glyph: dict) -> int:
    """Bitmap bytes of one glyph: column-native, ceil(h / 8) bytes per column."""
    return glyph['width'] * ((glyph['height'] + 7) // 8)


def parse_h_file(path: str) -> dict:
    """The first font of a header. fontconvert writes one font per run."""
    return parse_h_fonts(path)[0]


def parse_h_fonts(path: str) -> list:
    """Every GFXfont in a header, in file order.

    One dict per font: name, bitmap (bytes), glyphs (list of dicts), first, last,
    yAdvance. The firmware's headers hold many fonts each. A font without a
    bitmap (HelperFont in gfx_icons.h) is left out.
    """
    text = Path(path).read_text(encoding="utf-8", errors="replace")
    # The comments hold hex literals too, e.g. "/* range 0 (0x20 - 0x7e): */".
    text = re.sub(r'/\*.*?\*/|//[^\n]*', '', text, flags=re.DOTALL)

    bitmaps = {
        m.group(1): bytes(int(x, 16) for x in re.findall(r'0x([0-9A-Fa-f]{2})', m.group(2)))
        for m in re.finditer(r'const uint8_t (\w+)Bitmaps\[\][^={]*=\s*\{(.*?)\}\s*;',
                             text, re.DOTALL)
    }
    # Glyph array  { bmpOff, w, h, xAdv, xOff, yOff }
    glyph_arrays = {
        m.group(1): [
            dict(zip(('bitmapOffset', 'width', 'height', 'xAdvance', 'xOffset', 'yOffset'),
                     map(int, row)))
            for row in re.findall(
                r'\{\s*(\d+),\s*(\d+),\s*(\d+),\s*(-?\d+),\s*(-?\d+),\s*(-?\d+)\s*\}',
                m.group(2))
        ]
        for m in re.finditer(r'const GFXglyph (\w+)Glyphs\[\][^={]*=\s*\{(.*?)\}\s*;',
                             text, re.DOTALL)
    }

    fonts = []
    for m in re.finditer(
            r'const GFXfont (\w+)\s+PROGMEM\s*=\s*\{'
            r'\s*\(uint8_t\s*\*\)\s*(\w+)Bitmaps\s*,'
            r'\s*\(GFXglyph\s*\*\)\s*(\w+)Glyphs\s*,'
            r'\s*0x([0-9A-Fa-f]+)\s*,\s*0x([0-9A-Fa-f]+)\s*,\s*(\d+)\s*\}', text):
        name, bitmap_name, glyphs_name, first, last, y_advance = m.groups()
        if bitmap_name not in bitmaps or glyphs_name not in glyph_arrays:
            raise ValueError(f"{name}: {bitmap_name}Bitmaps[] or {glyphs_name}Glyphs[] "
                             f"not found in {path}")
        font = dict(
            name=name,
            bitmap=bitmaps[bitmap_name],
            glyphs=glyph_arrays[glyphs_name],
            first=int(first, 16),
            last=int(last, 16),
            yAdvance=int(y_advance),
        )
        _unwrap_offsets(font)
        fonts.append(font)
    if not fonts:
        raise ValueError(f"No GFXfont found in {path}")
    return fonts


def _unwrap_offsets(font: dict) -> None:
    """Recompute offsets that wrapped at 65536.

    GFXglyph.bitmapOffset was uint16_t before the PolyKybd font pack ABI 4, so
    headers made then wrap in fonts with more than 64 KB of bitmap data (e.g. all
    country flags in one header). Offsets that go down in a smaller font are real:
    gfx_icons.h stores some bitmaps out of glyph order.
    """
    if len(font['bitmap']) <= 0x10000:
        return
    drawn = [g for g in font['glyphs'] if g['width'] > 0 and g['height'] > 0]
    if all(a['bitmapOffset'] <= b['bitmapOffset'] for a, b in zip(drawn, drawn[1:])):
        return
    offset = 0
    for g in drawn:
        g['bitmapOffset'] = offset
        offset += glyph_size(g)


# ---------------------------------------------------------------------------
# Rendering helpers (pure pypng, no PIL)
# ---------------------------------------------------------------------------

def glyph_to_rows(glyph: dict, bitmap: bytes, scale: int = 4):
    """Return a list-of-lists (scanlines × pixel values 0/255) for one glyph.

    Pixel encoding mirrors the physical OLED: bit=1 (lit) → 255 (white),
    bit=0 (dark/off) → 0 (black).

    Reads the column-native layout fontconvert emits (byte = x * cb + (y >> 3), bit
    y & 7, LSB at the top). Row-major headers, such as this repo's Fonts/, do not
    decode.
    """
    w, h = glyph['width'], glyph['height']
    if w <= 0 or h <= 0:
        return [[0] * scale] * scale  # 1×1 upscaled dark tile

    offset = glyph['bitmapOffset']
    cb = (h + 7) // 8  # bytes per column
    rows = []
    for py in range(h * scale):
        gy = py // scale
        row = []
        for px in range(w * scale):
            gx = px // scale
            byte_pos = offset + gx * cb + (gy >> 3)
            bit_pos  = gy & 7
            pixel = 255 if (byte_pos < len(bitmap) and
                            (bitmap[byte_pos] >> bit_pos) & 1) else 0
            row.append(pixel)
        rows.append(row)
    return rows


def save_glyph_png(glyph: dict, bitmap: bytes, path: str, scale: int = 4) -> None:
    w, h = max(glyph['width'], 1), max(glyph['height'], 1)
    rows = glyph_to_rows(glyph, bitmap, scale)
    _write_png(path, rows, w * scale, len(rows))


def make_sheet_png(font: dict, path: str, scale: int = 4, cols: int = 16) -> tuple:
    """Build a contact-sheet PNG and write it to *path*.  Returns (width, height)."""
    glyphs = font['glyphs']
    bitmap = font['bitmap']
    if not glyphs:
        _write_png(path, [[200]], 1, 1)
        return 1, 1

    max_w = max((g['width']  for g in glyphs if g['width']  > 0), default=1)
    max_h = max((g['height'] for g in glyphs if g['height'] > 0), default=1)
    cell_w = (max_w + 2) * scale
    cell_h = (max_h + 2) * scale
    n_rows = (len(glyphs) + cols - 1) // cols
    img_w  = cols  * cell_w
    img_h  = n_rows * cell_h

    # Build pixel buffer: list of lists, initialised to dark grey (OLED frame colour)
    canvas = [[40] * img_w for _ in range(img_h)]

    for i, g in enumerate(glyphs):
        col, row  = i % cols, i // cols
        x_off = col * cell_w + scale
        y_off = row * cell_h + scale
        glyph_rows = glyph_to_rows(g, bitmap, scale)
        for dy, scanline in enumerate(glyph_rows):
            cy = y_off + dy
            if cy < img_h:
                for dx, px in enumerate(scanline):
                    cx = x_off + dx
                    if cx < img_w:
                        canvas[cy][cx] = px

    _write_png(path, canvas, img_w, img_h)
    return img_w, img_h


# ---------------------------------------------------------------------------
# Assertions
# ---------------------------------------------------------------------------

def run_assertions(font: dict, min_nonblank: int = 0) -> list:
    issues = []
    glyphs  = font['glyphs']
    bitmap  = font['bitmap']
    first   = font['first']
    last    = font['last']

    if not glyphs:
        return ['FAIL: no glyphs found in font']

    expected = last - first + 1
    if len(glyphs) != expected:
        issues.append(
            f"WARN: glyph count {len(glyphs)} != expected {expected} "
            f"(range 0x{first:X}–0x{last:X})"
        )

    nonblank = 0
    for i, g in enumerate(glyphs):
        cp = first + i
        if g['width'] < 0 or g['height'] < 0:
            issues.append(f"FAIL: glyph 0x{cp:X} has negative dimensions "
                          f"({g['width']}x{g['height']})")
        if g['width'] > 0 and g['height'] > 0:
            end_byte = g['bitmapOffset'] + glyph_size(g)
            if end_byte > len(bitmap):
                issues.append(
                    f"FAIL: glyph 0x{cp:X} bitmapOffset {g['bitmapOffset']} "
                    f"+ size overflows bitmap ({len(bitmap)} bytes)"
                )
            if g['xAdvance'] == 0:
                issues.append(f"WARN: glyph 0x{cp:X} has xAdvance=0 but non-zero size")
            start = g['bitmapOffset']
            chunk = bitmap[start:end_byte]
            if any(chunk):
                nonblank += 1

    if min_nonblank > 0 and nonblank < min_nonblank:
        issues.append(
            f"FAIL: only {nonblank}/{len(glyphs)} glyphs have non-zero bitmap content "
            f"(expected at least {min_nonblank}) — likely a rendering bug"
        )

    return issues


# ---------------------------------------------------------------------------
# CLI
# ---------------------------------------------------------------------------

_DEFAULT_SCAN_DIR = (
    Path(__file__).parent.parent.parent.parent /
    "qmk_firmware/keyboards/polykybd/fonts/generated"
)


def build_argparser() -> argparse.ArgumentParser:
    p = argparse.ArgumentParser(description=__doc__,
                                formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('h_file', nargs='?', help='Path to a single generated .h file')
    p.add_argument('--out-dir', default='font_test_output',
                   help='Directory for PNG output (default: font_test_output/)')
    p.add_argument('--scale', type=int, default=6,
                   help='Pixel magnification for PNG output (default: 6)')
    p.add_argument('--cols', type=int, default=16,
                   help='Glyphs per row on the contact sheet (default: 16)')
    p.add_argument('--strict', action='store_true',
                   help='Exit with code 1 if any FAIL assertion fires')
    p.add_argument('--check-nonblank', type=int, default=0, metavar='N',
                   help='Assert at least N glyphs have non-empty bitmaps')
    p.add_argument('--no-individual', action='store_true',
                   help='Skip saving individual per-glyph PNGs')

    scan = p.add_argument_group('directory scan mode')
    scan.add_argument('--scan-dir', nargs='?', const=str(_DEFAULT_SCAN_DIR),
                      metavar='DIR',
                      help='Scan a directory for *.h files and render all of them. '
                           f'Defaults to: {_DEFAULT_SCAN_DIR}')

    gen = p.add_argument_group('generate header on-the-fly')
    gen.add_argument('--generate-from', metavar='FONT.TTF',
                     help='Font file to pass to fontconvert')
    gen.add_argument('--fontconvert',
                     default='../cmake-build-debug/fontconvert',
                     help='Path to fontconvert binary')
    gen.add_argument('--size', type=int, default=14, help='Point size (default 14)')
    gen.add_argument('--grayscale', '-g', action='store_true',
                     help='Pass -g to fontconvert (grayscale/BGRA mode)')
    gen.add_argument('--variant', '-v', default='_Test_',
                     help='Font variant name (default: _Test_)')
    gen.add_argument('--range', nargs='+', metavar='HEX',
                     help='Codepoint range pairs, e.g. 0x41 0x7e')
    gen.add_argument('--sequence', '-S', metavar='CODEPOINTS',
                     help='Space-separated hex codepoint sequence for -S mode, '
                          'e.g. "1F1E9 1F1EA"')
    return p


def generate_header(args) -> str:
    """Run fontconvert and return path to a temp .h file."""
    cmd = [
        args.fontconvert,
        f'-f{args.generate_from}',
        f'-s{args.size}',
        f'-v{args.variant}',
    ]
    if args.grayscale:
        cmd.append('-g')
    if args.sequence:
        cmd += ['-S', args.sequence]
    elif args.range:
        cmd.extend(args.range)

    print(f"Running: {' '.join(cmd)}")
    result = subprocess.run(cmd, capture_output=True, text=True)
    if result.returncode != 0:
        print("fontconvert stderr:", result.stderr, file=sys.stderr)
        sys.exit(f"fontconvert failed (exit {result.returncode})")
    if result.stderr:
        print("fontconvert info:", result.stderr.strip())

    tmp = tempfile.NamedTemporaryFile(suffix='.h', delete=False, mode='w')
    tmp.write(result.stdout)
    tmp.close()
    return tmp.name


def process_font_file(h_path: str, args) -> bool:
    """Process every font in one .h file.  Returns True if any FAIL fired."""
    print(f"\nParsing: {h_path}")
    try:
        fonts = parse_h_fonts(h_path)
    except Exception as exc:
        print(f"  ERROR: {exc}")
        return False
    # A list, not a generator: any() must not stop at the first FAIL.
    return any([process_font(font, args) for font in fonts])


def process_font(font: dict, args) -> bool:
    """Print a summary of one font, write PNGs.  Returns True if any FAIL fired."""
    print(f"  Font name : {font['name']}")
    print(f"  Codepoints: 0x{font['first']:X} – 0x{font['last']:X}  "
          f"({len(font['glyphs'])} glyphs)")
    print(f"  Bitmap    : {len(font['bitmap'])} bytes")
    print(f"  yAdvance  : {font['yAdvance']} px")

    issues = run_assertions(font, min_nonblank=args.check_nonblank)
    if issues:
        for issue in issues:
            print(f"  {issue}")
    else:
        print(f"  All OK — {len(font['glyphs'])} glyphs, "
              f"{len(font['bitmap'])} bitmap bytes")

    out_dir = Path(args.out_dir)
    out_dir.mkdir(parents=True, exist_ok=True)

    sheet_path = str(out_dir / f"{font['name']}_sheet.png")
    w, h = make_sheet_png(font, sheet_path, scale=args.scale, cols=args.cols)
    print(f"  Contact sheet: {sheet_path}  ({w}×{h} px)")

    if not args.no_individual:
        glyph_dir = out_dir / font['name']
        glyph_dir.mkdir(exist_ok=True)
        for i, g in enumerate(font['glyphs']):
            cp = font['first'] + i
            save_glyph_png(g, font['bitmap'],
                           str(glyph_dir / f"U+{cp:04X}.png"),
                           scale=args.scale)
        print(f"  Individual glyphs: {glyph_dir}/  ({len(font['glyphs'])} files)")

    return any(issue.startswith('FAIL') for issue in issues)


def main() -> int:
    args = build_argparser().parse_args()

    if args.scan_dir:
        scan_path = Path(args.scan_dir)
        if not scan_path.is_dir():
            print(f"Error: scan directory not found: {scan_path}", file=sys.stderr)
            return 1
        headers = sorted(h for h in scan_path.glob("*.h")
                         if "Bitmaps[]" in h.read_text(encoding="utf-8", errors="replace"))
        if not headers:
            print(f"No font headers found in {scan_path}", file=sys.stderr)
            return 1
        print(f"Scanning {scan_path}  ({len(headers)} font headers found)")
        any_fail = False
        for h in headers:
            any_fail |= process_font_file(str(h), args)
        if args.strict and any_fail:
            print("\nExit 1 (--strict, FAIL assertions present)")
            return 1
        return 0

    if args.h_file:
        h_path = args.h_file
    elif args.generate_from:
        h_path = generate_header(args)
    else:
        build_argparser().print_help()
        return 1

    has_fails = process_font_file(h_path, args)
    if args.strict and has_fails:
        print("\nExit 1 (--strict, FAIL assertions present)")
        return 1
    return 0


if __name__ == '__main__':
    sys.exit(main())
