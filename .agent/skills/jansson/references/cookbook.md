# Jansson 代码配方

来源：Jansson 2.15.1 官方 `tutorial.rst`、`apiref.rst`、`examples/simple_parse.c`、`doc/github_commits.c`。所有示例基于 `#include <jansson.h>`，按实际项目字段修改。

## 编译与链接（CIMTools 仓库内）

Jansson 2.15.1 已作为 vendored 源码放在 `jansson/`，源码清单在 `win32/CIMTools.vcxproj`，
头文件搜索路径包含 `jansson/include` 与 `jansson/src`。业务代码只需：

```c
#include <jansson.h>
```

不要写 `-ljansson` / `pkg-config`，也不要对仓库内这份源码另跑 `configure` 或 CMake。
构建入口：

```bash
bash tools/build_app.sh                    # Release x64
bash tools/build_app.sh --full             # 全量重建
bash tools/build_app.sh --check src/xxx.c  # 单文件语法检查
```

新增 Jansson `.c/.h` 时同步 `CIMTools.vcxproj` 与 `CIMTools.vcxproj.filters`；
`tools/build_app.sh` 从 vcxproj 读取清单。MSVC 下 `JANSSON_THREAD_SAFE_REFCOUNT`
未定义，跨线程修改同一个 `json_t` 必须自己加锁。

## 1. 最小可运行示例：解析字符串并取字段

```c
#include <jansson.h>
#include <stdio.h>

int main(void)
{
    const char *text = "{\"name\":\"demo\",\"port\":8080}";
    json_error_t error;
    json_t *root = json_loads(text, 0, &error);
    if (!root) {
        fprintf(stderr, "parse error on line %d, column %d: %s\n",
                error.line, error.column, error.text);
        return 1;
    }

    json_t *name = json_object_get(root, "name");   /* borrowed reference */
    json_t *port = json_object_get(root, "port");   /* borrowed reference */
    if (json_is_string(name) && json_is_integer(port)) {
        printf("name=%s port=%" JSON_INTEGER_FORMAT "\n",
               json_string_value(name), json_integer_value(port));
    }

    json_decref(root);   /* root 释放后，name/port 指针失效 */
    return 0;
}
```

要点：`json_object_get()` 返回 borrowed reference；不要 `json_decref()` 它，也不要在 root 释放后继续使用。

## 2. 读取配置文件，带默认值和严格类型校验

```c
#include <jansson.h>
#include <stdio.h>
#include <string.h>

typedef struct {
    char name[64];
    int port;
    int enabled;
} Config;

static int load_config(const char *path, Config *cfg)
{
    json_error_t error;
    json_t *root = json_load_file(path, JSON_REJECT_DUPLICATES, &error);
    if (!root) {
        fprintf(stderr, "load %s failed: line %d: %s\n",
                path, error.line, error.text);
        return -1;
    }
    if (!json_is_object(root)) {
        fprintf(stderr, "%s: root is not an object\n", path);
        json_decref(root);
        return -1;
    }

    /* 先填默认值，再用文件中的值覆盖 */
    snprintf(cfg->name, sizeof cfg->name, "%s", "default");
    cfg->port = 8080;
    cfg->enabled = 1;

    json_t *v = json_object_get(root, "name");
    if (v) {
        if (!json_is_string(v))
            goto fail;
        snprintf(cfg->name, sizeof cfg->name, "%s", json_string_value(v));
    }
    v = json_object_get(root, "port");
    if (v) {
        if (!json_is_integer(v))
            goto fail;
        cfg->port = (int)json_integer_value(v);
    }
    v = json_object_get(root, "enabled");
    if (v) {
        if (!json_is_boolean(v))
            goto fail;
        cfg->enabled = json_is_true(v);
    }

    json_decref(root);
    return 0;

fail:
    json_decref(root);
    return -1;
}
```

`JSON_REJECT_DUPLICATES` 让重复 key 变成解码错误；不设置时最后一个同名 key 生效。

## 3. 构建嵌套 JSON 并原子写回配置文件

```c
#include <jansson.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int write_json_atomic(const char *path, const json_t *root)
{
    char *text = json_dumps(root, JSON_INDENT(2) | JSON_SORT_KEYS);
    if (!text)
        return -1;

    char tmp[512];
    snprintf(tmp, sizeof tmp, "%s.tmp", path);

    FILE *fp = fopen(tmp, "wb");
    int ok = fp != NULL;
    if (ok) {
        size_t len = strlen(text);
        ok = fwrite(text, 1, len, fp) == len;
        ok = (fflush(fp) == 0) && ok;
        ok = (fclose(fp) == 0) && ok;
    }
    if (ok)
        ok = (rename(tmp, path) == 0);   /* Windows 上如需覆盖已有文件，改用 MoveFileEx */
    if (!ok)
        remove(tmp);

    free(text);
    return ok ? 0 : -1;
}

int save_config(const char *path)
{
    json_t *cfg = json_pack("{s:s, s:i, s:b, s:[s,s]}",
                            "name", "demo",
                            "port", 8080,
                            "enabled", 1,
                            "tags", "alpha", "beta");
    if (!cfg)
        return -1;

    int ret = write_json_atomic(path, cfg);
    json_decref(cfg);
    return ret;
}
```

要点：`json_dumps()` 返回的字符串用 `free()` 释放；`JSON_INDENT(2)` 输出可读格式但不会追加末尾换行，需要时自行追加。

## 4. 用 json_unpack 一次性校验并提取字段

