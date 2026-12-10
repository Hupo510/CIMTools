/** @file lua_serial.c
 *  @brief 串口模块：当前这一路的线路参数、状态线、收发，以及端口枚举。
 *
 *  这个文件里有两种写法，落到的是同一份实现：
 *
 *      serial.baud(9600)                  直接照着 serial/win_serial.h 包了一圈
 *      sys.publish("serial/tx", "AT\r\n") 主题通道，给"发布即动作"的写法留的
 *
 *  主题那个方向不是另起一套：`serial/tx` 的处理者与 `serial.write()` 都调同一个
 *  `lex_put`，最后落到宿主的 host.write（那里统一累加状态栏的 Tx 读数）。RTS /
 *  DTR 同理。
 *
 *  ── 故意没包的接口，以及为什么 ─────────────────────────────────────────────
 *
 *  win_serial_open / close / destroy
 *      串口的生命周期归宿主：状态栏的电源开关、拔线重连、临时关闭都在管它。
 *      脚本要是能 close，收包线程、原始日志、界面状态会一起对不上。要"重开"
 *      就让用户点一下状态栏，或者等拔插自动接回。
 *
 *  win_serial_configure / configure_timeouts
 *      set_baud_rate / set_parity / set_timeout 的内部步骤，单独调没有意义。
 *
 *  win_serial_wait_rx / cancel_read / cancel_write / cancel_wait
 *      收包线程的睡眠与取消原语。脚本在界面线程，没有"另开一个线程去等"的
 *      场景；真需要定时就 sys.wait。
 *
 *  win_serial_read
 *      收包线程独占驱动缓冲（WaitCommEvent 等数据 + 重叠读），脚本再读一次会
 *      和它抢同一批字节：日志里少一段、两边各拿半包。脚本收数据统一订阅
 *      `serial/rx`，宿主每帧把收到的字节全量投进来，一个都不少。
 *
 *  win_serial_flush
 *      它是 `while (out_waiting) Sleep(50)`，在界面线程里调会把界面整段卡住
 *      （对端不排空时就是永久卡住）。要等发完就写
 *          while serial.out_waiting() > 0 do sys.wait(5) end
 *      语义一样，但这 5 毫秒是让出去的，界面照常画。
 */
#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lua.h"
#include "lauxlib.h"

#include "lua_ext_internal.h"
#include "../../serial/win_listports.h"
#include "../../serial/win_serial.h"

/* -------------------------------------------------------------------------- */
/*  公共                                                                       */
/* -------------------------------------------------------------------------- */

/* sys / serial 两边的函数都是"带虚拟机上值"的闭包：上值 1 就是 vm。定义在各自的
 * .c 里（static），链接期互不冲突。 */
static lua_ext_vm *lex_vm(lua_State *L) {
    return (lua_ext_vm *)lua_touserdata(L, lua_upvalueindex(1));
}

/* 当前这一路的串口句柄。**每次现取，不缓存**：临时关闭再打开、拔线重连都会换
 * 一个新对象，缓存下来就是野指针。没开（或正在换句柄）时返回 NULL。 */
static win_serial_handle lex_port(lua_ext_vm *vm) {
    win_serial_handle h =
        vm->host.port ? (win_serial_handle)vm->host.port(vm->host.user) : NULL;
    if (h && h->port_handle == INVALID_HANDLE_VALUE) return NULL;
    return h;
}

/* 没打开：nil + 一句原因。用 2 个返回值而不是抛错——脚本完全可能在串口临时
 * 关闭的时候跑（心跳、状态机），这时"问一下参数"不该让整个任务崩掉。 */
static int lex_no_port(lua_State *L) {
    lua_pushnil(L);
    lua_pushliteral(L, "串口未打开");
    return 2;
}

/* 操作失败：nil + 原因。错误码优先取 win_serial 记下的那个（write/read 会写），
 * 没有再退回 GetLastError。注意 lua_pushfstring 只认 %d/%s，别用 %lu。 */
static int lex_io_fail(lua_State *L, win_serial_handle h, const char *what) {
    DWORD e = win_serial_get_last_error(h);
    if (!e) e = GetLastError();
    lua_pushnil(L);
    if (e) lua_pushfstring(L, "%s失败（Windows 错误 %d）", what, (int)e);
    else lua_pushfstring(L, "%s失败", what);
    return 2;
}

/* 参数改完之后通知宿主把界面状态对齐（状态栏的速率、参数面板的下拉、RTS/DTR
 * 勾选）。控制台宿主没有这个回调，直接跳过。 */
static void lex_cfg_changed(lua_ext_vm *vm) {
    if (vm->host.cfg_sync) vm->host.cfg_sync(vm->host.user);
}

