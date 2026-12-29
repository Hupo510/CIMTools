/* ============================================================================
 *  uv_port.c —— 一路串口
 * ----------------------------------------------------------------------------
 *  槽位分配、打开 / 关闭 / 切换设备、收包线程与原始日志落盘、接收缓冲的
 *  搬运（drain）、清理请求，以及打开后实时改 DCB 参数。
 * ----------------------------------------------------------------------------
 *  页面结构与常量见 uartview_internal.h。
 * ============================================================================*/

#include "uartview_internal.h"
#include "serial_log.h"
#include <wchar.h>    /* 可配置的原始串口日志写入目录与目录准备 */

/* ------------------------------------------------------------------------ */
/* 槽位与日志视图                                                            */
/* ------------------------------------------------------------------------ */

/* 进入 / 退出"等设备插回来"的状态（定义在下面，槽位分配要先用到）。 */
void uv_wait_begin(uv_port *a, const char *device_id);
void uv_wait_cancel(uv_port *a);

/* 找一个空槽位并把要复用的缓冲接上。缓冲和临界区在页面存续期间一直留着，
 * 所以反复开关串口不会反复申请/初始化。 */
void uv_evt_init(uv_port *a);   /* 输出日志的缓冲，定义见下 */
uv_port *uv_slot_alloc(uv_page *p) {
    for (int i = 0; i < UV_MAX_PORTS; i++) {
        uv_port *a = &p->slots[i];
        if (a->used) continue;
        if (!a->rx_lock_ready) {
            InitializeCriticalSection(&a->rx_lock);
            a->rx_lock_ready = true;
        }
        if (!a->rx) {
            a->rx = (unsigned char *)malloc(UV_RX_CAP);
            if (!a->rx) return NULL;
            a->rx_cap = UV_RX_CAP;
        }
        a->slot = i;
        a->used = true;
        a->owner = p;
        a->name[0] = a->description[0] = a->title[0] = 0;
        uv_wait_cancel(a);              /* 槽位会被复用：别把上一路的等待状态带过来 */
        a->baud = p->setup_baud;
        a->data_bits_index = p->setup_data_bits;
        a->stop_bits_index = p->setup_stop_bits;
        a->parity_index = p->setup_parity;
        a->applied_baud = a->baud;
        a->applied_data_bits = a->data_bits_index;
        a->applied_stop_bits = a->stop_bits_index;
        a->applied_parity = a->parity_index;
        a->serial = NULL;
        a->reader = NULL;
        a->stop_reader = 0;
        a->reader_pending_stop = false;
        a->stop_deferred_full = false;
        a->stop_deferred_announce = false;
        a->stop_deferred_power_off = false;
        if (!a->wake_evt) a->wake_evt = CreateEventW(NULL, FALSE, FALSE, NULL);
        InterlockedExchange(&a->raw_reset, 0);
        InterlockedExchange(&a->raw_reset_ack, 0);
        InterlockedExchange(&a->raw_reopen, 0);
        InterlockedExchange(&a->raw_reopen_ack, 0);
        a->save_move_pending = false;
        a->clear_pending = false;
        rawlog_close(&a->raw, false);   /* 槽位上次用过的文件先收干净（buf 保留复用） */
        a->raw.len = 0;
        a->raw.bytes = 0;
        a->raw.failed = 0;
        a->raw.error = 0;
        a->raw.path[0] = 0;
        a->raw.path_w[0] = 0;
        a->rx_head = a->rx_tail = a->rx_used = 0;
        a->rx_total = a->rx_dropped = a->log_dropped = 0;
        a->pending_len = 0;
        a->next_log_flush = 0;
        a->view = NULL;
        a->rules = NULL;
        a->log_path[0] = 0;
        a->log_path_w[0] = 0;
        /* 输出日志：缓冲铺好并清空——同一槽位不该继承上一台设备的事件 */
        uv_evt_init(a);
        a->evt_find_sig = 0;
        a->evt_find_open = false;
        a->evt_find_check = 0;
        a->fmt_index = UV_FMT_ASCII;   /* 默认文本显示 */
        a->show_time = true;           /* 默认带行首时间戳 */
        a->line_start = true;
        a->hex_len = 0;
        a->hex_fresh = true;
        a->last_rx_tick = 0;
        a->send[0] = 0;
        /* 发送选项的初值：文本模式、末尾补 CRLF（改动前的行为）、不定时、
         * 周期 1 秒、两个电平都低（与 win_serial_open 写进 DCB 的 DISABLE 一致，
         * 界面上的勾选状态就等于线路的真实状态）。 */
        a->hex_send = false;
        a->esc_send = false;
        a->cr_index = UV_CR_CRLF;
        a->timed_send = false;
        snprintf(a->period, sizeof a->period, "%s", UV_PERIOD_DEFAULT);
        a->tx_total = 0;
        a->rts = a->dtr = false;
        a->next_send_tick = 0;
        a->multi_count = 0;
        a->multi_cycle = false;
        a->multi_next = 0;
        a->next_multi_tick = 0;
        a->multi_edit = -1;
        a->multi_dirty = false;
        for (int k = 0; k < UV_MULTI_ITEM_MAX; k++) a->multi_order[k] = k;
        memset(a->multi_items, 0, sizeof a->multi_items);
        /* 布局与页签的初值：功能区高度沿用上次退出时的那一份（配置里是千分比，
         * 0 表示当时是收起的，那新开的这一路也先收着），面板停在「单条发送」。
         * 收起时 fn_permille 仍要留一个默认值：往回拖到底展开的那一刻计算要用它
         * 兜底，否则会从 0 高度开始算，钳位得不出一个像样的高度。 */
        a->fn_permille = cim_config_fn_split();
        a->fn_fold = a->fn_permille <= 0;
        if (a->fn_permille <= 0) a->fn_permille = CIM_CONFIG_FN_SPLIT_DEF;
        a->fn_tab = 0;
        a->send_busy = false;
        a->send_busy_until = 0;
        uv_send_restore(a);
        uv_multi_restore(a);
        uv_rp_init(a);
        return a;
    }
    return NULL;
}

void uv_port_title(uv_port *a) {
    snprintf(a->title, sizeof a->title, "%s###uart_p%d", a->name[0] ? a->name : "串口", a->slot);
}

/* 已经按 snprintf 写好的文本，末尾要是被截在半个 UTF-8 序列上，就把那半个字去掉。
 * 设备描述是 UTF-8，直接按字节截会在轻提示里留一个乱码方块。 */
void uv_utf8_clip(char *s) {
    size_t n = strlen(s);
    if (!n) return;
    size_t i = n;
    while (i > 0 && ((unsigned char)s[i - 1] & 0xC0u) == 0x80u) i--;
    if (!i) return;
    unsigned char lead = (unsigned char)s[i - 1];
    size_t need = lead >= 0xF0u ? 4 : lead >= 0xE0u ? 3 : lead >= 0xC0u ? 2 : 1;
    if (n - (i - 1) < need) s[i - 1] = 0;
}

