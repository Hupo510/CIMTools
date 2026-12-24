/** @file lua_sys.c
 *  @brief Lua 扩展的 sys 模块 + 消息总线（MQTT 风格的主题订阅/发布）。
 *
 *  脚本能看见的东西：
 *
 *      sys.publish(topic, data)      发布
 *      sys.subscribe(topic, func)    订阅，回调签名 func(topic, data)
 *      sys.request(topic[, ms])      取当前值（有就立刻返回，没有就等下一次发布；
 *                                    ms 是超时，省略 = 永久等，超时返回 nil）
 *      sys.task(func, ...)           建协程并立即启动
 *      sys.wait(ms)                  协程里等 ms 毫秒
 *
 *  为什么自己写调度：Lua 的 coroutine 只是"让出/恢复"，没有时间概念，也没有
 *  "等某个主题出现"的概念。这里用一个很小的任务表把它们补上——每个协程要么
 *  等时间（WAIT_MS），要么等主题（WAIT_TOPIC），界面每帧调 lua_ext_pump 推进。
 *  于是脚本永远跑在界面线程里，不占线程、不加锁，也不会把界面卡住：一次 pump
 *  最多跑 finite 次 resume，长时间的等待都挂在任务表里。
 *
 *  主题语义照 MQTT：
 *    - 主题是 '/' 分隔的多段字符串；
 *    - 订阅时可用 '+' 匹配一段、'#' 匹配剩余所有段（只能出现在末尾）；
 *    - 发布是"发完就忘"，但这里额外保留一份最新值，让 sys.request 能直接拿到
 *      （相当于 MQTT 的 retained message）。
 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lua.h"
#include "lauxlib.h"
#include "lualib.h"

#include "lua_ext_internal.h"

/* ==========================================================================*/
/*  〇、中断守卫                                                               */
/* ==========================================================================*/
/* 每 guard_count 条指令被解释器叫一次。这里只做一件事：问宿主还要不要继续，
 * 不要就抛错——错误会顺着 lua_pcall / lua_resume 的既有路径回到调用方，
 * 该清理的（任务表、错误串）都不用另写一套。
 *
 * 为什么用指令计数而不是 sys.wait 那种合作式让出：用户按 Ctrl+C 时脚本可能正
 * 卡在 `while true do end` 里，它不会主动让出，只有钩子能从外面把它掐断。
 *
 * 注意 allowhook：Lua 在钩子里把 allowhook 关掉，所以这里不能再触发钩子——
 * luaL_error 是 longjmp，不经过钩子，安全。 */
static void lex_guard_hook(lua_State *L, lua_Debug *ar) {
    (void)ar;
    lua_ext_vm *vm = *(lua_ext_vm **)lua_getextraspace(L);
    if (vm && vm->guard && !vm->guard(vm->guard_user))
        luaL_error(L, "脚本已被中断");
}

/* 给一个线程装上（或拆掉）守卫钩子。L 为 NULL 表示用虚拟机的主线程。 */
static void lex_guard_arm(lua_ext_vm *vm, lua_State *L) {
    if (!vm) return;
    if (!L) L = vm->L;
    if (!L) return;
    int count = vm->guard_count > 0 ? vm->guard_count : 2000;
    /* 回调为空时也留着钩子：拆掉再装要在"正在跑"的时刻动线程状态，
     * 而钩子里一次函数指针判空的开销小到测不出来。 */
    lua_sethook(L, lex_guard_hook, LUA_MASKCOUNT, count);
}

void lua_ext_set_guard(lua_ext_vm *vm, bool (*fn)(void *user), void *user, int count) {
    if (!vm) return;
    vm->guard = fn;
    vm->guard_user = user;
    vm->guard_count = count > 0 ? count : 2000;
    /* 主线程与所有活着的协程都要换（count 可能变了）。协程在 vm->tasks 里，
     * 之后新建的那些由 lex_guard_arm 单独装。 */
    lex_guard_arm(vm, vm->L);
    for (lex_task *t = vm->tasks; t; t = t->next) lex_guard_arm(vm, t->co);
}

/* ==========================================================================*/
/*  一、主题匹配                                                               */
/* ==========================================================================*/
/* MQTT 的两条通配规则，按段比较：
 *   '+' 匹配恰好一段（可以为空段，如 "a//c" 里的空）；
 *   '#' 匹配"本段及之后的所有段"，因此它必须独占最后一段；"a/#" 也匹配 "a"
 *       （零段），这是 MQTT 的约定，别写成"至少一段"。
 * 用段比较而不是逐字符扫，是因为 "+" 不能跨 '/' 匹配，"a/+" 匹配 "a/b" 而不匹配
 * "a/b/c"；逐字符写法很容易在这里出错。 */
bool lex_topic_match(const char *pattern, const char *topic) {
    const char *p = pattern;
    const char *t = topic;

    if (!p || !t) return false;
    for (;;) {
        const char *ps = p, *ts = t;
        while (*p && *p != '/') p++;
        while (*t && *t != '/') t++;
        size_t pl = (size_t)(p - ps), tl = (size_t)(t - ts);

        if (pl == 1 && ps[0] == '#') return true;          /* 剩下的全吃 */
        bool wild = (pl == 1 && ps[0] == '+');
        if (!wild && (pl != tl || memcmp(ps, ts, pl) != 0)) return false;

        if (*p == '/') p++;
        if (*t == '/') t++;
        if (!*p && !*t) return true;                        /* 两边同时结束 */
        if (!*p) return false;                              /* 主题更长 */
        if (!*t) return (*p == '#' && p[1] == 0);           /* 只剩 "a/#" 的 # */
    }
}