/* 把字节交给宿主写。返回实际写出的字节数；<0 = 串口没开或宿主没有写能力。
 * 不直接调 win_serial_write：宿主在那里累加状态栏的 Tx 读数，绕过它会让
 * "脚本发的算不算 Tx" 变成两个答案。 */
static int lex_put(lua_ext_vm *vm, const char *data, size_t len) {
    if (!len) return 0;
    if (!vm->host.write) return -1;
    return vm->host.write(vm->host.user, data, len);
}

/* 参数在栈第 1 位。布尔/数字/字符串三种写法都认：
 *   true / 1 / "1" / "on"  → 置位
 *   false / 0 / "0" / "off" → 清零
 * 脚本里常见的是 sys.publish("serial/rts/set", 1)，也允许 "on" 这种口语写法。 */
static int lex_arg_on(lua_State *L, int idx) {
    int t = lua_type(L, idx);
    if (t == LUA_TBOOLEAN) return lua_toboolean(L, idx) ? 1 : 0;
    if (t == LUA_TNUMBER) return lua_tointeger(L, idx) != 0 ? 1 : 0;
    if (t == LUA_TSTRING) {
        const char *s = lua_tostring(L, idx);
        if (!s) return 0;
        if (!_stricmp(s, "1") || !_stricmp(s, "on") || !_stricmp(s, "true") ||
            !_stricmp(s, "set")) return 1;
        return 0;
    }
    return 0;
}

/* ---- 枚举值 ↔ 脚本侧的名字 -------------------------------------------------
 * 脚本里不写 0/1/2/3/4 这种数字（离开文档就没人记得住），也不写 Windows 的
 * MACRO 名。名字用中性的短词，读侧永远返回同一个词，写侧把几种常见写法都认了。 */

static const char *lex_parity_name(win_serial_parity p) {
    switch (p) {
        case WIN_SERIAL_ODD_PARITY:   return "odd";
        case WIN_SERIAL_EVEN_PARITY:  return "even";
        case WIN_SERIAL_MARK_PARITY:  return "mark";
        case WIN_SERIAL_SPACE_PARITY: return "space";
        case WIN_SERIAL_NO_PARITY:
        default:                      return "none";
    }
}

/* 解析校验方式：字符串（none/n/odd/o/even/e/mark/m/space/s）或数字 0..4，
 * 数字顺序与 serial.info() 返回的名字一致。失败返回 0。 */
static int lex_parity_of(lua_State *L, int idx, win_serial_parity *out) {
    if (lua_type(L, idx) == LUA_TNUMBER) {
        switch ((int)lua_tointeger(L, idx)) {
            case 0: *out = WIN_SERIAL_NO_PARITY;    return 1;
            case 1: *out = WIN_SERIAL_ODD_PARITY;   return 1;
            case 2: *out = WIN_SERIAL_EVEN_PARITY;  return 1;
            case 3: *out = WIN_SERIAL_MARK_PARITY;  return 1;
            case 4: *out = WIN_SERIAL_SPACE_PARITY; return 1;
            default: return 0;
        }
    }
    const char *s = luaL_checkstring(L, idx);
    if (!_stricmp(s, "none") || !_stricmp(s, "n") || !_stricmp(s, "no")) {
        *out = WIN_SERIAL_NO_PARITY; return 1;
    }
    if (!_stricmp(s, "odd") || !_stricmp(s, "o"))   { *out = WIN_SERIAL_ODD_PARITY;   return 1; }
    if (!_stricmp(s, "even") || !_stricmp(s, "e"))  { *out = WIN_SERIAL_EVEN_PARITY;  return 1; }
    if (!_stricmp(s, "mark") || !_stricmp(s, "m"))  { *out = WIN_SERIAL_MARK_PARITY;  return 1; }
    if (!_stricmp(s, "space") || !_stricmp(s, "s")) { *out = WIN_SERIAL_SPACE_PARITY; return 1; }
    return 0;
}

/* 停止位：读侧返回 1 / 1.5 / 2 三个数字（1.5 是 "1.5"，不是 15）。 */
static double lex_stop_value(win_serial_stop_bits s) {
    switch (s) {
        case WIN_SERIAL_ONE_POINT_FIVE_STOP_BITS: return 1.5;
        case WIN_SERIAL_TWO_STOP_BITS:            return 2.0;
        case WIN_SERIAL_ONE_STOP_BIT:
        default:                                  return 1.0;
    }
}