/* 一处设备在界面上的统一说法："COM3:USB-Enhanced-SERIAL-A CH342"。
 * 给不够宽的地方（轻提示标题）留了裁剪：截断后去掉半个字，再接省略号。 */
void uv_port_label(const char *name, const char *desc, char *out, size_t cap) {
    if (!out || !cap) return;
    if (desc && desc[0]) snprintf(out, cap, "%s:%s", name ? name : "", desc);
    else                 snprintf(out, cap, "%s", name ? name : "");
    if (strlen(out) + 1 >= cap) {
        uv_utf8_clip(out);
        size_t n = strlen(out);
        if (n + 4 <= cap) memcpy(out + n, "…", 4);   /* "…" 是三个字节 + NUL */
    }
}

void uv_wait_begin(uv_port *a, const char *device_id) {
    a->wait_insert = true;
    snprintf(a->wait_id, sizeof a->wait_id, "%s", device_id ? device_id : "");
}

void uv_wait_cancel(uv_port *a) {
    a->wait_insert = false;
    a->wait_id[0] = 0;
}

void uv_port_theme(uv_port *a, bool light) {
    cui_logview_theme t;
    if (light) cui_logview_theme_light(&t);
    else       cui_logview_theme_default(&t);
    if (a->view) cui_logview_view_set_theme(a->view, &t);
}

/* ------------------------------------------------------------------------ */
/* 串口：打开 / 关闭 / 实时改参数                                             */
/* ------------------------------------------------------------------------ */

bool uv_raw_open(uv_port *a);

DWORD WINAPI uv_reader_main(LPVOID user) {
    uv_port *a = (uv_port *)user;
    unsigned char chunk[4096];

    while (!InterlockedCompareExchange(&a->stop_reader, 0, 0)) {
        /* 状态栏点了"清理"：换一份新的原始日志文件。这里是文件唯一的写者，
         * 也只有在这里换才不用和 rawlog_write 抢（rawlog.h 的线程约定）。
         * 一字节都没收到的话，旧文件顺手删掉，不留 0 字节垃圾。 */
        if (InterlockedExchange(&a->raw_reset, 0)) {
            rawlog_close(&a->raw, true);
            /* 环形缓冲里还躺着的都是"旧文件"的字节：在这里丢掉，界面才不需要
             * 在换完文件后再去清一次缓冲——那样会把已经写进**新文件**的头几
             * 个字节也一起清掉，界面就比文件少一段（少则一行，高速时几十 KB）。 */
            EnterCriticalSection(&a->rx_lock);
            a->rx_head = a->rx_tail = a->rx_used = 0;
            LeaveCriticalSection(&a->rx_lock);
            uv_raw_open(a);            /* 失败时 error 里有码，状态栏会红着报"无文件" */
            InterlockedExchange(&a->raw_reset_ack, 1);
        }

        /* 「日志文件另存为」只换落盘文件：把旧文件缓冲全部落盘并关闭，立刻开新
         * 文件接着写。**不碰显示环**——显示环里攒着的字节是要给界面看的，不归
         * 这次另存为清掉；界面拿到 ack 后去 MoveFile 旧文件（写者约定不冲突）。 */
        if (InterlockedExchange(&a->raw_reopen, 0)) {
            rawlog_close(&a->raw, false);
            uv_raw_open(a);
            InterlockedExchange(&a->raw_reopen_ack, 1);
        }

        /* 阻塞等"有数据可读"：驱动在收到首字节时唤醒这个线程，没有数据就一个
         * 唤醒都不产生。**不要改成 Sleep(10) + 轮询 in_waiting**——那样开着串口
         * 一个字节不收，收包线程也每秒醒 100 次（实测静置 0.31% 单核）。
         * 唤醒后按实际排队的字节数读：读的时候不为了"凑满 4 KB"再等一个超时，
         * 否则每批数据会多背 100 ms 的延迟（COMMTIMEOUTS 的 ReadTotalTimeout）。 */
        if (!win_serial_wait_rx(a->serial, a->wake_evt, UV_READ_WAIT_MS)) {
            DWORD err = win_serial_get_last_error(a->serial);
            /* 驱动未按时完成取消（OVERLAPPED 已被标记 abandoned，不可再复用）：
             * 收包线程退出，交给串口关闭流程收尾，避免原地空转或踩已失效句柄。 */
            if (err == ERROR_IO_DEVICE) break;
            /* 超时 / 被取消是正常空返回，直接再来一轮。真正的硬错误（拔线、
             * 句柄失效）下等待会立刻失败，不退一步这里就成了 100% CPU 的死循环
             * ——退 10 ms，等设备监视器把这一路收掉。 */
            if (err != WAIT_TIMEOUT && err != ERROR_OPERATION_ABORTED && err != ERROR_SUCCESS)
                Sleep(10);
            continue;
        }
        DWORD available = win_serial_in_waiting(a->serial);
        if (!available) continue;
        DWORD want = UV_MIN(available, (DWORD)sizeof chunk);
        DWORD got = 0;
        if (!win_serial_read(a->serial, chunk, want, &got, 50) || !got) {
            if (win_serial_get_last_error(a->serial) == ERROR_IO_DEVICE) break;
            continue;
        }
        /* 先落盘、再进显示环：哪怕后面环溢出、视图队列满、界面一帧都没画，
         * 这一块也已经进了文件。落盘的顺序是"读线程 -> 64 KB 缓冲 -> 文件"，
         * 全程不碰 UI 的任何锁。 */
        rawlog_write(&a->raw, chunk, got);

        EnterCriticalSection(&a->rx_lock);
        if (got >= a->rx_cap) {
            a->rx_dropped += a->rx_used;
            memcpy(a->rx, chunk + got - a->rx_cap, a->rx_cap);
            a->rx_head = 0;
            a->rx_tail = 0;
            a->rx_used = a->rx_cap;
            a->rx_total += got;
        } else {
            size_t overflow = 0;
            if (a->rx_used + got > a->rx_cap) overflow = a->rx_used + got - a->rx_cap;
            if (overflow) {
                a->rx_tail = (a->rx_tail + overflow) % a->rx_cap;
                a->rx_used -= overflow;
                a->rx_dropped += overflow;
            }
            size_t first = UV_MIN((size_t)got, a->rx_cap - a->rx_head);
            memcpy(a->rx + a->rx_head, chunk, first);
            if (first < got) memcpy(a->rx, chunk + first, got - first);
            a->rx_head = (a->rx_head + got) % a->rx_cap;
            a->rx_used += got;
            a->rx_total += got;
        }
        LeaveCriticalSection(&a->rx_lock);
        /* 收到了就敲一下界面：静止时帧循环在无限等待，没有这一下就不会有帧，
         * 泵不跑，这块缓冲迟早溢出丢数据。节流到 ≤60 次/秒，别把消息队列刷满。 */
        struct uv_page *pg = a->owner;
        if (pg && pg->wake) {
            ULONGLONG now = GetTickCount64();
            if (now - a->last_wake >= 16) { a->last_wake = now; pg->wake(pg->wake_user); }
        }
    }
    /* 线程退出前把缓冲落干净：即使 UI 之后没能正常收尾，文件也是完整的 */
    rawlog_flush(&a->raw);
    return 0;
}