/* ==========================================================================*/
/*  二、总线：订阅表 / 缓存 / 主题处理者                                       */
/* ==========================================================================*/

void lex_bus_init(lua_ext_vm *vm) {
    vm->sub_count = 0;
    vm->retain_count = 0;
    vm->prov_count = 0;
}

void lex_bus_cleanup(lua_ext_vm *vm) {
    for (int i = 0; i < vm->retain_count; i++) {
        free(vm->retain[i].data);
        vm->retain[i].data = NULL;
    }
    vm->retain_count = 0;
    for (int i = 0; i < vm->sub_count; i++) {
        if (vm->subs[i].fn_ref != LUA_NOREF && vm->subs[i].fn_ref != LUA_REFNIL)
            luaL_unref(vm->L, LUA_REGISTRYINDEX, vm->subs[i].fn_ref);
    }
    vm->sub_count = 0;
}

void lex_bus_bind(lua_ext_vm *vm, const char *topic, lex_pub_fn pub, lex_get_fn get) {
    if (!topic || !topic[0] || vm->prov_count >= LEX_PROV_MAX) return;
    lex_prov *p = &vm->prov[vm->prov_count++];
    snprintf(p->topic, sizeof p->topic, "%s", topic);
    p->pub = pub;
    p->get = get;
}

static lex_prov *lex_prov_find(lua_ext_vm *vm, const char *topic) {
    for (int i = 0; i < vm->prov_count; i++)
        if (!strcmp(vm->prov[i].topic, topic)) return &vm->prov[i];
    return NULL;
}

/* 缓存一份最新值（retained）。同主题覆盖；满了就换掉最老的那条（表很小，
 * 顺序扫描足够）。 */
static void lex_retain_put(lua_ext_vm *vm, const char *topic, const char *data, size_t len) {
    lex_retain *slot = NULL;
    for (int i = 0; i < vm->retain_count; i++)
        if (!strcmp(vm->retain[i].topic, topic)) { slot = &vm->retain[i]; break; }
    if (!slot) {
        if (vm->retain_count < LEX_RETAIN_MAX) slot = &vm->retain[vm->retain_count++];
        else slot = &vm->retain[0];             /* 满了挤掉第一条，脚本不会因此崩 */
    }
    char *copy = malloc(len ? len : 1);
    if (!copy) return;
    if (len) memcpy(copy, data, len);
    free(slot->data);
    snprintf(slot->topic, sizeof slot->topic, "%s", topic);
    slot->data = copy;
    slot->len = len;
}

static const lex_retain *lex_retain_get(lua_ext_vm *vm, const char *topic) {
    for (int i = 0; i < vm->retain_count; i++)
        if (!strcmp(vm->retain[i].topic, topic)) return &vm->retain[i];
    /* 没有精确命中时退一步：拿第一个匹配通配的缓存。这样 sys.request("sensors/#")
     * 也能拿到刚发布过的 sensors/imu。 */
    for (int i = 0; i < vm->retain_count; i++)
        if (lex_topic_match(topic, vm->retain[i].topic)) return &vm->retain[i];
    return NULL;
}

/* ==========================================================================*/
/*  三、协程任务表                                                             */
/* ==========================================================================*/

static void lex_task_remove(lua_ext_vm *vm, lex_task *target) {
    lex_task **pp = &vm->tasks;
    while (*pp) {
        if (*pp == target) {
            *pp = target->next;
            if (target->value_ref != LUA_NOREF)
                luaL_unref(vm->L, LUA_REGISTRYINDEX, target->value_ref);
            if (target->value2_ref != LUA_NOREF)
                luaL_unref(vm->L, LUA_REGISTRYINDEX, target->value2_ref);
            luaL_unref(vm->L, LUA_REGISTRYINDEX, target->ref);
            free(target);
            vm->task_count--;
            return;
        }
        pp = &(*pp)->next;
    }
}

/* 把"还在后台跑着的东西"一次收干净：协程全丢、订阅全退、定时表清空。
 *
 * 为什么需要这个：守卫钩子是**按指令数**触发的，只对"正在算"的代码有效。
 * 一个 `while true do sys.wait(2000) print('x') end` 的脚本每次恢复只跑几十条
 * 指令就睡回去，钩子要攒好几秒才轮到——用户按 Ctrl+C 之后界面像是没反应。
 * 而这种脚本此刻并没有"正在跑的一段"，它就是一堆挂着的协程，直接丢掉即可，
 * 根本不必等它跑起来。
 *
 * 只能在虚拟机自己的线程里、且不在 resume 中的时刻调用（宿主通常在自己的
 * 循环里看到"该停"之后调）。
 *
 * 返回是否真的收掉了东西：宿主据此决定要不要打"已停止"（只有订阅、没有
 * 协程时 `lua_ext_alive` 是 false，但订阅确实被这一下清掉了，该说一声）。 */
bool lua_ext_stop_all(lua_ext_vm *vm) {
    if (!vm || !vm->L) return false;
    bool had = vm->task_count > 0 || vm->sub_count > 0;
    /* 先松开在途 HTTP / WebSocket / MQTT：任务马上要删，别让完成回调再碰它们。 */
    lex_http_stop_all(vm);
    lex_mqtt_stop_all(vm);
    while (vm->tasks) lex_task_remove(vm, vm->tasks);
    for (int i = 0; i < vm->sub_count; i++) {
        if (vm->subs[i].fn_ref != LUA_NOREF)
            luaL_unref(vm->L, LUA_REGISTRYINDEX, vm->subs[i].fn_ref);
        vm->subs[i].fn_ref = LUA_NOREF;
    }
    vm->sub_count = 0;
    vm->deadline = 0;
    return had;
}

