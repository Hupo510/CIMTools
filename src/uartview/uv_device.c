/* ============================================================================
 *  uv_device.c —— 设备枚举与插拔
 * ----------------------------------------------------------------------------
 *  串口列表的重查、按设备实例 ID 增量增删、等设备插回来（wait_insert）、
 *  系统设备通知的回调，以及主页 / 状态栏两个设备下拉的候选表。
 * ----------------------------------------------------------------------------
 *  页面结构与常量见 uartview_internal.h。
 * ============================================================================*/

#include "uartview_internal.h"

/* ------------------------------------------------------------------------ */
/* 设备枚举                                                                  */
/* ------------------------------------------------------------------------ */

void uv_refresh_ports(uv_page *p, bool announce) {
    char keep[UV_PORT_NAME_CAP] = "";
    if (p->ports && p->setup_port >= 0 && (size_t)p->setup_port < p->ports->length) {
        const char *name = p->ports->items[p->setup_port]->port_name;
        if (name) snprintf(keep, sizeof keep, "%s", name);
    }
    /* 还没有选中项（刚启动）时优先选上次打开过的设备：用户上次用的那个口
     * 往往这次还要用，省得每次都在列表里找。它不在了就退回最前面的一台。 */
    if (!keep[0]) snprintf(keep, sizeof keep, "%s", cim_config_last_port());

    win_serial_list_ports_free(p->ports);
    p->ports = win_serial_list_ports_get();
    if (p->ports) win_serial_list_ports_sort(p->ports);

    int selected = uv_find_port_name(p, keep);
    if (selected < 0 && p->ports && p->ports->length) selected = 0;
    p->setup_port = selected;

    if (announce) {
        uv_msg(p, "设备列表已刷新：%llu 个串口",
               (unsigned long long)(p->ports ? p->ports->length : 0));
    }
}

/* ------------------------------------------------------------------------ */
/* 设备通知：插拔即时增删，平时不轮询                                        */
/* ------------------------------------------------------------------------ */
/* 列表里按设备实例 ID 找一台。两侧都做过大写规范化（见 win_listports.c 与
 * win_devnotify.c），所以直接比较字符串。 */
int uv_find_port_id(const uv_page *p, const char *device_id) {
    if (!p->ports || !device_id || !device_id[0]) return -1;
    for (size_t i = 0; i < p->ports->length; i++) {
        const win_serial_port_info *item = p->ports->items[i];
        if (item && item->device_id && !strcmp(item->device_id, device_id)) return (int)i;
    }
    return -1;
}

/* 从列表里摘掉一项并释放。设备数是个位数，前移比维护链表省事。 */
void uv_ports_remove_at(uv_page *p, int index) {
    if (!p->ports || index < 0 || (size_t)index >= p->ports->length) return;
    win_serial_port_info *item = p->ports->items[index];
    for (size_t i = (size_t)index; i + 1 < p->ports->length; i++)
        p->ports->items[i] = p->ports->items[i + 1];
    p->ports->length--;
    p->ports->items[p->ports->length] = NULL;
    win_serial_port_info_free(item);
}

/* 让选中项落在 name 上。增删都会挪下标，不能继续用旧下标——那是另一台设备。 */
void uv_ports_reselect(uv_page *p, const char *name) {
    int selected = uv_find_port_name(p, name);
    if (selected < 0 && p->ports && p->ports->length) selected = 0;
    p->setup_port = selected;
}

/* 等重插的那一路回来了：按实例 ID 认人，名字换成新的（重插可能换 COM 号）后
 * 自动打开。打不开就留在等待态——原因已经写进日志并弹了轻提示，设备下次再
 * 插进来还会再试。 */
