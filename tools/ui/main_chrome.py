#!/usr/bin/env python3
"""Extract the live window's decorative plates from the approved design PNG.

Pillow and NumPy are only needed to regenerate this checked-in PNG or compare
preview images. The application and normal package build do not run this tool.
"""
from pathlib import Path
import argparse

import numpy as np
from PIL import Image, ImageDraw, ImageFilter


ROOT = Path(__file__).resolve().parents[2]
REFERENCE = ROOT / '芥子还原1.0.1.8.png'
ASSET = ROOT / 'skin/main-chrome.png'
TITLE_LOGO = ROOT / 'skin/title-logo.png'
SOURCE = (2047, 1152)
W = 1500
H = (W * SOURCE[1] + SOURCE[0] // 2) // SOURCE[0]


def sx(x):
    return (x * W + 512) // 1024


def sy(y):
    return (y * H + 288) // 576


def scale_box(box):
    l, t, r, b = box
    return sx(l), sy(t), sx(r), sy(b)


# Original layout measurements in the 1024×576 client, before scaling.
TAB_RECT = (26, 12, 339, 52)
LOGO_RECT = (449, 12, 634, 53)

# Restore screenshot ink only. Do not sample across the edge of a plate.
INK = (
    (38, 19, 168, 44), (200, 20, 331, 44), LOGO_RECT, (640, 16, 711, 41),
    (861, 23, 891, 44), (917, 22, 943, 46), (973, 22, 999, 46),
    (56, 126, 119, 152), (158, 119, 301, 149), (342, 119, 607, 149), (889, 118, 955, 148),
    (223, 160, 312, 182), (343, 160, 511, 182),
    (56, 222, 119, 247), (139, 219, 650, 250),
    (117, 269, 242, 294), (393, 269, 445, 294), (541, 269, 594, 294), (641, 269, 751, 294),
    (66, 319, 283, 354), (291, 313, 855, 359),
    (56, 433, 119, 458), (172, 433, 283, 464),
    (336, 432, 426, 465), (461, 432, 585, 465), (630, 432, 754, 465), (817, 432, 952, 465),
    (50, 539, 202, 566), (902, 539, 1003, 567),
)
# Unobstructed places where the old renderer visibly differed: frames, shadow,
# both meanders, and clean parts of the table. Measure only this decoration.
LANDMARKS = (
    (2, 85, 21, 504), (997, 91, 1022, 508), (20, 61, 1004, 74),
    (20, 515, 1004, 529), (20, 190, 1004, 202), (20, 392, 1004, 404),
    (366, 260, 969, 268), (71, 359, 925, 367), (28, 499, 997, 513),
)


def reference():
    with Image.open(REFERENCE) as rgb:
        if rgb.size != SOURCE:
            raise ValueError('Unexpected reference geometry')
        return rgb.convert('RGB').resize((W, H), Image.Resampling.LANCZOS)


def soften_samples(edge):
    # Keep directional texture from streaking across a wide erased row.
    radius = sx(3)
    padded = np.pad(edge, ((radius, radius), (0, 0)), mode='edge')
    count = 2 * radius + 1
    return sum(padded[i:i + len(edge)] for i in range(count)) / count


def clean_ink(pixels, box, grain):
    """Interpolate across glyphs using nearby samples on the same surface.

    Scoring the nearest letter-free rows/columns by distance keeps original
    lighting at the mask edges, including on the small blue badges.
    """
    l, t, r, b = box
    ww, hh = r - l, b - t
    top, bottom = pixels[t - 1, l:r], pixels[b, l:r]
    left, right = pixels[t:b, l - 1], pixels[t:b, r]
    x = (np.arange(ww)[None, :, None] + 1.0) / (ww + 1)
    y = (np.arange(hh)[:, None, None] + 1.0) / (hh + 1)
    vx = ww * np.minimum(x, 1 - x)
    vy = hh * np.minimum(y, 1 - y)
    wx = vy / (vx + vy)
    blend = sx(4)
    mix_v = np.minimum(vy / blend, 1)
    mix_h = np.minimum(vx / blend, 1)
    vertical = (1 - y) * (top + mix_v * (soften_samples(top) - top)) + y * (
        bottom + mix_v * (soften_samples(bottom) - bottom))
    horizontal = (1 - x) * (left[:, None, :] + mix_h * (soften_samples(left) - left)[:, None, :]) + x * (
        right[:, None, :] + mix_h * (soften_samples(right) - right)[:, None, :])
    texture = np.tile(grain, (hh // grain.shape[0] + 1, ww // grain.shape[1] + 1, 1))[:hh, :ww]
    border = np.minimum(np.minimum(vx, vy) / blend, 1)
    pixels[t:b, l:r] = (1 - wx) * vertical + wx * horizontal + texture * border


def build(image):
    # Use real paper grain rather than synthesizing white noise.
    sample = image.crop(scale_box((748, 166, 854, 180)))
    grain = np.asarray(sample, dtype=np.float32) - np.asarray(sample.filter(ImageFilter.GaussianBlur(sx(2))))
    pixels = np.array(image, dtype=np.float32)
    for rect in INK:
        clean_ink(pixels, scale_box(rect), grain)
    base = Image.fromarray(np.rint(np.clip(pixels, 0, 255)).astype('uint8'))

    # The alternate top plate reuses the exact active pill from the original.
    # It is drawn only when the real Backup option is selected.
    tabs = base.crop(scale_box(TAB_RECT))
    left, top, _, _ = TAB_RECT
    div = sx(left + 156) - sx(left)
    pill_top = sy(top + 1) - sy(top)
    pill = tabs.crop((0, pill_top, div, sy(top + 39) - sy(top)))
    off = tabs.crop((sx(left + 155) - sx(left), 0, tabs.width, tabs.height))
    tabs.paste(off.transpose(Image.Transpose.FLIP_LEFT_RIGHT).crop((0, 0, div, tabs.height)), (0, 0))
    mask = Image.new('L', (pill.width * 4, pill.height * 4))
    ImageDraw.Draw(mask).rounded_rectangle((1, 1, mask.width - 4, mask.height - 2), radius=sx(70), fill=255)
    mask = mask.resize(pill.size, Image.Resampling.LANCZOS)
    tabs.paste(pill, (div, pill_top), mask)

    # The brand plate is Chinese artwork only; the build version is never in it.
    atlas = Image.new('RGB', (W, H + sy(42)))
    atlas.paste(base, (0, 0))
    atlas.paste(tabs, (0, H))
    atlas.paste(image.crop(scale_box(LOGO_RECT)), (sx(320), H))
    return atlas


def build_title_logo():
    """Extract the calligraphic brand from the high-resolution original.

    The plate is keyed against the top-bar gradient so it can be drawn on the
    live vector title bar without the old screenshot rectangle (and without the
    neighbouring tab capsule).  The 2x source is downscaled once, then baked at
    the same 271x60 size as the atlas brand.
    """
    with Image.open(REFERENCE) as source:
        rgb = source.convert('RGB')
        l = round(449 / 1024 * rgb.width)
        t = round(12 / 576 * rgb.height)
        r = round(634 / 1024 * rgb.width)
        b = round(53 / 576 * rgb.height)
        crop = rgb.crop((l, t, r, b)).resize((271, 60), Image.Resampling.LANCZOS)
    arr = np.asarray(crop, dtype=np.float32)
    h, w, _ = arr.shape
    left = np.median(arr[:, 0:2, :], axis=1)
    right = np.median(arr[:, -2:, :], axis=1)
    x = np.linspace(0, 1, w)[None, :, None]
    bg = left[:, None, :] * (1 - x) + right[:, None, :] * x
    dist = np.sqrt(((arr - bg) ** 2).sum(axis=2))
    alpha = np.clip((dist - 28.0) / 32.0, 0.0, 1.0)
    alpha[alpha < 0.22] = 0.0
    out = np.dstack([arr, alpha * 255.0]).astype(np.uint8)
    plate = Image.fromarray(out)
    ys, xs = np.where(alpha > 0.0)
    plate = plate.crop((int(xs.min()), int(ys.min()),
                        int(xs.max()) + 1, int(ys.max()) + 1))
    plate.save(TITLE_LOGO, optimize=True)
    return plate


def compare(design, shot, out):
    with Image.open(shot) as img:
        if img.size != design.size:
            raise ValueError(f'{shot}: expected {design.size}, found {img.size}')
        actual = img.convert('RGB')
    delta = np.abs(np.asarray(design, dtype=np.int16) - np.asarray(actual))
    chips = np.concatenate([delta[t:b, l:r].reshape(-1, 3)
                            for l, t, r, b in map(scale_box, LANDMARKS)])
    print(f'Decorative landmarks mean RGB delta: {chips.mean():.2f} / 255; '
          f'whole canvas: {delta.mean():.2f} / 255')
    if out:
        pair = Image.new('RGB', (W * 2 + 8, H), '#edf1f3')
        pair.paste(design, (0, 0))
        pair.paste(actual, (W + 8, 0))
        pair.save(out)
    return 0 if chips.mean() < 1.5 else 1


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--generate', action='store_true', help='regenerate skin/main-chrome.png')
    parser.add_argument('--compare', type=Path, help=f'measure a {W}x{H} live-render preview')
    parser.add_argument('--pair', type=Path, help='save the design and comparison image side by side')
    args = parser.parse_args()
    image = reference()
    if args.generate:
        build(image).save(ASSET, optimize=True)
        logo = build_title_logo()
        print(f'{ASSET.name}: {ASSET.stat().st_size:,} bytes')
        print(f'{TITLE_LOGO.name}: {logo.size[0]}x{logo.size[1]}, '
              f'{TITLE_LOGO.stat().st_size:,} bytes')
    if args.compare:
        return compare(image, args.compare, args.pair)
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