static lex_task *lex_task_add(lua_ext_vm *vm, lua_State *co, int ref, int narg) {
    if (vm->task_count >= LEX_TASK_MAX) {
        luaL_unref(vm->L, LUA_REGISTRYINDEX, ref);
        lex_fail(vm, "协程数量已达上限（%d），这次 sys.task / 订阅回调被丢弃", LEX_TASK_MAX);
        return NULL;
    }
    lex_task *t = (lex_task *)calloc(1, sizeof *t);
    if (!t) {
        luaL_unref(vm->L, LUA_REGISTRYINDEX, ref);
        lex_fail(vm, "内存不足，创建协程失败");
        return NULL;
    }
    t->co = co;
    t->ref = ref;
    t->state = LEX_TASK_READY;
    t->narg = narg;
    t->value_ref = LUA_NOREF;
    t->value2_ref = LUA_NOREF;
    /* 尾插：调度顺序就是创建顺序，先建的任务先跑，脚本行为可预期 */
    lex_task **pp = &vm->tasks;
    while (*pp) pp = &(*pp)->next;
    *pp = t;
    vm->task_count++;
    return t;
}

/* 扫一遍任务表：到期的等待转成就绪，顺便算出下一个到期时刻。
 *
 * 两种等待都看 due：
 *   WAIT_MS     —— sys.wait，到点继续跑；
 *   WAIT_TOPIC  —— sys.request 带了超时，到点按"没等到"继续跑（不想给值，
 *                   resume 时实参个数为 0，脚本侧拿到 nil）。
 * WAIT_TOPIC 的 due == 0 表示"永久等"，它不算进 deadline——否则宿主会以为
 * 有个早就该醒的定时器，每帧被叫醒空转。
 *
 * WAIT_HTTP 不在这里处理：请求什么时候回来是网络说了算，预约不了。它的唤醒
 * 在完成回调里（见 lua_http.c 的 on_http_done），due 也不参与 deadline。 */
static void lex_task_refresh(lua_ext_vm *vm, uint64_t now_ms) {
    vm->deadline = 0;
    for (lex_task *t = vm->tasks; t; t = t->next) {
        if (t->state == LEX_TASK_WAIT_MS) {
            if (t->due <= now_ms) t->state = LEX_TASK_READY;
            else if (!vm->deadline || t->due < vm->deadline) vm->deadline = t->due;
        } else if (t->state == LEX_TASK_WAIT_TOPIC && t->due) {
            if (t->due <= now_ms) { t->due = 0; t->state = LEX_TASK_READY; }
            else if (!vm->deadline || t->due < vm->deadline) vm->deadline = t->due;
        } else if (t->state == LEX_TASK_WAIT_WS && t->due) {
            /* 到期转换在 lua_http.c 的 ws_expire_timeouts（需要投递 nil, "超时"），
             * 这里只把它算进下一次该醒的时刻。 */
            if (!vm->deadline || t->due < vm->deadline) vm->deadline = t->due;
        } else if (t->state == LEX_TASK_WAIT_MQTT && t->due) {
            /* 同理，MQTT 超时在 lua_mqtt.c 的 lex_mqtt_pump 里转 READY。 */
            if (!vm->deadline || t->due < vm->deadline) vm->deadline = t->due;
        }
    }
}

/* 把协程推进到下一次挂起（或结束）。挂起后的状态由 sys.wait / sys.request 写；
 * 返回后仍是 RUNNING 说明脚本自己调了 coroutine.yield —— 这种协程没人唤醒，
 * 直接判死并报一句，免得任务表里躺一个永远不动的僵尸。 */
static void lex_task_resume(lua_ext_vm *vm, lex_task *t) {
    lua_State *L = vm->L;
    lua_State *co = t->co;

    if (t->value_ref != LUA_NOREF) {
        /* LUA_REFNIL 表示"这个位置的值就是 nil"（http 失败时返回 nil, err）：
         * nil 在 registry 里没有实体，只能这样单独交代一句，不能指望
         * lua_rawgeti(LUA_REFNIL) 恰好取到 nil。 */
        if (t->value_ref == LUA_REFNIL) lua_pushnil(L);
        else lua_rawgeti(L, LUA_REGISTRYINDEX, t->value_ref);
        lua_xmove(L, co, 1);
        if (t->value_ref != LUA_REFNIL)
            luaL_unref(L, LUA_REGISTRYINDEX, t->value_ref);
        t->value_ref = LUA_NOREF;
        t->narg = 1;              /* 作为 yield 的返回值交回去 */
    }
    /* 第二个返回值：目前只有 http（失败时是 nil, err）。没有就不压，
     * narg 保持 1/0 —— 交回去的个数必须与实际压进去的一致。 */
    if (t->value2_ref != LUA_NOREF) {
        lua_rawgeti(L, LUA_REGISTRYINDEX, t->value2_ref);
        lua_xmove(L, co, 1);
        luaL_unref(L, LUA_REGISTRYINDEX, t->value2_ref);
        t->value2_ref = LUA_NOREF;
        t->narg = 2;
    }
    t->state = LEX_TASK_RUNNING;
    /* 存下外层正在跑的协程再恢复：resume 是可以嵌套的——任务里 sys.publish
     * 会立刻把订阅回调的协程推起来（见 lex_spawn_callback），回调跑完如果把
     * vm->running 直接置 NULL，外面那个任务就"失忆"了，紧接着的 sys.wait /
     * sys.request 会报"只能在任务里调用"，甚至把 yield 挂到别的协程上。 */
    lex_task *saved = vm->running;
    vm->running = t;

    int nres = 0;
    int st = lua_resume(co, L, t->narg, &nres);
    vm->running = saved;
    t->narg = 0;

    if (st == LUA_YIELD) {
        if (t->state == LEX_TASK_RUNNING) {
            lex_fail(vm, "协程直接 yield 了：请用 sys.wait / sys.request 挂起");
            t->state = LEX_TASK_DEAD;
        }
        return;
    }
    if (st != LUA_OK) {
        /* sys.exit 也是"抛错"，但它不是脚本错误：退出码/信息已经记在 vm 上，
         * 由宿主统一报告并收掉其它协程。这里只把任务标死，不能顺手报错。 */
        if (vm->exit_pending) {
            lua_settop(co, 0);
            t->state = LEX_TASK_DEAD;
            return;
        }
        const char *msg = lua_tostring(co, -1);
        lex_fail(vm, "脚本错误：%s", msg ? msg : "未知错误");
        lua_settop(co, 0);
    }
    t->state = LEX_TASK_DEAD;
}