void uv_wait_resume(cui_ctx *ui, uv_page *p, const char *device_id,
                           const char *name, const char *desc) {
    if (!name || !name[0]) return;
    for (int i = 0; i < UV_MAX_PORTS; i++) {
        uv_port *a = &p->slots[i];
        if (!a->used || !a->wait_insert) continue;
        /* 认人优先用设备实例 ID；老记录里没有 ID（理论上不会有）才退回端口名 */
        bool same = a->wait_id[0] && device_id && device_id[0]
                        ? !strcmp(a->wait_id, device_id)
                        : !strcmp(a->name, name);
        if (!same) continue;

        const char *d = desc ? desc : "";
        if (strcmp(a->name, name) || strcmp(a->description, d)) {
            snprintf(a->name, sizeof a->name, "%s", name);
            snprintf(a->description, sizeof a->description, "%s", d);
            uv_port_title(a);
        }
        if (!uv_port_open_serial(ui, p, a)) return;

        uv_wait_cancel(a);
        char line[64];
        uv_format_line(&a->baud, a->data_bits_index, a->stop_bits_index, a->parity_index,
                       line, sizeof line);
        uv_msg_at(p, a->slot, "已自动重新连接 %s @ %s", a->name, line);
        uv_evt(a, UV_LVL_INFO, UV_CAT_PORT, "设备重新接入，已自动重连 @ %s", line);
        if (ui) {
            /* 与"设备被拔除"同一个版式：第一行 设备 + 结果，第二行 眼下的连接参数 */
            char label[104], title[128], detail[80];
            uv_port_label(a->name, a->description, label, sizeof label);
            snprintf(title, sizeof title, "%s 已重新接入", label);
            snprintf(detail, sizeof detail, "已自动连接 %s", line);
            cui_toast(ui, title, .description = detail,
                      .tone = CUI_TONE_SUCCESS, .duration = 6);
        }
    }
}

/* 整表重查之后（睡眠唤醒）再扫一遍：睡着时的插拔不会补发通知，等待中的那几路
 * 可能已经回来了。 */
void uv_wait_resume_scan(cui_ctx *ui, uv_page *p) {
    if (!p->ports) return;
    for (size_t i = 0; i < p->ports->length; i++) {
        const win_serial_port_info *it = p->ports->items[i];
        if (!it || !it->port_name) continue;
        uv_wait_resume(ui, p, it->device_id, it->port_name, it->device_description);
    }
}

void uartview_page_device_changed(uv_page *p, bool arrived, const char *device_id) {
    if (!p || !device_id || !device_id[0]) return;

    /* 选中项按名字记住：后面无论插入还是删除，都把选中的那台找回来 */
    char keep[UV_PORT_NAME_CAP] = "";
    if (p->ports && p->setup_port >= 0 && (size_t)p->setup_port < p->ports->length)
        snprintf(keep, sizeof keep, "%s", p->ports->items[p->setup_port]->port_name);

    int at = uv_find_port_id(p, device_id);
    char name[UV_PORT_NAME_CAP] = "";
    char desc[UV_PORT_DESC_CAP] = "";

    if (arrived) {
        /* 实例 ID → 端口名/描述：只查这一台，不重枚举整张表。查询失败说明它不是
         * 串口（U 盘、打印机、网卡…），与这一页无关，静默忽略。 */
        win_serial_port_info *info = win_serial_port_info_from_id(device_id);
        if (!info) return;
        if (info->port_name) snprintf(name, sizeof name, "%s", info->port_name);
        if (info->device_description) snprintf(desc, sizeof desc, "%s", info->device_description);
        uint64_t file_time = info->file_time;
        win_serial_port_info_free(info);
        if (!name[0]) return;

        /* 同一台设备重新接入可能换了 COM 号：旧项作废，再按新的到达时间排序 */
        if (at >= 0) uv_ports_remove_at(p, at);
        p->ports = win_serial_list_ports_append(p->ports, name, desc, device_id, file_time);
        if (p->ports) win_serial_list_ports_sort(p->ports);
        uv_ports_reselect(p, keep);
        /* 列表里原本没有才是"新接入"；重新接入（换了端口号）也报，因为用户看到的
         * 端口号变了 */
        uv_msg(p, at < 0 ? "已接入 %s" : "%s 已重新接入", name);
        /* 等重插的那一路：同一台设备回来了就自动接上，失败会自己写日志与轻提示 */
        uv_wait_resume(p->dev_app ? cui_app_ui(p->dev_app) : NULL, p, device_id, name, desc);
    } else {
        if (at < 0) return;               /* 不在列表里：本来就不显示它 */
        const win_serial_port_info *item = p->ports->items[at];
        if (item->port_name) snprintf(name, sizeof name, "%s", item->port_name);
        uv_ports_remove_at(p, at);
        uv_ports_reselect(p, keep);
        if (!name[0]) return;

        int slot = uv_find_slot(p, name);
        if (slot < 0) {
            uv_msg(p, "%s 已移除", name);
            return;
        }

        uv_port *a = &p->slots[slot];
        /* 轻提示标题、状态栏都放不下完整描述：截到 104 字节，留出"… 设备被拔除" */
        char label[104];
        uv_port_label(a->name, a->description, label, sizeof label);
        bool was_open = a->serial != NULL;
        if (was_open) {
            /* 打开着的那一路：句柄已经没用了（再读只会是错误），收掉线程与句柄，
             * 面板、日志、参数都留着，进入"等它插回来"的状态。 */
            uv_port_stop_serial(a);
            uv_wait_begin(a, device_id);

            /* 消息回调在帧与帧之间执行，ui 可以正常用（没有正在构建的帧）。
             * 两条轻提示（拔掉 / 插回来）用同一个版式：第一行"哪个设备 + 怎么了"，
             * 第二行是下一步。不给时间戳——它只是让两条提示长得不一样，而"什么时候
             * 拔的"对用户没有用（日志里有每一路自己的时间）。 */
            cui_ctx *ui = p->dev_app ? cui_app_ui(p->dev_app) : NULL;
            if (ui) {
                char title[128];
                snprintf(title, sizeof title, "%s 设备被拔除", label);
                cui_toast(ui, title, .description = "等待设备重新插入，插入后自动重连",
                          .tone = CUI_TONE_WARNING, .duration = 6);
            }
        }
        uv_msg(p, was_open ? "%s 已拔除，等待重新插入" : "%s 已移除", label);
        if (was_open)
            uv_evt(a, UV_LVL_WARN, UV_CAT_PORT,
                   "%s 已拔除：句柄已释放，等待同一设备重新插入", label);
    }
}