/* 收尾等待 reader 线程退出的上限（毫秒）。发完停止信号后线程通常几毫秒内退出；
 * 2 秒尚未退出说明它卡在取消等待或慢盘写文件里，此时必须保持资源不动、延迟收尾。 */
#define UV_STOP_JOIN_MS 2000u

/* 确认 reader 线程已退出，然后销毁 serial / 关闭 rawlog 并复位换文件请求。
 * wait_ms == 0 只查询不阻塞（tick 用）。返回 false 时线程仍在运行：此时**没有改动
 * 任何它可能访问的对象**（serial / rawlog / wake_evt / rx_lock / rx），可稍后重试。 */
bool uv_port_reap_reader(uv_port *a, DWORD wait_ms) {
    if (!a) return true;
    if (a->reader) {
        DWORD w = WaitForSingleObject(a->reader, wait_ms);
        if (w != WAIT_OBJECT_0) {
            a->reader_pending_stop = true;
            return false;
        }
        CloseHandle(a->reader);
        a->reader = NULL;
    }
    a->reader_pending_stop = false;
    if (a->serial) {
        win_serial_destroy(a->serial);
        a->serial = NULL;
    }
    /* 读线程已经退出，这里收尾是安全的。文件保留（收到过数据的话）。 */
    rawlog_close(&a->raw, true);
    /* 收尾途中退出的话，那条"换文件"的请求没人接：这里摘掉，别让它留给
     * 下一次打开的收包线程——新的打开本来就会建一份新文件。 */
    InterlockedExchange(&a->raw_reset, 0);
    InterlockedExchange(&a->raw_reset_ack, 0);
    InterlockedExchange(&a->raw_reopen, 0);
    InterlockedExchange(&a->raw_reopen_ack, 0);
    InterlockedExchange(&a->stop_reader, 0);
    /* 如果另存为的换句柄请求已经发出但还没完成，现在读线程已退出、文件句柄已关，
     * 直接在这里把旧文件移到用户选好的目标，绝不让另存为请求悬着丢文件。 */
    if (a->save_move_pending) {
        if (MoveFileExW(a->save_move_src_w, a->save_move_dst_w,
                        MOVEFILE_REPLACE_EXISTING | MOVEFILE_COPY_ALLOWED)) {
            wcsncpy(a->raw.path_w, a->save_move_dst_w,
                    sizeof a->raw.path_w / sizeof a->raw.path_w[0] - 1);
            a->raw.path_w[sizeof a->raw.path_w / sizeof a->raw.path_w[0] - 1] = 0;
            WideCharToMultiByte(CP_UTF8, 0, a->raw.path_w, -1, a->raw.path,
                                (int)sizeof a->raw.path, NULL, NULL);
        }
        a->save_move_pending = false;
    }
    return true;
}

/* 只停线程与句柄，保留视图和参数（状态栏里换设备/拔线/断电时用）。
 * 返回 false：等待超时后线程尚未退出，所有资源保持原样，调用方必须放弃“已关闭”的假设。 */
bool uv_port_stop_serial(uv_port *a) {
    if (!a) return true;
    if (!a->serial && !a->reader) {
        a->reader_pending_stop = false;
        rawlog_close(&a->raw, true);
        return true;
    }
    InterlockedExchange(&a->stop_reader, 1);
    if (a->wake_evt) SetEvent(a->wake_evt);   /* 线程可能正阻塞在"等数据"上 */
    if (a->serial) {
        win_serial_cancel_wait(a->serial);    /* 正在 WaitCommEvent 里等数据 */
        win_serial_cancel_read(a->serial);
    }
    return uv_port_reap_reader(a, UV_STOP_JOIN_MS);
}

/* 系统错误的可读文本：FormatMessage 给的是本地化句子，末尾带换行，这里去掉，
 * 好放进一句轻提示的描述里。取不到就退化成空串。
 * 走 Wide 版再转 UTF-8：A 版按系统 ANSI 代码页返回，界面是 UTF-8，
 * 中文系统上整句会变成一串问号。 */
void uv_sys_error_text(DWORD error, char *out, size_t cap) {
    if (!out || !cap) return;
    out[0] = 0;
    if (!error) return;
    wchar_t wide[320];
    DWORD n = FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                             NULL, error, 0, wide,
                             (DWORD)(sizeof wide / sizeof wide[0]), NULL);
    if (!n) return;
    while (n > 0 && (wide[n - 1] == L'\r' || wide[n - 1] == L'\n' || wide[n - 1] == L' ')) wide[--n] = 0;
    if (!WideCharToMultiByte(CP_UTF8, 0, wide, -1, out, (int)cap, NULL, NULL)) out[0] = 0;
}

/* 打开失败：主页卡片收起来之后，状态栏那行字很容易被忽略（也可能根本不在
 * 当前标签页上），所以除了状态栏与日志，再弹一个轻提示。 */
void uv_toast_open_failed(cui_ctx *ui, const uv_port *a, const char *line, DWORD error) {
    if (!ui) return;
    char title[96], detail[256], text[160];
    snprintf(title, sizeof title, "打开 %s 失败", a->name);
    uv_sys_error_text(error, text, sizeof text);
    if (text[0]) snprintf(detail, sizeof detail, "%s · %s（错误 %lu）", line, text, (unsigned long)error);
    else         snprintf(detail, sizeof detail, "%s · 系统错误 %lu", line, (unsigned long)error);
    cui_toast(ui, title, .description = detail, .tone = CUI_TONE_DANGER, .duration = 6);
}

/* 原始日志目录：配置 uart.log_dir 非空时用它，否则默认 <配置目录>\logs
 * （在「设置 → 串口参数…」里修改）。目录不存在会递归创建；已打开的串口继续写
 * 自己手里的句柄，新打开的串口与点「清理」换的新文件写到当前生效目录。 */
bool uv_raw_open(uv_port *a) {
    wchar_t dir[1024];
    serial_log_dir_resolve_w(dir, (int)(sizeof dir / sizeof dir[0]));
    if (!dir[0]) {
        a->raw.error = ERROR_PATH_NOT_FOUND;
        return false;
    }
    if (!serial_log_dir_ensure_w(dir)) {
        DWORD e = GetLastError();
        a->raw.error = (LONG)(e ? e : ERROR_PATH_NOT_FOUND);
        return false;
    }
    return rawlog_open(&a->raw, dir, a->name[0] ? a->name : "port");
}

/* ------------------------------------------------------------------------ */
/* 清理：清空界面日志，并从 0 起换一份新的原始日志文件                         */
/* ------------------------------------------------------------------------ */

