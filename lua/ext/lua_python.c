/* ============================================================================
 *  lua/ext/lua_python.c —— Lua ↔ Python 桥
 * ----------------------------------------------------------------------------
 *  移植自 D:\Hupo\NoteSerial\luaiup\luapython.c（动态加载 CPython 稳定 ABI，
 *  不链接 pythonXX.lib），并针对 CIMTools 的多 Lua 虚拟机 / 多线程环境做了
 *  重写与优化：
 *
 *  正确性 / 架构
 *    · 多 VM：CIMTools 同时有终端、插件、串口等多个 Lua 状态，且分属不同线程。
 *      这里不再把 `lua` 回调模块绑死在一个 lua_State 上，而是用线程局部栈记录
 *      "当前正在从哪个 Lua 状态调用 Python"。Python 里 `import lua` 后调用
 *      lua.execute/eval 会回到当前调用方，嵌套调用也能正确逐层恢复。
 *    · 线程安全：Python 解释器全局唯一，所有 Python C API 通过 GIL 保护；
 *      自带递归计数，同一线程嵌套进入不重复 Ensure/Release。
 *    · 栈保护：原实现在 Python 回调 Lua 时 `lua_settop(L, 0)` 会清掉外层
 *      Lua C 函数正在用的参数栈；这里保存/恢复栈顶，只覆盖本次调用的部分。
 *    · 错误处理：Python 异常统一抓成 "traceback 文本" 再抛回 Lua，且所有
 *      luaL_error 都在释放 GIL 之后调用，不会 longjmp 泄漏 GIL。
 *    · 环境：首次初始化时由 src/python_env.c 取得选中 DLL 与按版本建好的
 *      venv，把 venv 的 site-packages 通过 site.addsitedir 加入 sys.path（处理
 *      .pth）、设置 sys.prefix / VIRTUAL_ENV / PATH，并把脚本根目录
 *      %LOCALAPPDATA%\CIMTools\script 加入 sys.path；同时把 Python 的
 *      stdout/stderr 路由到当前 Lua 宿主的 print 通道。
 *    · 解释器生命周期：DLL 与解释器在主线程预热（lex_python_prewarm），退出时
 *      在所有 Lua 虚拟机销毁后统一 Finalize。已初始化后切换 DLL 不热切换，
 *      需重启进程（与渲染器设置同一策略），避免残留 PyObject 指向已卸载解释器。
 *
 *  性能优化
 *    · 属性名驻留缓存：重复访问 obj.write / obj.readline 等属性时不再每次调用
 *      PyObject_GetAttrString 临时创建 Unicode 对象，改用缓存 key + PyObject_GetAttr。
 *    · 模块导入结果按 VM 缓存在 Lua registry：重复 python.import("os") 直接拿
 *      同一个 userdata，并去掉原实现的 lazycmd 二次分派。
 *    · 整数转换使用 64 位 PyLong_AsLongLong / PyLong_FromLongLong（原实现用 32 位
 *      long，Windows 下超过 2^31-1 会溢出）。
 *    · 运算符（__add / __sub / ...）改为直接调用 Python operator 模块里缓存的
 *      函数对象，不再为每个操作、每个 VM 现编译 Python lambda，也没有原实现
 *      静态 op_ref 跨 Lua 状态串号的隐患。
 *    · 递归 GIL 计数避免嵌套调用反复 PyGILState_Ensure/Release。
 *    · 字符串参数直接取 PyTuple_GetItem + PyUnicode_AsUTF8AndSize，绕开
 *      PyArg_ParseTuple("s#") 在 Windows 下 int/Py_ssize_t 的格式差异。
 *    · 异常路径修正多处引用泄漏（lua 模块、traceback 分隔串、异常对象等）。
 * ==========================================================================*/
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include "lua_ext_internal.h"
#include "lua_python.h"
#include "python_env.h"

/* ============================================================================
 *  一、CPython 动态 ABI 声明（只依赖稳定 ABI 与常用导出符号）
 * ==========================================================================*/
typedef void PyTypeObject;
typedef intptr_t Py_ssize_t;
typedef struct _object {
    Py_ssize_t ob_refcnt;
    PyTypeObject *ob_type;
} PyObject;
typedef PyObject *(*PyCFunction)(PyObject *, PyObject *);
typedef struct _PyMethodDef {
    const char *ml_name;
    PyCFunction ml_meth;
    int ml_flags;
    const char *ml_doc;
} PyMethodDef;
typedef int PyGILState_STATE;
typedef struct _ts PyThreadState;

#define PyAPI_DATA(T, N) static T *N = NULL
#define PyAPI_FUNC(R, F) static R (*F)() = NULL

PyAPI_DATA(PyObject, _Py_NoneStruct);
PyAPI_DATA(PyObject, _Py_TrueStruct);
PyAPI_DATA(PyObject, _Py_FalseStruct);
PyAPI_DATA(PyTypeObject, PyFloat_Type);
PyAPI_DATA(PyObject *, PyExc_RuntimeError);

PyAPI_FUNC(PyGILState_STATE, PyGILState_Ensure);
PyAPI_FUNC(void, PyGILState_Release);
PyAPI_FUNC(void, Py_Initialize);
PyAPI_FUNC(int, Py_FinalizeEx);
PyAPI_FUNC(int, Py_IsInitialized);
PyAPI_FUNC(PyThreadState *, PyEval_SaveThread);
PyAPI_FUNC(void, PyEval_RestoreThread);
PyAPI_FUNC(const char *, Py_GetVersion);
PyAPI_FUNC(unsigned long, PyType_GetFlags);
PyAPI_FUNC(int, PyType_IsSubtype);
PyAPI_FUNC(long long, PyLong_AsLongLong);
PyAPI_FUNC(PyObject *, PyLong_FromLongLong);
PyAPI_FUNC(double, PyFloat_AsDouble);
PyAPI_FUNC(PyObject *, PyFloat_FromDouble);
PyAPI_FUNC(void, Py_IncRef);
PyAPI_FUNC(void, Py_DecRef);
PyAPI_FUNC(void, PyErr_Clear);
PyAPI_FUNC(PyObject *, PyErr_Occurred);
PyAPI_FUNC(PyObject *, PyErr_Format);
PyAPI_FUNC(PyObject *, PyDict_New);
PyAPI_FUNC(int, PyDict_SetItemString);
PyAPI_FUNC(PyObject *, PyTuple_New);
PyAPI_FUNC(PyObject *, PyTuple_GetItem);
PyAPI_FUNC(int, PyTuple_SetItem);
PyAPI_FUNC(int, PyCallable_Check);
PyAPI_FUNC(PyObject *, PyObject_Call);
PyAPI_FUNC(PyObject *, PyObject_CallMethod);
PyAPI_FUNC(PyObject *, PyObject_GetAttrString);
PyAPI_FUNC(PyObject *, PyObject_GetAttr);
PyAPI_FUNC(int, PyObject_SetAttrString);
PyAPI_FUNC(int, PyObject_SetItem);
PyAPI_FUNC(PyObject *, PyObject_GetItem);
PyAPI_FUNC(int, PyObject_DelItem);
PyAPI_FUNC(PyObject *, PyObject_Str);
PyAPI_FUNC(PyObject *, PyModule_New);
PyAPI_FUNC(PyObject *, PyModule_GetDict);
PyAPI_FUNC(int, PyModule_AddFunctions);
PyAPI_FUNC(int, PyModule_AddStringConstant);
PyAPI_FUNC(PyObject *, PyImport_AddModule);
PyAPI_FUNC(PyObject *, PyImport_ImportModule);
PyAPI_FUNC(PyObject *, PyImport_GetModuleDict);
PyAPI_FUNC(PyObject *, PySys_GetObject);
PyAPI_FUNC(int, PyList_Append);
PyAPI_FUNC(int, PyRun_SimpleString);
PyAPI_FUNC(PyObject *, PyRun_String);
PyAPI_FUNC(PyObject *, PyUnicode_Join);
PyAPI_FUNC(PyObject *, PyUnicode_FromStringAndSize);
PyAPI_FUNC(const char *, PyUnicode_AsUTF8);
PyAPI_FUNC(const char *, PyUnicode_AsUTF8AndSize);
PyAPI_FUNC(int, PyBytes_AsStringAndSize);
PyAPI_FUNC(PyObject *, PyBytes_FromStringAndSize);
PyAPI_FUNC(Py_ssize_t, PyBytes_Size);
PyAPI_FUNC(char *, PyBytes_AsString);

