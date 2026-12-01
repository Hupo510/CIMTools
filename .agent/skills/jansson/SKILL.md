---
name: jansson
description: "在 CIMTools 项目中使用仓库内 vendored Jansson 2.15.1 读写 JSON：静态链接配置、引用计数、json_pack/json_unpack、错误处理、UTF-8 与数值边界、MSVC 注意事项。涉及 jansson.h、json_t、json_error_t、json_load_file、json_dump_file 或 JSON 配置文件时使用。"
metadata:
  short-description: "CIMTools 内 Jansson JSON 使用指南"
---

# Jansson 使用技能

## 概述

基于 Jansson 2.15.1 官方 `doc/` 文档（`gettingstarted`、`tutorial`、`apiref`、`conformance`、`threadsafety`、`upgrading`）整理，并按 CIMTools 仓库内 vendored 源码的 MSVC x64 配置做了适配。用于正确读写 JSON，避免引用计数、UTF-8、数值类型和线程安全方面的常见错误。

## 何时使用

- 编写或审查 CIMTools 中包含 `jansson.h` 的 C 代码。
- 实现 JSON 配置文件读取、串口/日志设置持久化或 JSON 生成写回。
- 排查 `json_loads` / `json_load_file` 解析失败、`json_dumps` 输出异常、内存泄漏或崩溃。
- 需要确定某个 Jansson API 的引用语义、flags、格式字符串或错误码。

## 快速开始

1. 在源文件中写 `#include <jansson.h>`；工程已把 `jansson/include` 和 `jansson/src` 加入头文件搜索路径。
2. 不要写 `-ljansson` 或 `pkg-config`：12 个 Jansson `.c` 已在 `win32/CIMTools.vcxproj` 清单里，随主程序静态编译。`dtoa.c` 不参与编译（`DTOA_ENABLED=0`）。
3. 构建与语法检查走 `bash tools/build_app.sh`（`--full` / `--check src/xxx.c`），不要另起 CMake 或 autotools 构建。
4. 配置头由本仓库维护：`jansson/include/jansson_config.h`（公开 API）与 `jansson/src/jansson_private_config.h`（内部）。修改前先确认兼容性影响。
5. 把完整可编译示例优先从 `references/cookbook.md` 取用，再按项目实际字段修改。

## 本仓库集成事实

- 源码版本：Jansson 2.15.1，MIT，上游 `https://github.com/akheron/jansson`；许可证与上游说明见 `jansson/LICENSE`、`jansson/README.rst`、`jansson/CHANGES`。
- 目录：`jansson/include/jansson.h`、`jansson/include/jansson_config.h`；内部实现在 `jansson/src/`。
- MSVC x64 / C17：`json_int_t` 是 `long long`，`JSON_INTEGER_FORMAT` 为 `"I64d"`，整数解析用 `_strtoi64`。
- `JSON_HAVE_ATOMIC_BUILTINS` 与 `JSON_HAVE_SYNC_BUILTINS` 均为 0，因此 `JANSSON_THREAD_SAFE_REFCOUNT` 未定义：引用计数不是原子的；跨线程只读安全，并发修改必须自己加锁。
- 哈希表种子在 Windows 上用 `CryptGenRandom`（`advapi32.lib` 已链接）；多线程程序可在创建任何 object 前显式 `json_object_seed(0)`。
- 新增 Jansson 相关 `.c/.h` 时必须同步 `win32/CIMTools.vcxproj` 和 `.filters`；`tools/build_app.sh` 从 vcxproj 读清单，不需要单独改源文件列表。
- 配置文件写回遵循工程硬规则：先写临时文件再原子替换；中间产物一律落在 `build/`，不要把 JSON 测试文件丢在仓库根目录。

## 必须遵守的核心规则

### 引用计数

- 把 `json_t *` 一律当作带引用计数的对象处理。构造函数返回 new reference，用完必须 `json_decref()`。
- `json_object_get()`、`json_array_get()`、`json_object_iter_value()` 返回 borrowed reference；需要长期保存时先 `json_incref()`。
- 函数名含 `_new` 或 `_new_` 的容器插入函数会窃取引用，例如 `json_object_set_new()`、`json_array_append_new()`；传入 freshly created 的值后不要再 `json_decref()` 该值。
- 直接循环引用会被拒绝；间接循环引用（A 含 B、B 含 A）不会被检测，会导致内存无法释放且编码失败，必须自己避免。
- 仅在 GCC/Clang 且不需要跨编译器时可考虑 `json_auto_t` 做作用域自动释放；传给窃取引用函数时仍要小心。

### 类型与数值