/* 解析停止位：1、1.5、2（也认 "1" / "1.5" / "2"）。失败返回 0。 */
static int lex_stop_of(lua_State *L, int idx, win_serial_stop_bits *out) {
    double v;
    if (lua_type(L, idx) == LUA_TNUMBER) v = (double)lua_tonumber(L, idx);
    else {
        const char *s = luaL_checkstring(L, idx);
        char *end = NULL;
        v = strtod(s, &end);
        if (!end || *end) return 0;
    }
    if (fabs(v - 1.0) < 1e-9) { *out = WIN_SERIAL_ONE_STOP_BIT;            return 1; }
    if (fabs(v - 1.5) < 1e-9) { *out = WIN_SERIAL_ONE_POINT_FIVE_STOP_BITS; return 1; }
    if (fabs(v - 2.0) < 1e-9) { *out = WIN_SERIAL_TWO_STOP_BITS;           return 1; }
    return 0;
}

/* -------------------------------------------------------------------------- */
/*  只读信息                                                                   */
/* -------------------------------------------------------------------------- */

static int m_is_open(lua_State *L) {
    lua_pushboolean(L, lex_port(lex_vm(L)) != NULL);
    return 1;
}

/* 一次拿全当前配置。字段与 serial.* 的读写接口一一对应，脚本可以把这张表
 * 直接 json.encode 出来当快照。
 *
 * last_error 读的是库内记下的值，**不清除**（要"读了就清"用 serial.error()）。 */
static int m_info(lua_State *L) {
    lua_ext_vm *vm = lex_vm(L);
    win_serial_handle h = lex_port(vm);

    lua_createtable(L, 0, 11);
    lua_pushstring(L, vm->host.port_name ? vm->host.port_name : "");
    lua_setfield(L, -2, "name");
    lua_pushboolean(L, h != NULL);
    lua_setfield(L, -2, "open");
    if (!h) return 1;

    lua_pushinteger(L, (lua_Integer)h->baud_rate);
    lua_setfield(L, -2, "baud");
    lua_pushinteger(L, (lua_Integer)h->byte_size);
    lua_setfield(L, -2, "data_bits");
    lua_pushstring(L, lex_parity_name(h->parity));
    lua_setfield(L, -2, "parity");
    lua_pushnumber(L, (lua_Number)lex_stop_value(h->stop_bits));
    lua_setfield(L, -2, "stop_bits");

    lua_createtable(L, 0, 4);
    lua_pushboolean(L, h->rs485_mode ? 1 : 0);
    lua_setfield(L, -2, "rs485");
    lua_pushboolean(L, h->rts_cts ? 1 : 0);
    lua_setfield(L, -2, "rts_cts");
    lua_pushboolean(L, h->dsr_dtr ? 1 : 0);
    lua_setfield(L, -2, "dsr_dtr");
    lua_pushboolean(L, h->xon_xoff ? 1 : 0);
    lua_setfield(L, -2, "xon_xoff");
    lua_setfield(L, -2, "flow");

    lua_createtable(L, 0, 3);
    lua_pushinteger(L, (lua_Integer)h->read_timeout);
    lua_setfield(L, -2, "read");
    lua_pushinteger(L, (lua_Integer)h->write_timeout);
    lua_setfield(L, -2, "write");
    lua_pushinteger(L, (lua_Integer)h->inter_byte_timeout);
    lua_setfield(L, -2, "inter");
    lua_setfield(L, -2, "timeout");

    /* 电平按驱动里读，不用缓存的 rts_state/dtr_state：别的程序刚动过线、
     * 或者流控接管了，缓存就是过期的。 */
    lua_pushboolean(L, win_serial_read_rts(h) ? 1 : 0);
    lua_setfield(L, -2, "rts");
    lua_pushboolean(L, win_serial_read_dtr(h) ? 1 : 0);
    lua_setfield(L, -2, "dtr");

    lua_pushinteger(L, (lua_Integer)h->last_error);
    lua_setfield(L, -2, "last_error");
    return 1;
}

/* -------------------------------------------------------------------------- */
/*  线路参数（读 + 写合一）                                                     */
/* -------------------------------------------------------------------------- */
/* 统一形状：不传参数 = 读，返回当前值；传了 = 写，成功后返回**写入后的当前值**
 * （可以当场确认驱动接受的到底是多少，自定义波特率被拒的例子很常见）。
 * 失败返回 nil, 原因。 */

