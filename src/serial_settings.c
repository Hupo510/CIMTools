/* ============================================================================
 *  src/serial_settings.c —— 「串口参数设置」抽屉实现（见 serial_settings.h）
 * ==========================================================================*/
#include "serial_settings.h"

#include "appconfig.h"
#include "serial_log.h"
#include "uartview/uartview.h"

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <shellapi.h>

#include <cui/cui_app.h>
#include <cui/cui_icons.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#define SPS_TITLE "串口参数设置"
#define SPS_WIDTH 700.0f
#define SPS_DIR_INPUT_ID "sps.dir_input"

struct serial_panel {
    bool was_open;

    char baud_text[32];
    char baud_err[160];

    char dir_edit[CIM_CONFIG_LOG_DIR_CAP];
    char dir_err[256];
    char watched_cfg_dir[CIM_CONFIG_LOG_DIR_CAP];  /* 上次看到的配置值（侦测外部改动） */

    int clean_idx;                                 /* 0=7天前 1=30天前 2=全部 */

    wchar_t stat_dir_w[1024];
    char stat_dir_u8[CIM_CONFIG_LOG_DIR_CAP];       /* 当前统计对应的已生效目录 */
    serial_log_stats stats;
    char clean_note[384];
    bool clean_note_ok;
};

/* --------------------------------------------------------------------------
 *  小工具
 * --------------------------------------------------------------------------*/
static void sps_scan_dir(serial_panel *p, const wchar_t *dir_w, const char *dir_u8) {
    serial_log_stats_scan(dir_w, &p->stats);
    snprintf(p->stat_dir_u8, sizeof p->stat_dir_u8, "%s", dir_u8 ? dir_u8 : "");
    size_t wcap = sizeof p->stat_dir_w / sizeof p->stat_dir_w[0];
    if (dir_w) {
        wcsncpy(p->stat_dir_w, dir_w, wcap - 1);
        p->stat_dir_w[wcap - 1] = 0;
    } else {
        p->stat_dir_w[0] = 0;
    }
}

/* 重新统计当前「已生效」目录（不看尚未保存的输入框草稿）。 */
static void sps_scan_applied(serial_panel *p) {
    char applied_u8[CIM_CONFIG_LOG_DIR_CAP];
    wchar_t applied_w[1024];
    serial_log_dir_resolve(applied_u8, sizeof applied_u8);
    serial_log_dir_resolve_w(applied_w, (int)(sizeof applied_w / sizeof applied_w[0]));
    sps_scan_dir(p, applied_w, applied_u8);
}

static void sps_sync_cfg_tracking(serial_panel *p) {
    snprintf(p->watched_cfg_dir, sizeof p->watched_cfg_dir, "%s", cim_config_uart_log_dir());
}

static void sps_reset_dir_draft(serial_panel *p) {
    serial_log_dir_resolve(p->dir_edit, sizeof p->dir_edit);
    p->dir_err[0] = 0;
    sps_sync_cfg_tracking(p);
}

static bool sps_parse_baud(const char *text, int *out) {
    if (!text || !text[0]) return false;
    long long v = 0;
    for (const char *c = text; *c; c++) {
        if (*c < '0' || *c > '9') return false;
        v = v * 10 + (*c - '0');
        if (v > 10000000LL) return false;
    }
    if (v < 50 || v > 4000000) return false;
    if (out) *out = (int)v;
    return true;
}

static void sps_add_baud(cui_ctx *ui, serial_panel *p) {
    int rate = 0;
    if (!sps_parse_baud(p->baud_text, &rate)) {
        snprintf(p->baud_err, sizeof p->baud_err, "%s", "波特率应为 50 – 4000000 之间的整数");
        cui_toast(ui, "波特率无效", .description = p->baud_err, .tone = CUI_TONE_WARNING);
        return;
    }
    if (uartview_baud_is_builtin(rate)) {
        p->baud_err[0] = 0;
        char tip[128];
        snprintf(tip, sizeof tip, "%d 已是内置波特率，下拉列表直接可选，无需重复添加", rate);
        cui_toast(ui, "这是内置波特率", .description = tip, .tone = CUI_TONE_INFO);
        return;
    }

    int count_before = cim_config_baud_count();
    bool existed = false;
    for (int i = 0; i < count_before; i++) {
        if (cim_config_baud_at(i) == rate) { existed = true; break; }
    }
    if (!existed && count_before >= CIM_CONFIG_BAUD_MAX) {
        cui_toast(ui, "自定义波特率已满",
                  .description = "最多保存 24 档自定义波特率，可先删除不常用的档位",
                  .tone = CUI_TONE_WARNING, .duration = 4);
        return;
    }
    cim_config_baud_add(rate);
    uartview_page_sync_bauds();
    p->baud_err[0] = 0;
    p->baud_text[0] = 0;
    cui_toast(ui, existed ? "已提前自定义波特率" : "已添加自定义波特率",
              .description = existed ? "该速率原本已在列表中，现已提到最前" : "已写入 config.json",
              .tone = CUI_TONE_SUCCESS);
}