```c
#include <jansson.h>
#include <stdio.h>

static int parse_with_unpack(json_t *root)
{
    const char *name;
    json_int_t port;
    int enabled;
    const char *tag0, *tag1;
    json_error_t error;

    /* JSON_STRICT 要求所有 key 都被消费；字段可能增加时改用 flags = 0 */
    int ret = json_unpack_ex(root, &error, JSON_STRICT,
                             "{s:s, s:I, s:b, s:[s,s]}",
                             "name", &name,
                             "port", &port,
                             "enabled", &enabled,
                             "tags", &tag0, &tag1);
    if (ret < 0) {
        fprintf(stderr, "unpack failed: %s\n", error.text);
        return -1;
    }

    printf("name=%s port=%" JSON_INTEGER_FORMAT " enabled=%d tag0=%s\n",
           name, port, enabled, tag0);
    return 0;
}
```

要点：`s` 提取出的 `const char *` 是 borrowed pointer，只在 root 存活期间有效；用 `O` 格式符时目标指针必须先置 NULL，且调用者负责 `json_decref()`。

## 5. 遍历对象与数组

```c
json_t *obj = json_pack("{s:i, s:i, s:i}", "a", 1, "b", 2, "c", 3);

const char *key;
json_t *value;
json_object_foreach(obj, key, value) {
    printf("%s = %" JSON_INTEGER_FORMAT "\n", key, json_integer_value(value));
}

/* 遍历中删除必须用 foreach_safe */
void *tmp;
json_object_foreach_safe(obj, tmp, key, value) {
    if (json_integer_value(value) == 2)
        json_object_del(obj, key);
}

json_t *arr = json_pack("[i,i,i]", 10, 20, 30);
size_t i;
json_array_foreach(arr, i, value) {
    printf("[%zu] = %" JSON_INTEGER_FORMAT "\n", i, json_integer_value(value));
}

json_decref(obj);
json_decref(arr);
```

## 6. 64 位整数

```c
json_int_t big = 9007199254740993LL;
json_t *jbig = json_integer(big);

printf("value=%" JSON_INTEGER_FORMAT "\n", json_integer_value(jbig));

/* 解析大整数时，超出 json_int_t 范围会得到 json_error_numeric_overflow */
json_error_t error;
json_t *parsed = json_loads("{\"id\":9223372036854775807}", 0, &error);
if (!parsed)
    fprintf(stderr, "load failed: %s\n", error.text);

json_decref(jbig);
if (parsed)
    json_decref(parsed);
```

不要假设 `json_int_t` 一定是 `long long`；打印时始终用 `JSON_INTEGER_FORMAT`。

## 7. UTF-8、内嵌 NUL 与重复 key

```c
/* 字符串值中嵌入 NUL，必须使用长度感知 API */
const char raw[] = {'a', '\0', 'b'};
json_t *blob = json_stringn(raw, sizeof raw);

json_t *obj = json_object();
json_object_set_new(obj, "blob", blob);      /* blob 引用被窃取，不再单独 decref */

/* 允许字符串值中的 \u0000（key 中永远不允许） */
json_error_t error;
json_t *with_nul = json_loads("{\"s\":\"\\u0000\"}", JSON_ALLOW_NUL, &error);

/* 重复 key 直接报错 */
json_t *dup = json_loads("{\"a\":1,\"a\":2}", JSON_REJECT_DUPLICATES, &error);
if (!dup)
    fprintf(stderr, "duplicate key: %s\n", error.text);

json_decref(obj);
if (with_nul)
    json_decref(with_nul);
```

未知来源的字符串不要使用 `_nocheck` 变体；先在程序边界校验 UTF-8。

## 8. 多线程与自定义分配器

```c
#include <jansson.h>
#include <stdlib.h>

int main(void)
{
    /* 必须在任何 Jansson API 之前调用一次，且之后不要更改 */
    json_set_alloc_funcs(malloc, free);

    /* 在生成任何线程之前初始化哈希表随机种子 */
    json_object_seed(0);

    /* 此后可创建线程。共享 JSON 值的只读访问安全；
       修改共享 json_t 必须在调用方加锁。*/
    return 0;
}
```

若程序在多线程中调用 `setlocale()`，改用 `uselocale()`，避免另一线程编解码时区域设置被改变。Jansson 2.15 起还可用 `json_set_alloc_funcs2(malloc, realloc, free)` 自定义 realloc。

## 9. 用固定长度 key 实现点号路径读取（2.14+）

```c
#include <string.h>
#include <jansson.h>

struct str_view { const char *s; size_t len; };

static size_t next_part(struct str_view *v, const char *sep)
{
    v->s += strspn(v->s, sep);
    v->len = strcspn(v->s, sep);
    return v->len;
}

#define str_view_foreach(v, sep) \
    for (; next_part(&(v), sep); (v).s += (v).len)

json_t *get_by_path(json_t *root, const char *path)
{
    struct str_view v = { path, 0 };
    json_t *cur = root;

    str_view_foreach(v, ".") {
        cur = json_object_getn(cur, v.s, v.len);   /* borrowed reference */
        if (!cur)
            return NULL;
    }
    return cur;
}

/* json_pack("{s:{s:{s:b}}}", "a", "b", "c", 1) 后：
   get_by_path(obj, "a.b.c") 返回 JSON_TRUE 值 */
```

固定长度 key API 适用于 key 不是 NUL 结尾、或 key 中含 U+0000 的场景；完整列表见 `api-quickref.md` 的 Object 段。