static int m_baud(lua_State *L) {
    lua_ext_vm *vm = lex_vm(L);
    win_serial_handle h = lex_port(vm);
    if (lua_isnoneornil(L, 1)) {
        if (!h) return lex_no_port(L);
        lua_pushinteger(L, (lua_Integer)h->baud_rate);
        return 1;
    }
    if (!h) return lex_no_port(L);
    int rate = (int)luaL_checkinteger(L, 1);
    if (rate < 50 || rate > 4000000)
        return luaL_argerror(L, 1, "波特率超出范围（50..4000000）");
    if (!win_serial_set_baud_rate(h, (DWORD)rate)) return lex_io_fail(L, h, "设置波特率");
    lex_cfg_changed(vm);
    lua_pushinteger(L, (lua_Integer)h->baud_rate);
    return 1;
}

static int m_data_bits(lua_State *L) {
    lua_ext_vm *vm = lex_vm(L);
    win_serial_handle h = lex_port(vm);
    if (lua_isnoneornil(L, 1)) {
        if (!h) return lex_no_port(L);
        lua_pushinteger(L, (lua_Integer)h->byte_size);
        return 1;
    }
    if (!h) return lex_no_port(L);
    int n = (int)luaL_checkinteger(L, 1);
    if (n < 5 || n > 8) return luaL_argerror(L, 1, "数据位只能是 5 / 6 / 7 / 8");
    if (!win_serial_set_byte_size(h, (win_serial_byte_size)n))
        return lex_io_fail(L, h, "设置数据位");
    lex_cfg_changed(vm);
    lua_pushinteger(L, (lua_Integer)h->byte_size);
    return 1;
}

static int m_parity(lua_State *L) {
    lua_ext_vm *vm = lex_vm(L);
    win_serial_handle h = lex_port(vm);
    if (lua_isnoneornil(L, 1)) {
        if (!h) return lex_no_port(L);
        lua_pushstring(L, lex_parity_name(h->parity));
        return 1;
    }
    if (!h) return lex_no_port(L);
    win_serial_parity p;
    if (!lex_parity_of(L, 1, &p))
        return luaL_argerror(L, 1, "校验方式只能是 none/odd/even/mark/space（或 0..4）");
    if (!win_serial_set_parity(h, p)) return lex_io_fail(L, h, "设置校验方式");
    lex_cfg_changed(vm);
    lua_pushstring(L, lex_parity_name(h->parity));
    return 1;
}

static int m_stop_bits(lua_State *L) {
    lua_ext_vm *vm = lex_vm(L);
    win_serial_handle h = lex_port(vm);
    if (lua_isnoneornil(L, 1)) {
        if (!h) return lex_no_port(L);
        lua_pushnumber(L, (lua_Number)lex_stop_value(h->stop_bits));
        return 1;
    }
    if (!h) return lex_no_port(L);
    win_serial_stop_bits s;
    if (!lex_stop_of(L, 1, &s))
        return luaL_argerror(L, 1, "停止位只能是 1 / 1.5 / 2");
    if (!win_serial_set_stop_bits(h, s)) return lex_io_fail(L, h, "设置停止位");
    lex_cfg_changed(vm);
    lua_pushnumber(L, (lua_Number)lex_stop_value(h->stop_bits));
    return 1;
}

/* 超时三个值放一张表里。读是 `serial.timeout()`，写是
 *   serial.timeout{read=100}              只改给出来的项
 *   serial.timeout(100)                   简写 = 读超时（最常用的那个）
 * 单位毫秒；-1 = 驱动默认，0 = 读"立即返回 / 写不限时"（win_serial 的约定）。 */
static void lex_push_timeouts(lua_State *L, win_serial_handle h) {
    lua_createtable(L, 0, 3);
    lua_pushinteger(L, (lua_Integer)h->read_timeout);
    lua_setfield(L, -2, "read");
    lua_pushinteger(L, (lua_Integer)h->write_timeout);
    lua_setfield(L, -2, "write");
    lua_pushinteger(L, (lua_Integer)h->inter_byte_timeout);
    lua_setfield(L, -2, "inter");
}

static int m_timeout(lua_State *L) {
    lua_ext_vm *vm = lex_vm(L);
    win_serial_handle h = lex_port(vm);
    if (lua_isnoneornil(L, 1)) {
        if (!h) return lex_no_port(L);
        lex_push_timeouts(L, h);
        return 1;
    }
    if (!h) return lex_no_port(L);

    if (lua_istable(L, 1)) {
        /* 逐项改：没写的键保持原值（脚本只关心读超时的时候不必把三个都抄一遍） */
        static const struct { const char *key; int which; } k_items[] = {
            { "read", 0 }, { "write", 1 }, { "inter", 2 }
        };
        for (int i = 0; i < (int)(sizeof k_items / sizeof k_items[0]); i++) {
            lua_getfield(L, 1, k_items[i].key);
            if (!lua_isnil(L, -1)) {
                LONG v = (LONG)luaL_checkinteger(L, -1);
                BOOL ok = k_items[i].which == 0 ? win_serial_set_read_timeout(h, v)
                        : k_items[i].which == 1 ? win_serial_set_write_timeout(h, v)
                                                : win_serial_set_inter_byte_timeout(h, v);
                if (!ok) {
                    lua_pop(L, 1);
                    return lex_io_fail(L, h, "设置超时");
                }
            }
            lua_pop(L, 1);
        }
    } else {
        LONG v = (LONG)luaL_checkinteger(L, 1);
        if (!win_serial_set_read_timeout(h, v)) return lex_io_fail(L, h, "设置读超时");
    }
    lex_push_timeouts(L, h);
    return 1;
}