static void sps_remove_baud(cui_ctx *ui, int rate) {
    int last_before = cim_config_baud_last();
    if (cim_config_baud_remove(rate)) {
        uartview_page_sync_bauds();
        char title[96], desc[160];
        snprintf(title, sizeof title, "已删除自定义波特率 %d", rate);
        if (last_before == rate)
            snprintf(desc, sizeof desc, "它原是默认波特率，已回退默认波特率为 115200");
        else
            snprintf(desc, sizeof desc, "主页与状态栏的波特率下拉已同步更新");
        cui_toast(ui, title, .description = desc, .tone = CUI_TONE_INFO, .duration = 4);
    }
}

/* 保存自定义目录；若与默认目录相同则写空串（保持「默认」语义，config 里不留冗余路径）。 */
static bool sps_apply_dir_text(cui_ctx *ui, serial_panel *p, const char *text) {
    char norm[CIM_CONFIG_LOG_DIR_CAP], err[256];
    if (!serial_log_dir_prepare(text, norm, sizeof norm, err, sizeof err)) {
        snprintf(p->dir_err, sizeof p->dir_err, "%s", err[0] ? err : "路径无效");
        cui_toast(ui, "日志目录不可用", .description = p->dir_err,
                  .tone = CUI_TONE_DANGER, .duration = 5);
        return false;
    }
    char def_dir[CIM_CONFIG_LOG_DIR_CAP];
    serial_log_dir_default(def_dir, sizeof def_dir);
    const char *to_save = (_stricmp(norm, def_dir) == 0) ? "" : norm;
    cim_config_set_uart_log_dir(to_save);
    sps_sync_cfg_tracking(p);
    snprintf(p->dir_edit, sizeof p->dir_edit, "%s", norm);
    p->dir_err[0] = 0;
    sps_scan_applied(p);
    p->clean_note[0] = 0;

    cui_toast(ui, "串口日志目录已保存",
              .description = "新打开的串口与点击「清理」后的日志将写入该目录",
              .tone = CUI_TONE_SUCCESS, .duration = 4);
    return true;
}

static void sps_restore_default_dir(cui_ctx *ui, serial_panel *p) {
    cim_config_set_uart_log_dir("");
    sps_reset_dir_draft(p);
    sps_scan_applied(p);
    p->clean_note[0] = 0;
    cui_toast(ui, "已恢复默认日志目录", .description = p->dir_edit,
              .tone = CUI_TONE_SUCCESS, .duration = 4);
}

static void sps_open_dir_in_explorer(cui_ctx *ui, const wchar_t *dir_w) {
    if (!dir_w || !dir_w[0]) return;
    if (!serial_log_dir_ensure_w(dir_w)) {
        cui_toast(ui, "目录不存在或无法创建", .tone = CUI_TONE_WARNING);
        return;
    }
    HINSTANCE r = ShellExecuteW(NULL, L"open", dir_w, NULL, NULL, SW_SHOWNORMAL);
    if ((INT_PTR)r <= 32)
        cui_toast(ui, "打开资源管理器失败", .tone = CUI_TONE_WARNING);
}

static void sps_stat_row(cui_ctx *ui, const char *label, const char *value) {
    cui_row(ui, .width = CUI_FILL, .gap = 10, .align = CUI_ALIGN_CENTER) {
        cui_text(ui, label, .size = 12, .width = CUI_PX(92),
                 .color = CUI_COLOR_TEXT_MUTED, .nowrap = true);
        cui_text(ui, value, .size = 12.5f, .width = CUI_FILL,
                 .color = CUI_COLOR_TEXT_SECONDARY, .nowrap = false);
    }
}

/* ============================================================================
 *  卡片 1：自定义波特率
 * ==========================================================================*/
