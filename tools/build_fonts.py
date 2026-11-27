#!/usr/bin/env python3
"""Regenerates the embedded font data used by CUI.

Inputs (already subset, committed in assets/fonts):
    Inter-Regular.ttf, Inter-Medium.ttf, Geist-Medium.ttf, GeistMono-Regular.ttf
Icon font (optional input, the full Lucide font):
    python3 tools/build_fonts.py --lucide path/to/lucide.ttf --codepoints path/to/codepoints.json
Codicon macros (optional, only rewrites the CUI_CODICON_* block of cui_icons.h):
    python3 tools/build_fonts.py --codicon-mapping assets/fonts/codicon-mapping.json --no-data

Outputs:
    assets/fonts/Lucide-CUI.ttf     (icon subset, only when --lucide is given)
    cui/include/cui/cui_icons.h     (Lucide when --lucide, Codicon when --codicon-mapping)
    src/cui_font_data.c             (unless --no-data)
    tests/icon_list.h, docs/icons.md (only when --lucide is given)

Requires: pip install fonttools (only for --lucide, which shells out to pyftsubset)
"""
import argparse
import json
import os
import struct
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
FONTS = os.path.join(ROOT, "assets", "fonts")
# 库本体在这个仓库里位于 cui/ 下（含 include/cui 与 src），与 assets/ 同级。
LIB = os.path.join(ROOT, "cui")
ICON_HEADER = os.path.join(LIB, "include", "cui", "cui_icons.h")

# The icons that ship inside the library. Any Lucide icon can still be used by
# loading the full Lucide font at runtime (see docs/icons.md).
ICONS = """
check x plus minus chevron-down chevron-up chevron-left chevron-right chevrons-up-down
chevrons-left chevrons-right search settings user users house bell mail calendar clock
trash-2 pencil copy check-check eye eye-off lock unlock star heart info circle-alert
triangle-alert circle-check circle-x circle-help ellipsis ellipsis-vertical menu panel-left
sun moon monitor download upload file folder folder-open image link external-link log-out
log-in arrow-right arrow-left arrow-up arrow-down arrow-up-right refresh-cw rotate-ccw filter
sliders-horizontal grip-vertical layout-dashboard chart-bar chart-line chart-pie inbox send
message-square bookmark tag zap sparkles shield credit-card globe map-pin phone play pause
square-terminal code terminal command keyboard save share-2 cloud database server cpu wifi
battery volume-2 volume-x mic camera video music palette type bold italic underline
align-left list list-checks grid-3x3 maximize-2 minimize-2 move zoom-in zoom-out undo-2
redo-2 loader-circle circle-dot dot plus-circle package box layers git-branch activity
trending-up trending-down dollar-sign shopping-cart wallet briefcase building-2 flag gift
award thumbs-up thumbs-down smile at-sign hash percent paperclip printer scissors clipboard
file-text notebook-pen square-pen badge-check circle-user user-plus key-round fingerprint
bug rocket target compass history archive circle square-check square
skip-back skip-forward shuffle repeat radio audio-lines
""".split()


def c_ident(name):
    return name.upper().replace("-", "_")


def utf8_escape(cp):
    return "".join("\\x%02x" % b for b in chr(cp).encode("utf-8"))


def build_icons(lucide, codepoints_path):
    cps = json.load(open(codepoints_path))
    missing = [n for n in ICONS if n not in cps]
    if missing:
        sys.exit("missing icons: %s" % missing)
    unicodes = ",".join("U+%04X" % cps[n] for n in ICONS)
    out = os.path.join(FONTS, "Lucide-CUI.ttf")
    subprocess.check_call(["pyftsubset", lucide, "--unicodes=" + unicodes,
                           "--output-file=" + out, "--no-hinting",
                           "--layout-features=", "--name-IDs=*"])
    hdr = ICON_HEADER
    # 重写前先把 Codicon 块摘出来，这样 --lucide 与 --codicon-mapping 可以分开跑。
    keep = ""
    if os.path.exists(hdr):
        old = open(hdr).read()
        if CODICON_BEGIN in old:
            keep = old[old.index(CODICON_BEGIN):old.index(CODICON_END) + len(CODICON_END)] + "\n\n"
    with open(hdr, "w", newline="\n") as f:
        f.write("/* 由 tools/build_fonts.py 生成，请勿手工编辑。\n")
        f.write(" * 图标字体两套并存：Lucide（ISC 许可证，https://lucide.dev）与\n")
        f.write(" * Codicon（CC BY 4.0，https://github.com/microsoft/vscode-codicons）。\n")
        f.write(" * 每个图标是一个 UTF-8 字符串，可单独使用，也可放在任意标签内：\n")
        f.write(" *     cui_button(ui, CUI_ICON_PLUS \" New project\");\n")
        f.write(" *     cui_button(ui, CUI_CODICON_ADD \" New file\"). */\n")
        f.write("#ifndef CUI_ICONS_H\n#define CUI_ICONS_H\n\n")
        for n in ICONS:
            f.write('#define CUI_ICON_%-24s "%s"\n' % (c_ident(n), utf8_escape(cps[n])))
        f.write("\n" + keep + "#endif /* CUI_ICONS_H */\n")
    # the icon sheet used by tests/component_shots.c
    with open(os.path.join(LIB, "tests", "icon_list.h"), "w", newline="\n") as f:
        f.write("/* Generated from cui_icons.h for the icon sheet. */\n")
        f.write("static const struct { const char *name, *icon; } icon_list[] = {\n")
        for n in ICONS:
            f.write('    { "%s", CUI_ICON_%s },\n' % (n, c_ident(n)))
        f.write("};\n")
    # the table in docs/icons.md
    doc = os.path.join(ROOT, "docs", "icons.md")
    text = open(doc).read()
    import re
    rows = ["| | | | |", "|---|---|---|---|"]
    names = ["`CUI_ICON_%s`" % c_ident(n) for n in ICONS]
    for i in range(0, len(names), 4):
        cells = names[i:i + 4] + [""] * (4 - len(names[i:i + 4]))
        rows.append("| " + " | ".join(cells) + " |")
    text = re.sub(r"\| \| \| \| \|\n\|---\|---\|---\|---\|\n(?:\|.*\|\n)*", "\n".join(rows) + "\n", text, count=1)
    text = re.sub(r"CUI embeds \d+ icons", "CUI embeds %d icons" % len(ICONS), text)
    open(doc, "w").write(text)
    print("wrote", out, hdr, "tests/icon_list.h and docs/icons.md")


