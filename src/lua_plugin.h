/* ============================================================================
 *  lua_plugin.h —— Lua 插件框架（目录扫描 / 头信息解析 / 异步调用宿主）
 * ----------------------------------------------------------------------------
 *  插件脚本统一放在 %LOCALAPPDATA%\\CIMTools\\script\\plugins\\ 下（允许子目录）。
 *  程序启动后在后台线程递归扫描所有 *.lua，只解析首行带 `-- ==LuaPlugin==`
 *  标记的脚本头；扫描结果存成只读快照，UI 线程按类型（如 annotate）取用。
 *
 *  插件执行也在独立的 lua_ext 虚拟机里（标准库 + sys/bytes/json/regex/crypto/
 *  http，无串口绑定），调用入口函数时放进 sys.task 协程，允许 HTTP 等异步让出；
 *  UI 线程每帧调 lua_plugin_tick() 推进，不阻塞绘制。
 *
 *  头格式、@menu/@param 子项目语法与 annotate 类型的输入/返回约定见
 *  lua/Plugin.md（仓库根 lua 目录）。
 * ==========================================================================*/
#ifndef CIMTOOLS_LUA_PLUGIN_H
#define CIMTOOLS_LUA_PLUGIN_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <wchar.h>

#ifdef __cplusplus
extern "C" {
#endif

#define LP_MAX_PLUGINS   128
#define LP_NAME_CAP      64
#define LP_VERSION_CAP   32
#define LP_AUTHOR_CAP    64
#define LP_DESC_CAP      256
#define LP_NS_CAP        64
#define LP_TYPE_CAP      32
#define LP_TYPES_MAX     8
#define LP_MENU_PATH_CAP 128
#define LP_MENU_ACTION_CAP 64
#define LP_MENUS_MAX     16
#define LP_PARAM_NAME_CAP 32
#define LP_PARAM_SPEC_CAP 96
#define LP_PARAM_DESC_CAP 128
#define LP_PARAM_ENUM_MAX 8
#define LP_PARAM_ENUM_CAP 32
#define LP_PARAMS_MAX    16
#define LP_PARAM_VALUE_CAP 128
#define LP_REL_PATH_CAP  260
#define LP_PATH_CAP      1024

typedef enum lua_plugin_param_type {
    LP_PARAM_STR = 0,
    LP_PARAM_INT,
    LP_PARAM_FLOAT,
    LP_PARAM_BOOL,
    LP_PARAM_ENUM
} lua_plugin_param_type;

/* 一个 @param:<name> 声明。int/float 的范围、enum 的候选值都预先解析好；
 * 调用时把 default（或零值）按类型塞进函数第二个参数表。 */
typedef struct {
    char name[LP_PARAM_NAME_CAP];
    lua_plugin_param_type type;
    bool temporary;                      /* @param 行带 temp：临时参数，不进取设置抽屉，
                                          * 由调用方（标注会话）在当前 Lua 虚拟机首次调用时
                                          * 弹框询问，并记进该 VM（随 VM 销毁） */
    char spec[LP_PARAM_SPEC_CAP];        /* 类型冒号后的原始文本（范围/枚举） */
    char enum_values[LP_PARAM_ENUM_MAX][LP_PARAM_ENUM_CAP];
    int enum_count;
    bool has_min, has_max;
    double min_val, max_val;
    bool has_default;
    char default_str[64];                /* 规范化后的默认值文本 */
    char desc[LP_PARAM_DESC_CAP];
} lua_plugin_param;

/* 一条 @menu:<type> "路径/子菜单":"函数名" 声明。type 为空表示适用于该插件
 * 声明的全部类型（单类型插件可省略 :type）。 */
typedef struct {
    char type[LP_TYPE_CAP];
    char path[LP_MENU_PATH_CAP];
    char action[LP_MENU_ACTION_CAP];
} lua_plugin_menu;

typedef struct {
    bool valid;
    char rel_path[LP_REL_PATH_CAP];      /* 相对 plugins 根目录，'/' 分隔 */
    wchar_t full_path[LP_PATH_CAP];
    char name[LP_NAME_CAP];
    char version[LP_VERSION_CAP];
    char author[LP_AUTHOR_CAP];
    char description[LP_DESC_CAP];
    char namespace[LP_NS_CAP];
    char types[LP_TYPES_MAX][LP_TYPE_CAP];
    int type_count;
    bool type_annotate;
    lua_plugin_menu menus[LP_MENUS_MAX];
    int menu_count;
    lua_plugin_param params[LP_PARAMS_MAX];
    int param_count;
} lua_plugin;

typedef enum lua_plugin_result_kind {
    LP_RESULT_PENDING = 0,
    LP_RESULT_TEXT,        /* 返回了字符串（可能同时带 ranges） */
    LP_RESULT_NIL,         /* 返回 nil：业务侧视为失败 */
    LP_RESULT_ERROR,       /* 执行报错 / 返回值格式不合法 */
    LP_RESULT_IDLE         /* 当前没有挂起的插件任务 */
} lua_plugin_result_kind;

typedef struct lua_plugin_range {
    long long offset;      /* 相对输入字符串的字节偏移，0 基 */
    long long length;      /* 字节长度，> 0 */
} lua_plugin_range;

typedef struct lua_plugin_result {
    lua_plugin_result_kind kind;
    char *text;            /* LP_RESULT_TEXT 时有效，按 text_len 计长（可含 NUL） */
    size_t text_len;
    bool has_ranges;
    lua_plugin_range *ranges;
    size_t range_count;
    char error[256];
} lua_plugin_result;

/* ---- 注册表（后台递归扫描） ---- */
void lua_plugin_registry_start(void);
void lua_plugin_registry_shutdown(void);
/* 后台扫描完成 / HTTP 结果到达时只调 wake（任意线程可调），宿主用它敲醒帧循环。 */
void lua_plugin_registry_set_waker(void (*wake)(void *user), void *user);
bool lua_plugin_registry_scanning(void);
bool lua_plugin_registry_ready(void);
int lua_plugin_registry_count(void);
const lua_plugin *lua_plugin_registry_at(int index);
const char *lua_plugin_registry_error(void);

/* ---- 参数值工具 ---- */
/* 按参数类型与约束校验并规范化一段值文本（str 原样；enum 必须是候选值之一；
 * int/float 解析数字并检查 @param 声明的范围；bool 接受 true/false/1/0/yes/no/
 * on/off 并规范成 true/false）。成功返回 true 并把规范化文本写进 out。 */
bool lua_plugin_param_normalize(const lua_plugin_param *pr, const char *value,
                                char *out, size_t cap);
/* 参数没有任何已存值时使用的文本：@param 声明的 default，否则类型零值
 * （str 空串、int/float 0、bool false、enum 首项）。 */
void lua_plugin_param_default_text(const lua_plugin_param *pr, char *out, size_t cap);

/* ---- 临时参数（保存在 Lua 虚拟机内，随 VM 销毁） ----
 * 运行时 VM 是懒创建的；临时参数挂在 VM 的 registry 表里，因此同一进程里
 * 换一台 VM（重建/重启）就算新的"首次"，需要重新询问；VM 关闭时一起销毁。 */
bool lua_plugin_runtime_ensure(char *err, size_t errcap);
/* 只查询 VM 是否已创建（不触发创建），供标注会话判断是否需要先展示加载提示。 */
bool lua_plugin_runtime_ready(void);
bool lua_plugin_temp_get(const lua_plugin *pl, const char *name, char *out, size_t cap);
bool lua_plugin_temp_set(const lua_plugin *pl, const char *name, const char *value);
/* 清除当前 VM 里该插件全部已记录的临时参数（其它插件的不受影响）；VM 尚未创建
 * 时本来就无记录，直接返回 true。 */
bool lua_plugin_temp_reset(const lua_plugin *pl);
/* 按 params 下标填 missing[]（每个临时参数缺没缺），返回缺失个数；VM 创建
 * 失败返回 -1。missing 容量至少为 LP_PARAMS_MAX。 */
int lua_plugin_temp_missing(const lua_plugin *pl, bool *missing);

/* ---- 插件脚本模块加载（UI 线程，不启动动作任务） ---- */
/* 查询当前 VM 是否已加载过该插件脚本模块（只查缓存，不创建 VM、不读文件）。 */
bool lua_plugin_module_loaded(const lua_plugin *pl);
/* 确保 VM 存在并把插件脚本加载进缓存（执行脚本顶层代码与 require 链），不调用
 * 入口函数。已加载过直接返回 true。标注会话在 loading 框显示后分帧调用它，
 * 避免首次点菜单时在菜单点击回调里同步卡界面。 */
bool lua_plugin_module_ensure(const lua_plugin *pl, char *err, size_t errcap);

/* ---- 异步执行（UI 线程） ---- */
/* 发起调用：input 是长度计数的原始字节（不要求 NUL 结尾）。成功返回 true 后
 * 任务进入运行态，由 lua_plugin_tick() 推进。同一时刻只允许一个插件任务。
 * param_values / param_value_count 按 plugin->params 顺序给出调用参数文本；
 * 传 NULL（或某项为 NULL）表示使用 @param 声明的默认值，对话框可据此覆盖。 */
bool lua_plugin_call_async(const lua_plugin *plugin, const char *action,
                           const void *input, size_t input_len,
                           const char *const *param_values, int param_value_count,
                           char *err, size_t errcap);
/* 每帧调一次：推进 VM 协程、检查任务完成并把结果提出来（abandoned 任务直接丢弃）。 */
void lua_plugin_tick(void);
/* 取结果：PENDING 表示还没好；IDLE 表示没有任务；TEXT/NIL/ERROR 时填好 out
 * 并结束任务。调用方用 lua_plugin_result_free 释放。 */
lua_plugin_result_kind lua_plugin_call_poll(lua_plugin_result *out);
/* 调用方不再关心当前任务（取消界面/关页）：任务继续在后台跑完并自动丢弃结果。 */
void lua_plugin_call_abandon(void);
void lua_plugin_result_free(lua_plugin_result *r);
bool lua_plugin_job_running(void);

void lua_plugin_runtime_shutdown(void);

#ifdef __cplusplus
}
#endif

#endif /* CIMTOOLS_LUA_PLUGIN_H */