static void sps_draw_bauds(cui_ctx *ui, serial_panel *p) {
    int count = cim_config_baud_count();
    int last = cim_config_baud_last();

    cui_card(ui, .width = CUI_FILL, .pad = 14, .gap = 10) {
        cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER) {
            cui_text(ui, "自定义波特率", .size = 14, .nowrap = true);
            char btxt[32];
            snprintf(btxt, sizeof btxt, "%d / %d", count, CIM_CONFIG_BAUD_MAX);
            cui_badge(ui, btxt, .tone = CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);
            cui_spacer(ui);
            cui_id_scope(ui, "sps.clear_bauds") {
                cui_disabled_scope(ui, count <= 0) {
                    if (cui_confirm_button(ui, "清空自定义",
                                           .confirm_label = "再点一次确认清空",
                                           .icon = CUI_ICON_TRASH_2,
                                           .variant = CUI_BUTTON_OUTLINE,
                                           .size = CUI_SIZE_SM)) {
                        int removed = cim_config_baud_clear();
                        uartview_page_sync_bauds();
                        char desc[128];
                        snprintf(desc, sizeof desc, "已移除 %d 档自定义波特率，内置波特率保留", removed);
                        cui_toast(ui, "已清空自定义波特率", .description = desc,
                                  .tone = CUI_TONE_INFO, .duration = 4);
                    }
                }
            }
        }

        cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER) {
            int r = cui_input(ui, "sps.baud_input", p->baud_text, sizeof p->baud_text,
                              .placeholder = "输入自定义波特率，如 256000（50–4000000）",
                              .digits_only = true, .size = CUI_SIZE_SM,
                              .font = CUI_FONT_MONO, .width = CUI_FILL);
            if (r & CUI_CHANGED) p->baud_err[0] = 0;
            if (cui_button(ui, "添加", .icon = CUI_ICON_PLUS, .size = CUI_SIZE_SM,
                           .variant = CUI_BUTTON_PRIMARY)) {
                sps_add_baud(ui, p);
            } else if (r & CUI_SUBMITTED) {
                sps_add_baud(ui, p);
            }
        }
        if (p->baud_err[0])
            cui_text(ui, p->baud_err, .size = 11.5f, .color = CUI_COLOR_DANGER, .nowrap = false);

        cui_text(ui, "内置波特率（11 档不可删除）：1200、2400、4800、9600、19200、38400、"
                     "57600、115200、230400、460800、921600",
                 .size = 11.5f, .color = CUI_COLOR_TEXT_MUTED, .nowrap = false);

        if (count <= 0) {
            cui_text(ui, "还没有自定义波特率。可在上方添加，或在主页波特率下拉中输入自定义值并在串口生效后自动记入。",
                     .size = 12, .color = CUI_COLOR_TEXT_MUTED, .nowrap = false);
        } else {
            /* 点击删除先记速率、循环结束后再真删：避免边遍历边改动配置数组 */
            int drop_rate = -1;
            for (int i = 0; i < count; i++) {
                int rate = cim_config_baud_at(i);
                if (rate <= 0) continue;
                cui_push_id_int(ui, rate);
                cui_row(ui, .width = CUI_FILL, .height = 34, .gap = 8, .align = CUI_ALIGN_CENTER) {
                    char num[24];
                    snprintf(num, sizeof num, "%d", rate);
                    cui_text(ui, num, .size = 13, .font = CUI_FONT_MONO,
                             .width = CUI_PX(92), .nowrap = true);
                    bool is_default = (rate == last);
                    cui_badge(ui, is_default ? "当前默认" : "自定义",
                              .tone = is_default ? CUI_TONE_ACCENT : CUI_TONE_NEUTRAL,
                              .size = CUI_SIZE_SM);
                    cui_spacer(ui);
                    if (cui_button(ui, "设为默认", .size = CUI_SIZE_SM,
                                   .variant = CUI_BUTTON_OUTLINE, .disabled = is_default,
                                   .tooltip = "设为主页预填的默认波特率")) {
                        cim_config_set_baud_last(rate);
                        cui_toast(ui, "默认波特率已更新",
                                  .description = "主页「打开串口」将预填该速率",
                                  .tone = CUI_TONE_SUCCESS);
                    }
                    if (cui_icon_button(ui, CUI_ICON_TRASH_2, .size = CUI_SIZE_SM,
                                        .color = CUI_COLOR_TEXT_MUTED,
                                        .tooltip = "删除这条自定义波特率")) {
                        drop_rate = rate;
                    }
                }
                cui_pop_id(ui);
            }
            if (drop_rate > 0) sps_remove_baud(ui, drop_rate);
        }
    }
}