/* 流控 / RS485。同样读写合一：
 *   serial.flow()                              → {rs485=, rts_cts=, dsr_dtr=, xon_xoff=}
 *   serial.flow{rts_cts=true, xon_xoff=false}  只改给出来的项
 * rs485 开着的时候 win_serial 会把 fRtsControl 交给 TOGGLE 并关掉 CTS 流控，
 * 两个同时开没有意义——要保持什么组合由调用方决定，这里不替用户做减法。 */
static void lex_push_flow(lua_State *L, win_serial_handle h) {
    lua_createtable(L, 0, 4);
    lua_pushboolean(L, h->rs485_mode ? 1 : 0);
    lua_setfield(L, -2, "rs485");
    lua_pushboolean(L, h->rts_cts ? 1 : 0);
    lua_setfield(L, -2, "rts_cts");
    lua_pushboolean(L, h->dsr_dtr ? 1 : 0);
    lua_setfield(L, -2, "dsr_dtr");
    lua_pushboolean(L, h->xon_xoff ? 1 : 0);
    lua_setfield(L, -2, "xon_xoff");
}

static int m_flow(lua_State *L) {
    lua_ext_vm *vm = lex_vm(L);
    win_serial_handle h = lex_port(vm);
    if (lua_isnoneornil(L, 1)) {
        if (!h) return lex_no_port(L);
        lex_push_flow(L, h);
        return 1;
    }
    if (!h) return lex_no_port(L);
    if (!lua_istable(L, 1)) return luaL_argerror(L, 1, "要一张表，例如 {rts_cts=true}");

    static const struct { const char *key; int which; } k_items[] = {
        { "rs485", 0 }, { "rts_cts", 1 }, { "dsr_dtr", 2 }, { "xon_xoff", 3 }
    };
    for (int i = 0; i < (int)(sizeof k_items / sizeof k_items[0]); i++) {
        lua_getfield(L, 1, k_items[i].key);
        if (!lua_isnil(L, -1)) {
            BOOL on = lex_arg_on(L, lua_gettop(L)) ? TRUE : FALSE;
            BOOL ok = k_items[i].which == 0 ? win_serial_set_rs485_mode(h, on)
                    : k_items[i].which == 1 ? win_serial_set_rts_cts(h, on)
                    : k_items[i].which == 2 ? win_serial_set_dsr_dtr(h, on)
                                            : win_serial_set_xon_xoff(h, on);
            if (!ok) {
                lua_pop(L, 1);
                return lex_io_fail(L, h, "设置流控");
            }
        }
        lua_pop(L, 1);
    }
    lex_cfg_changed(vm);
    lex_push_flow(L, h);
    return 1;
}

/* 驱动缓冲区大小（SetupComm 的建议值，驱动可以不理）。 */
static int m_buffer(lua_State *L) {
    win_serial_handle h = lex_port(lex_vm(L));
    if (!h) return lex_no_port(L);
    int rx = (int)luaL_checkinteger(L, 1);
    int tx = (int)luaL_checkinteger(L, 2);
    if (rx <= 0 || tx <= 0) return luaL_argerror(L, 1, "缓冲区大小要正整数");
    if (!win_serial_set_buffer_size(h, (DWORD)rx, (DWORD)tx))
        return lex_io_fail(L, h, "设置缓冲区");
    lua_pushboolean(L, 1);
    return 1;
}

/* 手动发一个 XON / XOFF 字符（软件流控的手动挡）。 */
static int m_xon(lua_State *L) {
    win_serial_handle h = lex_port(lex_vm(L));
    if (!h) return lex_no_port(L);
    if (!win_serial_set_output_flow_control(h, lex_arg_on(L, 1) ? TRUE : FALSE))
        return lex_io_fail(L, h, "发送流控字符");
    lua_pushboolean(L, 1);
    return 1;
}

/* -------------------------------------------------------------------------- */
/*  状态线与队列                                                               */
/* -------------------------------------------------------------------------- */