- 用 `json_is_object()` / `json_is_array()` / `json_is_string()` / `json_is_number()` 等宏做类型判断，不要解引用前假设类型。
- JSON number 在 Jansson 中分为 `JSON_INTEGER`（`json_int_t`，通常为 `long long`）和 `JSON_REAL`（`double`）；含 `e`、`E` 或 `.` 的词法形式按 real 解析。
- 大于 `json_int_t` 范围的整数、以及溢出的 real 会导致解码错误；极小的 real 会被静默近似为 `0.0`；real 解析可能丢失精度。
- 输出 real 时默认精度 17 位，可无损表示 IEEE 754 double；用 `JSON_REAL_PRECISION(n)` 调整，n 范围 0 到 31。
- 整数打印用 `%" JSON_INTEGER_FORMAT "`，不要假设 `json_int_t` 一定是 `long long`。

### 字符串与 UTF-8

- Jansson 只支持 UTF-8（ASCII 是其子集），不自动识别 UTF-16/UTF-32。所有 JSON 字符串必须是合法 UTF-8。
- 普通 `json_string()` / `json_object_set()` 会校验 UTF-8；已确认合法时可改用 `_nocheck` 变体，但不要对未知输入使用。
- 字符串值可通过 `json_stringn()`、`json_string_setn()`、`s#`、`s%`、`JSON_ALLOW_NUL` 处理内嵌 NUL；对象 key 永远不允许包含 NUL。
- 不做 Unicode 规范化；字符串和 key 的相等比较按 UTF-8 字节逐字节进行。
- 需要固定长度、非 NUL 结尾的 key 时，使用 2.14 引入的 `json_object_getn()` / `json_object_setn()` / `json_object_deln()` 等 API。

### 错误处理

- 解码函数接受 `json_error_t *`，失败时填充 `line`、`column`、`position`、`text`、`source`；成功时 `position` 写入已读字节数。不需要信息时可传 NULL。
- 用 `json_error_code()` 获取数值错误码，例如 `json_error_invalid_utf8`、`json_error_duplicate_key`、`json_error_numeric_overflow`、`json_error_wrong_type`。
- 默认拒绝重复 key 之外的行为是“最后一个同名 key 生效”；需要严格输入时用 `JSON_REJECT_DUPLICATES`。
- 默认解码要求根节点是 object 或 array；需要任意根值时用 `JSON_DECODE_ANY`，但会偏离 RFC 4627 严格兼容性。
- 编码时默认只接受 object 或 array 作为根值；任意根值用 `JSON_ENCODE_ANY`。默认输出无末尾换行，需要可读输出用 `JSON_INDENT(n)`（n 为 0 到 31）。

### 运行时安全与全局设置

- 库本身没有可变全局状态；多个线程共享 JSON 值时，只读访问安全，并发修改必须由调用方加锁。
- `JANSSON_THREAD_SAFE_REFCOUNT` 定义了才保证引用计数线程安全（2.11+，且编译器提供原子内建函数）；本仓库 MSVC 配置下未定义。
- 多线程程序在创建任何 object 之前调用 `json_object_seed(0)`，显式初始化哈希表随机种子；需要可重复结果时用固定种子如 `json_object_seed(1)`。
- 内存分配函数只能在程序启动时设置一次：`json_set_alloc_funcs()` 或 2.15 新增的 `json_set_alloc_funcs2()`。Windows 上用 `json_set_alloc_funcs(malloc, free)` 可规避不同 CRT 堆之间的释放问题。
- 若程序在多线程中调用 `setlocale()` 切换区域设置，同时在另一线程编解码 JSON，结果可能错误甚至崩溃；改用线程安全的 `uselocale()`。

## 常见任务路由

- 解析字符串或文件、处理 flags 与错误：查 `references/api-quickref.md` 的“Encoding / Decoding”段。
- 生成嵌套 JSON、从 JSON 提取字段并校验类型：优先用 `json_pack` / `json_unpack`，格式字符串查 `references/api-quickref.md` 的“Building / Parsing Values”段。
- 需要完整 C 示例（配置文件读写、遍历、64 位整数、原子写回、线程初始化、自定义分配器）：读 `references/cookbook.md`。
- 版本升级、2.x 兼容性、数值和 Unicode 细节：读 `references/api-quickref.md` 的“Compatibility / Conformance”段。

## 输出代码时的检查清单

1. 是否每个 new reference 都有对应的 `json_decref()`，且 stolen reference 没有被重复释放？
2. 是否在使用字段值前做了 `json_is_*` 或 `json_unpack` 类型校验？
3. 解码失败时是否读取了 `json_error_t` 并说明行号/列号？
4. 涉及 64 位整数时是否使用了 `json_int_t` 和 `JSON_INTEGER_FORMAT`？
5. 涉及用户可控 UTF-8 或重复 key 时是否选择了正确的 flags？
6. 多线程场景下是否调用了 `json_object_seed(0)`，是否避免并发修改共享 `json_t`？
7. 写配置文件时是否采用“临时文件 + 原子替换”而不是直接覆写？

## 参考资料

- `references/api-quickref.md`：Jansson 2.15.1 API 速查，包含函数签名、flags、格式字符串、错误码、线程与兼容性说明。需要精确签名或标志位时读取。
- `references/cookbook.md`：可直接复制修改的 C 代码示例与场景化配方。生成或修改 Jansson 代码时读取。
