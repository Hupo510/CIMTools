/* ============================================================================
 *  python_env.h —— Python 运行环境管理（DLL 选择 / 虚拟环境 / 第三方库列表）
 * ----------------------------------------------------------------------------
 *  一、目录约定
 *      脚本根目录      %LOCALAPPDATA%\CIMTools\script
 *      虚拟环境根      <脚本根目录>\.venv
 *      某版本的虚拟环境 <脚本根目录>\.venv\<版本号>      例如 .venv\3.14
 *      虚拟环境解释器  <虚拟环境>\Scripts\python.exe
 *
 *    一个 Python 版本对应一个 venv 子目录，互不污染。venv 由该版本 Python
 *    自带的 `-m venv` 创建（等同手工执行 `python -m venv .venv\3.14`），
 *    pip 由 ensurepip 自动装入虚拟环境；不联网升级、不额外安装第三方包。
 *
 *  二、线程模型
 *    venv 创建、pip 检查、`pip list` 都在后台工作线程里做（子进程方式调用
 *    对应版本的 python.exe），界面线程只通过本模块的只读快照拿状态/库列表。
 *    因此设置抽屉与终端都不会被几秒钟的建环境过程卡住。
 *
 *  三、配置
 *    选中的 DLL 路径由 appconfig（config.json）持久化；本模块只保存当前
 *    生效的选择并在变化时重新触发后台准备。选择为空表示尚未配置。
 * ==========================================================================*/
#ifndef CIMTOOLS_PYTHON_ENV_H
#define CIMTOOLS_PYTHON_ENV_H

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PY_ENV_PATH_CAP 768
#define PY_ENV_MAX_CANDIDATES 32
#define PY_ENV_PKG_MAX 512
#define PY_ENV_PKG_NAME_CAP 96
#define PY_ENV_PKG_VER_CAP 48

typedef enum py_env_state {
    PY_ENV_IDLE = 0,      /* 尚未选择 Python DLL */
    PY_ENV_WORKING,       /* 正在检查/创建虚拟环境/读取库列表 */
    PY_ENV_READY,         /* 虚拟环境就绪，库列表可用 */
    PY_ENV_ERROR          /* 环境准备失败，message 为原因 */
} py_env_state;

typedef struct py_env_candidate {
    char dll[PY_ENV_PATH_CAP];
    char version[16];            /* 3.14 / 3.8，来自 python3XX.dll */
    char label[PY_ENV_PATH_CAP + 32];
} py_env_candidate;

typedef struct py_env_pkg {
    char name[PY_ENV_PKG_NAME_CAP];
    char version[PY_ENV_PKG_VER_CAP];
} py_env_pkg;

typedef struct py_env_snapshot {
    py_env_state state;
    char message[512];           /* 进度或错误说明 */
    char dll[PY_ENV_PATH_CAP];   /* 当前目标 DLL */
    char version[16];            /* 对应 Python 版本（如 3.14） */
    char venv_dir[PY_ENV_PATH_CAP];
    char venv_python[PY_ENV_PATH_CAP];
    char base_python[PY_ENV_PATH_CAP];
    int package_count;
    unsigned revision;           /* 状态/包列表每变一次 +1，界面据此决定是否重读 */
} py_env_snapshot;

/* 后台状态变化时叫醒界面（通常传 main.c 的 app_wake），可为 NULL。 */
typedef void (*py_env_wake_fn)(void *user);
void python_env_set_waker(py_env_wake_fn fn, void *user);

/* 启动时初始化并传入已保存的 DLL 路径（空串 = 未配置）。会起后台工作线程。 */
void python_env_init(const char *selected_dll);
/* 停止工作线程并等待其退出（若正在建环境会等这一步做完）。 */
void python_env_shutdown(void);

/* 切换选中的 Python DLL（UTF-8 路径；空串 = 清除）。非空时立即排队检查/创建
 * 对应版本的虚拟环境并刷新库列表；实际创建在后台线程完成。 */
void python_env_set_dll(const char *dll);
void python_env_refresh(void);

/* 只读查询（线程安全，输出拷贝到调用方缓冲，cap 可为 0）。 */
void python_env_selected_dll(char *out, size_t cap);
void python_env_script_dir(char *out, size_t cap);
void python_env_venv_dir(char *out, size_t cap);
void python_env_venv_python(char *out, size_t cap);
bool python_env_venv_ready(void);
/* 虚拟环境的 python.exe 是否已经存在（哪怕后台还在读取库列表/刷新状态）。
 * 终端运行 Python 脚本只需要解释器存在，不必等库列表刷新完成。 */
bool python_env_venv_usable(void);

void python_env_snapshot(py_env_snapshot *out);
/* 复制当前已缓存的库列表（按名称排序）。返回实际复制条数，不超过 max。 */
int python_env_copy_packages(py_env_pkg *out, int max);

/* Python DLL 候选扫描（注册表 PEP 514 / py.exe 启动器 / 常见安装目录 / PATH）。
 * rescan 会同步扫描一次（仅设置抽屉打开或点刷新时调用），copy 读取缓存结果。 */
void python_env_rescan_candidates(void);
int python_env_copy_candidates(py_env_candidate *out, int max);

#ifdef __cplusplus
}
#endif

#endif /* CIMTOOLS_PYTHON_ENV_H */
