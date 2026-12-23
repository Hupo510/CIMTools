# libiconv 1.19（GNU libiconv，MSVC 静态集成）

- **版本**：GNU libiconv **1.19**（`_LIBICONV_VERSION = 0x0113`）
- **来源**：`D:/Hupo/CUI-Serial/libiconv-1.19`（上游 <https://www.gnu.org/software/libiconv/>）
- **许可证**：LGPL-2.1-or-later（见同目录 `COPYING.LIB`，`Licenses.txt` 已登记）
- **用法**：`#include <iconv.h>`，调用 `iconv_open` / `iconv` / `iconv_close`
  （头文件内已宏映射到 `libiconv_open` / `libiconv` / `libiconv_close`）。

## 移植范围

只保留库本体编译所需文件（不编 `src/iconv.c` 命令行工具、不跑 autotools/configure）：

```
libiconv/
  include/iconv.h                上游 include/iconv.h.build.in 填值生成
  lib/iconv.c, compat.c          核心实现（编码表/别名/转换循环）
  lib/*.h, *.def                 iconv.c 内含的编码表、别名表、转换器（281 个）
  lib/config.h                   本工程手工维护的 MSVC 配置
  libcharset/include/localcharset.h
  libcharset/lib/localcharset.c  Windows 下走 GetACP/GetOEMCP
  libcharset/lib/config.h        仅 #include "../../lib/config.h" 的转发头
  COPYING.LIB
```

`iconv.h` 的模板替换值：`HAVE_VISIBILITY = 0`、`DLL_VARIABLE = 空`、
`ICONV_CONST = 空`、`USE_MBSTATE_T = 1`、`BROKEN_WCHAR_H = 0`、`EILSEQ = 42`。

`lib/config.h` 关键值：

- `WORDS_LITTLEENDIAN 1`、`ENABLE_EXTRA 0`（不启用 extra 编码集）
- `ICONV_CONST` 空（与 `iconv.h` 中 `iconv` 原型一致）
- `HAVE_MBRTOWC / HAVE_WCRTOMB / HAVE_MBSINIT / HAVE_SETLOCALE 1`（UCRT 提供）
- `HAVE_LANGINFO_CODESET 0`、`HAVE_VISIBILITY 0`
- `USE_DOS` 由 `_MSC_VER` + `_WIN32` 在 `iconv.c` 内自动定义，带 CP/DOS 别名

**唯一的上游源改动**：`libcharset/lib/localcharset.c` 的 `#include <config.h>` 改为
`#include "config.h"`，并放 `libcharset/lib/config.h` 转发到 `../../lib/config.h`。
这样避免与 `mosquitto/config.h` 等其它库的 `config.h` 争抢 include 路径。

## 工程接线

- `win32/CIMTools.vcxproj` / `.filters`：显式加入 `libiconv/lib/iconv.c`、
  `libiconv/lib/compat.c`、`libiconv/libcharset/lib/localcharset.c`；include 目录追加
  `..\libiconv\include;..\libiconv\lib;..\libiconv\libcharset\include`。
- `tools/build_app.sh`：同样 include 目录；源文件归 `1i/4 C(iconv)` 批次，`/W0`、obj 子目录
  `_iconv`（与 libuv/curl/mbedtls 等第三方库同策略）。
- 验证：`bash tools/build_app.sh --check -s libiconv/lib/iconv.c libiconv/lib/compat.c libiconv/libcharset/lib/localcharset.c`
  0 警告 0 错误；HL 工具编码转换实测见 `AGENTS.md` 的 HEX/ASCII 条目。

## 警告设置

- 仅在 `libiconv` 库自身的 3 个源文件（`lib/compat.c`、`lib/iconv.c`、
  `libcharset/lib/localcharset.c`）上屏蔽 **C4311**（`“类型强制转换”：指针截断`）：
  vcxproj 用逐文件 `<DisableSpecificWarnings>4311</...>`，`build_app.sh` 的
  `1i/4 C(iconv)` 批次加 `/wd4311`。工程其它源文件仍保持原有警告级别，不受影响。
