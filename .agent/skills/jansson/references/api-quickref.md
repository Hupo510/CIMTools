# Jansson 2.15.1 API 速查

来源：Jansson 2.15.1 官方 `doc/apiref.rst`、`doc/conformance.rst`、`doc/threadsafety.rst`、`doc/upgrading.rst`。本文件用于查签名、flags、格式字符串和边界行为；使用流程见 `SKILL.md`。

## 基础

- 头文件：`#include <jansson.h>`（CIMTools 已配置 `jansson/include`、`jansson/src` 搜索路径）
- 链接：本仓库把 12 个 Jansson `.c` 静态编入主程序，不需要 `-ljansson` 或 `pkg-config`
- 命名约定：常量多为 `JSON_`，版本常量为 `JANSSON_`，函数与类型前缀 `json_`，类型后缀 `_t`。
- 版本宏：`JANSSON_MAJOR_VERSION`、`JANSSON_MINOR_VERSION`、`JANSSON_MICRO_VERSION`、`JANSSON_VERSION`、`JANSSON_VERSION_HEX`（如 `0x020F01` 表示 2.15.1）。
- 2.13 起：`const char *jansson_version_str(void)`、`int jansson_version_cmp(int major, int minor, int micro)`。
- 线程安全引用计数宏：`JANSSON_THREAD_SAFE_REFCOUNT`；2.11 之前或编译器无原子内建函数时未定义（本仓库 MSVC 配置未定义）。

## 值与类型

| JSON 类型 | Jansson 类型 | 判断宏 |
|---|---|---|
| object | `JSON_OBJECT` | `json_is_object()` |
| array | `JSON_ARRAY` | `json_is_array()` |
| string | `JSON_STRING` | `json_is_string()` |
| integer | `JSON_INTEGER` | `json_is_integer()` |
| real | `JSON_REAL` | `json_is_real()` |
| number | integer 或 real | `json_is_number()` |
| true | `JSON_TRUE` | `json_is_true()` / `json_is_boolean()` |
| false | `JSON_FALSE` | `json_is_false()` / `json_is_boolean()` |
| null | `JSON_NULL` | `json_is_null()` |

- `int json_typeof(const json_t *json)`：参数不能为 NULL，返回 `json_type` 强转 int；判断宏对 NULL 返回 0。
- `int json_boolean_value(const json_t *json)`：2.7 起，`json_is_true()` 的别名。
- 所有值通过 `json_t *` 使用；`json_t` 内含类型和引用计数。

## 引用计数

- `json_t *json_incref(json_t *json)`：NULL 安全，返回原指针。
- `void json_decref(json_t *json)`：计数归零即销毁，之后不可再用。
- 三类引用：
  - new reference：构造类函数返回，调用者负责 `json_decref()`。
  - borrowed reference：`json_object_get()`、`json_array_get()`、`json_object_iter_value()` 等返回；长期保存前 `json_incref()`。
  - stolen reference：名字含 `_new` / `_new_` 的插入函数接管引用，调用后不要再释放该参数。
- 示例：

```c
json_t *array = json_array();
json_array_append_new(array, json_integer(42));  /* 整数引用被窃取 */
json_decref(array);                              /* 数组释放时连带释放整数 */
```

- 直接自引用会被 `json_object_set()` 等拒绝；间接循环引用不会被自动检测，会导致泄漏，且编码器会报错。
- 2.9 起 `json_auto_t *` 可在 GCC/Clang 的作用域结束时自动 `json_decref()`；跨编译器项目避免依赖此特性。

## True / False / Null

- `json_t *json_true(void)`、`json_t *json_false(void)`、`json_t *json_null(void)`：new reference，返回单例。
- `json_t *json_boolean(int val)`：2.4 起，等价于 `val ? json_true() : json_false()`。

## String

- `json_t *json_string(const char *value)`：new reference；`value` 必须是合法 NUL 结尾 UTF-8。
- `json_t *json_stringn(const char *value, size_t len)`：2.7 起；显式长度，可含 NUL 或不以 NUL 结尾。
- `json_t *json_string_nocheck(const char *value)` / `json_t *json_stringn_nocheck(const char *value, size_t len)`：跳过 UTF-8 校验，仅在已确认合法时使用。
- `const char *json_string_value(const json_t *string)`：返回只读 UTF-8 字符串；生命周期随原 `json_t`，不可修改或释放。
- `size_t json_string_length(const json_t *string)`：2.7 起，返回 UTF-8 字节长度。
- `int json_string_set(json_t *string, const char *value)` 及 `json_string_setn()`、`json_string_set_nocheck()`、`json_string_setn_nocheck()`：成功 0，失败 -1。
- 2.11 起：`json_t *json_sprintf(const char *format, ...)`、`json_t *json_vsprintf(const char *format, va_list ap)`。