/* 较新/较旧版本可能缺失的 API：能解析到就用，解析不到走兼容回退。 */
PyAPI_FUNC(PyObject *, PyEval_GetBuiltins);
PyAPI_FUNC(PyObject *, PyEval_GetGlobals);
PyAPI_FUNC(PyObject *, PyEval_GetLocals);
PyAPI_FUNC(void, PyErr_Fetch);
PyAPI_FUNC(void, PyErr_NormalizeException);
PyAPI_FUNC(PyObject *, PyErr_GetRaisedException);

#define Py_None (_Py_NoneStruct)
#define Py_True (_Py_TrueStruct)
#define Py_False (_Py_FalseStruct)
#define Py_RuntimeError (*PyExc_RuntimeError)
#define Py_TYPE(ob) ((PyObject *)(ob)->ob_type)

#define Py_TPFLAGS_LONG_SUBCLASS (1UL << 24)
#define Py_TPFLAGS_LIST_SUBCLASS (1UL << 25)
#define Py_TPFLAGS_TUPLE_SUBCLASS (1UL << 26)
#define Py_TPFLAGS_BYTES_SUBCLASS (1UL << 27)
#define Py_TPFLAGS_UNICODE_SUBCLASS (1UL << 28)
#define Py_TPFLAGS_DICT_SUBCLASS (1UL << 29)
#define PyType_FastSubclass(T, F) ((PyType_GetFlags(T) & (F)) != 0)
#define PyObject_TypeCheck(ob, tp) (Py_TYPE(ob) == (tp) || PyType_IsSubtype(Py_TYPE(ob), (tp)))
#define PyFloat_Check(op) PyObject_TypeCheck(op, PyFloat_Type)
#define PyLong_Check(op) PyType_FastSubclass(Py_TYPE(op), Py_TPFLAGS_LONG_SUBCLASS)
#define PyBytes_Check(op) PyType_FastSubclass(Py_TYPE(op), Py_TPFLAGS_BYTES_SUBCLASS)
#define PyUnicode_Check(op) PyType_FastSubclass(Py_TYPE(op), Py_TPFLAGS_UNICODE_SUBCLASS)
#define PyDict_Check(op) PyType_FastSubclass(Py_TYPE(op), Py_TPFLAGS_DICT_SUBCLASS)
#define PyList_Check(op) PyType_FastSubclass(Py_TYPE(op), Py_TPFLAGS_LIST_SUBCLASS)
#define PyTuple_Check(op) PyType_FastSubclass(Py_TYPE(op), Py_TPFLAGS_TUPLE_SUBCLASS)

#define Py_single_input 256
#define Py_file_input 257
#define Py_eval_input 258

#define METH_VARARGS 0x0001

typedef struct {
    const char *Func;
    FARPROC *FuncPtr;
} PyAPI_t;

#define PyAPI_PROC(F) {#F, (FARPROC *)&F}
#define PySAPI_PROC(F, P) {#F, (FARPROC *)&P}

/* 必备符号：缺一个就认为这个 DLL 不能用于本桥。 */
static PyAPI_t PyAPI[] = {
    PyAPI_PROC(_Py_NoneStruct),
    PyAPI_PROC(_Py_TrueStruct),
    PyAPI_PROC(_Py_FalseStruct),
    PyAPI_PROC(PyFloat_Type),
    PyAPI_PROC(PyExc_RuntimeError),
    PyAPI_PROC(PyGILState_Ensure),
    PyAPI_PROC(PyGILState_Release),
    PyAPI_PROC(Py_Initialize),
    PyAPI_PROC(Py_FinalizeEx),
    PyAPI_PROC(Py_IsInitialized),
    PyAPI_PROC(PyEval_SaveThread),
    PyAPI_PROC(PyEval_RestoreThread),
    PyAPI_PROC(Py_GetVersion),
    PyAPI_PROC(PyType_GetFlags),
    PyAPI_PROC(PyType_IsSubtype),
    PyAPI_PROC(PyLong_AsLongLong),
    PyAPI_PROC(PyLong_FromLongLong),
    PyAPI_PROC(PyFloat_AsDouble),
    PyAPI_PROC(PyFloat_FromDouble),
    PyAPI_PROC(Py_IncRef),
    PyAPI_PROC(Py_DecRef),
    PyAPI_PROC(PyErr_Clear),
    PyAPI_PROC(PyErr_Occurred),
    PyAPI_PROC(PyErr_Format),
    PyAPI_PROC(PyDict_New),
    PyAPI_PROC(PyDict_SetItemString),
    PyAPI_PROC(PyTuple_New),
    PyAPI_PROC(PyTuple_GetItem),
    PyAPI_PROC(PyTuple_SetItem),
    PyAPI_PROC(PyCallable_Check),
    PyAPI_PROC(PyObject_Call),
    PyAPI_PROC(PyObject_CallMethod),
    PyAPI_PROC(PyObject_GetAttrString),
    PyAPI_PROC(PyObject_GetAttr),
    PyAPI_PROC(PyObject_SetAttrString),
    PyAPI_PROC(PyObject_SetItem),
    PyAPI_PROC(PyObject_GetItem),
    PyAPI_PROC(PyObject_DelItem),
    PyAPI_PROC(PyObject_Str),
    PyAPI_PROC(PyModule_New),
    PyAPI_PROC(PyModule_GetDict),
    PyAPI_PROC(PyModule_AddFunctions),
    PyAPI_PROC(PyModule_AddStringConstant),
    PyAPI_PROC(PyImport_AddModule),
    PyAPI_PROC(PyImport_ImportModule),
    PyAPI_PROC(PyImport_GetModuleDict),
    PyAPI_PROC(PySys_GetObject),
    PyAPI_PROC(PyList_Append),
    PyAPI_PROC(PyRun_SimpleString),
    PyAPI_PROC(PyRun_String),
    PyAPI_PROC(PyUnicode_Join),
    PyAPI_PROC(PyUnicode_FromStringAndSize),
    PyAPI_PROC(PyUnicode_AsUTF8),
    PyAPI_PROC(PyUnicode_AsUTF8AndSize),
    PyAPI_PROC(PyBytes_AsStringAndSize),
    PyAPI_PROC(PyBytes_FromStringAndSize),
    PyAPI_PROC(PyBytes_Size),
    PyAPI_PROC(PyBytes_AsString),
};

/* 可选符号。PyEval_GetFrame* 是 3.13+ 的名字，映射到原来的变量上：
 * 先清空，再按顺序解析；旧名字存在就先用，旧名字没了则用新名字兜底。 */
static PyAPI_t PySAPI[] = {
    PyAPI_PROC(PyEval_GetBuiltins),
    PySAPI_PROC(PyEval_GetFrameBuiltins, PyEval_GetBuiltins),
    PyAPI_PROC(PyEval_GetGlobals),
    PySAPI_PROC(PyEval_GetFrameGlobals, PyEval_GetGlobals),
    PyAPI_PROC(PyEval_GetLocals),
    PySAPI_PROC(PyEval_GetFrameLocals, PyEval_GetLocals),
    PyAPI_PROC(PyErr_Fetch),
    PyAPI_PROC(PyErr_NormalizeException),
    PyAPI_PROC(PyErr_GetRaisedException),
};

/* ============================================================================
 *  二、全局运行时状态
 * ==========================================================================*/
static CRITICAL_SECTION g_init_lock;
static bool g_lock_ok = false;
static INIT_ONCE g_init_once = INIT_ONCE_STATIC_INIT;
static HMODULE g_dll = NULL;
static char g_loaded_dll[PY_ENV_PATH_CAP];
static volatile LONG g_ready = 0;
static PyThreadState *g_main_tstate = NULL;
static char g_init_err[1024];
static char g_tried_dll[PY_ENV_PATH_CAP];
static bool g_tried = false;

/* 线程局部：当前 Lua 状态与 GIL 递归深度。 */
static __declspec(thread) lua_State *t_active_L = NULL;
static __declspec(thread) int t_gil_depth = 0;
static __declspec(thread) int t_gil_state = 0;

static lua_State *py_ctx_push(lua_State *L) {
    lua_State *prev = t_active_L;
    t_active_L = L;
    return prev;
}
static void py_ctx_pop(lua_State *prev) { t_active_L = prev; }

static void py_gil_enter(void) {
    if (t_gil_depth++ == 0 && g_ready) t_gil_state = PyGILState_Ensure();
}
static void py_gil_leave(void) {
    if (--t_gil_depth == 0 && g_ready) PyGILState_Release(t_gil_state);
}

static BOOL CALLBACK py_lock_once_cb(PINIT_ONCE once, PVOID param, PVOID *ctx) {
    (void)once; (void)param; (void)ctx;
    InitializeCriticalSection(&g_init_lock);
    g_lock_ok = true;
    return TRUE;
}
static void py_ensure_lock(void) {
    InitOnceExecuteOnce(&g_init_once, py_lock_once_cb, NULL, NULL);
}