/* 窗口消息回调：只挑串口的到达/移除，其余原样交回后端。 */
bool uv_device_msg(void *user, unsigned int msg, uintptr_t wp, uintptr_t lp, intptr_t *result) {
    uv_page *p = (uv_page *)user;
    (void)result;
    if (!p) return false;
    if (msg == WM_DEVICECHANGE) {
        if (wp == DBT_DEVICEARRIVAL || wp == DBT_DEVICEREMOVECOMPLETE) {
            const char *id = win_serial_device_id_from_notify((LPARAM)lp);
            if (id && id[0]) uartview_page_device_changed(p, wp == DBT_DEVICEARRIVAL, id);
            /* 列表和状态栏都变了：让这一帧之后立刻再出一帧。设备插拔经常发生在
             * 窗口闲着（没有输入、没有动画）的时候，不主动请求就只在下次鼠标
             * 移动时才看见变化。 */
            if (p->dev_app) cui_request_redraw(cui_app_ui(p->dev_app));
        }
        /* 插拔消息对界面没有别的含义，吃掉；注意返回 true 时 result 为 0，与
         * DefWindowProc 对该消息的返回值一致 */
        return true;
    }
    if (msg == WM_POWERBROADCAST) {
        /* 睡眠期间的插拔不会被补发，醒后整表重查一次（下一帧，不在这里枚举：
         * 消息回调保持最短，且枚举结果由帧内的代码统一使用）。 */
        p->ports_stale = true;
        return false;                     /* 电源消息继续交给系统默认处理 */
    }
    return false;
}

void uartview_page_watch_devices(uv_page *p, cui_app *app) {
    if (!p || !app) return;
    p->dev_app = app;
    if (!p->dev_notify) {
        HWND hwnd = (HWND)cui_app_native_window(app);
        if (hwnd) p->dev_notify = win_serial_register_device_notify(hwnd);
        /* 注册失败不致命：主页还有刷新按钮，启动时也枚举过一次 */
    }
    /* 消息回调无论通知句柄是否拿到都登记：WM_POWERBROADCAST 只置一位标记，不依赖
     * 设备句柄。重复登记同一回调在 CUI 里是幂等的。 */
    cui_app_register_msg(app, WM_DEVICECHANGE, uv_device_msg, p);
    cui_app_register_msg(app, WM_POWERBROADCAST, uv_device_msg, p);
}