def deflate(data):
    """Raw DEFLATE stream. Uses zopfli (pip install zopfli) when available,
    which packs about 4% tighter than zlib."""
    try:
        import zopfli.zlib
        z = zopfli.zlib.compress(data, numiterations=50)
    except ImportError:
        import zlib
        z = zlib.compress(data, 9)
    return z[2:-4]   # strip the zlib header and checksum


def emit_array(f, name, path):
    raw = open(path, "rb").read()
    data = deflate(raw)
    f.write("const unsigned int %s_size = %d;      /* unpacked */\n" % (name, len(raw)))
    f.write("const unsigned int %s_packed = %d;    /* raw DEFLATE */\n" % (name, len(data)))
    f.write("const unsigned char %s[%d] = {\n" % (name, len(data)))
    for i in range(0, len(data), 20):
        f.write("  " + ",".join(str(b) for b in data[i:i + 20]) + ",\n")
    f.write("};\n\n")


CODICON_BEGIN = "/* ---------------------------- Codicon ---------------------------- */"
CODICON_END = "/* -------------------------- Codicon end -------------------------- */"


def ttf_codepoints(path):
    """cmap 覆盖的码点集合。只认 format 4/12，够用且不需要 fontTools。"""
    b = open(path, "rb").read()
    count = struct.unpack(">H", b[4:6])[0]
    tables = {}
    for i in range(count):
        off = 12 + i * 16
        tag, _, toff, _tlen = struct.unpack(">4sIII", b[off:off + 16])
        tables[tag.decode("latin1")] = toff
    cm = tables["cmap"]
    subs = struct.unpack(">H", b[cm + 2:cm + 4])[0]
    out = set()
    for i in range(subs):
        sub = cm + struct.unpack(">I", b[cm + 8 + i * 8:cm + 12 + i * 8])[0]
        fmt = struct.unpack(">H", b[sub:sub + 2])[0]
        if fmt == 4:
            segx2 = struct.unpack(">H", b[sub + 6:sub + 8])[0]
            seg = segx2 // 2
            ends = struct.unpack(">%dH" % seg, b[sub + 14:sub + 14 + segx2])
            starts = struct.unpack(">%dH" % seg, b[sub + 16 + segx2:sub + 16 + 2 * segx2])
            deltas = struct.unpack(">%dh" % seg, b[sub + 16 + 2 * segx2:sub + 16 + 3 * segx2])
            ro = sub + 16 + 3 * segx2
            ros = struct.unpack(">%dH" % seg, b[ro:ro + segx2])
            for k in range(seg):
                if starts[k] == 0xFFFF:
                    continue
                for cp in range(starts[k], ends[k] + 1):
                    if ros[k] == 0:
                        gid = (cp + deltas[k]) & 0xFFFF
                    else:
                        at = ro + 2 * k + ros[k] + 2 * (cp - starts[k])
                        gid = struct.unpack(">H", b[at:at + 2])[0] if at + 2 <= len(b) else 0
                        if gid:
                            gid = (gid + deltas[k]) & 0xFFFF
                    if gid:
                        out.add(cp)
        elif fmt == 12:
            groups = struct.unpack(">I", b[sub + 12:sub + 16])[0]
            for k in range(groups):
                first, last, _ = struct.unpack(">III", b[sub + 16 + k * 12:sub + 28 + k * 12])
                out.update(range(first, last + 1))
    return out


