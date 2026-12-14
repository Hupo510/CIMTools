#!/usr/bin/env python3
"""把 lua/api、lua/examples、lua/plugins 打成 assets/lua.pak（内嵌资源）。

为什么要打包：这几个目录是给用户看的接口说明、示例脚本和现成插件，程序启动时要把它们
放到 %LOCALAPPDATA%\\CIMTools\\script\\ 下（安装目录可能不可写）。以**资源**的形式编进
exe，程序就不依赖"安装包有没有带 lua 目录"，也不会被杀毒软件当成"释放文件"的可疑行为。

产物路径（与 C 侧约定，改一边就得改另一边）：

    assets/lua.pak          → assets/app.rc 里 `LUA_PACK RCDATA "lua.pak"` 声明
                            → lua/resource/lua_pack.c 里 FindResourceW(h, L"LUA_PACK", RT_RCDATA)

**以后要给程序里塞别的资源**，照这套来：产物放 assets/、在 app.rc 加一条
`<名字> RCDATA "<文件>"`、读取侧 FindResourceW + SizeofResource + LockResource。
不要再生成"unsigned char 大数组"的 .c——那会把每次改脚本都变成几万行的 diff。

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

增量打包：源文件的路径 + 长度 + 内容算一个 sha256，连同格式版本写进
lua/resource/.lua_pack.digest（**这个文件不提交**）。下次跑脚本先比摘要，一样且
assets/lua.pak 还在就立刻退出，不重建、不碰文件时间——所以挂进 Makefile 每次构建都
跑也不会有额外开销。摘要丢了（比如新克隆的仓库）最多多打一次包。

用法：

    python lua/resource/make_pack.py            # 有变化才重打
    python lua/resource/make_pack.py --force    # 无条件重打
    python lua/resource/make_pack.py --check     # 只报是否需要重打，不写文件（退出码：
                                                 #   0 = 已是最新，1 = 需要重打，2 = 出错）

没装 Python 的机器不会跑这个脚本；assets/lua.pak 已经提交在仓库里，所以照样能编译。
"""

import argparse
import hashlib
import os
import struct
import sys
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))        # lua/resource -> 仓库根
SRC_DIRS = ("api", "examples", "plugins")

OUT_PAK = os.path.join(REPO, "assets", "lua.pak")
DIGEST = os.path.join(HERE, ".lua_pack.digest")

# 打包格式版本：改了条目结构 / 压缩方式 / 魔数就 +1，摘要随之失效，强制重打一份。
FORMAT = 1
MAGIC = b"LUAPACK\n"


def collect():
    """返回 [(相对路径, 内容)]，按路径排序，保证每次生成的字节完全一致。"""
    items = []
    for sub in SRC_DIRS:
        root = os.path.join(REPO, "lua", sub)
        if not os.path.isdir(root):
            continue
        for dirpath, dirnames, filenames in os.walk(root):
            dirnames[:] = sorted(d for d in dirnames
                                 if not d.startswith(".") and d != "__pycache__")
            for name in sorted(filenames):
                if name.startswith("."):
                    continue
                full = os.path.join(dirpath, name)
                rel = os.path.relpath(full, os.path.join(REPO, "lua")).replace(os.sep, "/")
                with open(full, "rb") as f:
                    items.append((rel, f.read()))
    items.sort(key=lambda it: it[0])
    return items


def source_digest(items):
    """源文件树 + 格式版本的 sha256。路径与长度也进摘要，免得"换名同内容"漏判。"""
    h = hashlib.sha256()
    h.update(b"luapack %d\n" % FORMAT)
    for rel, raw in items:
        name = rel.encode("utf-8")
        h.update(struct.pack("<I", len(name)))
        h.update(name)
        h.update(struct.pack("<Q", len(raw)))
        h.update(raw)
    return h.hexdigest()


def read_digest():
    """读上次的摘要；文件缺失/被手改/格式版本对不上都只当作"没有记录"。"""
    try:
        with open(DIGEST, "r", encoding="utf-8") as f:
            text = f.read()
    except OSError:
        return None
    got = {}
    for line in text.splitlines():
        if line.startswith("#") or "=" not in line:
            continue
        k, _, v = line.partition("=")
        got[k.strip()] = v.strip()
    if got.get("format") != str(FORMAT):
        return None
    digest = got.get("sha256", "")
    if len(digest) != 64 or any(c not in "0123456789abcdef" for c in digest):
        return None
    return digest


def write_digest(digest, count, pak_len):
    with open(DIGEST, "w", encoding="utf-8", newline="\n") as f:
        f.write("# lua 资源包（assets/lua.pak）的源文件摘要。\n")
        f.write("# make_pack.py 自动维护：内容一样就不重打包。不要手改，也不要提交。\n")
        f.write("format=%d\n" % FORMAT)
        f.write("files=%d\n" % count)
        f.write("bytes=%d\n" % pak_len)
        f.write("sha256=%s\n" % digest)


def deflate(raw):
    c = zlib.compressobj(9, zlib.DEFLATED, -15)      # 负的 wbits = 原始 DEFLATE
    return c.compress(raw) + c.flush()


def build(items):
    out = bytearray(MAGIC)
    out += struct.pack("<II", sum(len(d) for _, d in items), len(items))
    for rel, raw in items:
        name = rel.encode("utf-8")
        comp = deflate(raw)
        out += struct.pack("<H", len(name))
        out += name
        out += struct.pack("<II", len(raw), len(comp))
        out += comp
    return bytes(out)


def stale_pak(blob):
    """盘上的 .pak 是否已经不是这份内容（只用来决定要不要写盘 / 报"有变化"）。"""
    try:
        with open(OUT_PAK, "rb") as f:
            return f.read() != blob
    except OSError:
        return True


def main(argv=None):
    ap = argparse.ArgumentParser(description="打包 lua/api + lua/examples + lua/plugins 到 assets/lua.pak")
    ap.add_argument("--force", action="store_true", help="跳过摘要比对，无条件重打")
    ap.add_argument("--check", action="store_true", help="只判断要不要重打（0 最新 / 1 需重打 / 2 出错）")
    args = ap.parse_args(argv)

    items = collect()
    if not items:
        print("no files under lua/api, lua/examples or lua/plugins", file=sys.stderr)
        return 2

    digest = source_digest(items)
    fresh = not args.force and digest == read_digest() and os.path.isfile(OUT_PAK)

    if args.check:
        return 0 if fresh else 1
    if fresh:
        # 输出走 ASCII：Makefile 那条路是 cmd.exe 的代码页，中文会变乱码。
        print("lua pack up to date (%d files), skipped" % len(items))
        return 0

    blob = build(items)
    raw_total = sum(len(d) for _, d in items)
    if stale_pak(blob):
        os.makedirs(os.path.dirname(OUT_PAK), exist_ok=True)
        with open(OUT_PAK, "wb") as f:
            f.write(blob)
        wrote = "wrote"
    else:
        wrote = "unchanged"
    write_digest(digest, len(items), len(blob))
    print("%d files, %d -> %d bytes (%.0f%%), %s %s" % (
        len(items), raw_total, len(blob),
        100.0 * len(blob) / raw_total if raw_total else 0.0,
        wrote, os.path.relpath(OUT_PAK, REPO).replace(os.sep, "/")))
    return 0


if __name__ == "__main__":
    sys.exit(main())