/* Python 运算符函数缓存（初始化时从 operator 模块取一次）。 */
static PyObject *g_op_add = NULL, *g_op_sub = NULL, *g_op_mul = NULL;
static PyObject *g_op_div = NULL, *g_op_pow = NULL;

/* 属性名驻留缓存：按 C 字符串缓存 PyUnicode key，避免每次 GetAttrString 分配。 */
#define PYC_KEY_MAX 128
typedef struct pyc_key {
    char *name;
    PyObject *key;
} pyc_key;
static pyc_key g_keys[PYC_KEY_MAX];
static int g_key_count = 0;

/* 释放属性名缓存：dec_refs 为真时连同 PyUnicode key 的引用一起放（必须在解释器
 * 还活着且持有 GIL 时调用，即 Py_FinalizeEx 之前）。 */
static void py_keys_clear(bool dec_refs) {
    for (int i = 0; i < g_key_count; i++) {
        if (dec_refs && g_keys[i].key) Py_DecRef(g_keys[i].key);
        free(g_keys[i].name);
        g_keys[i].name = NULL;
        g_keys[i].key = NULL;
    }
    g_key_count = 0;
}

static PyObject *py_key_for(const char *name) {
    if (!name) return NULL;
    for (int i = 0; i < g_key_count; i++)
        if (strcmp(g_keys[i].name, name) == 0) return g_keys[i].key;
    if (g_key_count >= PYC_KEY_MAX) return NULL;
    PyObject *k = PyUnicode_FromStringAndSize(name, (Py_ssize_t)strlen(name));
    if (!k) {
        PyErr_Clear();
        return NULL;
    }
    char *copy = _strdup(name);
    if (!copy) {
        Py_DecRef(k);
        return NULL;
    }
    g_keys[g_key_count].name = copy;
    g_keys[g_key_count].key = k;
    g_key_count++;
    return k;
}

static PyObject *py_getattr_cached(PyObject *o, const char *name) {
    if (!o || !name) return NULL;
    PyObject *k = py_key_for(name);
    if (k) return PyObject_GetAttr(o, k);
    return PyObject_GetAttrString(o, name);
}

/* ============================================================================
 *  三、异常抓取 / 初始化辅助
 * ==========================================================================*/
/* 调用时须持有 GIL 且有 Python 异常挂起（或没有）。结果写入 out，随后清掉异常。
 * 输出形如 "<what>: <traceback/消息>"。 */
static void py_capture_exc(char *out, size_t cap, const char *what) {
    if (!out || !cap) return;
    out[0] = 0;
    char detail[2600];
    detail[0] = 0;

    PyObject *etype = NULL, *eval = NULL, *etb = NULL;
    if (PyErr_GetRaisedException) {
        eval = PyErr_GetRaisedException();
        if (eval) {
            etype = Py_TYPE(eval);
            Py_IncRef(etype);
            etb = PyObject_GetAttrString(eval, "__traceback__");
        }
    } else if (PyErr_Fetch && PyErr_NormalizeException) {
        PyErr_Fetch(&etype, &eval, &etb);
        if (eval) PyErr_NormalizeException(&etype, &eval, &etb);
    }

    if (eval && etb && etb != Py_None) {
        PyObject *tbmod = PyImport_ImportModule("traceback");
        if (tbmod) {
            PyObject *lst = PyObject_CallMethod(tbmod, "format_exception", "OOO", etype, eval, etb);
            if (lst) {
                PyObject *sep = PyUnicode_FromStringAndSize("", 0);
                if (sep) {
                    PyObject *joined = PyUnicode_Join(sep, lst);
                    Py_DecRef(sep);
                    if (joined) {
                        const char *s = PyUnicode_AsUTF8(joined);
                        if (s) snprintf(detail, sizeof detail, "%s", s);
                        Py_DecRef(joined);
                    }
                }
                Py_DecRef(lst);
            }
            Py_DecRef(tbmod);
        }
    }
    if (!detail[0] && eval) {
        PyObject *s = PyObject_Str(eval);
        if (s) {
            const char *cs = PyUnicode_AsUTF8(s);
            if (cs) snprintf(detail, sizeof detail, "%s", cs);
            Py_DecRef(s);
        }
    }
    if (etype) Py_DecRef(etype);
    if (eval) Py_DecRef(eval);
    if (etb) Py_DecRef(etb);
    PyErr_Clear();

    /* 去掉 traceback 末尾多余的换行，拼成一行前缀给 Lua 错误用。 */
    size_t n = strlen(detail);
    while (n > 0 && (detail[n - 1] == '\n' || detail[n - 1] == '\r')) detail[--n] = 0;
    if (what && what[0] && detail[0])
        snprintf(out, cap, "%s: %s", what, detail);
    else if (what && what[0])
        snprintf(out, cap, "%s", what);
    else
        snprintf(out, cap, "%s", detail);
}

/* 把任意路径安全地转成 Python 单引号字符串字面量的内容（转义反斜杠与单引号）。 */
static void py_escape_sq(const char *src, char *dst, size_t cap) {
    if (!dst || !cap) return;
    size_t o = 0;
    if (dst) dst[0] = 0;
    for (const unsigned char *p = (const unsigned char *)(src ? src : ""); *p && o + 3 < cap; p++) {
        if (*p == '\\' || *p == '\'') {
            dst[o++] = '\\';
            dst[o++] = (char)*p;
        } else if (*p == '\n') {
            dst[o++] = '\\'; dst[o++] = 'n';
        } else if (*p == '\r') {
            dst[o++] = '\\'; dst[o++] = 'r';
        } else if (*p >= 0x20 || *p >= 0x80) {
            dst[o++] = (char)*p;
        }
    }
    if (cap) dst[o] = 0;
}

/* 引导脚本：把 venv 与脚本目录接入 sys.path，并重定向 stdout/stderr。
 * 路径直接以 Python 字符串字面量拼进源码，不依赖进程环境变量（Windows 下
 * SetEnvironmentVariable 不一定会同步到 CPython 已缓存的 os.environ）。 */
static bool py_run_boot_script(const char *script_u8, const char *venv_u8) {
    char esc_s[PY_ENV_PATH_CAP * 2], esc_v[PY_ENV_PATH_CAP * 2];
    py_escape_sq(script_u8, esc_s, sizeof esc_s);
    py_escape_sq(venv_u8, esc_v, sizeof esc_v);
    char *code = (char *)malloc(8192);
    if (!code) return false;
    snprintf(code, 8192,
        "import sys, os, site, lua as _cim_lua\n"
        "_sd = '%s'\n"
        "_vd = '%s'\n"
        "if _vd:\n"
        "    _sp = os.path.join(_vd, 'Lib', 'site-packages')\n"
        "    if os.path.isdir(_sp):\n"
        "        site.addsitedir(_sp)\n"
        "    sys.prefix = _vd\n"
        "    sys.exec_prefix = _vd\n"
        "    os.environ['VIRTUAL_ENV'] = _vd\n"
        "    _sb = os.path.join(_vd, 'Scripts')\n"
        "    os.environ['PATH'] = _sb + os.pathsep + os.environ.get('PATH', '')\n"
        "    _py = os.path.join(_sb, 'python.exe')\n"
        "    if os.path.exists(_py):\n"
        "        sys.executable = _py\n"
        "if _sd and _sd not in sys.path:\n"
        "    sys.path.append(_sd)\n"
        "class _CimPyWriter:\n"
        "    __slots__ = ()\n"
        "    encoding = 'utf-8'\n"
        "    errors = 'replace'\n"
        "    def write(self, s):\n"
        "        if s:\n"
        "            _cim_lua._write(s)\n"
        "        return len(s)\n"
        "    def writelines(self, lines):\n"
        "        for s in lines:\n"
        "            self.write(s)\n"
        "    def flush(self):\n"
        "        pass\n"
        "    def isatty(self):\n"
        "        return False\n"
        "    def fileno(self):\n"
        "        raise OSError('not a file')\n"
        "sys.stdout = _CimPyWriter()\n"
        "sys.stderr = _CimPyWriter()\n",
        esc_s, esc_v);
    int rc = PyRun_SimpleString(code);
    free(code);
    return rc == 0;
}