/* 输入 / 输出队列里还有多少字节。注意输入队列不包括宿主已经读到环形缓冲的那部分
 * （那部分已经在 serial/rx 里了）——"还能抢在收包线程之前看到多少"没有意义，
 * 想知道攒了多少没处理的，自己在订阅里数。 */
static int m_in_waiting(lua_State *L) {
    win_serial_handle h = lex_port(lex_vm(L));
    if (!h) return lex_no_port(L);
    lua_pushinteger(L, (lua_Integer)win_serial_in_waiting(h));
    return 1;
}

static int m_out_waiting(lua_State *L) {
    win_serial_handle h = lex_port(lex_vm(L));
    if (!h) return lex_no_port(L);
    lua_pushinteger(L, (lua_Integer)win_serial_out_waiting(h));
    return 1;
}

/* 四条输入状态线。返回 true/false；没打开返回 nil（"读不到"和"读到低电平"
 * 不是一回事，别都压成 false）。 */
static int lex_push_line(lua_State *L, win_serial_handle h, BOOL on) {
    if (!h) return lex_no_port(L);
    lua_pushboolean(L, on ? 1 : 0);
    return 1;
}

static int m_cts(lua_State *L) {
    win_serial_handle h = lex_port(lex_vm(L));
    return lex_push_line(L, h, h ? win_serial_read_cts(h) : 0);
}

static int m_dsr(lua_State *L) {
    win_serial_handle h = lex_port(lex_vm(L));
    return lex_push_line(L, h, h ? win_serial_read_dsr(h) : 0);
}

static int m_ri(lua_State *L) {
    win_serial_handle h = lex_port(lex_vm(L));
    return lex_push_line(L, h, h ? win_serial_read_ri(h) : 0);
}

static int m_cd(lua_State *L) {
    win_serial_handle h = lex_port(lex_vm(L));
    return lex_push_line(L, h, h ? win_serial_read_cd(h) : 0);
}

/* RTS / DTR：不传参数 = 读，传了 = 写。写完**回读**再返回，所以拿到的是线上的
 * 实际状态，不是"我以为我设成了什么"（流控接管时两者会不一样）。 */
static int m_rts(lua_State *L) {
    lua_ext_vm *vm = lex_vm(L);
    win_serial_handle h = lex_port(vm);
    if (!h) return lex_no_port(L);
    if (!lua_isnoneornil(L, 1) &&
        !win_serial_write_rts(h, lex_arg_on(L, 1) ? TRUE : FALSE))
        return lex_io_fail(L, h, "设置 RTS");
    lua_pushboolean(L, win_serial_read_rts(h) ? 1 : 0);
    return 1;
}

static int m_dtr(lua_State *L) {
    lua_ext_vm *vm = lex_vm(L);
    win_serial_handle h = lex_port(vm);
    if (!h) return lex_no_port(L);
    if (!lua_isnoneornil(L, 1) &&
        !win_serial_write_dtr(h, lex_arg_on(L, 1) ? TRUE : FALSE))
        return lex_io_fail(L, h, "设置 DTR");
    lua_pushboolean(L, win_serial_read_dtr(h) ? 1 : 0);
    return 1;
}

/* 最近一次错误的 Windows 错误码，**读一次就清**（与 win_serial 的约定一致）。
 * 想知道但不想清，读 serial.info().last_error。 */
static int m_error(lua_State *L) {
    win_serial_handle h = lex_port(lex_vm(L));
    if (!h) return lex_no_port(L);
    lua_pushinteger(L, (lua_Integer)win_serial_get_last_error(h));
    return 1;
}

/* -------------------------------------------------------------------------- */
/*  动作                                                                       */
/* -------------------------------------------------------------------------- */

/* 写：字符串 / 数字 / 字节数组都行（与 serial/tx 同一套转换）。返回写出的字节数；
 * 部分写入返回 nil, "只写进去 n/m 字节"——脚本据此可以判断是不是对端满/流控卡住。 */
static int m_write(lua_State *L) {
    lua_ext_vm *vm = lex_vm(L);
    size_t len = 0;
    char *data = lex_value_bytes(L, 1, &len);
    if (!data) return luaL_argerror(L, 1, "要写的内容必须是字符串、数字或字节数组");
    if (!len) {
        free(data);
        lua_pushinteger(L, 0);
        return 1;
    }
    int n = lex_put(vm, data, len);
    free(data);
    if (n < 0) return lex_no_port(L);
    if ((size_t)n < len) {
        lua_pushnil(L);
        lua_pushfstring(L, "只写进去 %d/%d 字节", n, (int)len);
        return 2;
    }
    lua_pushinteger(L, (lua_Integer)n);
    return 1;
}

