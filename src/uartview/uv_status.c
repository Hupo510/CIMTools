/* ============================================================================
 *  uv_status.c —— 底部状态栏
 * ----------------------------------------------------------------------------
 *  状态栏左边是当前这一路串口的设备与参数（就地可改），分隔线右边是日志
 *  视图自己的状态（格式切换、清理、字节 / 行数 / 丢弃），主页上则是首页
 *  状态栏。
 * ----------------------------------------------------------------------------
 *  页面结构与常量见 uartview_internal.h。
 * ============================================================================*/

#include "uartview_internal.h"

/* ------------------------------------------------------------------------ */
/* 状态栏                                                                    */
/* ------------------------------------------------------------------------ */

/* 左边：这一路串口的设备与参数，就地可改。每格前面带一行小字说明它是什么：
 * 状态栏比表单矮，标签比悬停提示更直接。 */
void uv_status_config(cui_ctx *ui, uv_page *p, uv_port *a) {
    int n = uv_bar_choices(p, a);
    /* 串口这一路的状态：只松/接句柄，面板、日志、参数都留着。
     * 三态电源开关：
     *   已打开  开：轨道绿、滑块靠右（点它 = 关闭串口）
     *   待插入  开的样子，但滑块停在正中、变成三个点（打开着被拔掉，等同一台设备
     *           回来；点它 = 放弃等待，落到关闭态）
     *   已关闭  关：轨道灰、滑块靠左（点它 = 打开串口）
     * id 是固定的 "uart.bar.power"：文字变、状态变，动画与悬停底都不会跟着丢。 */
    {
        cui_status_power_state st = a->serial ? CUI_STATUS_POWER_ON
                                   : a->wait_insert ? CUI_STATUS_POWER_WAIT
                                                    : CUI_STATUS_POWER_OFF;
        const char *word = st == CUI_STATUS_POWER_ON   ? "已打开"
                         : st == CUI_STATUS_POWER_WAIT ? "待插入"
                                                       : "已关闭";
        const char *tip = st == CUI_STATUS_POWER_ON   ? "关闭串口"
                        : st == CUI_STATUS_POWER_WAIT ? "设备已拔除，等待同一台设备重新插入；点击放弃等待"
                                                      : "打开串口";
        if (cui_status_bar_power(ui, "uart.bar.power", word, &st, .tooltip = tip)) {
            if (a->wait_insert) {
                /* 串口本来就断了，这一下只是"不再等了"：面板与日志原样保留 */
                uv_wait_cancel(a);
                uv_msg_at(p, a->slot, "已放弃等待 %s 重新插入", a->name);
                uv_evt(a, UV_LVL_INFO, UV_CAT_PORT, "放弃等待 %s 重新插入", a->name);
            } else {
                uv_port_toggle_power(ui, p, a, st == CUI_STATUS_POWER_ON);
            }
        }
    }

    int sel = p->bar_index < 0 ? 0 : p->bar_index;
    /* 和主页卡片同格式（"COM4:设备描述"），所以这一格要比只写端口号时宽：
     * 描述长的时候仍会被省略号截断，但"COM4:USB-Enhanc…"已经能分清是哪个设备。
     * 栏真的放不下时由宽度预算整条省掉，不会挤掉后面的格。 */
    if (cui_status_bar_select(ui, "uart.bar.port", p->bar_choices, n, &sel,
                              .label = "串口:", .width = 128,
                              .tooltip = a->description[0] ? a->description : a->name)) {
        if (sel >= 0 && sel < n) {
            /* 候选写的是 "COM3:设备描述"，切换只认冒号前面那截 */
            char name[UV_PORT_NAME_CAP];
            uv_choice_port_name(p->bar_choices[sel], name, sizeof name);
            uv_switch_port(ui, p, a, name);
        }
    }

    {
        int idx = uv_baud_find(uv_baud_rate(&a->baud));
        if (idx < 0) idx = uv_baud_intern(uv_baud_rate(&a->baud));
        const char *items[UV_BAUD_POOL_MAX];
        int bn = uv_baud_items_build(items);
        if (cui_status_bar_select(ui, "uart.bar.baud", items, bn, &idx, .label = "波特率:",
                                  .editable = true, .custom_label = "自定义…",
                                  .custom_value = a->baud.text,
                                  .custom_value_cap = sizeof a->baud.text,
                                  .custom_check = uv_baud_check,
                                  .custom_error = UV_BAUD_ERROR,
                                  .tooltip = "下拉选常用值；双击可直接输入自定义波特率")) {
            /* 自定义值同样按大小插回候选表，展开时它就在该在的位置上 */
            if (idx >= 0 && idx < bn) a->baud.rate = atoi(items[idx]);
            else if (a->baud.text[0]) a->baud.rate = atoi(a->baud.text);
            if (a->baud.rate > 0) uv_baud_intern(a->baud.rate);
            uv_apply_param(p, a, UV_PARAM_BAUD);
        }
    }

    /* 数据位 / 停止位 / 校验位合成一格：一行塞三个下拉太挤，而这三项总是一起调。
     * 点开是一张浮层，每项一行、各一排选项，改完一项还能接着改下一项。 */
    {
        static const char *const names[3] = { "数据位", "停止位", "校验位" };
        static const char *const *const groups[3] = { k_data_bits, k_stop_bits, k_parities };
        const int counts[3] = {
            (int)(sizeof k_data_bits / sizeof k_data_bits[0]),
            (int)(sizeof k_stop_bits / sizeof k_stop_bits[0]),
            (int)(sizeof k_parities / sizeof k_parities[0])
        };
        int *vals[3] = { &a->data_bits_index, &a->stop_bits_index, &a->parity_index };
        int db = a->data_bits_index, sb = a->stop_bits_index, par = a->parity_index;
        /* 提示里把那三项读全（"8 数据位、1 停止位、无校验"）：触发器上只有
         * "8,1,无"三个数字，悬停能补上单位就不必点开浮层去确认 */
        int di = a->data_bits_index, si = a->stop_bits_index, pi = a->parity_index;
        if (di < 0 || di >= (int)(sizeof k_data_bits / sizeof k_data_bits[0])) di = 3;
        if (si < 0 || si >= (int)(sizeof k_stop_bits / sizeof k_stop_bits[0])) si = 0;
        if (pi < 0 || pi >= (int)(sizeof k_parities / sizeof k_parities[0])) pi = 0;
        snprintf(p->stat[8], sizeof p->stat[8], "%s数据位、%s停止位、%s校验",
                 k_data_bits[di], k_stop_bits[si], k_parities[pi]);

        /* 宽度按内容走：校验位选“标记”时这一格会变宽，宁可整格挪一点，
         * 也不要把末尾截掉——那正好是要读的那一项 */
        if (cui_status_bar_settings(ui, "uart.bar.frame", names, groups, counts, vals, 3,
                                    .tooltip = p->stat[8])) {
            if (db != a->data_bits_index) uv_apply_param(p, a, UV_PARAM_DATA_BITS);
            if (sb != a->stop_bits_index) uv_apply_param(p, a, UV_PARAM_STOP_BITS);
            if (par != a->parity_index) uv_apply_param(p, a, UV_PARAM_PARITY);
        }
    }

    /* 分割线：左边是「这一路的配置」，右边是「这一路日志的状态」 */
    cui_separator(ui);

    /* 时间显示：每行开头补 [时:分:秒.毫秒]，做法同 notelog.c 的 lexAppendTs——
     * 只补在行首，一块数据被拆成几次读进来也不会多出时间戳 */
    {
        bool show_time = a->show_time;
        if (cui_status_bar_checkbox(ui, "uart.bar.time", "显示时间", &show_time,
                                    .tooltip = a->show_time ? "关掉行首时间戳"
                                                            : "在每行开头显示数据到达的时间")) {
            a->show_time = show_time;
            uv_msg_at(p, a->slot, "行首时间戳已%s", show_time ? "打开" : "关闭");
            uv_evt(a, UV_LVL_INFO, UV_CAT_CFG, "行首时间戳%s", show_time ? "打开" : "关闭");
        }
    }

    cui_separator(ui);

    /* 接收数据的显示格式：HEX / ASCII。换格式只影响之后收到的数据，
     * 已经写进日志的内容保持原样 */
    if (cui_status_bar_radio_group(ui, "uart.bar.format", k_formats,
                                   (int)(sizeof k_formats / sizeof k_formats[0]),
                                   &a->fmt_index, .tooltip = "接收数据的显示格式")) {
        uv_hex_flush(a);            /* 攒着的半行还是按旧格式收尾 */
        a->line_start = true;
        a->hex_fresh = true;
        a->last_rx_tick = 0;
        uv_msg_at(p, a->slot, "接收显示已切换为 %s", k_formats[a->fmt_index]);
        uv_evt(a, UV_LVL_INFO, UV_CAT_CFG, "接收显示切换为 %s（只影响之后收到的数据）",
               k_formats[a->fmt_index]);
    }

    cui_separator(ui);

    /* 清理：清空当前这一路的日志内容，并新建一份原始日志文件从 0 接收。
     * 图标用 codicon 的 clear-all（VS Code 终端里"清屏"就是它）。纯图标条目，
     * 文案靠悬停提示；id 里带稳定 key，提示换字也不会丢悬停态。
     * 图标按 16×16 画、左右 pad 收到 3：条目行高固定 22 点（状态栏高度由它定，
     * 不会因为图标变大而变高），16 + 上下各 3 正好顶满，整块是 22×22 的方形；
     * 12 号字形的笔画落在半个像素上会发虚，16 是这套图标字体的整数栅格点。 */
    if (cui_status_bar_item(ui, "###uart.bar.clear", .icon = CUI_CODICON_CLEAR_ALL,
                            .icon_size = 16, .pad = 3,
                            .tooltip = "清空当前接收，并重新开始"))
        uv_clear_request(a);

    /* 用户要的两条线：HEX/ASCII 与清理图标之间一条，清理图标之后再来一条，
     * 把它和右侧的光标/文件这些"读数"分开 */
    cui_separator(ui);
    cui_status_bar_spacer(ui);

    /* 这一路的最后一条消息：编码报错、写失败、开关切换……都是"刚才那一下"的
     * 反馈，得让人看见——功能面板里没有地方放提示条，状态栏中段这块留白正好。
     * 夹在两段弹性留白之间居中，出现与退场都不会把左边的配置、右边的读数推来
     * 推去；点它一下可以提前收起。 */
    if (p->message[0] && p->msg_slot == a->slot && GetTickCount64() < p->msg_until) {
        snprintf(p->stat[10], sizeof p->stat[10], "%s###uart.bar.msg", p->message);
        cui_status_bar_text(ui, p->stat[10], .icon = CUI_CODICON_INFO,
                            .tooltip = p->message);
        cui_status_bar_spacer(ui);
    }

    if (!a->view) return;
    cui_logview_view_state st;
    memset(&st, 0, sizeof st);
    cui_logview_view_get_state(a->view, &st);

    /* 与 src/logview 的状态栏同一套说法。两处细节：
     *
     *  1) 顺序按"宽度变化频率"排，且宽度会涨的项一律排在光标位置右边。
     *     光标一动行列就得跟着变，它右侧又有同词/丢弃/文件在涨，把它放右边
     *     会被反复左右推；放最左则左边只有留白，谁也推不动它。
     *  2) 文字会变的格都带 "###稳定 key"。状态栏控件的 id 取自标签文字
     *     （见 cui_make_id 的约定），不带 key 的话每来一批数据 id 就换一个，
     *     悬停态与提示气泡的计时全部从头开始，表现为气泡"一闪一闪"。 */

    /* 光标位置：点击把光标所在行居中显示（不动光标、不改选区）。
     * 用 caret_hint 而不是 st.caret_line：滚出视口后那一格必须还在，
     * 否则"把光标找回来"的入口正好在需要它的时候消失。 */
    {
        uint64_t line = 0, col = 0;
        if (cui_logview_view_caret_hint(a->view, &line, &col)) {
            /* 已选择按原文字节计，与 src/logview 的说法一致：同一个数在
             * 两个页面里不能一个按字节、一个按字符，否则复制上限看着对不上。
             * 行尾 CR 由 view 减掉（它是零宽字素，用户眼里没有这个字）。 */
            uint64_t sel_bytes = st.selection_bytes;
            if (sel_bytes)
                snprintf(p->stat[9], sizeof p->stat[9], "行%llu, 列%llu (已选择%llu)###uart.bar.caret",
                         (unsigned long long)line, (unsigned long long)col,
                         (unsigned long long)sel_bytes);
            else
                snprintf(p->stat[9], sizeof p->stat[9], "行%llu, 列%llu###uart.bar.caret",
                         (unsigned long long)line, (unsigned long long)col);
            if (cui_status_bar_item(ui, p->stat[9],
                                    .tooltip = "光标位置\n点击把光标所在行居中显示"))
                cui_logview_view_reveal_center(a->view, st.caret);
        }
    }

    cui_logview_search_state occ;
    memset(&occ, 0, sizeof occ);
    cui_logview_view_occurrence_state(a->view, &occ);
    if (occ.count > 0) {
        char num[32];
        uv_fmt_count((unsigned long long)occ.count, num, sizeof num);
        snprintf(p->stat[7], sizeof p->stat[7], "%s 处同词###uart.bar.occ", num);
        cui_status_bar_item(ui, p->stat[7], .tooltip = "当前搜索词在日志里的出现次数");
    }

    unsigned long long lost = a->rx_dropped + a->log_dropped;
    if (lost) {
        uv_fmt_bytes(lost, p->stat[4], sizeof p->stat[4]);
        snprintf(p->stat[5], sizeof p->stat[5], "显示丢弃 %s###uart.bar.lost", p->stat[4]);
        cui_status_bar_item(ui, p->stat[5], .tone = CUI_TONE_DANGER,
                            .tooltip = "显示链路来不及处理而少显示的字节。"
                                       "原始字节已单独落盘，文件里是完整的");
    }

    /* 落盘是硬性要求，但"落盘多少 / 界面这份日志多长"本来就是同一个问题，
     * 拆成两格既占地方又容易读错，所以合并成一格：`文件: 落盘/字节 单位`。
     * 两个数用同一单位（按较大的那个定），才能一眼看出差多少。
     * 点击这一格在资源管理器里定位这份原始日志。 */
    {
        long long raw_failed = (long long)a->raw.failed;
        char pair[64];
        uv_fmt_bytes_pair((unsigned long long)a->raw.bytes, (unsigned long long)st.size,
                          pair, sizeof pair);
        snprintf(p->stat[6], sizeof p->stat[6], "文件: %s###uart.bar.file", pair);
        if (raw_failed > 0) {
            /* 写失败必须一眼看见：红字 + 提示里给出失败字节与错误码 */
            snprintf(p->stat[1], sizeof p->stat[1],
                     "写盘失败 %lld 字节（系统错误 %ld），未写入的部分只在界面缓冲里",
                     raw_failed, (long)a->raw.error);
            if (cui_status_bar_item(ui, p->stat[6], .tone = CUI_TONE_DANGER,
                                    .tooltip = p->stat[1]))
                uv_reveal_path(a->raw.path_w);
        } else if (a->raw.file) {
            snprintf(p->stat[1], sizeof p->stat[1], "%s\n点击在资源管理器中显示",
                     a->raw.path[0] ? a->raw.path : "原始字节已写入日志文件");
            if (cui_status_bar_item(ui, p->stat[6], .tooltip = p->stat[1]))
                uv_reveal_path(a->raw.path_w);
        } else if (a->serial) {
            /* 串口开着却没有文件：rawlog_open 失败，硬性要求没做到，必须红着 */
            uv_fmt_bytes_pair(0, (unsigned long long)st.size, pair, sizeof pair);
            snprintf(p->stat[6], sizeof p->stat[6], "无文件 %s###uart.bar.file", pair);
            if (cui_status_bar_item(ui, p->stat[6], .tone = CUI_TONE_DANGER,
                                    .tooltip = "原始日志文件创建失败，这路数据只存在于界面缓冲中"))
                uv_reveal_path(a->raw.path_w);
        } else if (a->raw.path[0]) {
            /* 串口临时关掉了：rawlog 已经收尾（句柄关了，字节数定格在关闭那一刻），
             * 但这一格是"这一路数据去哪儿了"的交代，不能跟着串口一起消失 ——
             * 日志、面板都还在，读数凭什么没了。文件还在盘上，点开照样能定位。 */
            snprintf(p->stat[1], sizeof p->stat[1],
                     "%s\n串口已关闭，文件已收尾保存\n点击在资源管理器中显示", a->raw.path);
            if (cui_status_bar_item(ui, p->stat[6], .tooltip = p->stat[1]))
                uv_reveal_path(a->raw.path_w);
        } else {
            /* 关着、而且从来没有文件（一个字节都没收到，空文件按约定删掉了）：
             * 仍然留着这一格，用 0 和说明交代清楚。整条消失会让人以为界面漏了
             * 东西，也不知道这一路到底有没有落盘。 */
            uv_fmt_bytes_pair(0, (unsigned long long)st.size, pair, sizeof pair);
            snprintf(p->stat[6], sizeof p->stat[6], "文件: %s###uart.bar.file", pair);
            cui_status_bar_item(ui, p->stat[6],
                                .tooltip = "本次没有收到数据，未生成原始日志文件");
        }
    }
}

