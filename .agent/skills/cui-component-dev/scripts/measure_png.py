#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""measure_png.py —— 无第三方依赖的截图像素量测工具。

为什么不用 PIL：本机没有安装 Pillow，而"文本是否居中、滚动条压没压内容"
这类问题只有量像素才能定论。这里用 zlib + struct 自己解码 PNG（8 位、
颜色类型 2/6、非隔行），再提供区域统计与放大导出。

子命令（全部输出到 stdout，便于管道）：

    info                        尺寸、颜色类型、四角颜色
    px    --x X --y Y           单点 RGB
    runs  --y Y [--x0 --x1]     一行里与背景不同的横向色段
    cols  --x X [--y0 --y1]     一列里与背景不同的纵向色段
    bands [--x0 --x1 --y0 --y1] 区域内的墨迹行带（文本行、图标行）
    bbox  [区域] --color NAME   符合颜色条件的包围盒与中心
    zoom  [区域] --scale N --out F  最近邻放大另存
    diff  OTHER                 两张图逐像素差异的包围盒与计数

背景判定默认取区域内出现次数最多的颜色（通常是底色），可用 --bg r,g,b 覆盖。
所有坐标是图片像素坐标，左上角为原点，与截图 1:1（scale=1 时等于逻辑点）。
"""

import argparse
import struct
import sys
import zlib
from collections import Counter

# --------------------------------------------------------------------------
# PNG 解码
# --------------------------------------------------------------------------


def load_png(path):
    """解码 PNG，返回 (w, h, rgba_bytes)。仅支持 8 位、非隔行、颜色类型 2/6。"""
    data = open(path, "rb").read()
    if data[:8] != b"\x89PNG\r\n\x1a\n":
        raise SystemExit("%s: 不是 PNG 文件" % path)

    i = 8
    idat = bytearray()
    w = h = depth = ctype = interlace = None
    while i < len(data):
        (length,) = struct.unpack(">I", data[i:i + 4])
        tag = data[i + 4:i + 8]
        body = data[i + 8:i + 8 + length]
        if tag == b"IHDR":
            w, h, depth, ctype, _, _, interlace = struct.unpack(">IIBBBBB", body)
        elif tag == b"IDAT":
            idat += body
        elif tag == b"IEND":
            break
        i += 12 + length

    if depth != 8 or ctype not in (2, 6) or interlace != 0:
        raise SystemExit("不支持的 PNG：depth=%s ctype=%s interlace=%s"
                         % (depth, ctype, interlace))

    bpp = 3 if ctype == 2 else 4
    stride = w * bpp
    raw = zlib.decompress(bytes(idat))
    out = bytearray(h * stride)
    prev = bytearray(stride)
    p = 0
    for y in range(h):
        f = raw[p]
        p += 1
        line = bytearray(raw[p:p + stride])
        p += stride
        if f == 1:                      # Sub
            for x in range(bpp, stride):
                line[x] = (line[x] + line[x - bpp]) & 255
        elif f == 2:                    # Up
            for x in range(stride):
                line[x] = (line[x] + prev[x]) & 255
        elif f == 3:                    # Average
            for x in range(stride):
                a = line[x - bpp] if x >= bpp else 0
                line[x] = (line[x] + ((a + prev[x]) >> 1)) & 255
        elif f == 4:                    # Paeth
            for x in range(stride):
                a = line[x - bpp] if x >= bpp else 0
                b = prev[x]
                c = prev[x - bpp] if x >= bpp else 0
                pa, pb, pc = abs(b - c), abs(a - c), abs(a + b - 2 * c)
                pr = a if (pa <= pb and pa <= pc) else (b if pb <= pc else c)
                line[x] = (line[x] + pr) & 255
        out[y * stride:(y + 1) * stride] = line
        prev = line

    # 统一成 RGBA，后续切片简单
    if bpp == 4:
        return w, h, bytes(out)
    rgba = bytearray(w * h * 4)
    for k in range(w * h):
        rgba[k * 4:k * 4 + 3] = out[k * 3:k * 3 + 3]
        rgba[k * 4 + 3] = 255
    return w, h, bytes(rgba)


def save_png(path, w, h, rgba):
    """写 8 位 RGBA PNG（filter 0）。"""
    stride = w * 4
    raw = bytearray()
    for y in range(h):
        raw.append(0)
        raw += rgba[y * stride:(y + 1) * stride]

    def chunk(tag, body):
        return (struct.pack(">I", len(body)) + tag + body
                + struct.pack(">I", zlib.crc32(tag + body) & 0xFFFFFFFF))

    out = b"\x89PNG\r\n\x1a\n"
    out += chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0))
    out += chunk(b"IDAT", zlib.compress(bytes(raw), 6))
    out += chunk(b"IEND", b"")
    open(path, "wb").write(out)


class Img(object):
    def __init__(self, path):
        self.path = path
        self.w, self.h, self.px = load_png(path)

    def rgb(self, x, y):
        o = (y * self.w + x) * 4
        return self.px[o], self.px[o + 1], self.px[o + 2]

    def clip(self, x0, y0, x1, y1):
        x0 = max(0, min(self.w, x0))
        x1 = max(0, min(self.w, x1))
        y0 = max(0, min(self.h, y0))
        y1 = max(0, min(self.h, y1))
        if x1 <= x0 or y1 <= y0:
            raise SystemExit("空区域：x %d..%d y %d..%d" % (x0, x1, y0, y1))
        return x0, y0, x1, y1

    def mode_color(self, x0, y0, x1, y1):
        """区域内出现最多的颜色，作为背景估计。"""
        c = Counter()
        for y in range(y0, y1, max(1, (y1 - y0) // 200)):
            for x in range(x0, x1, max(1, (x1 - x0) // 200)):
                c[self.rgb(x, y)] += 1
        return c.most_common(1)[0][0]


# --------------------------------------------------------------------------
# 颜色条件
# --------------------------------------------------------------------------

NAMED = {
    "red":    lambda c: c[0] > 150 and c[0] - c[1] > 50 and c[0] - c[2] > 50,
    "green":  lambda c: c[1] > 120 and c[1] - c[0] > 30 and c[1] - c[2] > 20,
    "blue":   lambda c: c[2] > 120 and c[2] - c[0] > 40 and c[2] - c[1] > 20,
    "accent": lambda c: c[2] > 110 and c[2] - c[0] > 30,
    "white":  lambda c: min(c) > 235,
    "black":  lambda c: max(c) < 40,
}


def color_test(spec):
    if spec in NAMED:
        return NAMED[spec]
    parts = [p.strip() for p in spec.split(",")]
    if len(parts) < 3:
        raise SystemExit("--color 需要名称或 r,g,b[,tol]，收到 %r" % spec)
    r, g, b = (int(parts[0]), int(parts[1]), int(parts[2]))
    tol = int(parts[3]) if len(parts) > 3 else 24

    def test(c):
        return (abs(c[0] - r) <= tol and abs(c[1] - g) <= tol
                and abs(c[2] - b) <= tol)
    return test


def differs(c, bg, tol):
    return (abs(c[0] - bg[0]) > tol or abs(c[1] - bg[1]) > tol
            or abs(c[2] - bg[2]) > tol)


def parse_bg(s, im, box):
    if not s or s == "auto":
        return im.mode_color(*box)
    parts = [int(p) for p in s.split(",")]
    if len(parts) != 3:
        raise SystemExit("--bg 需要 r,g,b 或 auto")
    return tuple(parts)


# --------------------------------------------------------------------------
# 区段工具
# --------------------------------------------------------------------------


def segments(flags):
    """把布尔序列压成 [(start, end_inclusive), ...]。"""
    out = []
    start = None
    for i, v in enumerate(flags):
        if v and start is None:
            start = i
        elif not v and start is not None:
            out.append((start, i - 1))
            start = None
    if start is not None:
        out.append((start, len(flags) - 1))
    return out


def fmt_seg(a, b):
    return "%d..%d (宽 %d)" % (a, b, b - a + 1)


# --------------------------------------------------------------------------
# 子命令
# --------------------------------------------------------------------------


def cmd_info(im, a):
    print("file   %s" % im.path)
    print("size   %dx%d" % (im.w, im.h))
    print("corner TL %s  TR %s  BL %s  BR %s"
          % (im.rgb(0, 0), im.rgb(im.w - 1, 0),
             im.rgb(0, im.h - 1), im.rgb(im.w - 1, im.h - 1)))
    print("center %s" % (im.rgb(im.w // 2, im.h // 2),))


def cmd_px(im, a):
    x, y = a.x, a.y
    print("(%d,%d) = %s" % (x, y, im.rgb(x, y)))


def cmd_runs(im, a):
    x0, y0, x1, y1 = im.clip(a.x0, a.y, a.x1, a.y + 1)
    bg = parse_bg(a.bg, im, (x0, y0, x1, y1))
    flags = [differs(im.rgb(x, a.y), bg, a.tol) for x in range(x0, x1)]
    segs = segments(flags)
    print("y=%d  bg=%s  tol=%d  背景不同段 %d 个:" % (a.y, bg, a.tol, len(segs)))
    for s, e in segs:
        print("  x %-18s 中点色 %s" % (fmt_seg(x0 + s, x0 + e),
                                       im.rgb(x0 + (s + e) // 2, a.y)))


def cmd_cols(im, a):
    x0, y0, x1, y1 = im.clip(a.x, a.y0, a.x + 1, a.y1)
    bg = parse_bg(a.bg, im, (x0, y0, x1, y1))
    flags = [differs(im.rgb(a.x, y), bg, a.tol) for y in range(y0, y1)]
    segs = segments(flags)
    print("x=%d  bg=%s  tol=%d  背景不同段 %d 个:" % (a.x, bg, a.tol, len(segs)))
    for s, e in segs:
        print("  y %-18s 中点色 %s" % (fmt_seg(y0 + s, y0 + e),
                                       im.rgb(a.x, y0 + (s + e) // 2)))


def cmd_bands(im, a):
    x0, y0, x1, y1 = im.clip(a.x0, a.y0, a.x1, a.y1)
    bg = parse_bg(a.bg, im, (x0, y0, x1, y1))
    flags = []
    for y in range(y0, y1):
        hit = 0
        for x in range(x0, x1):
            if differs(im.rgb(x, y), bg, a.tol):
                hit += 1
                if hit >= a.min_px:
                    break
        flags.append(hit >= a.min_px)
    segs = segments(flags)
    print("区域 x %d..%d y %d..%d  bg=%s  tol=%d  墨迹带 %d 个:"
          % (x0, x1 - 1, y0, y1 - 1, bg, a.tol, len(segs)))
    prev = None
    for s, e in segs:
        ga, gb = y0 + s, y0 + e
        gap = "" if prev is None else "  间隙 %d" % (ga - prev - 1)
        print("  y %-16s 中心 %.1f%s" % (fmt_seg(ga, gb), (ga + gb) / 2.0, gap))
        prev = gb


def cmd_bbox(im, a):
    x0, y0, x1, y1 = im.clip(a.x0, a.y0, a.x1, a.y1)
    test = color_test(a.color)
    xs, ys = [], []
    for y in range(y0, y1):
        for x in range(x0, x1):
            if test(im.rgb(x, y)):
                xs.append(x)
                ys.append(y)
    if not xs:
        print("未找到符合 %s 的像素" % a.color)
        return 1
    ax, bx = min(xs), max(xs)
    ay, by = min(ys), max(ys)
    print("bbox x %d..%d  y %d..%d" % (ax, bx, ay, by))
    print("尺寸 %dx%d  中心 (%.1f, %.1f)  像素数 %d"
          % (bx - ax + 1, by - ay + 1, (ax + bx) / 2.0, (ay + by) / 2.0, len(xs)))
    return 0


def cmd_zoom(im, a):
    x0, y0, x1, y1 = im.clip(a.x0, a.y0, a.x1, a.y1)
    z = max(1, a.scale)
    cw, ch = (x1 - x0) * z, (y1 - y0) * z
    out = bytearray(cw * ch * 4)
    for oy in range(ch):
        sy = y0 + oy // z
        for ox in range(cw):
            sx = x0 + ox // z
            o = (oy * cw + ox) * 4
            r, g, b = im.rgb(sx, sy)
            out[o] = r
            out[o + 1] = g
            out[o + 2] = b
            out[o + 3] = 255
    save_png(a.out, cw, ch, bytes(out))
    print("已写出 %s  %dx%d（源 x %d..%d y %d..%d，%dx）"
          % (a.out, cw, ch, x0, x1 - 1, y0, y1 - 1, z))


def cmd_diff(im, a):
    other = Img(a.other)
    if (other.w, other.h) != (im.w, im.h):
        print("尺寸不同：%dx%d vs %dx%d" % (im.w, im.h, other.w, other.h))
        return 1
    xs, ys, n = [], [], 0
    for y in range(im.h):
        for x in range(im.w):
            if im.rgb(x, y) != other.rgb(x, y):
                n += 1
                xs.append(x)
                ys.append(y)
    print("相同尺寸 %dx%d，不同像素 %d (%.3f%%)"
          % (im.w, im.h, n, 100.0 * n / (im.w * im.h)))
    if n:
        print("差异 bbox x %d..%d y %d..%d"
              % (min(xs), max(xs), min(ys), max(ys)))
    return 0


# --------------------------------------------------------------------------
# 命令行
# --------------------------------------------------------------------------


def main(argv=None):
    p = argparse.ArgumentParser(description="PNG 像素量测（无第三方依赖）")
    p.add_argument("image")
    sub = p.add_subparsers(dest="cmd")

    def region(sp, dx0, dy0, dx1, dy1):
        sp.add_argument("--x0", type=int, default=dx0)
        sp.add_argument("--y0", type=int, default=dy0)
        sp.add_argument("--x1", type=int, default=dx1)
        sp.add_argument("--y1", type=int, default=dy1)
        sp.add_argument("--bg", default="auto", help="r,g,b 或 auto")
        sp.add_argument("--tol", type=int, default=6, help="与背景的通道容差")

    s = sub.add_parser("info")
    s.set_defaults(func=cmd_info)

    s = sub.add_parser("px")
    s.add_argument("--x", type=int, required=True)
    s.add_argument("--y", type=int, required=True)
    s.set_defaults(func=cmd_px)

    s = sub.add_parser("runs")
    region(s, 0, 0, 0, 0)
    s.add_argument("--y", type=int, required=True)
    s.set_defaults(func=cmd_runs)

    s = sub.add_parser("cols")
    region(s, 0, 0, 0, 0)
    s.add_argument("--x", type=int, required=True)
    s.set_defaults(func=cmd_cols)

    s = sub.add_parser("bands")
    region(s, 0, 0, 0, 0)
    s.add_argument("--min-px", dest="min_px", type=int, default=1,
                   help="一行至少多少个不同像素才算墨迹（滤抗锯齿噪声）")
    s.set_defaults(func=cmd_bands)

    s = sub.add_parser("bbox")
    region(s, 0, 0, 0, 0)
    s.add_argument("--color", required=True,
                   help="red/green/blue/accent/white/black 或 r,g,b[,tol]")
    s.set_defaults(func=cmd_bbox)

    s = sub.add_parser("zoom")
    region(s, 0, 0, 0, 0)
    s.add_argument("--scale", type=int, default=6)
    s.add_argument("--out", required=True)
    s.set_defaults(func=cmd_zoom)

    s = sub.add_parser("diff")
    s.add_argument("other")
    s.set_defaults(func=cmd_diff)

    a = p.parse_args(argv)
    if not a.cmd:
        p.print_help()
        return 2

    im = Img(a.image)
    if a.cmd in ("runs", "cols", "bands", "bbox", "zoom"):
        # 未显式给区域时，用整幅图
        if a.x1 <= a.x0:
            a.x1 = im.w
        if a.y1 <= a.y0:
            a.y1 = im.h
    rc = a.func(im, a)
    return rc or 0


if __name__ == "__main__":
    sys.exit(main())