/* 订阅回调：每次匹配的发布都开一个新协程来跑，而不是在主协程里直接调。
 * 这样回调里可以放心 sys.wait（等 100 ms 再回包这种用法），也不会因为回调
 * 的耗时把发布者卡住；代价是"回调何时跑完"是异步的，文档里写清楚。 */
static void lex_spawn_callback(lua_ext_vm *vm, int fn_ref, const char *topic,
                               const char *data, size_t len) {
    lua_State *L = vm->L;
    lua_State *co = lua_newthread(L);
    lex_guard_arm(vm, co);                     /* 中断守卫跟着协程走 */
    int ref = luaL_ref(L, LUA_REGISTRYINDEX);      /* 弹掉 thread，只留引用 */
    lua_rawgeti(L, LUA_REGISTRYINDEX, fn_ref);
    lua_xmove(L, co, 1);
    lua_pushlstring(co, topic, strlen(topic));
    lua_pushlstring(co, data, len);
    if (lex_task_add(vm, co, ref, 2)) {
        /* 立即推进一次：回调开头那段（多半是 sys.wait 之前的准备工作）当场跑完，
         * 用户看到的现象才像"订阅到了"。 */
        lex_task *t = vm->tasks;
        while (t && t->co != co) t = t->next;
        if (t) lex_task_resume(vm, t);
        if (t && t->state == LEX_TASK_DEAD) lex_task_remove(vm, t);
    }
}

/* 发布：① 主题处理者（serial/tx 这类"发布即动作"）；② 订阅回调；③ 唤醒
 * 等这个主题的 sys.request；④ 更新缓存。
 *
 * 顺序有讲究：处理者先跑，脚本 publish 完 serial/tx 时数据就已经写出去了，
 * 回调里再读串口状态看到的是新状态。 */
void lex_bus_publish(lua_ext_vm *vm, lua_State *L, const char *topic,
                     const char *data, size_t len, bool retain) {
    int top = lua_gettop(L);

    lex_prov *p = lex_prov_find(vm, topic);
    if (p && p->pub) {
        lua_settop(L, 0);
        lua_pushlstring(L, data, len);
        p->pub(vm, L, topic, 1);
        lua_settop(L, top);       /* 处理者不该留下垃圾，保险起见复位 */
    }

    for (int i = 0; i < vm->sub_count; i++) {
        if (lex_topic_match(vm->subs[i].topic, topic))
            lex_spawn_callback(vm, vm->subs[i].fn_ref, topic, data, len);
    }

    /* 等主题的 request：每个等待者都要一份独立的字符串（registry 引用）。
     * 等到了就把超时时刻清掉：task_refresh 不会再用它判超时。 */
    for (lex_task *t = vm->tasks; t; t = t->next) {
        if (t->state != LEX_TASK_WAIT_TOPIC) continue;
        if (!lex_topic_match(t->topic, topic)) continue;
        if (t->value_ref != LUA_NOREF) luaL_unref(L, LUA_REGISTRYINDEX, t->value_ref);
        lua_pushlstring(L, data, len);
        t->value_ref = luaL_ref(L, LUA_REGISTRYINDEX);
        t->due = 0;
        t->state = LEX_TASK_READY;
    }

    /* 有了处理者的主题（serial/tx、serial/rts/set…）不再缓存：它们的"值"就是
     * 一次动作，缓存下来只会让 sys.request("serial/tx") 返回上次发的数据。 */
    if (retain && !p) lex_retain_put(vm, topic, data, len);
}

/* ==========================================================================*/
/*  四、print / 错误输出                                                       */
/* ==========================================================================*/

void lex_print(lua_ext_vm *vm, const char *fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    size_t len = (size_t)n;
    if (len > sizeof buf - 2) len = sizeof buf - 2;   /* 截断也要留换行 */
    buf[len++] = '\n';
    if (vm->host.print) vm->host.print(vm->host.user, buf, len);
}

void lex_fail(lua_ext_vm *vm, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(vm->err, sizeof vm->err, fmt, ap);
    va_end(ap);
    vm->errors++;
    lex_print(vm, "%s", vm->err);
}