/* 虚拟环境创建完成 / 变更后刷新路径与 sys.prefix 等（处理 .pth 与后期 pip 安装）。 */
static bool py_run_refresh_script(const char *venv_u8) {
    char esc_v[PY_ENV_PATH_CAP * 2];
    py_escape_sq(venv_u8, esc_v, sizeof esc_v);
    char *code = (char *)malloc(4096);
    if (!code) return false;
    snprintf(code, 4096,
        "import sys, os, site\n"
        "_vd = '%s'\n"
        "if _vd:\n"
        "    _sp = os.path.join(_vd, 'Lib', 'site-packages')\n"
        "    if os.path.isdir(_sp):\n"
        "        site.addsitedir(_sp)\n"
        "    elif _sp not in sys.path:\n"
        "        sys.path.append(_sp)\n"
        "    sys.prefix = _vd\n"
        "    sys.exec_prefix = _vd\n"
        "    os.environ['VIRTUAL_ENV'] = _vd\n"
        "    _sb = os.path.join(_vd, 'Scripts')\n"
        "    os.environ['PATH'] = _sb + os.pathsep + os.environ.get('PATH', '')\n"
        "    _py = os.path.join(_sb, 'python.exe')\n"
        "    if os.path.exists(_py):\n"
        "        sys.executable = _py\n",
        esc_v);
    int rc = PyRun_SimpleString(code);
    free(code);
    return rc == 0;
}

/* Python 侧 `lua` 模块的 C 函数（模块全局唯一，按线程局部当前 Lua 状态工作）。 */
static PyObject *py_lua_execute(PyObject *self, PyObject *args);
static PyObject *py_lua_eval(PyObject *self, PyObject *args);
static PyObject *py_lua_write(PyObject *self, PyObject *args);

static PyMethodDef py_lua_methods[] = {
    {"execute", py_lua_execute, METH_VARARGS, NULL},
    {"eval", py_lua_eval, METH_VARARGS, NULL},
    {"_write", py_lua_write, METH_VARARGS, NULL},
    {NULL, NULL, 0, NULL},
};

static bool py_register_lua_module(char *err, size_t errcap) {
    PyObject *module = PyModule_New("lua");
    if (!module) {
        py_capture_exc(err, errcap, "创建 Python lua 模块失败");
        return false;
    }
    bool ok = true;
    if (PyModule_AddFunctions(module, py_lua_methods) < 0) {
        py_capture_exc(err, errcap, "注册 Python lua 模块函数失败");
        ok = false;
    }
    if (ok) {
        PyObject *sysmod = PyImport_GetModuleDict();
        if (!sysmod || PyDict_SetItemString(sysmod, "lua", module) != 0) {
            py_capture_exc(err, errcap, "写入 sys.modules['lua'] 失败");
            ok = false;
        }
    }
    Py_DecRef(module);
    return ok;
}

static void py_try_init_ops(void) {
    PyObject *op = PyImport_ImportModule("operator");
    if (!op) {
        PyErr_Clear();
        return;
    }
    g_op_add = PyObject_GetAttrString(op, "add");
    g_op_sub = PyObject_GetAttrString(op, "sub");
    g_op_mul = PyObject_GetAttrString(op, "mul");
    g_op_div = PyObject_GetAttrString(op, "truediv");
    g_op_pow = PyObject_GetAttrString(op, "pow");
    if (!g_op_add || !g_op_sub || !g_op_mul || !g_op_div || !g_op_pow) {
        PyErr_Clear();
        if (g_op_add) { Py_DecRef(g_op_add); g_op_add = NULL; }
        if (g_op_sub) { Py_DecRef(g_op_sub); g_op_sub = NULL; }
        if (g_op_mul) { Py_DecRef(g_op_mul); g_op_mul = NULL; }
        if (g_op_div) { Py_DecRef(g_op_div); g_op_div = NULL; }
        if (g_op_pow) { Py_DecRef(g_op_pow); g_op_pow = NULL; }
    }
    Py_DecRef(op);
}

/* 加载 DLL + 初始化解释器。调用方已持有 g_init_lock 且 g_ready==0。 */
static bool py_init_once(char *err, size_t errcap) {
    char selected[PY_ENV_PATH_CAP];
    python_env_selected_dll(selected, sizeof selected);
    if (!selected[0]) {
        snprintf(err, errcap, "未选择 Python DLL（设置 → Python 运行环境…）");
        return false;
    }
    if (g_tried && strcmp(g_tried_dll, selected) == 0 && g_init_err[0]) {
        snprintf(err, errcap, "%s", g_init_err);
        return false;
    }
    g_tried = true;
    snprintf(g_tried_dll, sizeof g_tried_dll, "%s", selected);

    wchar_t dll_w[PY_ENV_PATH_CAP];
    if (!MultiByteToWideChar(CP_UTF8, 0, selected, -1, dll_w, PY_ENV_PATH_CAP) || !dll_w[0]) {
        snprintf(g_init_err, sizeof g_init_err, "Python DLL 路径无效：%s", selected);
        snprintf(err, errcap, "%s", g_init_err);
        return false;
    }
    HMODULE mod = LoadLibraryExW(dll_w, NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!mod) {
        snprintf(g_init_err, sizeof g_init_err, "加载 Python DLL 失败（错误 %lu）：%s",
                 GetLastError(), selected);
        snprintf(err, errcap, "%s", g_init_err);
        return false;
    }
    for (size_t i = 0; i < sizeof PyAPI / sizeof PyAPI[0]; i++) {
        *PyAPI[i].FuncPtr = GetProcAddress(mod, PyAPI[i].Func);
        if (!*PyAPI[i].FuncPtr) {
            snprintf(g_init_err, sizeof g_init_err, "Python DLL 缺少接口：%s", PyAPI[i].Func);
            snprintf(err, errcap, "%s", g_init_err);
            FreeLibrary(mod);
            return false;
        }
    }
    for (size_t i = 0; i < sizeof PySAPI / sizeof PySAPI[0]; i++) *PySAPI[i].FuncPtr = NULL;
    for (size_t i = 0; i < sizeof PySAPI / sizeof PySAPI[0]; i++) {
        if (*PySAPI[i].FuncPtr != NULL) continue;
        *PySAPI[i].FuncPtr = GetProcAddress(mod, PySAPI[i].Func);
    }

    bool initialized_here = false;
    bool ok = true;
    if (!Py_IsInitialized()) {
        Py_Initialize();
        initialized_here = true;
    }
    if (!Py_IsInitialized()) {
        snprintf(g_init_err, sizeof g_init_err, "Python 解释器初始化失败");
        snprintf(err, errcap, "%s", g_init_err);
        FreeLibrary(mod);
        return false;
    }

    /* 注册 Python 侧 lua 模块，必须在引导脚本之前（引导脚本会 import lua）。 */
    if (ok && !py_register_lua_module(err, errcap)) {
        snprintf(g_init_err, sizeof g_init_err, "%s", err);
        ok = false;
    }
    if (ok) {
        py_try_init_ops();
        char script_u8[PY_ENV_PATH_CAP], venv_u8[PY_ENV_PATH_CAP];
        python_env_script_dir(script_u8, sizeof script_u8);
        python_env_venv_dir(venv_u8, sizeof venv_u8);
        if (!py_run_boot_script(script_u8, venv_u8)) {
            if (PyErr_Occurred()) py_capture_exc(g_init_err, sizeof g_init_err, "初始化 Python 环境失败");
            else snprintf(g_init_err, sizeof g_init_err, "初始化 Python 环境失败");
            snprintf(err, errcap, "%s", g_init_err);
            ok = false;
        }
    }
    if (!ok) {
        if (initialized_here) {
            PyErr_Clear();
            Py_FinalizeEx();
        }
        FreeLibrary(mod);
        return false;
    }

    g_dll = mod;
    snprintf(g_loaded_dll, sizeof g_loaded_dll, "%s", selected);
    g_init_err[0] = 0;
    g_main_tstate = PyEval_SaveThread();   /* 释放 GIL，后续调用走 PyGILState_Ensure */
    InterlockedExchange(&g_ready, 1);
    return true;
}

static bool py_ensure_ready(char *err, size_t errcap) {
    if (InterlockedCompareExchange(&g_ready, 0, 0) != 0) return true;
    py_ensure_lock();
    EnterCriticalSection(&g_init_lock);
    bool ok;
    if (InterlockedCompareExchange(&g_ready, 0, 0) != 0) {
        ok = true;
    } else {
        ok = py_init_once(err, errcap);
    }
    LeaveCriticalSection(&g_init_lock);
    return ok;
}

bool lex_python_prewarm(char *err, size_t errcap) {
    if (err && errcap) err[0] = 0;
    return py_ensure_ready(err, errcap);
}

bool lex_python_initialized(void) {
    return InterlockedCompareExchange(&g_ready, 0, 0) != 0;
}

const char *lex_python_runtime_version(void) {
    if (!lex_python_initialized() || !Py_GetVersion) return "";
    const char *v = Py_GetVersion();
    return v ? v : "";
}