/* 状态栏点了清理图标：只挂请求，真正的换文件在收包线程里做（见 uv_reader_main）。
 * 视图要等文件换完再清——那条 ack 是两边共同的"从这一刻起算 0"的分界线。
 * 串口关着（没有写者）就不必绕这一圈，下一帧 tick 直接清视图。 */
/* ------------------------------------------------------------------------ */
/* 状态栏「文件 → 日志文件另存为」：弹保存框后把原始日志移动并重命名             */
/* ------------------------------------------------------------------------ */

static void s_raw_set_path_w(rawlog *r, const wchar_t *w) {
    if (!r || !w) return;
    wcsncpy(r->path_w, w, sizeof r->path_w / sizeof r->path_w[0] - 1);
    r->path_w[sizeof r->path_w / sizeof r->path_w[0] - 1] = 0;
    WideCharToMultiByte(CP_UTF8, 0, r->path_w, -1, r->path, (int)sizeof r->path, NULL, NULL);
}

/* 执行一次物理移动。返回 true 表示已完成（save_move_pending 也会清掉）。
 * 调用前必须保证源文件句柄已关闭（读线程 ack 或读线程已停/未开）。 */
static bool s_do_save_move(cui_ctx *ui, uv_page *p, uv_port *a) {
    if (!a || !a->save_move_pending) return false;
    /* 调用前已保证旧文件句柄关闭（raw_reopen_ack 或读线程已停）；此时若
     * a->raw.file 非空，那是收包线程刚换开的**新**文件句柄，不要碰它。 */
    wchar_t src_w[1024], dst_w[1024];
    wcsncpy(src_w, a->save_move_src_w, 1023); src_w[1023] = 0;
    wcsncpy(dst_w, a->save_move_dst_w, 1023); dst_w[1023] = 0;
    bool update_status_path = !a->reader;

    a->save_move_pending = false;
    InterlockedExchange(&a->raw_reopen_ack, 0);

    if (MoveFileExW(src_w, dst_w, MOVEFILE_REPLACE_EXISTING | MOVEFILE_COPY_ALLOWED)) {
        /* 串口仍开着时，状态栏「文件」指正在写的新日志；串口已关闭时指向刚移动过去的文件，
         * 这样左键定位、右键复制都还能找到用户刚另存的那份。 */
        if (update_status_path) s_raw_set_path_w(&a->raw, dst_w);
        char dst_u8[1200];
        WideCharToMultiByte(CP_UTF8, 0, dst_w, -1, dst_u8, (int)sizeof dst_u8, NULL, NULL);
        if (ui) {
            cui_toast(ui, "日志文件已另存为", .description = dst_u8,
                      .tone = CUI_TONE_SUCCESS, .duration = 5);
        }
        if (p && a->used) {
            uv_msg_at(p, a->slot, "日志文件已另存为");
            uv_evt(a, UV_LVL_INFO, UV_CAT_APP, "原始日志已移动另存为：%s", dst_u8);
        }
        return true;
    }

    DWORD err = GetLastError();
    char src_u8[1200], desc[1500];
    WideCharToMultiByte(CP_UTF8, 0, src_w, -1, src_u8, (int)sizeof src_u8, NULL, NULL);
    snprintf(desc, sizeof desc, "系统错误 %lu，原文件仍保留在：\n%s", (unsigned long)err, src_u8);
    if (ui) {
        cui_toast(ui, "日志文件另存为失败", .description = desc,
                  .tone = CUI_TONE_DANGER, .duration = 8);
    }
    if (p && a->used)
        uv_msg_at(p, a->slot, "日志文件另存为失败（系统错误 %lu），原文件保留", (unsigned long)err);
    return false;
}

void uv_raw_save_move_step(cui_ctx *ui, uv_page *p, uv_port *a) {
    if (!a || !a->save_move_pending) return;
    /* 旧句柄已关的两种情形：① 收包线程换好新文件并置 ack（此时 a->raw.file
     * 是新句柄，非空属正常）；② 读线程已退出且句柄已收尾（期间关了串口）。 */
    bool rotated = InterlockedCompareExchange(&a->raw_reopen_ack, 0, 0) != 0;
    bool closed_by_stop = !a->reader && !a->raw.file;
    if (!rotated && !closed_by_stop) {
        /* 收包线程还没换完句柄：超时就放弃本次移动，旧文件原样留在盘上（安全）。 */
        if (GetTickCount64() - a->save_move_since > 5000) {
            a->save_move_pending = false;
            InterlockedExchange(&a->raw_reopen, 0);   /* 尚未消费的请求撤掉 */
            if (ui) {
                cui_toast(ui, "日志另存为未执行", .description = "等待换日志句柄超时，原文件未移动。",
                          .tone = CUI_TONE_WARNING);
            }
        }
        return;
    }
    s_do_save_move(ui, p, a);
}

bool uv_raw_save_as(cui_ctx *ui, uv_port *a) {
    if (!ui || !a || !a->raw.path_w[0]) return false;
    DWORD attr = GetFileAttributesW(a->raw.path_w);
    if (attr == INVALID_FILE_ATTRIBUTES || (attr & FILE_ATTRIBUTE_DIRECTORY)) {
        cui_toast(ui, "当前没有可另存的日志文件", .tone = CUI_TONE_WARNING);
        return false;
    }
    if (a->save_move_pending) {
        cui_toast(ui, "上一笔日志另存为正在处理中，请稍候", .tone = CUI_TONE_INFO);
        return false;
    }

    /* 默认位置与文件名都用当前这份日志：系统保存框会直接开在源文件所在目录并选中文件名。 */
    char default_name[1024];
    default_name[0] = 0;
    WideCharToMultiByte(CP_UTF8, 0, a->raw.path_w, -1, default_name,
                        (int)sizeof default_name, NULL, NULL);
    char dst_u8[1200] = {0};
    cui_file_dialog_opts o;
    memset(&o, 0, sizeof o);
    o.kind = CUI_FILE_SAVE;
    o.title = "日志文件另存为";
    o.filter_name = "日志文件";
    o.filter = "log";
    o.default_name = default_name;
    if (!cui_app_file_dialog(NULL, &o, dst_u8, sizeof dst_u8) || !dst_u8[0]) return false;

    /* 用户没敲扩展名时补 .log */
    char *leaf = dst_u8;
    for (char *q = dst_u8; *q; q++) {
        if (*q == '\\' || *q == '/') leaf = q + 1;
    }
    if (!strchr(leaf, '.') && strlen(dst_u8) + 4 < sizeof dst_u8)
        strcat(dst_u8, ".log");

    wchar_t dst_w[1024];
    if (!MultiByteToWideChar(CP_UTF8, 0, dst_u8, -1, dst_w, (int)(sizeof dst_w / sizeof dst_w[0]))) {
        cui_toast(ui, "保存路径无效", .tone = CUI_TONE_DANGER);
        return false;
    }
    if (_wcsicmp(dst_w, a->raw.path_w) == 0) {
        cui_toast(ui, "保存位置与原日志文件相同，无需移动", .tone = CUI_TONE_INFO);
        return false;
    }

    if (a->clear_pending || InterlockedCompareExchange(&a->raw_reset, 0, 0) != 0) {
        cui_toast(ui, "正在切换日志文件，请稍候再试", .tone = CUI_TONE_WARNING);
        return false;
    }

    wcsncpy(a->save_move_src_w, a->raw.path_w,
            sizeof a->save_move_src_w / sizeof a->save_move_src_w[0] - 1);
    a->save_move_src_w[sizeof a->save_move_src_w / sizeof a->save_move_src_w[0] - 1] = 0;
    wcsncpy(a->save_move_dst_w, dst_w,
            sizeof a->save_move_dst_w / sizeof a->save_move_dst_w[0] - 1);
    a->save_move_dst_w[sizeof a->save_move_dst_w / sizeof a->save_move_dst_w[0] - 1] = 0;

    if (a->raw.file && a->reader) {
        /* 收包线程正在写：交给它 flush+close 旧文件并开新文件（不清界面日志） */
        a->save_move_since = GetTickCount64();
        a->save_move_pending = true;
        InterlockedExchange(&a->raw_reopen_ack, 0);
        InterlockedExchange(&a->raw_reopen, 1);
        if (a->wake_evt) SetEvent(a->wake_evt);
        uv_raw_save_move_step(ui, a->owner, a);
        return true;
    }

    /* 串口已关闭 / 句柄未开：直接同步移动 */
    if (a->raw.file) rawlog_close(&a->raw, false);
    a->save_move_pending = true;
    s_do_save_move(ui, a->owner, a);
    return true;
}