def codicon_ident(name):
    return "CUI_CODICON_" + name.upper().replace("-", "_").replace(".", "_")


def build_codicons(mapping_path):
    """把 CUI_CODICON_* 宏写进 cui_icons.h 的标记块（可反复运行）。

    mapping.json 取自 microsoft/vscode-codicons 的 src/template/mapping.json：
    键是**十进制**码点（60000 == U+EA60），值是名字列表，第一个是正名、其余是
    别名。只输出 codicon.ttf 的 cmap 里真正存在的码点，避免生成指向空字形的宏。
    """
    mapping = json.load(open(mapping_path))
    have = ttf_codepoints(os.path.join(FONTS, "codicon.ttf"))
    entries = []
    for key, names in mapping.items():
        cp = int(key)
        if cp not in have:
            continue
        entries.extend((cp, n) for n in names)
    entries.sort()
    macros = [codicon_ident(n) for _, n in entries]
    seen, dup = set(), []
    for m in macros:
        if m in seen:
            dup.append(m)
        seen.add(m)
    if dup:
        sys.exit("duplicate macro names: %s" % sorted(set(dup)))
    # 列宽封顶 40：个别超长名字（如 DEBUG_BREAKPOINT_CONDITIONAL_UNVERIFIED）
    # 不参与对齐，否则每一行都要多垫十几个空格。
    width = min(max(len(m) for m in macros), 40)

    block = [CODICON_BEGIN,
             "/* Codicon 图标（CC BY 4.0，https://github.com/microsoft/vscode-codicons）。",
             " * 与 Lucide 并存：Codicon 占 U+EA60-EC33，Lucide 占 U+E038-E596，两段",
             " * 私用区互不重叠，因此两套图标可以混在同一个字符串里。同一码点的别名",
             " * 都列出——CUI_CODICON_ADD 与 CUI_CODICON_PLUS 指向同一个字形。",
             " * 由 tools/build_fonts.py --codicon-mapping 生成，请勿手工编辑。 */"]
    for (cp, _), mac in zip(entries, macros):
        if len(mac) <= width:
            block.append('#define %-*s "%s"' % (width, mac, utf8_escape(cp)))
        else:
            block.append('#define %s "%s"' % (mac, utf8_escape(cp)))
    unnamed = sorted(have - {int(k) for k in mapping})
    if unnamed:
        block.append("")
        block.append("/* 字体里有、mapping.json 尚未命名：%s */"
                     % ", ".join("U+%04X" % c for c in unnamed))
    block.append(CODICON_END)

    text = open(ICON_HEADER, newline="").read()
    if CODICON_BEGIN in text:
        text = (text[:text.index(CODICON_BEGIN)].rstrip("\n") + "\n\n"
                + "\n".join(block)
                + text[text.index(CODICON_END) + len(CODICON_END):])
    else:
        at = text.rindex("#endif /* CUI_ICONS_H */")
        text = text[:at] + "\n".join(block) + "\n\n" + text[at:]
    open(ICON_HEADER, "w", newline="").write(text)
    print("wrote %s: %d codepoint(s), %d macro(s)" % (ICON_HEADER, len({c for c, _ in entries}), len(macros)))


def build_data():
    out = os.path.join(ROOT, "src", "cui_font_data.c")
    with open(out, "w", newline="\n") as f:
        f.write("/* Generated by tools/build_fonts.py. Do not edit.\n")
        f.write(" * Inter and Geist: SIL Open Font License 1.1. Lucide: ISC.\n")
        f.write(" * See assets/fonts for the license texts.\n")
        f.write(" * Stored as raw DEFLATE streams and unpacked when a context is created. */\n")
        f.write("#include \"cui_internal.h\"\n\n")
        f.write("#ifndef CUI_NO_DEFAULT_FONTS\n\n")
        for name, file in [("cui_font_inter_regular", "Inter-Regular.ttf"),
                           ("cui_font_inter_medium", "Inter-Medium.ttf"),
                           ("cui_font_geist_medium", "Geist-Medium.ttf"),
                           ("cui_font_geist_mono", "GeistMono-Regular.ttf"),
                           ("cui_font_lucide", "Lucide-CUI.ttf"),
                           ("cui_font_codicon", "codicon.ttf")]:
            emit_array(f, name, os.path.join(FONTS, file))
        f.write("#endif\n")
    print("wrote", out)


if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("--lucide")
    ap.add_argument("--codepoints")
    ap.add_argument("--codicon-mapping", help="codicons 的 src/template/mapping.json")
    ap.add_argument("--no-data", action="store_true", help="只更新头文件，不重写 cui_font_data.c")
    a = ap.parse_args()
    if a.lucide:
        build_icons(a.lucide, a.codepoints)
    if a.codicon_mapping:
        build_codicons(a.codicon_mapping)
    if not a.no_data:
        build_data()