const char *lex_python_runtime_dll(void) {
    return lex_python_initialized() ? g_loaded_dll : "";
}

void lex_python_refresh_paths(void) {
    if (!lex_python_initialized()) return;
    char u8[PY_ENV_PATH_CAP];
    python_env_venv_dir(u8, sizeof u8);
    if (!u8[0]) return;
    py_gil_enter();
    if (!py_run_refresh_script(u8)) PyErr_Clear();
    py_gil_leave();
}

void lex_python_shutdown(void) {
    py_ensure_lock();
    EnterCriticalSection(&g_init_lock);
    if (g_dll) {
        if (InterlockedCompareExchange(&g_ready, 0, 0) != 0 && g_main_tstate) {
            PyEval_RestoreThread(g_main_tstate);
            g_main_tstate = NULL;
            py_keys_clear(true);
            PyErr_Clear();
            Py_FinalizeEx();
        } else if (g_main_tstate) {
            PyEval_RestoreThread(g_main_tstate);
            g_main_tstate = NULL;
        }
        FreeLibrary(g_dll);
        g_dll = NULL;
    }
    InterlockedExchange(&g_ready, 0);
    g_loaded_dll[0] = 0;
    g_op_add = g_op_sub = g_op_mul = g_op_div = g_op_pow = NULL;
    py_keys_clear(false);
    g_tried = false;
    g_tried_dll[0] = 0;
    g_init_err[0] = 0;
    LeaveCriticalSection(&g_init_lock);
}

/* ============================================================================
 *  四、对象转换
 * ==========================================================================*/
#define POBJECT "cim.python.object"

typedef struct py_object {
    PyObject *o;
    bool isindx;
} py_object;

static int luaPy_topobj(lua_State *L, PyObject *o, bool isindx) {
    py_object *obj = (py_object *)lua_newuserdata(L, sizeof(py_object));
    if (!obj) return luaL_error(L, "failed to allocate userdata object");
    Py_IncRef(o);
    obj->o = o;
    obj->isindx = isindx;
    luaL_getmetatable(L, POBJECT);
    lua_setmetatable(L, -2);
    return 1;
}

/* 调用时须持有 GIL。把 Python 值转换成 Lua 值压栈。 */
static int luaPy_convert(lua_State *L, PyObject *o) {
    if (!o || o == Py_None) {
        lua_pushnil(L);
        return 1;
    }
    if (o == Py_True) { lua_pushboolean(L, 1); return 1; }
    if (o == Py_False) { lua_pushboolean(L, 0); return 1; }
    if (PyLong_Check(o)) {
        long long v = PyLong_AsLongLong(o);
        if (v == -1 && PyErr_Occurred()) {
            PyErr_Clear();
            lua_pushnil(L);
            return 1;
        }
        lua_pushinteger(L, (lua_Integer)v);
        return 1;
    }
    if (PyFloat_Check(o)) {
        lua_pushnumber(L, (lua_Number)PyFloat_AsDouble(o));
        return 1;
    }
    if (PyBytes_Check(o)) {
        char *s = PyBytes_AsString(o);
        Py_ssize_t len = PyBytes_Size(o);
        if (s) lua_pushlstring(L, s, (size_t)len);
        else lua_pushliteral(L, "");
        return 1;
    }
    if (PyUnicode_Check(o)) {
        Py_ssize_t len = 0;
        const char *s = PyUnicode_AsUTF8AndSize(o, &len);
        if (!s) {
            PyErr_Clear();
            lua_pushnil(L);
            return 1;
        }
        lua_pushlstring(L, s, (size_t)len);
        return 1;
    }
    bool isindx = PyDict_Check(o) || PyList_Check(o) || PyTuple_Check(o);
    return luaPy_topobj(L, o, isindx);
}

/* 调用时须持有 GIL。Lua 值 → 新引用 PyObject（失败返回 NULL，不抛 Lua 错误）。 */
static PyObject *luaL_convert(lua_State *L, int n) {
    switch (lua_type(L, n)) {
    case LUA_TNIL:
        Py_IncRef(Py_None);
        return Py_None;
    case LUA_TBOOLEAN:
        if (lua_toboolean(L, n)) { Py_IncRef(Py_True); return Py_True; }
        Py_IncRef(Py_False);
        return Py_False;
    case LUA_TNUMBER:
        if (lua_isinteger(L, n))
            return PyLong_FromLongLong((long long)lua_tointeger(L, n));
        return PyFloat_FromDouble((double)lua_tonumber(L, n));
    case LUA_TSTRING: {
        size_t len = 0;
        const char *s = lua_tolstring(L, n, &len);
        PyObject *u = PyUnicode_FromStringAndSize(s, (Py_ssize_t)len);
        if (!u) {
            PyErr_Clear();
            u = PyBytes_FromStringAndSize(s, (Py_ssize_t)len);
        }
        return u;
    }
    case LUA_TUSERDATA: {
        if (lua_getmetatable(L, n)) {
            luaL_getmetatable(L, POBJECT);
            bool equal = lua_rawequal(L, -1, -2) != 0;
            lua_pop(L, 2);
            if (equal) {
                py_object *obj = (py_object *)lua_touserdata(L, n);
                if (obj && obj->o) {
                    Py_IncRef(obj->o);
                    return obj->o;
                }
            }
        }
        return NULL;
    }
    default:
        return NULL;
    }
}

static bool lua_obj_array(lua_State *L, int idx, py_object **out) {
    py_object *obj = (py_object *)luaL_checkudata(L, idx, POBJECT);
    if (!obj || !obj->o) {
        luaL_error(L, "invalid python object");
        return false;
    }
    *out = obj;
    return true;
}

/* ============================================================================
 *  五、Python 侧回调 Lua（import lua; lua.execute / lua.eval / _write）
 * ==========================================================================*/
static PyObject *pyLua_run(PyObject *self, PyObject *args, bool eval) {
    (void)self;
    lua_State *L = t_active_L;
    if (!L) {
        PyErr_Format(Py_RuntimeError, "没有活动的 Lua 虚拟机上下文（只能从 Lua 调用的 Python 代码里回调）");
        return NULL;
    }
    PyObject *arg = PyTuple_GetItem(args, 0);
    if (!arg) return NULL;
    Py_ssize_t len = 0;
    const char *src = PyUnicode_AsUTF8AndSize(arg, &len);
    if (!src) return NULL;

    char *buf = NULL;
    if (eval) {
        size_t n = (size_t)len;
        buf = (char *)malloc(n + 8);
        if (!buf) return PyErr_Format(Py_RuntimeError, "out of memory");
        memcpy(buf, "return ", 7);
        memcpy(buf + 7, src, n);
        src = buf;
        len = (Py_ssize_t)(n + 7);
    }

    int base = lua_gettop(L);
    int st = luaL_loadbufferx(L, src, (size_t)len, "<python>", "t");
    free(buf);
    if (st != LUA_OK) {
        const char *msg = lua_tostring(L, -1);
        PyErr_Format(Py_RuntimeError, "error loading Lua code: %s", msg ? msg : "?");
        lua_settop(L, base);
        return NULL;
    }
    st = lua_pcall(L, 0, 1, 0);
    if (st != LUA_OK) {
        const char *msg = lua_tostring(L, -1);
        PyErr_Format(Py_RuntimeError, "error executing Lua code: %s", msg ? msg : "?");
        lua_settop(L, base);
        return NULL;
    }
    PyObject *ret = luaL_convert(L, -1);
    if (!ret && !PyErr_Occurred())
        PyErr_Format(Py_RuntimeError, "Lua 返回值类型无法转换为 Python 对象：%s",
                     lua_typename(L, lua_type(L, -1)));
    lua_settop(L, base);
    return ret;
}

static PyObject *py_lua_execute(PyObject *self, PyObject *args) {
    return pyLua_run(self, args, false);
}
static PyObject *py_lua_eval(PyObject *self, PyObject *args) {
    return pyLua_run(self, args, true);
}

static PyObject *py_lua_write(PyObject *self, PyObject *args) {
    (void)self;
    PyObject *arg = PyTuple_GetItem(args, 0);
    if (!arg) return NULL;
    Py_ssize_t len = 0;
    const char *s = PyUnicode_AsUTF8AndSize(arg, &len);
    if (!s) return NULL;
    lua_State *L = t_active_L;
    if (L && len > 0) {
        lua_ext_vm *vm = *(lua_ext_vm **)lua_getextraspace(L);
        if (vm && vm->host.print) vm->host.print(vm->host.user, s, (size_t)len);
    }
    Py_IncRef(Py_None);
    return Py_None;
}

/* ============================================================================
 *  六、Lua 侧 `python` 模块
 * ==========================================================================*/
