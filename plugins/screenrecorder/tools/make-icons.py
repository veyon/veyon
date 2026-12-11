#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Draws the icons of the screen recorder plugin (128x128 PNG like all other Veyon icons).
# usage: make-icons.py <output directory>

import sys
from PIL import Image, ImageDraw

SIZE = 128
SCALE = 4  # supersampling factor for anti-aliasing

TEAL = (29, 142, 166, 255)
TEAL_DARK = (22, 110, 130, 255)
SCREEN = (233, 245, 249, 255)
RED = (218, 68, 83, 255)
RED_DARK = (173, 44, 58, 255)
RED_LIGHT = (253, 232, 234, 255)
WHITE = (255, 255, 255, 255)
DARK = (49, 54, 59, 255)
BLUE = (61, 174, 233, 255)
BLUE_DARK = (41, 128, 185, 255)


def canvas():
    image = Image.new("RGBA", (SIZE * SCALE, SIZE * SCALE), (0, 0, 0, 0))
    return image, ImageDraw.Draw(image)


def s(*values):
    return [v * SCALE for v in values]


def save(image, path):
    image.resize((SIZE, SIZE), Image.LANCZOS).save(path, optimize=True)


def monitor(path, frame, frame_dark, screen, dot, ring):
    image, draw = canvas()
    # stand
    draw.rectangle(s(56, 92, 72, 106), fill=frame_dark)
    draw.rounded_rectangle(s(38, 104, 90, 112), radius=3 * SCALE, fill=frame_dark)
    # frame and screen
    draw.rounded_rectangle(s(8, 18, 120, 94), radius=8 * SCALE, fill=frame)
    draw.rounded_rectangle(s(16, 26, 112, 86), radius=3 * SCALE, fill=screen)
    # record symbol
    draw.ellipse(s(42, 34, 86, 78), fill=ring)
    draw.ellipse(s(48, 40, 80, 72), fill=dot)
    save(image, path)


def record(path):
    image, draw = canvas()
    draw.ellipse(s(14, 14, 114, 114), fill=RED_DARK)
    draw.ellipse(s(20, 20, 108, 108), fill=RED)
    save(image, path)


def stop(path):
    image, draw = canvas()
    draw.rounded_rectangle(s(20, 20, 108, 108), radius=10 * SCALE, fill=DARK)
    save(image, path)


def folder(path):
    image, draw = canvas()
    # tab and body
    draw.rounded_rectangle(s(10, 22, 60, 50), radius=6 * SCALE, fill=BLUE_DARK)
    draw.rounded_rectangle(s(10, 34, 118, 106), radius=6 * SCALE, fill=BLUE)
    # play symbol
    draw.polygon(s(52, 52, 52, 90, 84, 71), fill=WHITE)
    save(image, path)


if __name__ == "__main__":
    out = sys.argv[1] if len(sys.argv) > 1 else "."
    monitor(f"{out}/screen-recorder.png", TEAL, TEAL_DARK, SCREEN, RED, WHITE)
    monitor(f"{out}/screen-recorder-active.png", RED, RED_DARK, RED_LIGHT, RED, WHITE)
    record(f"{out}/media-record.png")
    stop(f"{out}/media-stop.png")
    folder(f"{out}/folder-videos.png")