void uv_clear_request(uv_port *a) {
    if (a->clear_pending || a->save_move_pending) return;
    a->clear_pending = true;
    if (a->reader) {
        InterlockedExchange(&a->raw_reset_ack, 0);
        InterlockedExchange(&a->raw_reset, 1);
        /* 收包线程正阻塞在"等数据"上：叫醒它。用事件而不是 CancelIoEx——取消
         * 可能赶在 WaitCommEvent 挂起之前到达，那一下就白取消了，线程要睡满
         * 一个超时才会回来看请求（见 win_serial_wait_rx 的说明）。 */
        if (a->wake_evt) SetEvent(a->wake_evt);
    }
}

/* 换一份空的日志视图：正文落在临时文件里，重建视图就是换一份空文件。
 * 调用点必须在**本帧绘制之前**（tick 在帧首）：view 的约定是同一帧只能画一次、
 * 销毁要等这一帧结束之后。
 *
 * 查找栏要跨过这一次重建：清理的是日志内容，不是用户正在找的东西。栏开着就
 * 把**全部条件**（输入框那条 + 历史标签 tags，各自的三个匹配开关）与"栏/结果
 * 面板展开"一起带过去，新文档从 0 开始重扫，数据到了命中自然长出来。 */
bool uv_view_reset(cui_ctx *ui, uv_port *a, bool light) {
    cui_logview_find_state find;
    bool keep_find = a->view && cui_logview_view_find_state_capture(a->view, &find);
    uv_page *page = a->owner;
    if (page && a->view && page->annot.view == a->view) annot_session_detach(&page->annot);
    if (a->view) cui_logview_view_destroy(a->view);
    a->view = NULL;
    if (a->rules) {
        cui_logview_rules_destroy(a->rules);
        a->rules = NULL;
    }
    if (a->log_path_w[0]) {
        DeleteFileW(a->log_path_w);
        a->log_path_w[0] = 0;
    }
    a->log_path[0] = 0;
    if (!uv_view_create(ui, a)) return false;
    uv_port_theme(a, light);
    if (keep_find) cui_logview_view_find_state_restore(a->view, &find);
    cui_logview_view_reveal(a->view, UINT64_MAX, true);
    return true;
}

/* 每帧（绘制前）推进一次清理请求。收包线程最多卡在一次读超时（50 ms）里，
 * 所以正常情况下一两帧就等到 ack；没等到就放着，下一帧再看，不阻塞界面。 */
void uv_clear_step(cui_ctx *ui, uv_page *p, uv_port *a) {
    if (!a->clear_pending) return;
    bool reader_flushed = false;
    if (a->serial && a->reader) {
        if (!InterlockedCompareExchange(&a->raw_reset_ack, 0, 0)) return;   /* 还没换完 */
        InterlockedExchange(&a->raw_reset_ack, 0);
        /* 收包线程在换文件的那一刻已经把环形缓冲清干净了（见 uv_reader_main），
         * 所以这里不能再清一次：那会把新文件的头几个字节从界面这一侧吃掉。 */
        reader_flushed = true;
    }
    /* 到这里新文件已经就绪（或本来就没在接收）：把界面这份也归零。
     * 顺序是先丢缓冲、再换视图，中间不跑 drain，旧字节不会搬进新日志。 */
    EnterCriticalSection(&a->rx_lock);
    if (!reader_flushed) a->rx_head = a->rx_tail = a->rx_used = 0;
    a->rx_total = a->rx_dropped = 0;
    LeaveCriticalSection(&a->rx_lock);
    a->log_dropped = 0;
    a->pending_len = 0;
    a->hex_len = 0;
    a->line_start = true;
    a->hex_fresh = true;
    a->last_rx_tick = 0;
    a->clear_pending = false;

    /* 右键菜单记的是"上一帧那份正文"：视图马上要换掉，先把它收起来并摘掉指针，
     * 别让菜单下一帧拿它去找一个已经销毁的视图。 */
    if (p->ctx_view == a->view) {
        cui_popover_close(ui, UV_CTX_ID);
        p->ctx_view = NULL;
        p->ctx_hit_slot = -1;
    }
    if (!uv_view_reset(ui, a, p->light)) {
        uv_msg_at(p, a->slot, "日志视图重建失败，接收与落盘未受影响");
        uv_evt(a, UV_LVL_WARN, UV_CAT_APP, "清空接收日志失败：视图重建失败");
        return;
    }
    if (a->serial)
        uv_msg_at(p, a->slot, "已清理接收日志");
    else
        uv_msg_at(p, a->slot, "已清理日志");
    uv_evt(a, UV_LVL_INFO, UV_CAT_APP, "清空接收日志（原始日志换新文件）");
}