static int luaC_execute(lua_State *L) {
    const char *cmd = luaL_checkstring(L, 1);
    char err[3072];
    if (!py_ensure_ready(err, sizeof err)) return luaL_error(L, "%s", err);
    size_t n = strlen(cmd);
    bool need_nl = n == 0 || cmd[n - 1] != '\n';
    char *code = NULL;
    if (need_nl) {
        code = (char *)malloc(n + 2);
        if (!code) return luaL_error(L, "out of memory");
        memcpy(code, cmd, n);
        code[n] = '\n';
        code[n + 1] = 0;
        cmd = code;
    }
    err[0] = 0;
    lua_State *prev = py_ctx_push(L);
    py_gil_enter();
    PyObject *mainmod = PyImport_AddModule("__main__");
    PyObject *globals = mainmod ? PyModule_GetDict(mainmod) : NULL;
    bool ok = false;
    if (!globals) {
        py_capture_exc(err, sizeof err, "无法取得 __main__ 模块");
    } else {
        PyObject *res = PyRun_String(cmd, Py_file_input, globals, globals);
        if (res) {
            Py_DecRef(res);
            ok = true;
        } else {
            py_capture_exc(err, sizeof err, "Python 执行失败");
        }
    }
    py_gil_leave();
    py_ctx_pop(prev);
    free(code);
    if (!ok) return luaL_error(L, "%s", err);
    return 0;
}

static int luaC_eval(lua_State *L) {
    const char *expr = luaL_checkstring(L, 1);
    char err[3072];
    if (!py_ensure_ready(err, sizeof err)) return luaL_error(L, "%s", err);
    err[0] = 0;
    int nret = 0;
    lua_State *prev = py_ctx_push(L);
    py_gil_enter();
    PyObject *mainmod = PyImport_AddModule("__main__");
    PyObject *globals = mainmod ? PyModule_GetDict(mainmod) : NULL;
    if (!globals) {
        py_capture_exc(err, sizeof err, "无法取得 __main__ 模块");
    } else {
        PyObject *res = PyRun_String(expr, Py_eval_input, globals, globals);
        if (res) {
            nret = luaPy_convert(L, res);
            Py_DecRef(res);
        } else {
            py_capture_exc(err, sizeof err, "Python 求值失败");
        }
    }
    py_gil_leave();
    py_ctx_pop(prev);
    if (err[0]) return luaL_error(L, "%s", err);
    return nret;
}

/* 模块导入：结果按 Lua VM 缓存在 registry；重复 import 直接命中 userdata。 */
static int luaC_import(lua_State *L) {
    const char *name = luaL_checkstring(L, 1);
    static const char *k_cache = "cim.python.imports";
    lua_settop(L, 1);
    lua_getfield(L, LUA_REGISTRYINDEX, k_cache);
    if (!lua_istable(L, -1)) {
        lua_pop(L, 1);
        lua_newtable(L);
        lua_pushvalue(L, -1);
        lua_setfield(L, LUA_REGISTRYINDEX, k_cache);
    }
    lua_pushvalue(L, 1);
    lua_rawget(L, -2);
    if (lua_type(L, -1) == LUA_TUSERDATA) return 1;
    lua_pop(L, 1);   /* 去掉 nil/占位，保留 [name, cache] */

    char err[3072];
    if (!py_ensure_ready(err, sizeof err)) return luaL_error(L, "%s", err);
    err[0] = 0;
    int nret = 0;
    lua_State *prev = py_ctx_push(L);
    py_gil_enter();
    PyObject *mod = PyImport_ImportModule(name);
    if (mod) {
        nret = luaPy_topobj(L, mod, false);
        Py_DecRef(mod);
    } else {
        py_capture_exc(err, sizeof err, "Python 导入失败");
    }
    py_gil_leave();
    py_ctx_pop(prev);
    if (!nret) return luaL_error(L, "failed importing '%s': %s", name, err);
    /* 写回缓存：[name, cache, userdata] → cache[name] = userdata */
    lua_pushvalue(L, 1);
    lua_pushvalue(L, -2);
    lua_rawset(L, -4);
    return 1;   /* 返回栈顶 userdata */
}

/* 以 _strdup 保存的已格式化错误在离开 GIL 后再 luaL_error。 */

static int luaPo_call(lua_State *L) {
    py_object *obj = (py_object *)luaL_checkudata(L, 1, POBJECT);
    char err[3072];
    if (!py_ensure_ready(err, sizeof err)) return luaL_error(L, "%s", err);
    err[0] = 0;
    int nret = 0;
    lua_State *prev = py_ctx_push(L);
    py_gil_enter();

    if (!obj || !obj->o) {
        PyErr_Format(Py_RuntimeError, "invalid python object");
        py_capture_exc(err, sizeof err, "调用 Python 对象失败");
        goto done;
    }
    if (!PyCallable_Check(obj->o)) {
        PyErr_Format(Py_RuntimeError, "object is not callable");
        py_capture_exc(err, sizeof err, "调用 Python 对象失败");
        goto done;
    }
    {
        int nargs = lua_gettop(L) - 1;
        PyObject *args = NULL;
        PyObject *kwargs = NULL;
        if (nargs == 1 && lua_istable(L, 2)) {
            /* 关键字调用风格：{x, y, c='red'}；数字键当位置参数，字符串键当关键字。 */
            int maxpos = 0;
            lua_pushnil(L);
            while (lua_next(L, 2) != 0) {
                if (lua_isinteger(L, -2)) {
                    lua_Integer k = lua_tointeger(L, -2);
                    if (k >= 1 && k < 100000 && (int)k > maxpos) maxpos = (int)k;
                }
                lua_pop(L, 1);
            }
            args = PyTuple_New((Py_ssize_t)maxpos);
            kwargs = PyDict_New();
            if (!args || !kwargs) {
                PyErr_Format(Py_RuntimeError, "failed to create call arguments");
                if (args) Py_DecRef(args);
                if (kwargs) Py_DecRef(kwargs);
                py_capture_exc(err, sizeof err, "调用 Python 对象失败");
                goto done;
            }
            if (maxpos > 0) {
                for (int i = 0; i < maxpos; i++) {
                    Py_IncRef(Py_None);
                    PyTuple_SetItem(args, i, Py_None);
                }
            }
            lua_pushnil(L);
            while (lua_next(L, 2) != 0) {
                if (lua_isinteger(L, -2)) {
                    lua_Integer k = lua_tointeger(L, -2);
                    PyObject *v = luaL_convert(L, -1);
                    if (!v) {
                        PyErr_Format(Py_RuntimeError, "failed to convert argument #%lld",
                                     (long long)k);
                        Py_DecRef(args);
                        if (kwargs) Py_DecRef(kwargs);
                        lua_pop(L, 2);
                        py_capture_exc(err, sizeof err, "调用 Python 对象失败");
                        goto done;
                    }
                    if (k >= 1 && k <= maxpos) {
                        PyObject *old = PyTuple_GetItem(args, (Py_ssize_t)(k - 1));
                        if (old) {
                            /* PyTuple_SetItem 会窃取 v；先把旧的 None 减引用。 */
                            Py_IncRef(old);
                            PyTuple_SetItem(args, (Py_ssize_t)(k - 1), v);
                            Py_DecRef(old);
                        } else {
                            Py_DecRef(v);
                        }
                    } else {
                        Py_DecRef(v);
                    }
                } else if (lua_isstring(L, -2)) {
                    const char *key = lua_tostring(L, -2);
                    PyObject *v = luaL_convert(L, -1);
                    if (!v) {
                        PyErr_Format(Py_RuntimeError, "failed to convert keyword '%s'", key ? key : "?");
                        Py_DecRef(args);
                        Py_DecRef(kwargs);
                        lua_pop(L, 2);
                        py_capture_exc(err, sizeof err, "调用 Python 对象失败");
                        goto done;
                    }
                    PyObject *pyk = py_key_for(key);
                    if (pyk) {
                        if (PyObject_SetItem(kwargs, pyk, v) != 0) {
                            Py_DecRef(v);
                            Py_DecRef(args);
                            Py_DecRef(kwargs);
                            lua_pop(L, 2);
                            py_capture_exc(err, sizeof err, "调用 Python 对象失败");
                            goto done;
                        }
                    } else if (PyDict_SetItemString(kwargs, key, v) != 0) {
                        Py_DecRef(v);
                        Py_DecRef(args);
                        Py_DecRef(kwargs);
                        lua_pop(L, 2);
                        py_capture_exc(err, sizeof err, "调用 Python 对象失败");
                        goto done;
                    }
                    Py_DecRef(v);
                }
                lua_pop(L, 1);
            }
        } else {
            args = PyTuple_New((Py_ssize_t)nargs);
            if (!args) {
                PyErr_Format(Py_RuntimeError, "failed to create arguments tuple");
                py_capture_exc(err, sizeof err, "调用 Python 对象失败");
                goto done;
            }
            for (int i = 0; i < nargs; i++) {
                PyObject *arg = luaL_convert(L, i + 2);
                if (!arg) {
                    const char *tn = lua_typename(L, lua_type(L, i + 2));
                    PyErr_Format(Py_RuntimeError, "failed to convert argument #%d (%s)",
                                 i + 1, tn ? tn : "?");
                    Py_DecRef(args);
                    py_capture_exc(err, sizeof err, "调用 Python 对象失败");
                    goto done;
                }
                PyTuple_SetItem(args, (Py_ssize_t)i, arg);
            }
        }
        PyObject *value = PyObject_Call(obj->o, args, kwargs);
        Py_DecRef(args);
        if (kwargs) Py_DecRef(kwargs);
        if (value) {
            nret = luaPy_convert(L, value);
            Py_DecRef(value);
        } else {
            py_capture_exc(err, sizeof err, "调用 Python 函数失败");
        }
    }

done:
    py_gil_leave();
    py_ctx_pop(prev);
    if (err[0]) return luaL_error(L, "%s", err);
    return nret;
}

