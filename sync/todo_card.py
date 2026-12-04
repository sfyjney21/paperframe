"""Render unfinished Microsoft To Do items in the frame's native four-color format."""
from __future__ import annotations

import argparse
from datetime import date
import json
from pathlib import Path

from PIL import Image, ImageDraw, ImageFont

WIDTH, HEIGHT, RADIUS = 768, 552, 54
FRAME_BYTES = WIDTH * HEIGHT // 4
INK, PAPER, OCHRE, CLAY = range(4)
PALETTE = [0, 0, 0, 255, 255, 255, 255, 219, 0, 175, 34, 25]
ROW_LIMIT = 5


def _date_label(value: object) -> str:
    value = value.get("dateTime") if isinstance(value, dict) else None
    if not isinstance(value, str):
        return ""
    try:
        return date.fromisoformat(value[:10]).strftime("%m/%d")
    except ValueError:
        return ""


def open_items(tasks: list[dict]) -> list[tuple[str, str, bool]]:
    open_tasks = sorted(
        (task for task in tasks if task.get("status") != "completed"),
        key=lambda task: str(task.get("createdDateTime") or ""), reverse=True,
    )
    return [
        (" ".join(str(task.get("title") or "未命名事项").split()),
         _date_label(task.get("dueDateTime")), task.get("importance") == "high")
        for task in open_tasks
    ]


def _face(path: Path, size: int, weight: int) -> ImageFont.FreeTypeFont:
    font = ImageFont.truetype(str(path), size)
    font.set_variation_by_axes([weight])
    return font


def _shorten(text: str, font: ImageFont.FreeTypeFont, width: int) -> str:
    if font.getlength(text) <= width:
        return text
    end = min(len(text), width)
    while end and font.getlength(text[:end] + "…") > width:
        end -= 1
    return text[:end] + "…"


def render(tasks: list[dict], font_path: Path) -> Image.Image:
    tasks = open_items(tasks)
    title = _face(font_path, 66, 650)
    body = _face(font_path, 34, 580)
    detail = _face(font_path, 25, 560)
    paper = Image.new("P", (WIDTH, HEIGHT), PAPER)
    paper.putpalette(PALETTE)
    draw = ImageDraw.Draw(paper)
    draw.fontmode = "1"
    draw.text((54, 117), "待办", font=title, anchor="ls", fill=INK)
    draw.text((714, 111), f"{len(tasks)} 项未完成", font=detail, anchor="rs", fill=CLAY)
    draw.line((54, 143, 714, 143), fill=INK, width=2)

    if not tasks:
        draw.text((54, 227), "暂无待办", font=body, anchor="ls", fill=INK)

    for index, (label, due, important) in enumerate(tasks[:ROW_LIMIT]):
        baseline = 207 + index * 66
        draw.rounded_rectangle((56, baseline - 30, 82, baseline - 4), radius=4, outline=INK, width=2)
        if important:
            draw.rectangle((63, baseline - 23, 75, baseline - 11), fill=OCHRE)
        draw.text((108, baseline), _shorten(label, body, 486 if due else 603), font=body, anchor="ls", fill=INK)
        if due:
            draw.text((711, baseline - 1), due, font=detail, anchor="rs", fill=CLAY)
        if index < min(len(tasks), ROW_LIMIT) - 1:
            draw.line((108, baseline + 18, 713, baseline + 18), fill=INK, width=1)

    crop = Image.new("1", paper.size)
    ImageDraw.Draw(crop).rounded_rectangle((0, 0, WIDTH - 1, HEIGHT - 1), radius=RADIUS, fill=1)
    paper.paste(PAPER, (0, 0, WIDTH, HEIGHT), crop.point(lambda value: 0 if value else 1, "1"))
    return paper


def pack(picture: Image.Image) -> bytes:
    pixels = picture.tobytes()
    assert picture.mode == "P" and picture.size == (WIDTH, HEIGHT) and max(pixels) <= CLAY
    return bytes((a << 6) | (b << 4) | (c << 2) | d
                 for a, b, c, d in zip(pixels[::4], pixels[1::4], pixels[2::4], pixels[3::4]))


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("tasks", type=Path, help="JSON array of Graph To Do tasks")
    parser.add_argument("--font", required=True, type=Path, help="Noto Serif SC variable TTF")
    parser.add_argument("--preview", required=True, type=Path)
    parser.add_argument("--frame", type=Path)
    args = parser.parse_args()
    picture = render(json.loads(args.tasks.read_text()), args.font)
    picture.save(args.preview, optimize=True)
    if args.frame:
        args.frame.write_bytes(pack(picture))


if __name__ == "__main__":
    main()