/* ==========================================================================*/
/*  五、Lua 侧的 sys 表                                                        */
/* ==========================================================================*/

static lua_ext_vm *lex_vm(lua_State *L) {
    return (lua_ext_vm *)lua_touserdata(L, lua_upvalueindex(1));
}

/* Lua 的 print：所有参数 tostring 后以空格分隔、末尾换行，交给宿主。
 * 用空格而不是标准 print 的 '\t'：日志视图把制表符展开得很宽，脚本里
 * print("a", b, "c") 会拉出一大片空白，读起来反而更费力。
 * 宿主把它当"接收数据"排版，所以"显示时间"开关对脚本输出同样有效。 */
static int lex_l_print(lua_State *L) {
    lua_ext_vm *vm = lex_vm(L);
    int n = lua_gettop(L);
    char buf[2048];
    size_t o = 0;

    for (int i = 1; i <= n; i++) {
        size_t len = 0;
        const char *s = luaL_tolstring(L, i, &len);   /* 会 push 一个字符串 */
        if (i > 1 && o + 1 < sizeof buf) buf[o++] = ' ';
        if (o + len > sizeof buf - 2) len = sizeof buf - 2 - o;
        memcpy(buf + o, s, len);
        o += len;
        lua_pop(L, 1);
    }
    buf[o++] = '\n';
    if (vm->host.print) vm->host.print(vm->host.user, buf, o);
    return 0;
}

/* Lua 的 sys.write：原样交给宿主，**不加空格、不补换行**。
 *
 * 存在的唯一理由就是画原地刷新的进度条：`print` 一定补 '\n'，而进度条靠
 * "\r" 回到行首重画，补了换行就变成"每步一行"，滚出一屏。参数规则同 print
 * （tostring 后直接连接），单次最多 2 KB——一次写一屏文字不属于这个接口。
 *
 * 终端把它写进输出缓冲，'\r' 由终端自己处理；串口页的日志视图按行排版，
 * '\r' 不会回到行首（那边没有"一行"的概念，只有一条条日志）。 */
static int lex_l_write(lua_State *L) {
    lua_ext_vm *vm = lex_vm(L);
    int n = lua_gettop(L);
    char buf[2048];
    size_t o = 0;

    for (int i = 1; i <= n && o < sizeof buf - 1; i++) {
        size_t len = 0;
        const char *s = luaL_tolstring(L, i, &len);   /* 会 push 一个字符串 */
        if (len > sizeof buf - 1 - o) len = sizeof buf - 1 - o;
        memcpy(buf + o, s, len);
        o += len;
        lua_pop(L, 1);
    }
    if (o && vm->host.print) vm->host.print(vm->host.user, buf, o);
    return 0;
}

/* publish / subscribe / request 三个入口共用同一套主题校验。
 * 少校验一处就是这个下场：主题被 snprintf 截断进 sub->topic / retain->topic，
 * 之后既匹配不上也不报错——用户只会看到"订阅了收不到"，而且完全无从排查。
 * 所以这里是"要么全通过，要么当场抛错"。 */
static const char *lex_check_topic(lua_State *L, int idx, const char *who) {
    const char *topic = luaL_checkstring(L, idx);
    /* luaL_error 是 longjmp，不会回来；MSVC 不知道这一点，所以给个 return NULL
     * 把"这里其实不返回"表达出来（写成 return luaL_error(...) 会报 C4047）。 */
    if (!topic[0]) {
        luaL_error(L, "%s：主题不能为空", who);
        return NULL;
    }
    if (strlen(topic) >= LEX_TOPIC_CAP) {
        luaL_error(L, "%s：主题太长（最多 %d 字节）", who, (int)(LEX_TOPIC_CAP - 1));
        return NULL;
    }
    return topic;
}

static int lex_l_publish(lua_State *L) {
    lua_ext_vm *vm = lex_vm(L);
    const char *topic = lex_check_topic(L, 1, "sys.publish");
    size_t len = 0;
    char *data = NULL;
    if (lua_gettop(L) >= 2) data = lex_value_bytes(L, 2, &len);
    if (!data) { lua_pushboolean(L, 0); return 1; }
    lex_bus_publish(vm, L, topic, data, len, true);
    free(data);
    lua_pushboolean(L, 1);
    return 1;
}

static int lex_l_subscribe(lua_State *L) {
    lua_ext_vm *vm = lex_vm(L);
    const char *topic = lex_check_topic(L, 1, "sys.subscribe");
    luaL_checktype(L, 2, LUA_TFUNCTION);
    if (vm->sub_count >= LEX_SUB_MAX)
        return luaL_error(L, "sys.subscribe：订阅数已达上限（%d）", LEX_SUB_MAX);

    lua_pushvalue(L, 2);
    int ref = luaL_ref(L, LUA_REGISTRYINDEX);
    lex_sub *s = &vm->subs[vm->sub_count++];
    snprintf(s->topic, sizeof s->topic, "%s", topic);
    s->fn_ref = ref;
    lua_pushboolean(L, 1);
    return 1;
}