/* ============================================================================
 *  卡片 2：串口日志写入目录
 * ==========================================================================*/
static void sps_draw_dir(cui_ctx *ui, serial_panel *p) {
    bool is_custom = cim_config_uart_log_dir()[0] != 0;
    char applied[CIM_CONFIG_LOG_DIR_CAP];
    serial_log_dir_resolve(applied, sizeof applied);

    cui_card(ui, .width = CUI_FILL, .pad = 14, .gap = 9) {
        cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER) {
            cui_text(ui, "串口日志写入目录", .size = 14, .nowrap = true);
            cui_badge(ui, is_custom ? "自定义" : "默认",
                      .tone = is_custom ? CUI_TONE_INFO : CUI_TONE_NEUTRAL,
                      .dot = true, .size = CUI_SIZE_SM);
            cui_spacer(ui);
            if (cui_button(ui, "打开目录", .icon = CUI_ICON_FOLDER_OPEN,
                           .size = CUI_SIZE_SM, .variant = CUI_BUTTON_OUTLINE,
                           .tooltip = "在资源管理器中打开当前生效的日志目录")) {
                wchar_t wdir[1024];
                serial_log_dir_resolve_w(wdir, (int)(sizeof wdir / sizeof wdir[0]));
                sps_open_dir_in_explorer(ui, wdir);
            }
        }

        cui_text(ui, applied, .size = 11.5f, .color = CUI_COLOR_TEXT_MUTED, .nowrap = false);

        int r = cui_input(ui, SPS_DIR_INPUT_ID, p->dir_edit, sizeof p->dir_edit,
                          .label = "默认写入路径", .placeholder = "例如 D:\\serial-logs",
                          .size = CUI_SIZE_SM, .width = CUI_FILL,
                          .error = p->dir_err[0] ? p->dir_err : NULL);
        if (r & CUI_CHANGED) p->dir_err[0] = 0;
        if (r & CUI_SUBMITTED) sps_apply_dir_text(ui, p, p->dir_edit);

        cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER) {
            if (cui_button(ui, "保存路径", .icon = CUI_ICON_SAVE,
                           .size = CUI_SIZE_SM, .variant = CUI_BUTTON_PRIMARY)) {
                sps_apply_dir_text(ui, p, p->dir_edit);
            }
            if (cui_button(ui, "浏览目录…", .icon = CUI_ICON_FOLDER,
                           .size = CUI_SIZE_SM, .variant = CUI_BUTTON_OUTLINE)) {
                char picked[CIM_CONFIG_LOG_DIR_CAP] = {0};
                cui_file_dialog_opts o;
                memset(&o, 0, sizeof o);
                o.kind = CUI_FILE_FOLDER;
                o.title = "选择串口日志写入目录";
                if (cui_app_file_dialog(NULL, &o, picked, sizeof picked) && picked[0])
                    sps_apply_dir_text(ui, p, picked);
            }
            if (cui_button(ui, "恢复默认", .size = CUI_SIZE_SM,
                           .variant = CUI_BUTTON_OUTLINE, .disabled = !is_custom,
                           .tooltip = "改回默认目录 %LOCALAPPDATA%\\CIMTools\\logs")) {
                sps_restore_default_dir(ui, p);
            }
            cui_spacer(ui);
        }

        cui_text(ui, "串口打开时，原始字节按原始格式写入该目录（如 COM3_20261224_162800_1234_p1.log）；"
                     "界面显示用的临时文件随关串口删除，不受此项影响。",
                 .size = 11.5f, .color = CUI_COLOR_TEXT_MUTED, .nowrap = false);
        cui_text(ui, "保存后对新打开的串口和点「清理」后新建的日志文件生效；"
                     "已经打开的串口继续写各自当前的日志文件。",
                 .size = 11.5f, .color = CUI_COLOR_TEXT_MUTED, .nowrap = false);
    }
}

/* ============================================================================
 *  卡片 3：日志统计与清理
 * ==========================================================================*/