## Number

- `json_int_t`：最宽有符号整数类型，通常是 `long long`，否则 `long`。
- `JSON_INTEGER_IS_LONG_LONG`：1 表示 `json_int_t` 是 `long long`。
- `JSON_INTEGER_FORMAT`：`printf` 长度修饰符，不含 `%`，如 `printf("%" JSON_INTEGER_FORMAT "\n", x);`。
- `json_t *json_integer(json_int_t value)` / `json_int_t json_integer_value(const json_t *integer)` / `int json_integer_set(const json_t *integer, json_int_t value)`
- `json_t *json_real(double value)` / `double json_real_value(const json_t *real)` / `int json_real_set(const json_t *real, double value)`
- `double json_number_value(const json_t *json)`：integer 或 real 都转 double，其他类型返回 0.0。
- 数值边界：
  - 含 `e`、`E` 或 `.` 的词法形式按 real 解析；`1E6`、`3.0` 都是 real。
  - `JSON_DECODE_INT_AS_REAL` 让所有数字按 real 解析，可能静默丢失精度。
  - 超出 `json_int_t` 的整数、溢出 double 的 real 会报解码错误；极小 real 会近似为 0.0。
  - real 输出默认 17 位精度，可无损表示 double；`JSON_REAL_PRECISION(n)` 中 n 为 0 到 31。
  - `json_equal()` 中 integer 永不等于 real；real 3.0 编码为 `3.0` 而不是 `3`。

## Array

- `json_t *json_array(void)`：new reference。
- `size_t json_array_size(const json_t *array)`
- `json_t *json_array_get(const json_t *array, size_t index)`：borrowed reference；越界或非数组返回 NULL。
- `int json_array_set(json_t *array, size_t index, json_t *value)` / `json_array_set_new(...)`：替换指定下标。
- `int json_array_append(json_t *array, json_t *value)` / `json_array_append_new(...)`：追加。
- `int json_array_insert(json_t *array, size_t index, json_t *value)` / `json_array_insert_new(...)`：插入并后移。
- `int json_array_remove(json_t *array, size_t index)` / `int json_array_clear(json_t *array)` / `int json_array_extend(json_t *array, json_t *other_array)`
- 2.5 起：`json_array_foreach(array, index, value)`，展开为普通 for，按 index 递增遍历：

```c
size_t i;
json_t *value;
json_array_foreach(array, i, value) {
    /* 使用 i 和 value */
}
```

## Object

- `json_t *json_object(void)`：new reference。
- `size_t json_object_size(const json_t *object)`
- `json_t *json_object_get(const json_t *object, const char *key)`：borrowed reference，未找到返回 NULL。
- `int json_object_set(json_t *object, const char *key, json_t *value)` / `json_object_set_new(...)`：设置或替换。
- `int json_object_del(json_t *object, const char *key)` / `int json_object_clear(json_t *object)`
- `int json_object_update(json_t *object, json_t *other)`：覆盖同名 key。
- 2.3 起：`json_object_update_existing()` 只更新已有 key；`json_object_update_missing()` 只新增 key；二者都有 `_new` 窃取版本。
- 另有 `json_object_update_recursive()`，对双方都是 object 的值递归合并。
- 2.3 起：`json_object_foreach(object, key, value)`；遍历期间删除要用 2.8 起 `json_object_foreach_safe(object, tmp, key, value)`。
- 2.14 起固定长度 key API：`json_object_getn()`、`json_object_setn()`、`json_object_setn_new()`、`json_object_setn_nocheck()`、`json_object_setn_new_nocheck()`、`json_object_deln()`、`json_object_iter_key_len()`、`json_object_keylen_foreach()`、`json_object_keylen_foreach_safe()`。
- 底层迭代器：`json_object_iter()`、`json_object_iter_at()`、`json_object_iter_next()`、`json_object_iter_key()`、`json_object_iter_value()`、`json_object_iter_set()`、`json_object_iter_set_new()`。`json_object_key_to_iter()` 只能用于 `json_object_iter_key()` 返回的指针。
- `void json_object_seed(size_t seed)`：2.6 起。必须在任何 `json_object()` 之前调用；0 表示从系统熵源生成（失败时回退到时间戳+PID），固定值如 1 用于可重复测试。
- key 约束：key 是 Unicode 字符串，必须合法 UTF-8；即使使用 `JSON_ALLOW_NUL`，key 也不能含 NUL。