bool uv_port_open_serial(cui_ctx *ui, uv_page *p, uv_port *a) {
    /* 上一轮关闭还在等 reader 线程退出：serial 仍被旧线程使用，绝不能当“已打开”直接返回，
     * 也不能在同一对象上重开（否则两个读线程共享同一份 serial/raw）。等 tick 收尾后再试。 */
    if (a->reader_pending_stop) return false;
    if (a->serial) return true;
    char line[64];
    uv_format_line(&a->baud, a->data_bits_index, a->stop_bits_index, a->parity_index,
                   line, sizeof line);

    win_serial_timeout timeout = {100, 1000, 10};
    SetLastError(ERROR_SUCCESS);
    a->serial = win_serial_open(a->name, (DWORD)uv_baud_rate(&a->baud),
                                uv_data_bits_value(a->data_bits_index),
                                uv_stop_bits_value(a->stop_bits_index),
                                uv_parity_value(a->parity_index), &timeout);
    if (!a->serial) {
        DWORD error = GetLastError();
        uv_msg_at(p, a->slot, "无法打开 %s @ %s（系统错误 %lu）", a->name, line, (unsigned long)error);
        uv_evt(a, UV_LVL_ERROR, UV_CAT_PORT, "打开 %s @ %s 失败：系统错误 %lu", a->name, line,
               (unsigned long)error);
        uv_toast_open_failed(ui, a, line, error);
        return false;
    }

    InterlockedExchange(&a->stop_reader, 0);
    /* 原始流落盘先于接收线程：线程一开跑就可能收到数据，必须保证那时文件已就绪。
     * 打不开文件不阻止串口工作（界面上还能看），但状态栏会一直报落盘失败。 */
    if (!uv_raw_open(a)) {
        uv_msg_at(p, a->slot, "%s 的原始日志无法创建（系统错误 %ld），这路数据不会落盘",
                  a->name, (long)a->raw.error);
        uv_evt(a, UV_LVL_WARN, UV_CAT_APP, "原始日志无法创建（系统错误 %ld），数据不会落盘",
               (long)a->raw.error);
        if (ui) cui_toast(ui, "原始日志无法落盘",
                          .description = "串口仍可接收，但数据不会写入文件；请检查日志目录权限。",
                          .tone = CUI_TONE_DANGER, .duration = 8);
    }
    a->reader = CreateThread(NULL, 0, uv_reader_main, a, 0, NULL);
    if (!a->reader) {
        DWORD error = GetLastError();
        rawlog_close(&a->raw, true);
        win_serial_destroy(a->serial);
        a->serial = NULL;
        uv_msg_at(p, a->slot, "无法创建 %s 的接收线程（系统错误 %lu）", a->name, (unsigned long)error);
        uv_evt(a, UV_LVL_ERROR, UV_CAT_PORT, "接收线程创建失败：系统错误 %lu", (unsigned long)error);
        uv_toast_open_failed(ui, a, line, error);
        return false;
    }

    a->applied_baud = a->baud;
    a->applied_data_bits = a->data_bits_index;
    a->applied_stop_bits = a->stop_bits_index;
    a->applied_parity = a->parity_index;

    /* 输出电平以**线路的实际状态**为准：打开（含临时关掉再接回、拔插后自动重连）
     * 之后从串口读一次 RTS/DTR，界面上的勾跟着它走。
     *
     * 以前这里是把界面记住的 a->rts/a->dtr 硬写进线路——DCB 每次打开都是新的，
     * 写下去等于"用上次的界面状态盖掉设备现在的状态"。改成读回来之后，勾选永远
     * 等于真实的电平：别的程序刚把 DTR 拉低、转换器上电默认电平不同，界面都说得对。 */
    a->rts = win_serial_read_rts(a->serial) ? true : false;
    a->dtr = win_serial_read_dtr(a->serial) ? true : false;

    /* 这一路现在真的能用了：设备与（自定义）速率都记进配置。下次启动时
     * 首页会默认选中这个设备，波特率候选表里也直接有这一档。 */
    cim_config_port_add(a->name);
    int rate = uv_baud_rate(&a->baud);
    if (!uv_baud_is_builtin(rate)) cim_config_baud_add(rate);
    /* 打开用的速率就是"上次真正用过的那个"：主页下次预填它，别的实例也跟着它走。
     * 内置档也要记——用户可能就是偏好 9600，而不是因为它是自定义值。 */
    cim_config_set_baud_last(rate);
    /* 一行里放齐"开了哪个设备、什么参数、当时的电平"：复盘时这三样往往就是
     * 答案（参数对不上、DTR 被别的程序拉着）。 */
    {
        char label[128];
        uv_port_label(a->name, a->description, label, sizeof label);
        uv_evt(a, UV_LVL_INFO, UV_CAT_PORT, "打开 %s @ %s（RTS=%s DTR=%s）",
               label, line, a->rts ? "高" : "低", a->dtr ? "高" : "低");
    }
    return true;
}

/* 状态栏上的开关：临时松开 / 接回串口句柄。面板、日志、参数都留着，
 * 让出设备或暂停接收之后还能接着看原来的日志。 */
void uv_port_toggle_power(cui_ctx *ui, uv_page *p, uv_port *a, bool on) {
    if (on) {
        if (!uv_port_open_serial(ui, p, a)) return;   /* 失败原因已写进日志、状态栏与轻提示 */
        char line[64];
        uv_format_line(&a->baud, a->data_bits_index, a->stop_bits_index, a->parity_index,
                       line, sizeof line);
        uv_msg_at(p, a->slot, "已重新打开 %s @ %s", a->name, line);
        return;
    }
    if (!uv_port_stop_serial(a)) {
        /* 线程未在超时内退出：先不动它的 serial/rawlog，等 tick 确认退出后再补公告 */
        a->stop_deferred_power_off = true;
        uv_msg_at(p, a->slot, "正在关闭 %s，等待接收线程退出…", a->name);
        return;
    }
    uv_msg_at(p, a->slot, "已临时关闭 %s", a->name);
    uv_evt(a, UV_LVL_INFO, UV_CAT_PORT, "临时关闭 %s（句柄已释放，面板与日志保留）", a->name);
}

/* 串口的接收数据往日志视图里灌：每帧搬一块，剩下的留到下一帧。
 * 脚本运行中改走虚拟机（serial/rx 主题），**不刷日志视图**——此时屏幕上只有
 * 脚本自己的 print，这正是"脚本接管这一路"该有的样子。 */