static void sps_run_clean(cui_ctx *ui, serial_panel *p) {
    int days = 7;
    if (p->clean_idx == 1) days = 30;
    else if (p->clean_idx >= 2) days = 0;   /* 0 = 全部未在写入 */

    serial_log_clean_result res;
    bool ok = serial_log_clean(p->stat_dir_w, days, &res);
    char freed[32];
    serial_log_format_size(res.deleted_bytes, freed, sizeof freed);
    char desc[256];
    if (!ok) {
        p->clean_note_ok = false;
        snprintf(p->clean_note, sizeof p->clean_note, "%s", "清理失败：目标目录不存在或不可访问。");
        cui_toast(ui, "日志清理失败", .description = p->clean_note, .tone = CUI_TONE_DANGER);
    } else {
        p->clean_note_ok = true;
        if (res.deleted_count > 0 || res.skipped_count > 0) {
            if (res.skipped_count > 0)
                snprintf(desc, sizeof desc,
                         "已删除 %llu 个日志，释放 %s；跳过 %llu 个（正在写入或无权限，错误码 %lu）。",
                         res.deleted_count, freed, res.skipped_count, (unsigned long)res.error_code);
            else
                snprintf(desc, sizeof desc, "已删除 %llu 个日志，释放 %s。",
                         res.deleted_count, freed);
        } else {
            snprintf(desc, sizeof desc, "没有符合清理条件的旧日志（正在写入的日志始终跳过）。");
        }
        snprintf(p->clean_note, sizeof p->clean_note, "%s", desc);
        cui_toast(ui, "日志清理完成", .description = p->clean_note,
                  .tone = CUI_TONE_SUCCESS, .duration = 5);
    }
    /* 清完立即重新统计，大小和数量反映最新盘面 */
    sps_scan_applied(p);
}

static void sps_draw_stats(cui_ctx *ui, serial_panel *p) {
    serial_log_stats *st = &p->stats;
    static const char *const k_clean_modes[3] = { "7 天前", "30 天前", "全部日志" };

    cui_card(ui, .width = CUI_FILL, .pad = 14, .gap = 9) {
        cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER) {
            cui_text(ui, "日志统计与清理", .size = 14, .nowrap = true);
            cui_badge(ui, ".log 文件", .tone = CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);
            cui_spacer(ui);
            if (cui_button(ui, "刷新统计", .icon = CUI_ICON_ROTATE_CCW,
                           .size = CUI_SIZE_SM, .variant = CUI_BUTTON_OUTLINE)) {
                sps_scan_applied(p);
            }
        }

        char stat_head[CIM_CONFIG_LOG_DIR_CAP + 32];
        snprintf(stat_head, sizeof stat_head, "统计目录：%s",
                 p->stat_dir_u8[0] ? p->stat_dir_u8 : "（未设置）");
        cui_text(ui, stat_head, .size = 11.5f, .color = CUI_COLOR_TEXT_MUTED, .nowrap = false);

        char total_sz[32], busy_sz[32], old7_sz[32], old30_sz[32];
        serial_log_format_size(st->total_bytes, total_sz, sizeof total_sz);
        serial_log_format_size(st->busy_bytes, busy_sz, sizeof busy_sz);
        serial_log_format_size(st->old7_bytes, old7_sz, sizeof old7_sz);
        serial_log_format_size(st->old30_bytes, old30_sz, sizeof old30_sz);

        char line[256];
        if (!st->exists) {
            cui_text(ui, "目录尚未创建，产生第一份串口日志时会自动创建。",
                     .size = 12.5f, .color = CUI_COLOR_TEXT_MUTED, .nowrap = false);
        } else if (st->file_count == 0) {
            cui_text(ui, "当前目录下没有 .log 日志文件。", .size = 12.5f,
                     .color = CUI_COLOR_TEXT_MUTED, .nowrap = true);
        } else {
            snprintf(line, sizeof line, "%s（共 %llu 个文件）", total_sz, st->file_count);
            sps_stat_row(ui, "累计大小", line);
            snprintf(line, sizeof line, "%llu 个 · %s（清理时自动跳过）",
                     st->busy_count, busy_sz);
            sps_stat_row(ui, "正在写入", line);
            snprintf(line, sizeof line, "%llu 个 · %s", st->old7_count, old7_sz);
            sps_stat_row(ui, "7 天前可清", line);
            snprintf(line, sizeof line, "%llu 个 · %s", st->old30_count, old30_sz);
            sps_stat_row(ui, "30 天前可清", line);
            char t0[40], t1[40];
            serial_log_format_time(st->oldest_mtime, t0, sizeof t0);
            serial_log_format_time(st->newest_mtime, t1, sizeof t1);
            snprintf(line, sizeof line, "%s ～ %s", t0[0] ? t0 : "?", t1[0] ? t1 : "?");
            sps_stat_row(ui, "修改时间", line);
        }
        cui_text(ui, "「7/30 天前可清」按文件最后修改时间统计，且不含正在写入的文件。",
                 .size = 11, .color = CUI_COLOR_TEXT_MUTED, .nowrap = false);

        cui_segmented(ui, "sps.clean_mode", k_clean_modes, 3, &p->clean_idx,
                      .full_width = true, .size = CUI_SIZE_SM);

        /* 预计本次清理可释放的体积 */
        unsigned long long est_bytes = 0, est_count = 0;
        if (p->clean_idx == 0) {
            est_bytes = st->old7_bytes; est_count = st->old7_count;
        } else if (p->clean_idx == 1) {
            est_bytes = st->old30_bytes; est_count = st->old30_count;
        } else {
            est_bytes = st->total_bytes > st->busy_bytes ? st->total_bytes - st->busy_bytes : 0;
            est_count = st->file_count > st->busy_count ? st->file_count - st->busy_count : 0;
        }
        char est_sz[32];
        serial_log_format_size(est_bytes, est_sz, sizeof est_sz);
        snprintf(line, sizeof line, "按当前统计预计清理约 %llu 个（%s）；不会删除正在写入的文件。",
                 est_count, est_sz);
        cui_text(ui, line, .size = 11.5f, .color = CUI_COLOR_TEXT_MUTED, .nowrap = false);

        cui_row(ui, .width = CUI_FILL, .gap = 10, .align = CUI_ALIGN_CENTER) {
            cui_id_scope(ui, "sps.clean_logs") {
                if (cui_confirm_button(ui, "清理日志",
                                       .confirm_label = "再点一次确认删除",
                                       .icon = CUI_ICON_TRASH_2,
                                       .variant = CUI_BUTTON_OUTLINE,
                                       .size = CUI_SIZE_SM)) {
                    sps_run_clean(ui, p);
                }
            }
            cui_text(ui, "仅清理上方统计目录直属的 *.log 文件，不递归子目录、不动其它类型文件。",
                     .size = 11.5f, .color = CUI_COLOR_TEXT_MUTED, .width = CUI_FILL,
                     .nowrap = false);
        }

        if (p->clean_note[0]) {
            cui_alert(ui, p->clean_note_ok ? "清理结果" : "清理失败",
                      .description = p->clean_note,
                      .tone = p->clean_note_ok ? CUI_TONE_SUCCESS : CUI_TONE_DANGER);
        }
    }
}