/* 索引/属性读取：obj[key] 或 obj.attr。 */
static int luaPo_index_get_forward(lua_State *L);
static int luaPo_newindex_set_forward(lua_State *L);

static int luaPo_index(lua_State *L) {
    py_object *obj = (py_object *)luaL_checkudata(L, 1, POBJECT);
    char err[3072];
    if (!py_ensure_ready(err, sizeof err)) return luaL_error(L, "%s", err);
    err[0] = 0;
    int nret = 0;
    lua_State *prev = py_ctx_push(L);
    py_gil_enter();
    if (!obj || !obj->o) goto done;
    if (obj->isindx || lua_type(L, 2) != LUA_TSTRING) {
        PyObject *key = luaL_convert(L, 2);
        if (!key) {
            PyErr_Format(Py_RuntimeError, "failed to convert key");
            py_capture_exc(err, sizeof err, "读取 Python 对象失败");
            goto done;
        }
        PyObject *item = PyObject_GetItem(obj->o, key);
        if (!item) {
            PyErr_Clear();
            item = py_getattr_cached(obj->o, lua_tostring(L, 2));
        }
        Py_DecRef(key);
        if (item) {
            nret = luaPy_convert(L, item);
            Py_DecRef(item);
        } else {
            PyErr_Clear();
            if (lua_gettop(L) > 2) {
                lua_pushvalue(L, 3);
                nret = 1;
            } else {
                lua_pushnil(L);
                nret = 1;
            }
        }
        goto done;
    }
    {
        const char *attr = lua_tostring(L, 2);
        if (!attr) goto done;
        if (strcmp(attr, "__get") == 0) {
            lua_pushvalue(L, 1);
            lua_pushcclosure(L, luaPo_index_get_forward, 1);
            nret = 1;
            goto done;
        }
        if (strcmp(attr, "__set") == 0) {
            lua_pushvalue(L, 1);
            lua_pushcclosure(L, luaPo_newindex_set_forward, 1);
            nret = 1;
            goto done;
        }
        PyObject *value = py_getattr_cached(obj->o, attr);
        if (value) {
            nret = luaPy_convert(L, value);
            Py_DecRef(value);
        } else {
            PyErr_Clear();
            lua_pushnil(L);
            nret = 1;
        }
    }
done:
    py_gil_leave();
    py_ctx_pop(prev);
    if (err[0]) return luaL_error(L, "%s", err);
    return nret;
}

/* 供 `obj.__get(k[, default])` 使用的闭包实现。 */
static int luaPo_index_get_forward(lua_State *L) {
    char err[3072];
    if (!py_ensure_ready(err, sizeof err)) return luaL_error(L, "%s", err);
    err[0] = 0;
    int nret = 0;
    lua_State *prev = py_ctx_push(L);
    py_gil_enter();
    py_object *obj = (py_object *)luaL_checkudata(L, lua_upvalueindex(1), POBJECT);
    if (obj && obj->o) {
        PyObject *key = luaL_convert(L, 1);
        if (!key) {
            PyErr_Format(Py_RuntimeError, "failed to convert key");
            py_capture_exc(err, sizeof err, "读取 Python 对象失败");
        } else {
            PyObject *item = PyObject_GetItem(obj->o, key);
            if (!item) {
                PyErr_Clear();
                item = py_getattr_cached(obj->o, lua_tostring(L, 1));
            }
            Py_DecRef(key);
            if (item) {
                nret = luaPy_convert(L, item);
                Py_DecRef(item);
            } else {
                PyErr_Clear();
                if (lua_gettop(L) > 1) { lua_pushvalue(L, 2); nret = 1; }
                else { lua_pushnil(L); nret = 1; }
            }
        }
    }
    py_gil_leave();
    py_ctx_pop(prev);
    if (err[0]) return luaL_error(L, "%s", err);
    return nret;
}

static int luaPo_newindex(lua_State *L) {
    py_object *obj = (py_object *)luaL_checkudata(L, 1, POBJECT);
    char err[3072];
    if (!py_ensure_ready(err, sizeof err)) return luaL_error(L, "%s", err);
    err[0] = 0;
    lua_State *prev = py_ctx_push(L);
    py_gil_enter();
    if (!obj || !obj->o) goto done;
    if (obj->isindx || lua_type(L, 2) != LUA_TSTRING) {
        PyObject *key = luaL_convert(L, 2);
        if (!key) { PyErr_Format(Py_RuntimeError, "failed to convert key"); goto fail; }
        if (!lua_isnil(L, 3)) {
            PyObject *val = luaL_convert(L, 3);
            if (!val) { Py_DecRef(key); PyErr_Format(Py_RuntimeError, "failed to convert value"); goto fail; }
            int rc = PyObject_SetItem(obj->o, key, val);
            Py_DecRef(val);
            Py_DecRef(key);
            if (rc != 0) goto fail;
        } else {
            int rc = PyObject_DelItem(obj->o, key);
            Py_DecRef(key);
            if (rc != 0) goto fail;
        }
        goto done;
    }
    {
        const char *attr = lua_tostring(L, 2);
        if (!attr) goto done;
        PyObject *val = luaL_convert(L, 3);
        if (!val) { PyErr_Format(Py_RuntimeError, "failed to convert value"); goto fail; }
        int rc = PyObject_SetAttrString(obj->o, attr, val);
        Py_DecRef(val);
        if (rc != 0) goto fail;
    }
    goto done;
fail:
    py_capture_exc(err, sizeof err, "设置 Python 对象失败");
done:
    py_gil_leave();
    py_ctx_pop(prev);
    if (err[0]) return luaL_error(L, "%s", err);
    return 0;
}

static int luaPo_newindex_set_forward(lua_State *L) {
    char err[3072];
    if (!py_ensure_ready(err, sizeof err)) return luaL_error(L, "%s", err);
    err[0] = 0;
    lua_State *prev = py_ctx_push(L);
    py_gil_enter();
    py_object *obj = (py_object *)luaL_checkudata(L, lua_upvalueindex(1), POBJECT);
    if (obj && obj->o) {
        PyObject *key = luaL_convert(L, 1);
        if (!key) {
            PyErr_Format(Py_RuntimeError, "failed to convert key");
            py_capture_exc(err, sizeof err, "设置 Python 对象失败");
        } else if (!lua_isnil(L, 2)) {
            PyObject *val = luaL_convert(L, 2);
            if (!val) {
                PyErr_Format(Py_RuntimeError, "failed to convert value");
                py_capture_exc(err, sizeof err, "设置 Python 对象失败");
            } else {
                if (PyObject_SetItem(obj->o, key, val) != 0)
                    py_capture_exc(err, sizeof err, "设置 Python 对象失败");
                Py_DecRef(val);
            }
            Py_DecRef(key);
        } else {
            if (PyObject_DelItem(obj->o, key) != 0)
                py_capture_exc(err, sizeof err, "删除 Python 对象项失败");
            Py_DecRef(key);
        }
    }
    py_gil_leave();
    py_ctx_pop(prev);
    if (err[0]) return luaL_error(L, "%s", err);
    return 0;
}

static int luaC_asindx(lua_State *L) {
    py_object *obj = (py_object *)luaL_checkudata(L, 1, POBJECT);
    char err[512];
    if (!py_ensure_ready(err, sizeof err)) return luaL_error(L, "%s", err);
    lua_State *prev = py_ctx_push(L);
    py_gil_enter();
    int ret = 0;
    if (obj && obj->o) ret = luaPy_topobj(L, obj->o, true);
    py_gil_leave();
    py_ctx_pop(prev);
    return ret;
}