void uv_status(cui_ctx *ui, uv_page *p) {
    uv_port *a = uv_active_port(p);
    int open_count = uv_open_count(p);
    cui_color bg_color = cui_get_theme_mode(ui) == CUI_THEME_LIGHT ? CUI_RGB(0xf5f7fa) : CUI_RGB(0x090c11);
    /* id 是给上层量高度用的（串口页总高度 = 上半页 + 这一块），不是给命中用的：
     * 状态栏自己的命中 id 还是里面那条 cui_status_bar 的 "uartview/status"。 */
    cui_column(ui, .id = UV_STATUS_ID, .width = CUI_FILL, .height = CUI_FIT, .bg = bg_color) {
        cui_status_bar(ui, "uartview/status", .no_border = false) {
            if (a) {
                /* 有激活的串口面板：左边第一格就是它的设备，后面是参数 */
                uv_status_config(ui, p, a);
            } else {
                /* 主页：只显示与具体串口无关的那句话；打开失败时槽位已经
                 * 回收，消息也随之退回成通用提示，所以失败原因还看得见 */
                const char *hint = (p->message[0] && p->msg_slot < 0 &&
                                    GetTickCount64() < p->msg_until) ? p->message : "就绪";
                cui_status_bar_text(ui, hint, .icon = CUI_CODICON_INFO);
                cui_status_bar_spacer(ui);
                if (open_count > 0)
                    snprintf(p->stat[0], sizeof p->stat[0], "%d 个串口已打开", open_count);
                else
                    snprintf(p->stat[0], sizeof p->stat[0], "%d 个串口可用",
                             (int)(p->ports ? p->ports->length : 0));
                cui_status_bar_item(ui, p->stat[0],
                                    .tooltip = open_count > 0 ? "切到串口标签页查看它的状态"
                                                              : "当前没有打开的串口");
            }
        }
    }
}