static int lex_l_request(lua_State *L) {
    lua_ext_vm *vm = lex_vm(L);
    const char *topic = lex_check_topic(L, 1, "sys.request");
    /* 超时：省略或负数 = 永久等（老行为）；0 = 不等，没有就当场给 nil */
    lua_Integer ms = luaL_optinteger(L, 2, -1);

    /* ① 有处理者（serial/rts/get 这类）：当场取当前值，不用挂起 */
    lex_prov *p = lex_prov_find(vm, topic);
    if (p && p->get) {
        int n = p->get(vm, L, topic);
        if (n > 0) return n;          /* get 只 push 结果，栈下面的参数不影响 */
    }
    /* ② 有缓存：直接返回最近一次发布的值 */
    const lex_retain *r = lex_retain_get(vm, topic);
    if (r) {
        lua_pushlstring(L, r->data, r->len);
        return 1;
    }
    /* ③ 没值可给：在协程里就等下一次发布（或超时）；顶层没有"下一次"可等 */
    if (!vm->running || ms == 0) {
        lua_pushnil(L);
        return 1;
    }
    snprintf(vm->running->topic, sizeof vm->running->topic, "%s", topic);
    vm->running->state = LEX_TASK_WAIT_TOPIC;
    /* due == 0 表示永久等；>0 是超时时刻，到点由 lex_task_refresh 唤醒给 nil */
    vm->running->due = ms > 0 ? vm->now + (uint64_t)ms : 0;
    return lua_yield(L, 0);            /* 唤醒时发布的 data 作为返回值 */
}

static int lex_l_wait(lua_State *L) {
    lua_ext_vm *vm = lex_vm(L);
    lua_Integer ms = luaL_optinteger(L, 1, 0);
    if (!vm->running)
        return luaL_error(L, "sys.wait 只能在 sys.task 创建的任务或订阅回调里调用");
    if (ms < 0) ms = 0;
    vm->running->state = LEX_TASK_WAIT_MS;
    /* wait(0) 是"让出一帧"，不是"同一帧里立刻回来"：给个 1 ms 的下限，本帧后续
     * 的 pump 就不会再挑中它。写成 due = now 的话，`while true do ... sys.wait(0)
     * end` 会在同一帧里把 64 次 resume 预算全吃掉，同一帧后建的任务只能干等，
     * 调度退化成"后建的任务饿死"。 */
    vm->running->due = vm->now + (uint64_t)(ms > 0 ? ms : 1);
    return lua_yield(L, 0);
}

static int lex_l_task(lua_State *L) {
    lua_ext_vm *vm = lex_vm(L);
    int n = lua_gettop(L);
    luaL_checktype(L, 1, LUA_TFUNCTION);
    n--;                                        /* 函数后面才是参数 */

    lua_State *co = lua_newthread(L);
    lex_guard_arm(vm, co);                     /* 中断守卫跟着协程走 */
    int ref = luaL_ref(L, LUA_REGISTRYINDEX);   /* newthread 的返回值出栈 */
    lua_pushvalue(L, 1);
    for (int i = 2; i <= n + 1; i++) lua_pushvalue(L, i);
    lua_xmove(L, co, n + 1);                    /* 函数 + 参数一起搬过去 */

    lex_task *t = lex_task_add(vm, co, ref, n);
    if (t) {
        lex_task_resume(vm, t);                 /* "创建并启动"：当场跑到第一次挂起 */
        if (t->state == LEX_TASK_DEAD) lex_task_remove(vm, t);
    }
    return 0;
}

/* sys.exit(code)：结束当前脚本。
 *
 *   无参 / nil  → 退出码 0
 *   number      → 退出码取整数部分
 *   string      → 当错误信息报（退出码 1）
 *   其它类型    → tostring 之后当错误信息（与 print 的宽容一致）
 *
 * 真正干的事只有一件：抛一个 Lua 错误把当前这一段立刻掐断。**收尾交给宿主**
 * ——停掉其它协程、打印结果、清状态，全都不能在 resume 里做（从订阅回调里
 * exit 时正处在嵌套 resume 中，这时释放任务表就是 use-after-free）。 */
static int lex_l_exit(lua_State *L) {
    lua_ext_vm *vm = lex_vm(L);
    int code = 0;
    int t = lua_gettop(L) >= 1 ? lua_type(L, 1) : LUA_TNONE;
    vm->exit_msg[0] = 0;
    if (t == LUA_TSTRING) {
        snprintf(vm->exit_msg, sizeof vm->exit_msg, "%s", lua_tostring(L, 1));
        code = 1;
    } else if (t == LUA_TNUMBER) {
        code = (int)lua_tointeger(L, 1);
    } else if (t != LUA_TNONE && t != LUA_TNIL) {
        const char *s = luaL_tolstring(L, 1, NULL);   /* push 一份字符串 */
        snprintf(vm->exit_msg, sizeof vm->exit_msg, "%s", s ? s : "退出");
        code = 1;
    }
    vm->exit_code = code;
    vm->exit_pending = true;
    /* 用 lua_error 而不是 luaL_error：后者会加上 "文件:行:" 前缀，而这条消息
     * 只用来让 Lua 停下，宿主要看的是 vm->exit_msg。 */
    lua_pushliteral(L, "__lex_exit__");
    return lua_error(L);
}

static const luaL_Reg lex_sys_funcs[] = {
    { "publish",   lex_l_publish },
    { "subscribe", lex_l_subscribe },
    { "request",   lex_l_request },
    { "task",      lex_l_task },
    { "wait",      lex_l_wait },
    { "write",     lex_l_write },
    { "exit",      lex_l_exit },
    { NULL, NULL }
};

/* ==========================================================================*/
/*  六、虚拟机生命周期                                                         */
/* ==========================================================================*/