/* 清缓冲。win_serial 的两个 Purge 是分开的接口，这里合成一个：
 *   serial.clear()        两个都清
 *   serial.clear("in")    只清接收（连同宿主还没读走的那一批一起丢）
 *   serial.clear("out")   只清发送（中止正在发的，对端会收到半帧）
 * 警告写进文档：清接收是**主动丢数据**，脚本正在分帧时别在中途清。 */
static int m_clear(lua_State *L) {
    win_serial_handle h = lex_port(lex_vm(L));
    if (!h) return lex_no_port(L);
    const char *what = luaL_optstring(L, 1, "both");
    int in = !_stricmp(what, "in") || !_stricmp(what, "both") || !_stricmp(what, "rx");
    int out = !_stricmp(what, "out") || !_stricmp(what, "both") || !_stricmp(what, "tx");
    if (!in && !out) return luaL_argerror(L, 1, "只能是 \"in\" / \"out\" / \"both\"");
    if (in && !win_serial_reset_input_buffer(h)) return lex_io_fail(L, h, "清接收缓冲");
    if (out && !win_serial_reset_output_buffer(h)) return lex_io_fail(L, h, "清发送缓冲");
    lua_pushboolean(L, 1);
    return 1;
}

/* BREAK：拉低 TXD（两边的波特率/极性不匹配时常用的"发个全 0"，也用于唤醒对端）。
 * 不传参数 = 现在置上，由调用方再调一次关掉。
 *
 * 名字只能缩写成 brk：`break` 是 Lua 关键字，`serial.break(...)` 连语法都过不去。 */
static int m_brk(lua_State *L) {
    win_serial_handle h = lex_port(lex_vm(L));
    if (!h) return lex_no_port(L);
    int on = lua_isnoneornil(L, 1) ? 1 : lex_arg_on(L, 1);
    if (!win_serial_update_break_state(h, on ? TRUE : FALSE))
        return lex_io_fail(L, h, on ? "置 BREAK" : "清 BREAK");
    lua_pushboolean(L, 1);
    return 1;
}

/* -------------------------------------------------------------------------- */
/*  端口枚举（win_listports.h）                                                */
/* -------------------------------------------------------------------------- */
/* 返回数组：{ {name="COM3", description="USB-SERIAL CH340", id="USB\\VID_…",
 *            time=1765000000}, … }
 *
 * time 是**设备最近接入的 Unix 秒**（0 = 系统没给）。不直接给 FILETIME 的
 * 100ns 计数：那个值现在约 1.3e17，超过 double 能精确表示的 2^53，脚本里
 * 拿来比大小会莫名其妙地相等。默认按接入时间降序排（刚插上的排最前）。 */
static int m_ports(lua_State *L) {
    int sort = lua_isnoneornil(L, 1) ? 1 : (lua_toboolean(L, 1) ? 1 : 0);
    win_serial_port_list *list = win_serial_list_ports_get();
    if (!list) {
        lua_newtable(L);      /* 没有设备：给空表，别让调用方到处判 nil */
        return 1;
    }
    if (sort) win_serial_list_ports_sort(list);

    const unsigned long long epoch = 116444736000000000ull;   /* 1601-01-01 → 1970-01-01 */
    lua_createtable(L, (int)list->length, 0);
    for (size_t i = 0; i < list->length; i++) {
        const win_serial_port_info *it = list->items[i];
        if (!it) continue;
        lua_createtable(L, 0, 4);
        lua_pushstring(L, it->port_name ? it->port_name : "");
        lua_setfield(L, -2, "name");
        lua_pushstring(L, it->device_description ? it->device_description : "");
        lua_setfield(L, -2, "description");
        lua_pushstring(L, it->device_id ? it->device_id : "");
        lua_setfield(L, -2, "id");
        lua_Integer sec = 0;
        if (it->file_time >= epoch)
            sec = (lua_Integer)((it->file_time - epoch) / 10000000ull);
        lua_pushinteger(L, sec);
        lua_setfield(L, -2, "time");
        lua_rawseti(L, -2, (lua_Integer)i + 1);
    }
    win_serial_list_ports_free(list);
    return 1;
}

/* -------------------------------------------------------------------------- */
/*  主题通道（发布即动作）                                                      */
/* -------------------------------------------------------------------------- */

/* serial/tx：把发布的数据原样写出去。写不出去（串口没开/写失败）只报一句，
 * 不抛错——脚本可能在串口关着的时候发心跳，让它崩掉没有意义。serial.write()
 * 走的是同一个 lex_put，只是把结果交给调用方判断。 */