static int luaC_asattr(lua_State *L) {
    py_object *obj = (py_object *)luaL_checkudata(L, 1, POBJECT);
    char err[512];
    if (!py_ensure_ready(err, sizeof err)) return luaL_error(L, "%s", err);
    lua_State *prev = py_ctx_push(L);
    py_gil_enter();
    int ret = 0;
    if (obj && obj->o) ret = luaPy_topobj(L, obj->o, false);
    py_gil_leave();
    py_ctx_pop(prev);
    return ret;
}

static int luaC_asfunc_closure(lua_State *L) {
    lua_pushvalue(L, lua_upvalueindex(1));
    lua_insert(L, 1);
    return luaPo_call(L);
}

static int luaC_asfunc(lua_State *L) {
    py_object *obj = (py_object *)luaL_checkudata(L, 1, POBJECT);
    char err[512];
    if (!py_ensure_ready(err, sizeof err)) return luaL_error(L, "%s", err);
    lua_State *prev = py_ctx_push(L);
    py_gil_enter();
    bool callable = obj && obj->o && PyCallable_Check(obj->o);
    py_gil_leave();
    py_ctx_pop(prev);
    if (!callable) return luaL_error(L, "object is not callable");
    lua_settop(L, 1);
    lua_pushcclosure(L, luaC_asfunc_closure, 1);
    return 1;
}

static int luaC_globals(lua_State *L) {
    char err[512];
    if (!py_ensure_ready(err, sizeof err)) return luaL_error(L, "%s", err);
    if (lua_gettop(L) != 0) return luaL_error(L, "invalid arguments");
    int ret = 0;
    lua_State *prev = py_ctx_push(L);
    py_gil_enter();
    PyObject *globals = PyEval_GetGlobals ? PyEval_GetGlobals() : NULL;
    if (!globals) {
        PyObject *module = PyImport_AddModule("__main__");
        if (module) globals = PyModule_GetDict(module);
    }
    if (globals) ret = luaPy_topobj(L, globals, true);
    py_gil_leave();
    py_ctx_pop(prev);
    if (!ret) return luaL_error(L, "can't get globals");
    return ret;
}

static int luaC_locals(lua_State *L) {
    char err[512];
    if (!py_ensure_ready(err, sizeof err)) return luaL_error(L, "%s", err);
    if (lua_gettop(L) != 0) return luaL_error(L, "invalid arguments");
    int ret = 0;
    lua_State *prev = py_ctx_push(L);
    py_gil_enter();
    PyObject *locals = PyEval_GetLocals ? PyEval_GetLocals() : NULL;
    if (!locals) {
        PyErr_Clear();
        PyObject *module = PyImport_AddModule("__main__");
        if (module) locals = PyModule_GetDict(module);
    }
    if (locals) ret = luaPy_topobj(L, locals, true);
    py_gil_leave();
    py_ctx_pop(prev);
    if (!ret) return luaL_error(L, "can't get locals");
    return ret;
}

static int luaC_builtins(lua_State *L) {
    char err[512];
    if (!py_ensure_ready(err, sizeof err)) return luaL_error(L, "%s", err);
    if (lua_gettop(L) != 0) return luaL_error(L, "invalid arguments");
    int ret = 0;
    lua_State *prev = py_ctx_push(L);
    py_gil_enter();
    PyObject *builtins = PyEval_GetBuiltins ? PyEval_GetBuiltins() : NULL;
    if (builtins) ret = luaPy_topobj(L, builtins, true);
    py_gil_leave();
    py_ctx_pop(prev);
    if (!ret) return luaL_error(L, "failed to get builtins");
    return ret;
}

static int luaPo_gc(lua_State *L) {
    py_object *obj = (py_object *)luaL_checkudata(L, 1, POBJECT);
    if (!obj || !obj->o) return 0;
    if (!lex_python_initialized()) {
        obj->o = NULL;
        return 0;
    }
    lua_State *prev = py_ctx_push(L);
    py_gil_enter();
    if (obj->o) {
        Py_DecRef(obj->o);
        obj->o = NULL;
    }
    py_gil_leave();
    py_ctx_pop(prev);
    return 0;
}

static int luaPo_tostring(lua_State *L) {
    py_object *obj = (py_object *)luaL_checkudata(L, 1, POBJECT);
    char err[1024];
    if (!py_ensure_ready(err, sizeof err)) return luaL_error(L, "%s", err);
    err[0] = 0;
    int nret = 0;
    lua_State *prev = py_ctx_push(L);
    py_gil_enter();
    if (obj && obj->o) {
        PyObject *repr = PyObject_Str(obj->o);
        if (repr) {
            nret = luaPy_convert(L, repr);
            Py_DecRef(repr);
        } else {
            char buf[64];
            PyErr_Clear();
            snprintf(buf, sizeof buf, "python object: %p", (void *)obj->o);
            lua_pushstring(L, buf);
            nret = 1;
        }
    } else {
        lua_pushliteral(L, "python object: <empty>");
        nret = 1;
    }
    py_gil_leave();
    py_ctx_pop(prev);
    if (err[0]) return luaL_error(L, "%s", err);
    return nret;
}

/* 二元运算符：直接调用 operator 模块缓存的函数。 */
static int luaPo_binop(lua_State *L, PyObject *op) {
    char err[3072];
    if (!py_ensure_ready(err, sizeof err)) return luaL_error(L, "%s", err);
    if (!op) return luaL_error(L, "Python operator 不可用");
    err[0] = 0;
    int nret = 0;
    lua_State *prev = py_ctx_push(L);
    py_gil_enter();
    PyObject *a = luaL_convert(L, 1);
    PyObject *b = a ? luaL_convert(L, 2) : NULL;
    if (!a || !b) {
        if (a) Py_DecRef(a);
        if (b) Py_DecRef(b);
        PyErr_Format(Py_RuntimeError, "failed to convert operands");
        py_capture_exc(err, sizeof err, "Python 运算符调用失败");
    } else {
        PyObject *args = PyTuple_New(2);
        if (!args) {
            Py_DecRef(a); Py_DecRef(b);
            py_capture_exc(err, sizeof err, "Python 运算符调用失败");
        } else {
            PyTuple_SetItem(args, 0, a);
            PyTuple_SetItem(args, 1, b);
            PyObject *res = PyObject_Call(op, args, NULL);
            Py_DecRef(args);
            if (res) {
                nret = luaPy_convert(L, res);
                Py_DecRef(res);
            } else {
                py_capture_exc(err, sizeof err, "Python 运算符调用失败");
            }
        }
    }
    py_gil_leave();
    py_ctx_pop(prev);
    if (err[0]) return luaL_error(L, "%s", err);
    return nret;
}

static int py_object_add(lua_State *L) { return luaPo_binop(L, g_op_add); }
static int py_object_sub(lua_State *L) { return luaPo_binop(L, g_op_sub); }
static int py_object_mul(lua_State *L) { return luaPo_binop(L, g_op_mul); }
static int py_object_div(lua_State *L) { return luaPo_binop(L, g_op_div); }
static int py_object_pow(lua_State *L) { return luaPo_binop(L, g_op_pow); }

/* ============================================================================
 *  七、注册
 * ==========================================================================*/
static int luaopen_python(lua_State *L) {
    static const luaL_Reg py_object_mt[] = {
        {"__call", luaPo_call},
        {"__index", luaPo_index},
        {"__newindex", luaPo_newindex},
        {"__tostring", luaPo_tostring},
        {"__gc", luaPo_gc},
        {"__add", py_object_add},
        {"__sub", py_object_sub},
        {"__mul", py_object_mul},
        {"__div", py_object_div},
        {"__pow", py_object_pow},
        {NULL, NULL},
    };
    static const luaL_Reg python_funcs[] = {
        {"execute", luaC_execute},
        {"eval", luaC_eval},
        {"asindx", luaC_asindx},
        {"asattr", luaC_asattr},
        {"asfunc", luaC_asfunc},
        {"locals", luaC_locals},
        {"globals", luaC_globals},
        {"builtins", luaC_builtins},
        {"import", luaC_import},
        {NULL, NULL},
    };
    luaL_newmetatable(L, POBJECT);
    luaL_setfuncs(L, py_object_mt, 0);
    lua_pop(L, 1);
    luaL_newlib(L, python_funcs);
    return 1;
}

void lex_python_register(lua_ext_vm *vm) {
    if (!vm || !vm->L) return;
    luaL_requiref(vm->L, "python", luaopen_python, 1);
    lua_pop(vm->L, 1);
}