void uv_port_drain(uv_port *a) {
    if (!a->view && !a->lua_vm && !a->rp.running) return;

    size_t total = 0;
    ULONGLONG now = 0;
    while (total < UV_DRAW_RX_LIMIT) {
        size_t take = 0;
        EnterCriticalSection(&a->rx_lock);
        take = UV_MIN(a->rx_used, UV_RX_CHUNK);
        if (take) {
            size_t first = UV_MIN(take, a->rx_cap - a->rx_tail);
            memcpy(a->drain, a->rx + a->rx_tail, first);
            if (first < take) memcpy(a->drain + first, a->rx, take - first);
            a->rx_tail = (a->rx_tail + take) % a->rx_cap;
            a->rx_used -= take;
        }
        LeaveCriticalSection(&a->rx_lock);
        if (!take) break;
        now = GetTickCount64();
        /* 正则绘图吃的是设备原始字节（在显示格式化与 Lua 接管之前）：按行匹配
         * 原始文本，与界面上是否带时间戳 / 是否 HEX 显示无关。 */
        uv_rp_feed(a, a->drain, take, now);
        if (a->lua_vm) {
            /* 脚本接管：字节进虚拟机的 serial/rx，界面一条都不显示。
             * 没有订阅者时这些字节就丢掉（脚本可以只拿来做别的判断）。 */
            lua_ext_feed_rx(a->lua_vm, (const char *)a->drain, take);
            a->last_rx_tick = now;
            total += take;
            continue;
        }
        if (!a->view) {
            /* 没有显示视图（创建失败）但正则绘图在跑：只喂数据，不再排显示格式化 */
            a->last_rx_tick = now;
            total += take;
            continue;
        }
        /* 停了这么久又来数据：十六进制视图把它当成新的一轮，先空一行，
         * 配上时间戳就能一眼看出每一轮是什么时候到的 */
        if (a->last_rx_tick && now - a->last_rx_tick > UV_RX_GAP_MS) {
            uv_hex_flush(a);          /* 上一轮末尾那半行先落地 */
            a->hex_fresh = true;
        }
        uv_rx_format(a, a->drain, take);
        a->last_rx_tick = now;
        total += take;
        /* 循环里每攒够 128 KB 就提交一次：一帧最多搬 512 KB，而视图一条任务
         * 能吃下的远不止这些，早点交出去就不会把待提交缓冲撑爆（撑爆就是
         * log_dropped，界面缺一段）。WOULD_BLOCK 时 uv_flush_log 会保留缓冲，
         * 下一轮再试，不丢。 */
        if (a->pending_len >= UV_LOG_FLUSH_BYTES) uv_flush_log(a);
    }
    ULONGLONG tick = GetTickCount64();
    /* 十六进制视图攒着的半行：一串数据就这么结束了（后面没有新字节来触发上面的
     * 判断）也要落下来，否则最后那几字节要等到下一轮才出现 */
    if (a->hex_len > 0 && a->last_rx_tick && tick - a->last_rx_tick > UV_RX_GAP_MS)
        uv_hex_flush(a);
    if (a->pending_len >= UV_LOG_FLUSH_BYTES || tick >= a->next_log_flush) uv_flush_log(a);
}

/* 确认 reader 线程已退出后的整路收尾（关虚拟机、日志视图、规则、临时文件并释放槽位）。 */
static void uv_port_stop_finish(uv_page *p, uv_port *a, bool announce) {
    /* 这一路没了，它的脚本虚拟机也一起收掉：协程、订阅、缓存都随它走。
     * 临时关闭（uv_port_stop_serial，比如拔线重连）**不关**虚拟机——脚本常驻，
     * 重连后接着收发，这是"每个串口一个虚拟机"该有的寿命。
     * 关之前先往接收日志补一行：脚本是被关标签带走的，还是随程序退出的，
     * 事后翻日志要能看出来。顺序不能反——日志视图就在下面销毁。 */
    if (a->lua_vm) {
        uv_lua_log(a, p->exiting ? "程序退出，脚本 %s 已退出"
                                 : "串口已关闭，脚本 %s 已退出",
                   a->lua_script[0] ? a->lua_script : "(已卸载)");
        lua_ext_close(a->lua_vm);
        a->lua_vm = NULL;
        a->lua_script[0] = 0;
    }
    /* 关闭这一路会把这个标签一起收掉，事件流水也就没人看了——不再记"关闭"
     * 那一行。缓冲留着，下一个占用这个槽位的串口进来时由 uv_evt_init 清空。 */
    if (a->view) {
        if (p->annot.view == a->view) annot_session_detach(&p->annot);
        cui_logview_view_destroy(a->view);
        a->view = NULL;
    }
    if (a->rules) {
        cui_logview_rules_destroy(a->rules);
        a->rules = NULL;
    }
    if (a->log_path_w[0]) {
        DeleteFileW(a->log_path_w);
        a->log_path_w[0] = 0;
    }
    a->log_path[0] = 0;
    /* 正则绘图：停匹配、释放折线图与编译对象（槽位复用时会重新从历史恢复） */
    uv_rp_reset(a);
    /* 关闭是「这一路已经不在了」，所以这条消息不再属于某个槽位 */
    if (announce) uv_msg(p, "已关闭 %s", a->name);
    else if (p->msg_slot == a->slot) p->msg_slot = -1;   /* 槽位会被下一路复用，别把旧消息带过去 */
    uv_wait_cancel(a);
    a->stop_deferred_full = false;
    a->stop_deferred_announce = false;
    a->stop_deferred_power_off = false;
    a->used = false;
}

/* 关掉一路串口：线程、句柄、视图、临时文件全部收干净。
 * 若 reader 线程没在超时内退出：不能销毁它仍在使用的 serial / rawlog / wake_evt / 视图 /
 * 槽位；把完整收尾挂起（保留 used=true，槽位不会被复用），由 tick 的 uv_port_stop_step
 * 在确认线程退出后补完。 */
void uv_port_stop(uv_page *p, uv_port *a, bool announce) {
    if (!uv_port_stop_serial(a)) {
        a->stop_deferred_full = true;
        a->stop_deferred_announce = announce;
        return;
    }
    uv_port_stop_finish(p, a, announce);
}

/* 每帧（tick）推进：处理因等待超时而挂起的停止请求。线程退出前只询问不阻塞，
 * 不动任何它可能访问的资源，并预约下一帧继续看。 */
void uv_port_stop_step(cui_ctx *ui, uv_page *p, uv_port *a) {
    if (!a || !a->reader_pending_stop) return;
    if (!uv_port_reap_reader(a, 0)) {
        if (ui) cui_request_wakeup(ui, .03f);
        return;
    }
    /* reader 线程已确认退出，现在补完挂起的收尾是安全的 */
    if (a->stop_deferred_full) {
        bool ann = a->stop_deferred_announce;
        bool was_active = (p->active_slot == a->slot);
        uv_port_stop_finish(p, a, ann);
        uv_tab_sync(p);   /* 槽位真正释放了，标签条同步摘掉 */
        if (was_active) p->active_slot = -1;   /* 原先选中的页已关：回到主页，避免指着空闲槽位 */
    } else if (a->stop_deferred_power_off) {
        a->stop_deferred_power_off = false;
        uv_msg_at(p, a->slot, "已临时关闭 %s", a->name);
        uv_evt(a, UV_LVL_INFO, UV_CAT_PORT, "临时关闭 %s（句柄已释放，面板与日志保留）", a->name);
    }
    /* 拔线后等待重插的那一路：线程已退出，若设备现在就在，再按等待表尝试自动重连 */
    if (a->used && a->wait_insert) uv_wait_resume_scan(ui, p);
}

