/** @file lua_serial.c
 *  @brief 串口主题通道：把一路串口包装成几个 MQTT 主题。
 *
 *      serial/tx         发布 = 往串口写（只写）
 *      serial/rx         串口收到的数据，由宿主投递进来（只读，订阅它）
 *      serial/rts/set    publish 1/0 改 RTS
 *      serial/rts/get    request 取当前 RTS
 *      serial/dtr/set    publish 1/0 改 DTR
 *      serial/dtr/get    request 取当前 DTR
 *
 *  这一层只做"翻译"：主题里的动作换成宿主提供的五个函数（lua_ext_host）。
 *  串口收包线程永远不进来——rx 是界面线程在 lua_ext_feed_rx 里投的，所以这里
 *  所有代码都在界面线程，和 Lua 虚拟机同一个执行者。
 */
#include <stdlib.h>
#include <string.h>

#include "lua.h"
#include "lauxlib.h"

#include "lua_ext_internal.h"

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

/* serial/tx：把发布的数据原样写出去。字符串按字节写（可以含 \0），字节数组
 * table 也支持；写不出去（串口没开/写失败）只报一句，不抛错——脚本可能在
 * 串口关着的时候发心跳，让它崩掉没有意义。 */
static void lex_pub_tx(lua_ext_vm *vm, lua_State *L, const char *topic, int narg) {
    (void)topic;
    if (narg < 1) return;
    size_t len = 0;
    char *data = lex_value_bytes(L, 1, &len);
    if (!data) return;
    if (len && vm->host.write) {
        int n = vm->host.write(vm->host.user, data, len);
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

void lex_serial_register(lua_ext_vm *vm) {
    lex_bus_bind(vm, "serial/tx", lex_pub_tx, NULL);
    lex_bus_bind(vm, "serial/rts/set", lex_pub_rts_set, NULL);
    lex_bus_bind(vm, "serial/rts/get", NULL, lex_get_rts);
    lex_bus_bind(vm, "serial/dtr/set", lex_pub_dtr_set, NULL);
    lex_bus_bind(vm, "serial/dtr/get", NULL, lex_get_dtr);

    /* serial 表：只放只读信息，动作一律走主题（sys.publish / sys.request）。
     * 不做 serial.write() 这类"第二个入口"，免得同一件事有两条路。 */
    lua_State *L = vm->L;
    lua_newtable(L);
    lua_pushstring(L, vm->host.port_name ? vm->host.port_name : "");
    lua_setfield(L, -2, "name");
    lua_pushliteral(L, "1.0");
    lua_setfield(L, -2, "version");
    lua_setglobal(L, "serial");
}