static void lex_pub_tx(lua_ext_vm *vm, lua_State *L, const char *topic, int narg) {
    (void)topic;
    if (narg < 1) return;
    size_t len = 0;
    char *data = lex_value_bytes(L, 1, &len);
    if (!data) return;
    if (len) {
        int n = lex_put(vm, data, len);
        if (n < 0) lex_print(vm, "serial/tx 写失败：串口未打开或写错误");
        else if ((size_t)n < len) lex_print(vm, "serial/tx 只写进去 %d/%d 字节", n, (int)len);
    }
    free(data);
}

static void lex_pub_rts_set(lua_ext_vm *vm, lua_State *L, const char *topic, int narg) {
    (void)topic;
    if (narg < 1 || !vm->host.rts_set) return;
    if (vm->host.rts_set(vm->host.user, lex_arg_on(L, 1)) < 0)
        lex_print(vm, "serial/rts/set 失败：串口未打开");
}

static int lex_get_rts(lua_ext_vm *vm, lua_State *L, const char *topic) {
    (void)topic;
    int on = vm->host.rts_get ? vm->host.rts_get(vm->host.user) : -1;
    lua_pushinteger(L, on < 0 ? 0 : on);
    return 1;
}

static void lex_pub_dtr_set(lua_ext_vm *vm, lua_State *L, const char *topic, int narg) {
    (void)topic;
    if (narg < 1 || !vm->host.dtr_set) return;
    if (vm->host.dtr_set(vm->host.user, lex_arg_on(L, 1)) < 0)
        lex_print(vm, "serial/dtr/set 失败：串口未打开");
}

static int lex_get_dtr(lua_ext_vm *vm, lua_State *L, const char *topic) {
    (void)topic;
    int on = vm->host.dtr_get ? vm->host.dtr_get(vm->host.user) : -1;
    lua_pushinteger(L, on < 0 ? 0 : on);
    return 1;
}

/* -------------------------------------------------------------------------- */
/*  注册                                                                       */
/* -------------------------------------------------------------------------- */

/* 每个函数都带一个上值（虚拟机），与 sys 模块的做法一致：lex_vm() 从
 * lua_upvalueindex(1) 取，不必再往 registry 里塞一份。 */
static void lex_set_fns(lua_State *L, int tidx, int upidx, const luaL_Reg *fns) {
    tidx = lua_absindex(L, tidx);
    upidx = lua_absindex(L, upidx);
    for (; fns->name; fns++) {
        lua_pushvalue(L, upidx);
        lua_pushcclosure(L, fns->func, 1);
        lua_setfield(L, tidx, fns->name);
    }
}

void lex_serial_register(lua_ext_vm *vm) {
    lex_bus_bind(vm, "serial/tx", lex_pub_tx, NULL);
    lex_bus_bind(vm, "serial/rts/set", lex_pub_rts_set, NULL);
    lex_bus_bind(vm, "serial/rts/get", NULL, lex_get_rts);
    lex_bus_bind(vm, "serial/dtr/set", lex_pub_dtr_set, NULL);
    lex_bus_bind(vm, "serial/dtr/get", NULL, lex_get_dtr);

    static const luaL_Reg k_fns[] = {
        /* 只读信息 */
        { "is_open", m_is_open },
        { "info", m_info },
        /* 线路参数 */
        { "baud", m_baud },
        { "data_bits", m_data_bits },
        { "parity", m_parity },
        { "stop_bits", m_stop_bits },
        { "timeout", m_timeout },
        { "flow", m_flow },
        { "buffer", m_buffer },
        { "xon", m_xon },
        /* 状态线与队列 */
        { "in_waiting", m_in_waiting },
        { "out_waiting", m_out_waiting },
        { "cts", m_cts },
        { "dsr", m_dsr },
        { "ri", m_ri },
        { "cd", m_cd },
        { "rts", m_rts },
        { "dtr", m_dtr },
        { "error", m_error },
        /* 动作 */
        { "write", m_write },
        { "clear", m_clear },
        { "brk", m_brk },
        /* 枚举 */
        { "ports", m_ports },
        { NULL, NULL }
    };

    lua_State *L = vm->L;
    lua_newtable(L);
    int t = lua_gettop(L);
    lua_pushlightuserdata(L, vm);          /* 上值：虚拟机 */
    int up = lua_gettop(L);
    lex_set_fns(L, t, up, k_fns);
    lua_pop(L, 1);                         /* 上值用完了 */

    lua_pushstring(L, vm->host.port_name ? vm->host.port_name : "");
    lua_setfield(L, t, "name");
    lua_pushliteral(L, "1.1");
    lua_setfield(L, t, "version");
    lua_setglobal(L, "serial");
}