void uartview_page_unwatch_devices(uv_page *p, cui_app *app) {
    if (!p || !app) return;
    cui_app_unregister_msg(app, WM_DEVICECHANGE, uv_device_msg);
    cui_app_unregister_msg(app, WM_POWERBROADCAST, uv_device_msg);
    if (p->dev_notify) {
        win_serial_unregister_device_notify(p->dev_notify);
        p->dev_notify = NULL;
    }
    p->dev_app = NULL;
}

/* 主页卡片上的候选列表，文字是 "COM3:设备描述"：设备一多，光看端口号分不清
 * 是哪个设备，描述跟在冒号后面。当前打开的设备如果已经拔掉，仍然放在最前面：
 * 否则下拉会显示成别的端口，看着像悄悄换过设备。 */
int uv_port_choices(uv_page *p, const uv_port *a) {
    int n = 0;
    p->choice_index = -1;
    if (p->ports) {
        for (size_t i = 0; i < p->ports->length && n < UV_PORT_CHOICE_CAP - 1; i++) {
            const win_serial_port_info *item = p->ports->items[i];
            const char *name = item ? item->port_name : NULL;
            if (!name) continue;
            const char *desc = item->device_description;
            if (desc && desc[0])
                snprintf(p->choice_text[n], sizeof p->choice_text[n], "%s:%s", name, desc);
            else
                snprintf(p->choice_text[n], sizeof p->choice_text[n], "%s", name);
            p->choices[n] = p->choice_text[n];
            if (a && !strcmp(name, a->name)) p->choice_index = n;
            n++;
        }
    }
    if (a && p->choice_index < 0) {
        /* 拔掉的设备放在最前面。文字借最后一格缓冲：那一格不参与枚举
         * （循环只用到 UV_PORT_CHOICE_CAP - 1） */
        memmove(p->choices + 1, p->choices, sizeof p->choices[0] * (size_t)n);
        char *text = p->choice_text[UV_PORT_CHOICE_CAP - 1];
        if (a->description[0]) snprintf(text, sizeof p->choice_text[0], "%s:%s", a->name, a->description);
        else snprintf(text, sizeof p->choice_text[0], "%s", a->name);
        p->choices[0] = text;
        p->choice_index = 0;
        n++;
    }
    return n;
}

/* 从 "COM3:设备描述" 里取出端口号。冒号是固定分隔符，没有冒号就是整串。 */
void uv_choice_port_name(const char *choice, char *out, size_t cap) {
    size_t i = 0;
    if (!choice) { out[0] = 0; return; }
    while (choice[i] && choice[i] != ':' && i + 1 < cap) { out[i] = choice[i]; i++; }
    out[i] = 0;
}

/* 状态栏那一格用的候选：与主页卡片同格式（"COM3:设备描述"），切换时按冒号取
 * 端口号。当前打开的设备如果已经拔掉，同样放在最前面，免得看起来像悄悄换了端口。 */
int uv_bar_choices(uv_page *p, const uv_port *a) {
    int n = 0;
    p->bar_index = -1;
    if (p->ports) {
        for (size_t i = 0; i < p->ports->length && n < UV_PORT_CHOICE_CAP - 1; i++) {
            const win_serial_port_info *item = p->ports->items[i];
            const char *name = item ? item->port_name : NULL;
            if (!name) continue;
            const char *desc = item->device_description;
            if (desc && desc[0])
                snprintf(p->bar_text[n], sizeof p->bar_text[n], "%s:%s", name, desc);
            else
                snprintf(p->bar_text[n], sizeof p->bar_text[n], "%s", name);
            p->bar_choices[n] = p->bar_text[n];
            if (a && !strcmp(name, a->name)) p->bar_index = n;
            n++;
        }
    }
    if (a && p->bar_index < 0) {
        /* 拔掉的设备放在最前面。文字借最后一格缓冲：那一格不参与枚举 */
        memmove(p->bar_choices + 1, p->bar_choices, sizeof p->bar_choices[0] * (size_t)n);
        char *text = p->bar_text[UV_PORT_CHOICE_CAP - 1];
        if (a->description[0]) snprintf(text, sizeof p->bar_text[0], "%s:%s", a->name, a->description);
        else snprintf(text, sizeof p->bar_text[0], "%s", a->name);
        p->bar_choices[0] = text;
        p->bar_index = 0;
        n++;
    }
    return n;
}
