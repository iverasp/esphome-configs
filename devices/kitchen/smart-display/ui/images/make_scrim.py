"""Generate scrim.png: the media card's bottom fade as a pre-dithered alpha mask.

The device renders in RGB565, so a smooth LVGL gradient shows visible bands
(the Editor renders in 32-bit and looks fine). LVGL 9 has no gradient
dithering, so the fade is baked here with an 8x8 Bayer dither that steps in
units matching RGB565's 5-bit channels.

The image is a narrow strip that the card tiles horizontally. Its height must
match the scrim box: (800 - 2 * space_xl) * 55% = 404 px.
"""

from PIL import Image

WIDTH, HEIGHT = 64, 404
MAX_OPA = 0.70
STEP = 8  # alpha quantization step, ~ one RGB565 5-bit level

BAYER = [
    [0, 32, 8, 40, 2, 34, 10, 42],
    [48, 16, 56, 24, 50, 18, 58, 26],
    [12, 44, 4, 36, 14, 46, 6, 38],
    [60, 28, 52, 20, 62, 30, 54, 22],
    [3, 35, 11, 43, 1, 33, 9, 41],
    [51, 19, 59, 27, 49, 17, 57, 25],
    [15, 47, 7, 39, 13, 45, 5, 37],
    [63, 31, 55, 23, 61, 29, 53, 21],
]

img = Image.new("RGBA", (WIDTH, HEIGHT))
px = img.load()
for y in range(HEIGHT):
    a = 255 * MAX_OPA * y / (HEIGHT - 1)
    for x in range(WIDTH):
        threshold = (BAYER[y % 8][x % 8] + 0.5) / 64
        q = int(a / STEP + threshold) * STEP
        px[x, y] = (0, 0, 0, max(0, min(255, q)))

img.save(__file__.replace("make_scrim.py", "scrim.png"))