/* 状态栏里的设备下拉选了另一个口：用同样的参数换设备，失败就把原来的开回来。 */
bool uv_switch_port(cui_ctx *ui, uv_page *p, uv_port *a, const char *name) {
    if (!name || !name[0] || !strcmp(name, a->name)) return false;

    char old[UV_PORT_NAME_CAP];
    snprintf(old, sizeof old, "%s", a->name);
    if (!uv_port_stop_serial(a)) {
        uv_msg_at(p, a->slot, "%s 的接收线程尚未退出，暂时无法切换设备，请稍后重试", old);
        return false;
    }
    uv_wait_cancel(a);              /* 用户主动换成别的口：不再等原来那台回来 */

    snprintf(a->name, sizeof a->name, "%s", name);
    int idx = uv_find_port_name(p, name);
    const char *desc = idx >= 0 && p->ports->items[idx]->device_description
                           ? p->ports->items[idx]->device_description : "";
    snprintf(a->description, sizeof a->description, "%s", desc);
    uv_port_title(a);

    if (!uv_port_open_serial(ui, p, a)) {
        /* 新口开不了：回到原来的设备，别把一个能用的串口换成死面板 */
        snprintf(a->name, sizeof a->name, "%s", old);
        idx = uv_find_port_name(p, old);
        desc = idx >= 0 && p->ports->items[idx]->device_description
                   ? p->ports->items[idx]->device_description : "";
        snprintf(a->description, sizeof a->description, "%s", desc);
        uv_port_title(a);
        uv_port_open_serial(ui, p, a);
        uv_msg_at(p, a->slot, "切换到 %s 失败，已退回 %s", name, old);
        uv_evt(a, UV_LVL_WARN, UV_CAT_PORT, "切换到 %s 失败，已退回 %s", name, old);
        return false;
    }

    char line[64];
    uv_format_line(&a->baud, a->data_bits_index, a->stop_bits_index, a->parity_index,
                   line, sizeof line);
    uv_msg_at(p, a->slot, "已切换到 %s @ %s", a->name, line);
    uv_evt(a, UV_LVL_INFO, UV_CAT_PORT, "切换设备 %s → %s @ %s（参数沿用）", old, a->name, line);
    return true;
}

/* 打开后改参数：直接写 DCB，不用关掉重开；失败就把下拉恢复成实际生效的值。 */
void uv_apply_param(uv_page *p, uv_port *a, uv_param which) {
    if (!a->serial) {
        /* 临时关掉的串口改参数不用报错：新的值记在面板上，重新打开时照它打开，
         * 这里只把这件事写进日志，免得看着像没生效 */
        char line[64];
        uv_format_line(&a->baud, a->data_bits_index, a->stop_bits_index, a->parity_index,
                       line, sizeof line);
        uv_msg_at(p, a->slot, "串口未打开，参数改为 %s，重新打开时生效", line);
        uv_evt(a, UV_LVL_INFO, UV_CAT_CFG, "串口未打开，参数改为 %s（重新打开时生效）", line);
        return;
    }

    /* 改之前的生效值：事件里要写"从什么变成什么"，只写新值等于没写。 */
    char before[32] = "";
    switch (which) {
        case UV_PARAM_BAUD:      snprintf(before, sizeof before, "%d", uv_baud_rate(&a->applied_baud)); break;
        case UV_PARAM_DATA_BITS: snprintf(before, sizeof before, "%s", k_data_bits[a->applied_data_bits]); break;
        case UV_PARAM_STOP_BITS: snprintf(before, sizeof before, "%s", k_stop_bits[a->applied_stop_bits]); break;
        case UV_PARAM_PARITY:    snprintf(before, sizeof before, "%s", k_parities[a->applied_parity]); break;
    }

    BOOL ok = FALSE;
    const char *name = "串口参数";
    int *shown = NULL, *applied = NULL;
    switch (which) {
        case UV_PARAM_BAUD:
            /* 波特率不是单个下标：自定义时 index 与 rate / text 要一起回退，
             * 所以在下面的失败分支里单独处理 */
            ok = win_serial_set_baud_rate(a->serial, (DWORD)uv_baud_rate(&a->baud));
            name = "波特率";
            break;
        case UV_PARAM_DATA_BITS:
            ok = win_serial_set_byte_size(a->serial, uv_data_bits_value(a->data_bits_index));
            name = "数据位"; shown = &a->data_bits_index; applied = &a->applied_data_bits;
            break;
        case UV_PARAM_STOP_BITS:
            ok = win_serial_set_stop_bits(a->serial, uv_stop_bits_value(a->stop_bits_index));
            name = "停止位"; shown = &a->stop_bits_index; applied = &a->applied_stop_bits;
            break;
        case UV_PARAM_PARITY:
            ok = win_serial_set_parity(a->serial, uv_parity_value(a->parity_index));
            name = "校验位"; shown = &a->parity_index; applied = &a->applied_parity;
            break;
    }

    if (!ok) {
        DWORD error = GetLastError();
        if (shown && applied) *shown = *applied;
        if (which == UV_PARAM_BAUD) {
            /* 驱动不接受这个速率（自定义值常见）：连同文本一起退回上一次生效的 */
            int requested = uv_baud_rate(&a->baud);
            a->baud = a->applied_baud;
            uv_msg_at(p, a->slot, "波特率 %d 不被设备接受，已退回 %d（系统错误 %lu）",
                      requested, uv_baud_rate(&a->baud), (unsigned long)error);
            uv_evt(a, UV_LVL_WARN, UV_CAT_CFG, "波特率 %d 不被设备接受，已退回 %d（系统错误 %lu）",
                   requested, uv_baud_rate(&a->baud), (unsigned long)error);
            return;
        }
        uv_msg_at(p, a->slot, "%s实时调整失败（系统错误 %lu）", name, (unsigned long)error);
        uv_evt(a, UV_LVL_WARN, UV_CAT_CFG, "%s实时调整失败（系统错误 %lu）", name,
               (unsigned long)error);
        return;
    }
    if (applied && shown) *applied = *shown;
    if (which == UV_PARAM_BAUD) {
        a->applied_baud = a->baud;
        /* 设备接受了这个速率（自定义值常见）才值得记住：写进配置，下次启动
         * 波特率下拉里就有它，不用再输一遍；同时它也成为主页的预填值。 */
        int rate = uv_baud_rate(&a->baud);
        if (!uv_baud_is_builtin(rate)) cim_config_baud_add(rate);
        cim_config_set_baud_last(rate);
    }

    char line[64];
    uv_format_line(&a->baud, a->data_bits_index, a->stop_bits_index, a->parity_index,
                   line, sizeof line);
    uv_msg_at(p, a->slot, "%s已调整为 %s", name, line);
    /* 事件里写"旧 → 新"：只写新值的话，复盘时看不出这次是"从 9600 改到 115200"
     * 还是"本来就是这个值又被点了一下"。后面再跟一份完整参数，省得回头拼。 */
    char after[32] = "";
    switch (which) {
        case UV_PARAM_BAUD:      snprintf(after, sizeof after, "%d", uv_baud_rate(&a->baud)); break;
        case UV_PARAM_DATA_BITS: snprintf(after, sizeof after, "%s", k_data_bits[a->data_bits_index]); break;
        case UV_PARAM_STOP_BITS: snprintf(after, sizeof after, "%s", k_stop_bits[a->stop_bits_index]); break;
        case UV_PARAM_PARITY:    snprintf(after, sizeof after, "%s", k_parities[a->parity_index]); break;
    }
    uv_evt(a, UV_LVL_INFO, UV_CAT_CFG, "%s %s → %s（当前 %s）", name, before, after, line);
}