## 错误报告

- `json_error_t` 成员：
  - `char text[]`：UTF-8 错误消息；最后一个字节是数值错误码。
  - `char source[]`：错误来源，如文件名或 `<string>`。
  - `int line`：行号。
  - `int column`：字符列，多字节 UTF-8 字符按 1 列计。
  - `int position`：从输入起始的字节偏移；解码成功时写入已读字节数。
- `enum json_error_code json_error_code(const json_error_t *error)`：2.11 起。
- 错误码：`json_error_unknown`、`out_of_memory`、`stack_overflow`、`cannot_open_file`、`invalid_argument`、`invalid_utf8`、`premature_end_of_input`、`end_of_input_expected`、`invalid_syntax`、`invalid_format`、`wrong_type`、`null_character`、`null_value`、`null_byte_in_key`、`duplicate_key`、`numeric_overflow`、`item_not_found`、`index_out_of_range`。
- 函数调用成功时 `error` 内容通常未定义；解码函数仍会写 `position`。不需要信息时传 NULL。

## Encoding

- 默认根值只能是 object 或 array；输出 UTF-8，无末尾换行，元素间默认用 `", "` 和 `": "`。
- flags（可按位或）：
  - `JSON_INDENT(n)`：美化输出，n 为 0 到 31；`JSON_MAX_INDENT` 为 31。n=0 或不设置时不插入换行。
  - `JSON_COMPACT`：紧凑输出，分隔符为 `","` 和 `":"`。
  - `JSON_ENSURE_ASCII`：转义非 ASCII 字符，输出纯 ASCII。
  - `JSON_SORT_KEYS`：按 key 排序输出，便于 diff。
  - `JSON_PRESERVE_ORDER`：2.8 起弃用，key 顺序始终保留。
  - `JSON_ENCODE_ANY`：允许任意根值，偏离 RFC 4627 严格兼容。
  - `JSON_ESCAPE_SLASH`：把 `/` 转义为 `\/`。
  - `JSON_REAL_PRECISION(n)`：real 最多 n 位精度，0 到 31，默认 17。
  - `JSON_EMBED`：省略最外层 `[]` 或 `{}`，便于拼接流。
- 函数：
  - `char *json_dumps(const json_t *json, size_t flags)`：返回堆字符串，用 `free()` 释放；若替换过分配函数则用对应自定义 free。
  - `size_t json_dumpb(const json_t *json, char *buffer, size_t size, size_t flags)`：写入 buffer，返回本应写入的字节数，0 表示错误；buffer 不以 NUL 结尾；buffer 为 NULL 可用于探测长度。
  - `int json_dumpf(const json_t *json, FILE *output, size_t flags)` / `int json_dumpfd(const json_t *json, int output, size_t flags)`：写流或 POSIX 流式文件描述符；`dumpfd` 在非 POSIX 系统失败，不能用于非流式 fd。
  - `int json_dump_file(const json_t *json, const char *path, size_t flags)`：写文件，存在则覆盖。
  - `int json_dump_callback(const json_t *json, json_dump_callback_t callback, void *data, size_t flags)`：分块回调，callback 返回 0 成功、-1 中止。

## Decoding

- 默认根值必须是 array 或 object。
- flags：
  - `JSON_REJECT_DUPLICATES`：重复 key 报错；默认最后一个同名 key 生效，按字节比较 key。
  - `JSON_DECODE_ANY`：允许任意根值，偏离 RFC 4627 严格兼容。
  - `JSON_DISABLE_EOF_CHECK`：允许 JSON 文本后有多余数据；与 `JSON_DECODE_ANY` 同用时可能多读一个 UTF-8 码元，连续值之间建议加空白。
  - `JSON_DECODE_INT_AS_REAL`：所有数字按 real 解析，可能丢失精度或溢出。
  - `JSON_ALLOW_NUL`：允许字符串值中的 `\u0000`；key 仍不允许 NUL。
