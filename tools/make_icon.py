#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""由 assets/icons/icon.png 生成 assets/icons/icon.ico（多尺寸）。

为什么要有这个脚本：.ico 里每一档都要单独缩放，手工用画图/在线工具做一次就
没法复现，下次换源稿又得从头来。这里一条命令重生成，尺寸表和缩放算法都在代码
里，改动可评审。

用法：
    python tools/make_icon.py                 # 写 assets/icons/icon.ico
    python tools/make_icon.py --sizes 16,32,256
    python tools/make_icon.py --dry-run       # 只打印会生成什么，不写文件

尺寸表怎么定的（16/20/24/32/40/48/64/128/256）：
    16  标题栏、任务栏小图标（100% DPI）
    20  任务栏（125% DPI）
    24  任务栏 / Alt+Tab（150% DPI）、列表视图
    32  桌面快捷方式（100%）、Alt+Tab
    40  桌面快捷方式（125%）
    48  资源管理器"中等图标"、Alt+Tab 大图
    64  资源管理器"大图标"（100%）
    128 资源管理器"大图标"（200%）、属性页
    256 资源管理器"超大图标"、缩略图式展示（.ico 的上限档）

编码方式：
    <= 64   32 位 BMP（BITMAPINFOHEADER + BGRA 倒序行 + 全零 AND 掩码）。
            老外壳（XP 时代）只认这种，小尺寸用它兼容性最好。
    >= 128  PNG（Vista 起支持）。256 用 BMP 要 256 KB，PNG 几十 KB。
"""
import argparse
import io
import struct
import sys
from pathlib import Path

try:
    from PIL import Image
except ImportError:
    sys.exit("需要 Pillow：python -m pip install pillow")

ROOT = Path(__file__).resolve().parent.parent
SRC = ROOT / "assets" / "icons" / "icon.png"
DST = ROOT / "assets" / "icons" / "icon.ico"

DEFAULT_SIZES = (16, 20, 24, 32, 40, 48, 64, 128, 256)
PNG_FROM = 128          # 这一档及以上用 PNG 压缩


def bmp_entry(img):
    """把一帧编成 ICO 里的 BMP 形式：INFO 头 + 倒序 BGRA + 全零 AND 掩码。

    ICO 的 BMP 与普通 .bmp 有两处不同：biHeight 是两倍（XOR 位图 + AND 掩码
    各占一份高度），且不写 BMP 文件头（那 14 字节由 ICONDIRENTRY 代替）。
    AND 掩码给全零即可——32 位图靠 alpha 通道决定透明，掩码只是历史包袱，
    但长度必须按 4 字节对齐补齐。
    """
    w, h = img.size
    px = img.convert("RGBA").tobytes("raw", "BGRA")   # 顶行在前的 BGRA
    rows = [px[y * w * 4:(y + 1) * w * 4] for y in range(h)]
    xor = b"".join(reversed(rows))                    # ICO 要求自下而上
    mask_row = ((w + 31) // 32) * 4                   # 每行 1bpp，4 字节对齐
    and_mask = b"\x00" * (mask_row * h)
    header = struct.pack("<IiiHHIIiiII", 40, w, h * 2, 1, 32, 0,
                         len(xor) + len(and_mask), 0, 0, 0, 0)
    return header + xor + and_mask


def png_entry(img):
    buf = io.BytesIO()
    img.save(buf, format="PNG", optimize=True)
    return buf.getvalue()


def build(src, sizes):
    base = Image.open(src)
    if base.mode != "RGBA":
        base = base.convert("RGBA")
    bw, bh = base.size
    biggest = max(sizes)
    if biggest > min(bw, bh):
        sys.exit(f"源图 {bw}x{bh} 不够 {biggest}x{biggest}，请换更大的源稿")

    frames = []
    for s in sizes:
        # 等比缩放到正方形画布，源稿不是正方形时居中留白，不拉伸变形
        scale = min(s / bw, s / bh)
        nw, nh = max(1, round(bw * scale)), max(1, round(bh * scale))
        tile = Image.new("RGBA", (s, s), (0, 0, 0, 0))
        if (nw, nh) == (bw, bh) and s == bw == bh:
            resized = base                                    # 256 档直接用原图
        else:
            resized = base.resize((nw, nh), Image.LANCZOS)
        tile.paste(resized, ((s - nw) // 2, (s - nh) // 2))
        payload = png_entry(tile) if s >= PNG_FROM else bmp_entry(tile)
        frames.append((s, payload))

    # ICONDIR + ICONDIRENTRY[] + 各帧数据
    out = io.BytesIO()
    out.write(struct.pack("<HHH", 0, 1, len(frames)))
    offset = 6 + 16 * len(frames)
    for s, payload in frames:
        # 宽高字段是单字节，256 记 0；planes/bitcount 对 PNG 帧无意义，仍填 1/32
        out.write(struct.pack("<BBBBHHII", s & 0xFF, s & 0xFF, 0, 0, 1, 32,
                              len(payload), offset))
        offset += len(payload)
    for _, payload in frames:
        out.write(payload)
    return out.getvalue(), frames


def main():
    ap = argparse.ArgumentParser(description="由 icon.png 生成多尺寸 icon.ico")
    ap.add_argument("--src", type=Path, default=SRC)
    ap.add_argument("--out", type=Path, default=DST)
    ap.add_argument("--sizes", default=",".join(map(str, DEFAULT_SIZES)),
                    help="逗号分隔，默认 " + ",".join(map(str, DEFAULT_SIZES)))
    ap.add_argument("--dry-run", action="store_true")
    a = ap.parse_args()

    sizes = sorted({int(x) for x in a.sizes.split(",") if x.strip()})
    if not sizes:
        sys.exit("尺寸表是空的")
    if any(s < 1 or s > 256 for s in sizes):
        sys.exit("尺寸必须在 1..256 之间（.ico 的宽高字段只有一个字节）")

    data, frames = build(a.src, sizes)
    print(f"源图 {a.src}  ->  {a.out}")
    for s, payload in frames:
        kind = "PNG" if s >= PNG_FROM else "BMP"
        print(f"  {s:>3}x{s:<3} {kind}  {len(payload):>6} 字节")
    print(f"合计 {len(data)} 字节（{len(frames)} 档）")
    if a.dry_run:
        return
    a.out.write_bytes(data)
    print("已写入")


if __name__ == "__main__":
    main()