/* ============================================================================
 *  对外接口
 * ==========================================================================*/
serial_panel *serial_panel_create(void) {
    serial_panel *p = (serial_panel *)calloc(1, sizeof *p);
    if (!p) return NULL;
    return p;
}

void serial_panel_destroy(serial_panel *p) {
    free(p);
}

void serial_panel_draw(cui_ctx *ui, serial_panel *p, bool *open) {
    if (!ui || !p || !open) return;

    if (*open && !p->was_open) {
        sps_reset_dir_draft(p);
        sps_scan_applied(p);
        p->clean_note[0] = 0;
        p->baud_err[0] = 0;
    }
    p->was_open = *open;

    /* 其它实例（或手工改 config.json）改了 uart.log_dir：
     * 若输入框没有聚焦编辑，同步草稿；已生效目录的统计也刷新。 */
    if (*open && strcmp(cim_config_uart_log_dir(), p->watched_cfg_dir) != 0) {
        sps_sync_cfg_tracking(p);
        cui_id dir_id = cui_make_id(ui, SPS_DIR_INPUT_ID);
        if (cui_focused_id(ui) != dir_id) sps_reset_dir_draft(p);
        sps_scan_applied(p);
    }

    cui_sheet(ui, SPS_TITLE, open, .side = CUI_SIDE_RIGHT, .size = SPS_WIDTH,
              .description = "管理自定义波特率、默认串口日志写入目录，以及统计和清理积累的原始串口日志。") {
        cui_scroll(ui, .id = "sps.scroll", .width = CUI_FILL, .height = CUI_FILL) {
            cui_column(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 12) {
                sps_draw_bauds(ui, p);
                sps_draw_dir(ui, p);
                sps_draw_stats(ui, p);
            }
        }
    }
}