- 函数：
  - `json_t *json_loads(const char *input, size_t flags, json_error_t *error)`：new reference。
  - `json_t *json_loadb(const char *buffer, size_t buflen, size_t flags, json_error_t *error)`：2.1 起，buffer 不必以 NUL 结尾。
  - `json_t *json_loadf(FILE *input, size_t flags, json_error_t *error)`：从当前文件位置读取；错误时位置未定义。
  - `json_t *json_loadfd(int input, size_t flags, json_error_t *error)`：2.10 起，POSIX 流式 fd；不支持非阻塞 fd。
  - `json_t *json_load_file(const char *path, size_t flags, json_error_t *error)`：读文件。
  - `json_t *json_load_callback(json_load_callback_t callback, void *data, size_t flags, json_error_t *error)`：2.4 起，分块读取；callback 返回 0 表示 EOF，返回 `(size_t)-1` 表示错误。

## Building values：`json_pack`

- `json_t *json_pack(const char *fmt, ...)`：new reference，失败返回 NULL。
- `json_t *json_pack_ex(json_error_t *error, size_t flags, const char *fmt, ...)` 与 `json_pack_v` 变体 `json_vpack_ex(...)`：flags 当前未使用，传 0；主要用于调试格式串。
- 格式符（括号内为 JSON 类型，方括号内为 C 参数类型）：

| 格式 | 含义 |
|---|---|
| `s` | `const char *`，NUL 结尾 UTF-8 字符串 |
| `s?` | NULL 时输出 JSON null（2.8） |
| `s*` | NULL 时不输出；在对象中连 key 一起抑制（2.11） |
| `s#` | `const char *, int`，指定长度；长度不能为负（2.5） |
| `s%` | `const char *, size_t`，指定长度（2.6） |
| `+`、`+#`、`+%` | 拼接在前一个字符串之后 |
| `n` | JSON null，不消耗参数 |
| `b` | `int` 转 boolean，0 为 false |
| `i` | `int` 转 integer |
| `I` | `json_int_t` 转 integer |
| `f` | `double` 转 real |
| `o` | `json_t *` 原样输出；加入容器时窃取引用 |
| `O` | 同 `o`，但增加引用计数，调用者保留自己的引用 |
| `o?` / `O?` | NULL 时输出 null（2.8） |
| `o*` / `O*` | NULL 时不输出，对象中连 key 一起抑制（2.11） |
| `[fmt]` | 数组，可递归 |
| `{fmt}` | 对象；奇数位格式符是字符串 key，偶数位是 value；可递归 |

- 空白、`:` 和 `,` 被忽略。
- 示例：

```c
json_pack("i", 42);                                  /* 42 */
json_pack("[ssb]", "foo", "bar", 1);                 /* ["foo", "bar", true] */
json_pack("{s:i, s:i}", "foo", 42, "bar", 7);        /* {"foo":42,"bar":7} */
json_pack("[[i,i],{s:b}]", 1, 2, "cool", 1);         /* [[1,2],{"cool":true}] */
char buf[4] = {'t','e','s','t'};
json_pack("s#", buf, 4);                             /* "test" */
json_pack("s++", "foo", "bar", "baz");               /* "foobarbaz" */
```

## Parsing and validating values：`json_unpack`

- `int json_unpack(json_t *root, const char *fmt, ...)`：成功 0，失败 -1。
- `int json_unpack_ex(json_t *root, json_error_t *error, size_t flags, const char *fmt, ...)` 和 `json_vunpack_ex(...)`：提供错误信息和 flags。
- 第一参数是 `json_t *` 而非 `const json_t *`，因为 `O` 会增加引用、`o` 可能允许修改；不用 `o`/`O` 时可安全强转 const 指针。
- 格式符：

| 格式 | 含义 |
|---|---|
| `s` | 输出 `const char *`，指向 JSON 字符串值，生命周期随原值 |
| `s%` | 输出 `const char *` 和 `size_t *` 长度（2.6） |
| `n` | 期望 JSON null，不提取 |
| `b` | JSON boolean 转 `int` |
| `i` | JSON integer 转 `int` |
| `I` | JSON integer 转 `json_int_t` |
| `f` | JSON real 转 `double` |
| `F` | JSON integer 或 real 转 `double` |
| `o` | 原样存 `json_t *`，不增引用 |
| `O` | 原样存 `json_t *` 并增引用；目标指针应先置 NULL，调用者负责释放 |
| `[fmt]` | 数组，可递归 |
| `{fmt}` | 对象；奇数位 key 必须是 `s`，偶数位为写入地址；可递归 |
| `s?` 作为 key | 2.3 起，key 可选，不存在时不提取 |
| `!` | 放在数组/对象格式末尾，要求所有项都被访问 |
| `*` | 与 `!` 相反，在 `JSON_STRICT` 下局部关闭严格检查 |

