#!/usr/bin/env python3
"""把 lua/api、lua/examples、lua/plugins 打成一个内嵌资源包（lua_pack_data.c）。

为什么要打包：这几个目录是给用户看的接口说明、示例脚本和现成插件，程序启动时要把它们
放到 %LOCALAPPDATA%\\CIMTools\\script\\ 下（安装目录可能不可写）。以源码数组
的形式编进 exe，程序就不依赖"安装包有没有带 lua 目录"，也不会被杀毒软件当成
"释放文件"的可疑行为。

格式（小端）：

    0   "LUAPACK\\n"        8 字节魔数
    8   u32 total_raw       所有条目解压后的总字节数（只是个参考值）
    12  u32 count           条目数
    16  条目 × count
         u16 name_len       UTF-8 相对路径长度（'/' 分隔，不含结尾 0）
         name[name_len]
         u32 raw_len
         u32 comp_len
         comp[comp_len]     raw DEFLATE（无 zlib 头），与 C 端 cui_inflate_raw 对应

用法（改了 api/ 或 examples/ 之后跑一次）：

    python lua/resource/make_pack.py

产物 lua_pack_data.c 是生成文件，不要手改；它已经提交在仓库里，所以没装 Python
的机器也能直接编译。构建脚本 tools/build_app.sh 会在 Python 可用时自动重新生成。
"""

import os
import struct
import sys
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))        # lua/resource -> 仓库根
SRC_DIRS = ("api", "examples", "plugins")
OUT_C = os.path.join(HERE, "lua_pack_data.c")
SYM = "lua_pack_data"


def collect():
    """返回 [(相对路径, 内容)]，按路径排序，保证每次生成的字节完全一致。"""
    items = []
    for sub in SRC_DIRS:
        root = os.path.join(REPO, "lua", sub)
        if not os.path.isdir(root):
            continue
        for dirpath, dirnames, filenames in os.walk(root):
            dirnames[:] = sorted(d for d in dirnames if not d.startswith(".") and d != "__pycache__")
            for name in sorted(filenames):
                if name.startswith("."):
                    continue
                full = os.path.join(dirpath, name)
                rel = os.path.relpath(full, os.path.join(REPO, "lua")).replace(os.sep, "/")
                with open(full, "rb") as f:
                    items.append((rel, f.read()))
    items.sort(key=lambda it: it[0])
    return items


def deflate(raw):
    c = zlib.compressobj(9, zlib.DEFLATED, -15)      # 负的 wbits = 原始 DEFLATE
    return c.compress(raw) + c.flush()


def build(items):
    out = bytearray(b"LUAPACK\n")
    out += struct.pack("<II", sum(len(d) for _, d in items), len(items))
    for rel, raw in items:
        name = rel.encode("utf-8")
        comp = deflate(raw)
        out += struct.pack("<H", len(name))
        out += name
        out += struct.pack("<II", len(raw), len(comp))
        out += comp
    return bytes(out)


def emit_c(blob, items):
    lines = []
    for i in range(0, len(blob), 12):
        lines.append("    " + ", ".join("0x%02X" % b for b in blob[i:i + 12]) + ",")
    with open(OUT_C, "w", encoding="utf-8", newline="\n") as f:
        f.write("/* 由 lua/resource/make_pack.py 生成，不要手改。\n")
        f.write(" * 内容：%d 个文件，压缩后 %d 字节。 */\n\n" % (len(items), len(blob)))
        f.write("#include \"lua_pack.h\"\n\n")
        f.write("const unsigned char %s[] = {\n" % SYM)
        f.write("\n".join(lines))
        f.write("\n};\n\n")
        f.write("const unsigned int %s_len = sizeof %s;\n" % (SYM, SYM))


def main():
    items = collect()
    if not items:
        print("no files under lua/api or lua/examples", file=sys.stderr)
        return 1
    blob = build(items)
    emit_c(blob, items)
    raw_total = sum(len(d) for _, d in items)
    print("%d files, %d -> %d bytes (%.0f%%), wrote %s" % (
        len(items), raw_total, len(blob),
        100.0 * len(blob) / raw_total if raw_total else 0.0, OUT_C))
    return 0


if __name__ == "__main__":
    sys.exit(main())