/* 把 Lua 值转成字节串。规则（文档里同步写）：
 *   string  → 原样（可以含 \0，串口二进制要用它）
 *   table   → 每个元素当字节（0..255）拼起来
 *   number / boolean / nil → tostring() 的文本
 * 返回 malloc 的缓冲，调用方 free。 */
char *lex_value_bytes(lua_State *L, int idx, size_t *len) {
    *len = 0;
    idx = lua_absindex(L, idx);

    if (lua_type(L, idx) == LUA_TTABLE) {
        size_t n = (size_t)lua_rawlen(L, idx);
        char *buf = (char *)malloc(n ? n : 1);
        if (!buf) return NULL;
        for (size_t i = 1; i <= n; i++) {
            lua_rawgeti(L, idx, (lua_Integer)i);
            buf[i - 1] = (char)(lua_tointeger(L, -1) & 0xFF);
            lua_pop(L, 1);
        }
        *len = n;
        return buf;
    }
    const char *s = luaL_tolstring(L, idx, len);   /* push 字符串 */
    char *buf = (char *)malloc(*len ? *len : 1);
    if (buf && *len) memcpy(buf, s, *len);
    lua_pop(L, 1);
    return buf;
}

lua_ext_vm *lua_ext_open(const lua_ext_host *host) {
    if (!host) return NULL;
    lua_ext_vm *vm = (lua_ext_vm *)calloc(1, sizeof *vm);
    if (!vm) return NULL;
    vm->host = *host;
    vm->L = luaL_newstate();
    if (!vm->L) { free(vm); return NULL; }
    /* 守卫钩子要从 lua_State 找回虚拟机，而钩子的签名只有 (L, ar)。
     * extraspace 是 Lua 给宿主预留的那块指针大小的空间，lua_newthread 会把它
     * 一起复制给新线程——所以在这里放一次，之后所有协程都认得自己的 vm。 */
    *(lua_ext_vm **)lua_getextraspace(vm->L) = vm;
    luaL_openlibs(vm->L);

    lex_bus_init(vm);

    /* print 覆盖成"交给宿主"：默认的 print 写 stdout，GUI 里根本看不到 */
    lua_pushlightuserdata(vm->L, vm);
    lua_pushcclosure(vm->L, lex_l_print, 1);
    lua_setglobal(vm->L, "print");

    /* sys 表 */
    lua_newtable(vm->L);
    lua_pushlightuserdata(vm->L, vm);
    luaL_setfuncs(vm->L, lex_sys_funcs, 1);
    /* sys.argv 先建空表：没有参数时也不该是 nil，脚本里 `#sys.argv` 和
     * `ipairs` 就不用先判空。跑脚本前 lua_ext_set_argv 会填它。 */
    lua_newtable(vm->L);
    lua_setfield(vm->L, -2, "argv");
    lua_setglobal(vm->L, "sys");

    lex_serial_register(vm);
    lex_bytes_register(vm);
    lex_json_register(vm);
    lex_regex_register(vm);
    lex_crypto_register(vm);
    lex_python_register(vm);
    lex_http_register(vm);
    lex_mqtt_register(vm);
    return vm;
}

void lua_ext_add_package_path(lua_ext_vm *vm, const char *entry) {
    if (!vm || !vm->L || !entry || !entry[0]) return;
    lua_State *L = vm->L;
    int top = lua_gettop(L);
    lua_getglobal(L, "package");
    if (!lua_istable(L, -1)) { lua_settop(L, top); return; }
    lua_getfield(L, -1, "path");              /* package, old */
    if (!lua_isstring(L, -1)) {
        lua_pop(L, 1);
        lua_pushliteral(L, "");
    }
    lua_pushstring(L, entry);                 /* package, old, entry */
    lua_pushliteral(L, ";");                  /* package, old, entry, ";" */
    lua_pushvalue(L, -3);                     /* package, old, entry, ";", old */
    lua_concat(L, 3);                         /* package, old, entry..";"..old */
    lua_replace(L, -2);                       /* package, old(combined) */
    lua_setfield(L, -2, "path");              /* package */
    lua_settop(L, top);
}

void lua_ext_close(lua_ext_vm *vm) {
    if (!vm) return;
    if (vm->L) {
        /* HTTP 必须先拆：客户端在途的请求里挂着指向任务的作业记录，free 的语义
         * 是"丢弃、不回调"，所以之后的 lex_task_remove 不会踩到已释放的堆。
         * 顺序反了就是 use-after-free（回调去写已经 free 掉的 lex_task）。 */
        lex_mqtt_shutdown(vm);
        lex_http_shutdown(vm);
        /* 再解掉任务与订阅（它们持有 registry 引用），最后关状态机 */
        while (vm->tasks) lex_task_remove(vm, vm->tasks);
        lex_bus_cleanup(vm);
        lua_close(vm->L);
        vm->L = NULL;
    }
    free(vm);
}