- flags：`JSON_STRICT` 全局要求所有 object/array 项都被访问；`JSON_VALIDATE_ONLY` 只校验不提取（key 仍需传入）。
- 示例：

```c
int myint;
json_unpack(root, "i", &myint);                       /* root 是 42 */

const char *str;
int boolean;
json_unpack(root, "{s:s, s:b}", "foo", &str, "quux", &boolean);

json_error_t error;
json_unpack_ex(root, &error, JSON_VALIDATE_ONLY, "[[i,i], {s:n}]", "baz");

int a = 0, b = 0;
json_unpack(root, "{s?i, s?i}", "foo", &a, "bar", &b);  /* 缺失字段保持原值 */
```

## Equality / Copy

- `int json_equal(json_t *value1, json_t *value2)`：按内容比较；integer 与 real 即使数值相同也不等；字符串按 UTF-8 字节比较；嵌套超过 `JSON_PARSER_MAX_DEPTH` 不再递归并视为不等。
- `json_t *json_copy(json_t *value)`：new reference，浅拷贝第一层容器，子值共享。
- `json_t *json_deep_copy(const json_t *value)`：new reference，递归深拷贝；嵌套过深时返回 NULL。
- 拷贝 object 保留 key 插入顺序。

## 自定义内存分配

- `json_set_alloc_funcs(json_malloc_t malloc_fn, json_free_t free_fn)`：必须在任何其他 Jansson API 之前调用。
- 2.15 起：`json_set_alloc_funcs2(json_malloc_t malloc_fn, json_realloc_t realloc_fn, json_free_t free_fn)`。
- `json_get_alloc_funcs(...)`（2.8）和 `json_get_alloc_funcs2(...)`（2.15）可读取当前函数指针，参数可为 NULL。
- Windows 常见写法：`json_set_alloc_funcs(malloc, free);`，避免 DLL/exe CRT 堆不一致。
- `json_dumps()` 返回的字符串要用对应的 free 函数释放。

## 线程安全与一致性

- 库无可变全局状态，但内部不加锁。
- 多线程共享 JSON 值：只读访问安全；并发修改必须由调用方加锁。
- 引用计数线程安全取决于 `JANSSON_THREAD_SAFE_REFCOUNT`。
- 在线程创建前调用 `json_object_seed(0)`；需要确定性哈希时用固定种子。
- 分配函数只在启动时设置一次。
- 多线程中避免一个线程 `setlocale()` 而另一个线程正在编解码；改用 `uselocale()`。
- UTF-8 only；支持 U+0000 到 U+10FFFF，字符串值可借助长度感知 API 含 NUL，key 不可含 NUL；不做 Unicode 规范化。
- 数组/对象嵌套默认深度上限 `JSON_PARSER_MAX_DEPTH`（2048），定义在 `jansson_config.h`，用于防止栈耗尽。

## 版本兼容

- Jansson 2.x 全系列保证 API 与 ABI 向后兼容；1.x 升级到 2.0 需要修改源码并重新编译。
- 1.x 到 2.0 的主要不兼容变化：
  - `json_loads()` / `json_loadf()` / `json_load_file()` 增加第二个 `flags` 参数，老代码传 `0`。
  - JSON integer 底层从 `int` 改为 `json_int_t`。
  - `JSON_INDENT()` 最大值从 255 改为 31。
  - API 中 `unsigned int` / `unsigned long` 统一改为 `size_t`。
- 常用版本新增标记：`json_array_foreach`（2.5）、`json_object_foreach`（2.3）、`json_auto_t`（2.9）、`json_loadfd` / `json_dumpfd`（2.10）、`s?` / `o?`（2.8）、`s*` / `o*`（2.11）、`json_sprintf`（2.11）、`json_error_code`（2.11）、固定长度 key API（2.14）、`json_set_alloc_funcs2` / `json_get_alloc_funcs2`（2.15）。