bool lua_ext_run(lua_ext_vm *vm, const char *chunkname, const char *src,
                 uint64_t now_ms, char *err, size_t errcap) {
    if (!vm || !vm->L) return false;
    /* 先把钟对好再跑：sys.task 的任务在顶层执行期间就会跑到第一次挂起，
     * sys.wait / sys.request 的到期时刻是从这里起算的（见 lua_ext.h）。 */
    vm->now = now_ms;
    int st = luaL_loadbufferx(vm->L, src, strlen(src),
                              chunkname && chunkname[0] ? chunkname : "=script", "t");
    if (st != LUA_OK) {
        const char *msg = lua_tostring(vm->L, -1);
        if (err && errcap) snprintf(err, errcap, "%s", msg ? msg : "编译失败");
        lua_settop(vm->L, 0);
        return false;
    }
    /* 顶层 chunk 跑起来这一段也要算"没结束"：脚本可能还没建协程，只有这个
     * 信号能回答"命令还在跑吗"（见 lua_ext_alive）。 */
    vm->in_run = true;
    st = lua_pcall(vm->L, 0, 0, 0);
    vm->in_run = false;
    if (st != LUA_OK) {
        /* sys.exit：码/信息在 vm->exit_pending 上，不是错误。返回 false 让宿主
         * 走"已退出"的分支（它看 exit_pending 决定打什么，不会当成脚本错误）。 */
        if (vm->exit_pending) {
            lua_settop(vm->L, 0);
            if (err && errcap) err[0] = 0;
            return false;
        }
        const char *msg = lua_tostring(vm->L, -1);
        if (err && errcap) snprintf(err, errcap, "%s", msg ? msg : "运行失败");
        lua_settop(vm->L, 0);
        return false;
    }
    lua_settop(vm->L, 0);
    return true;
}

int lua_ext_pump(lua_ext_vm *vm, uint64_t now_ms) {
    if (!vm || !vm->L) return 0;
    vm->now = now_ms;

    /* 先把已经回来的 HTTP 结果搬给等着的协程：这一步会把任务标成 READY，
     * 下面同一个 pump 里就能接着把它跑起来，结果不用多等一帧。
     * 放在 refresh 之前是因为 refresh 只认时间，与网络无关。 */
    lex_http_pump(vm);
    lex_mqtt_pump(vm);

    /* 到期的 sys.wait / sys.request 超时转成就绪；顺便算出下一个到期时刻 */
    lex_task_refresh(vm, now_ms);

    /* 每帧的 resume 次数封顶：脚本里写死循环（sys.wait(0) 的空转）也只是
     * 每帧占这 64 次，界面不会卡死；下一次 pump 接着跑。 */
    int ran = 0;
    int budget = 64;
    while (budget-- > 0) {
        lex_task *t = vm->tasks;
        while (t && t->state != LEX_TASK_READY) t = t->next;
        if (!t) break;
        lex_task_resume(vm, t);
        ran++;
        if (t->state == LEX_TASK_DEAD) lex_task_remove(vm, t);
        /* 到期表可能被新任务改变，重算一次，保证 next_due 准确 */
        lex_task_refresh(vm, now_ms);
    }
    return ran;
}

uint64_t lua_ext_next_due(const lua_ext_vm *vm) {
    return vm ? vm->deadline : 0;
}

bool lua_ext_alive(const lua_ext_vm *vm) {
    /* "还在跑"= 有没跑完的协程，或有在途的 HTTP 请求（后者一定对应一个
     * WAIT_HTTP 协程，留在这里是双重保险）。
     *
     * **订阅不算**：`sys.subscribe("serial/rx", f)` 之后脚本顶层就返回了，
     * 没有协程、没有正在执行的函数——按"脚本是否结束"的标准它就是结束了。
     * 订阅只是留了个回调，把它算成"运行中"会让终端永远解锁不了输入
     * （见 lua_ext_subscribed：那是另一条信息，不能混进来）。 */
    if (!vm) return false;
    return vm->in_run || vm->task_count > 0 || vm->http_busy > 0 || vm->mq_busy > 0;
}

bool lua_ext_subscribed(const lua_ext_vm *vm) {
    return vm && vm->sub_count > 0;
}

/* ---- 命令行参数 ---- */

void lua_ext_set_argv(lua_ext_vm *vm, int argc, const char *const *argv) {
    if (!vm || !vm->L) return;
    lua_State *L = vm->L;
    int top = lua_gettop(L);
    lua_getglobal(L, "sys");
    if (!lua_istable(L, -1)) { lua_settop(L, top); return; }
    lua_newtable(L);
    for (int i = 0; i < argc; i++) {
        const char *s = argv && argv[i] ? argv[i] : "";
        lua_pushstring(L, s);
        lua_rawseti(L, -2, i + 1);
    }
    /* 顺手挂一个零基视图？不加：两种下标并存只会让脚本更难读。Lua 下标从 1
     * 起，顺序与 Python 的 argv 一致（[1] 脚本名，[2..] 参数）。 */
    lua_setfield(L, -2, "argv");
    lua_settop(L, top);
}

bool lua_ext_exit_pending(const lua_ext_vm *vm) { return vm && vm->exit_pending; }
int lua_ext_exit_code(const lua_ext_vm *vm) { return vm ? vm->exit_code : 0; }
const char *lua_ext_exit_message(const lua_ext_vm *vm) { return vm ? vm->exit_msg : ""; }

void lua_ext_clear_exit(lua_ext_vm *vm) {
    if (!vm) return;
    vm->exit_pending = false;
    vm->exit_code = 0;
    vm->exit_msg[0] = 0;
}

void lua_ext_feed_rx(lua_ext_vm *vm, const char *data, size_t len) {
    if (!vm || !vm->L || !len) return;
    /* 不缓存：串口数据是流，留"最后一帧"没有意义，还会把内存吃掉 */
    lex_bus_publish(vm, vm->L, "serial/rx", data, len, false);
}

const char *lua_ext_last_error(const lua_ext_vm *vm) {
    return vm ? vm->err : "";
}

void lua_ext_clear_error(lua_ext_vm *vm) {
    if (vm) vm->err[0] = 0;
}
