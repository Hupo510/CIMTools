/* ============================================================================
 *  src/python_settings.c —— 「Python 运行环境」设置抽屉实现
 * ==========================================================================*/
#include "python_settings.h"

#include "appconfig.h"
#include "python_env.h"

#include <cui/cui_app.h>
#include <cui/cui_icons.h>

#include "lua_python.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PY_PANEL_TITLE "Python 运行环境"
#define PY_PANEL_WIDTH 700.0f

struct python_panel {
    bool was_open;
    bool scanned;
    py_env_candidate cands[PY_ENV_MAX_CANDIDATES + 1];
    int cand_count;
    const char *labels[PY_ENV_MAX_CANDIDATES + 1];

    char sel_dll[PY_ENV_PATH_CAP];
    int sel_idx;

    unsigned env_rev;
    py_env_snapshot snap;
    py_env_pkg pkgs[PY_ENV_PKG_MAX];
    int pkg_count;
};

static void ps_rebuild_labels(python_panel *p) {
    int n = p->cand_count;
    if (n > PY_ENV_MAX_CANDIDATES + 1) n = PY_ENV_MAX_CANDIDATES + 1;
    for (int i = 0; i < n; i++) p->labels[i] = p->cands[i].label;
    p->cand_count = n;
}

/* 保证当前选中的 DLL 在候选列表里（手工浏览或配置里的旧路径），便于下拉显示。 */
static void ps_ensure_selected_listed(python_panel *p) {
    p->sel_idx = -1;
    if (!p->sel_dll[0]) return;
    for (int i = 0; i < p->cand_count; i++) {
        if (_stricmp(p->cands[i].dll, p->sel_dll) == 0) {
            p->sel_idx = i;
            return;
        }
    }
    if (p->cand_count < PY_ENV_MAX_CANDIDATES + 1) {
        py_env_candidate *c = &p->cands[p->cand_count];
        memset(c, 0, sizeof *c);
        snprintf(c->dll, sizeof c->dll, "%s", p->sel_dll);
        snprintf(c->label, sizeof c->label, "当前选择  ·  %s", p->sel_dll);
        p->sel_idx = p->cand_count;
        p->cand_count++;
        ps_rebuild_labels(p);
    }
}

static void ps_scan_candidates(python_panel *p) {
    python_env_rescan_candidates();
    int n = python_env_copy_candidates(p->cands, PY_ENV_MAX_CANDIDATES);
    p->cand_count = n < 0 ? 0 : n;
    ps_rebuild_labels(p);
    ps_ensure_selected_listed(p);
}

static void ps_sync_selected(python_panel *p) {
    python_env_selected_dll(p->sel_dll, sizeof p->sel_dll);
    ps_ensure_selected_listed(p);
}

static void ps_poll_env(python_panel *p) {
    py_env_snapshot s;
    python_env_snapshot(&s);
    p->snap = s;
    if (s.revision != p->env_rev) {
        p->env_rev = s.revision;
        p->pkg_count = python_env_copy_packages(p->pkgs, PY_ENV_PKG_MAX);
        char cur[PY_ENV_PATH_CAP];
        python_env_selected_dll(cur, sizeof cur);
        if (strcmp(cur, p->sel_dll) != 0) {
            snprintf(p->sel_dll, sizeof p->sel_dll, "%s", cur);
            ps_ensure_selected_listed(p);
        }
    }
}

static void ps_choose(python_panel *p, const char *dll) {
    const char *v = dll ? dll : "";
    snprintf(p->sel_dll, sizeof p->sel_dll, "%s", v);
    /* 写共享配置（其它实例同步），并触发后台准备/读取库列表。 */
    cim_config_set_python_dll(p->sel_dll);
    python_env_set_dll(p->sel_dll);
    ps_ensure_selected_listed(p);
    p->env_rev = 0;
}

static const char *ps_state_text(py_env_state st) {
    switch (st) {
    case PY_ENV_WORKING: return "准备中";
    case PY_ENV_READY: return "就绪";
    case PY_ENV_ERROR: return "失败";
    case PY_ENV_IDLE:
    default: return "未配置";
    }
}

static cui_tone ps_state_tone(py_env_state st) {
    switch (st) {
    case PY_ENV_WORKING: return CUI_TONE_INFO;
    case PY_ENV_READY: return CUI_TONE_SUCCESS;
    case PY_ENV_ERROR: return CUI_TONE_DANGER;
    case PY_ENV_IDLE:
    default: return CUI_TONE_NEUTRAL;
    }
}

static void ps_section_head(cui_ctx *ui, const char *title, const char *badge,
                            cui_tone tone, bool badge_on) {
    cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER) {
        cui_text(ui, title, .size = 14, .nowrap = true);
        if (badge_on && badge && badge[0])
            cui_badge(ui, badge, .tone = tone, .dot = true, .size = CUI_SIZE_SM);
        cui_spacer(ui);
    }
}

static void ps_draw_interp(cui_ctx *ui, python_panel *p) {
    cui_card(ui, .width = CUI_FILL, .pad = 14, .gap = 9) {
        ps_section_head(ui, "Python 解释器", NULL, CUI_TONE_NEUTRAL, false);
        int idx = p->sel_idx;
        if (p->cand_count > 0) {
            bool changed = cui_select(ui, "pys.dll", p->labels, p->cand_count, &idx,
                                      .label = "Python DLL", .width = CUI_FILL,
                                      .searchable = true,
                                      .placeholder = "选择 python3XX.dll");
            if (changed && idx >= 0 && idx < p->cand_count) {
                p->sel_idx = idx;
                ps_choose(p, p->cands[idx].dll);
            }
        } else {
            cui_text(ui, "未检测到 Python 3 安装；请点击「浏览 DLL…」手动选择。",
                     .size = 12, .color = CUI_COLOR_TEXT_MUTED, .nowrap = false);
        }
        cui_row(ui, .gap = 8, .align = CUI_ALIGN_CENTER) {
            if (cui_button(ui, "浏览 DLL…", .icon = CUI_ICON_FOLDER_OPEN,
                           .size = CUI_SIZE_SM, .variant = CUI_BUTTON_OUTLINE)) {
                char path[PY_ENV_PATH_CAP] = {0};
                cui_file_dialog_opts o;
                memset(&o, 0, sizeof o);
                o.kind = CUI_FILE_OPEN;
                o.title = "选择 Python DLL";
                o.filter_name = "Python DLL";
                o.filter = "dll";
                if (cui_app_file_dialog(NULL, &o, path, sizeof path) && path[0])
                    ps_choose(p, path);
            }
            if (cui_button(ui, "重新扫描", .icon = CUI_ICON_ROTATE_CCW,
                           .size = CUI_SIZE_SM, .variant = CUI_BUTTON_OUTLINE)) {
                ps_scan_candidates(p);
            }
        }
        if (p->sel_dll[0]) {
            cui_text(ui, p->sel_dll, .size = 11.5f, .color = CUI_COLOR_TEXT_MUTED,
                     .nowrap = false);
        } else {
            cui_text(ui, "尚未选择 Python DLL。", .size = 11.5f,
                     .color = CUI_COLOR_TEXT_MUTED, .nowrap = true);
        }
    }
}

static void ps_draw_venv(cui_ctx *ui, python_panel *p) {
    const py_env_snapshot *s = &p->snap;
    cui_card(ui, .width = CUI_FILL, .pad = 14, .gap = 8) {
        ps_section_head(ui, "虚拟环境", ps_state_text(s->state), ps_state_tone(s->state), true);
        if (s->state == PY_ENV_WORKING) {
            cui_row(ui, .gap = 8, .align = CUI_ALIGN_CENTER) {
                cui_spinner(ui, 14);
                cui_text(ui, s->message[0] ? s->message : "正在准备虚拟环境…",
                         .size = 12, .color = CUI_COLOR_TEXT_SECONDARY, .nowrap = false);
            }
        } else if (s->message[0]) {
            cui_text(ui, s->message, .size = 12,
                     .color = s->state == PY_ENV_ERROR ? CUI_COLOR_TEXT_SECONDARY
                                                       : CUI_COLOR_TEXT_MUTED,
                     .nowrap = false);
        }
        if (s->state == PY_ENV_ERROR) {
            cui_alert(ui, "Python 环境准备失败", .description = s->message, .tone = CUI_TONE_DANGER);
        } else if (s->venv_dir[0]) {
            char line[PY_ENV_PATH_CAP + 32];
            snprintf(line, sizeof line, "虚拟环境目录：%s", s->venv_dir);
            cui_text(ui, line, .size = 11.5f, .color = CUI_COLOR_TEXT_MUTED, .nowrap = false);
            if (s->version[0]) {
                snprintf(line, sizeof line, "按 Python %s 创建（每个版本独立目录）", s->version);
                cui_text(ui, line, .size = 11.5f, .color = CUI_COLOR_TEXT_MUTED, .nowrap = true);
            }
        } else {
            cui_text(ui, "选择 DLL 后会在 %LOCALAPPDATA%\\CIMTools\\script\\.venv\\<版本> "
                         "下创建虚拟环境并自动安装 pip。",
                     .size = 11.5f, .color = CUI_COLOR_TEXT_MUTED, .nowrap = false);
        }
        /* 已加载的内嵌解释器与当前所选 DLL 不一致时给出提示（不热切换）。 */
        const char *loaded = lex_python_runtime_dll();
        if (loaded && loaded[0] && p->sel_dll[0] && _stricmp(loaded, p->sel_dll) != 0) {
            char note[PY_ENV_PATH_CAP + 64];
            snprintf(note, sizeof note, "Lua 内置 Python 当前已加载：%s（切换 DLL 需重启生效）", loaded);
            cui_text(ui, note, .size = 11.5f, .color = CUI_COLOR_TEXT_MUTED, .nowrap = false);
        }
    }
}

static void ps_draw_packages(cui_ctx *ui, python_panel *p) {
    const py_env_snapshot *s = &p->snap;
    cui_card(ui, .width = CUI_FILL, .height = CUI_FILL, .pad = 14, .gap = 8) {
        cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER) {
            cui_text(ui, "已安装的第三方库", .size = 14, .nowrap = true);
            if (s->state == PY_ENV_READY) {
                char cnt[32];
                snprintf(cnt, sizeof cnt, "%d 个", p->pkg_count);
                cui_badge(ui, cnt, .tone = CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);
            }
            cui_spacer(ui);
            if (cui_button(ui, "刷新", .icon = CUI_ICON_ROTATE_CCW, .size = CUI_SIZE_SM,
                           .variant = CUI_BUTTON_OUTLINE,
                           .disabled = s->state != PY_ENV_READY)) {
                p->env_rev = 0;
                python_env_refresh();
            }
        }
        if (s->state == PY_ENV_WORKING) {
            cui_row(ui, .gap = 8, .align = CUI_ALIGN_CENTER) {
                cui_spinner(ui, 14);
                cui_text(ui, "正在读取虚拟环境中的库…", .size = 12,
                         .color = CUI_COLOR_TEXT_SECONDARY, .nowrap = true);
            }
        } else if (s->state != PY_ENV_READY) {
            cui_text(ui, s->state == PY_ENV_ERROR ? "环境准备失败，暂无库信息。"
                                                   : "请先选择 Python DLL 并等待虚拟环境创建完成。",
                     .size = 12, .color = CUI_COLOR_TEXT_MUTED, .nowrap = false);
        } else if (p->pkg_count <= 0) {
            cui_text(ui, "该虚拟环境中还没有安装任何包。", .size = 12,
                     .color = CUI_COLOR_TEXT_MUTED, .nowrap = true);
        } else {
            cui_table_column cols[2];
            memset(cols, 0, sizeof cols);
            cols[0].title = "库";
            cols[0].width = CUI_FILL;
            cols[1].title = "版本";
            cols[1].width = CUI_PX(140);
            cui_table(ui, "pys.pkgs", cols, 2, .height = CUI_FILL, .striped = true,
                      .compact = true) {
                for (int i = 0; i < p->pkg_count; i++) {
                    cui_table_row(ui, false);
                    cui_table_cell_text(ui, p->pkgs[i].name);
                    cui_table_cell_text(ui, p->pkgs[i].version);
                }
            }
        }
    }
}

python_panel *python_panel_create(void) {
    python_panel *p = (python_panel *)calloc(1, sizeof *p);
    if (!p) return NULL;
    p->sel_idx = -1;
    return p;
}

void python_panel_destroy(python_panel *p) { free(p); }

void python_panel_draw(cui_ctx *ui, python_panel *p, bool *open) {
    if (!ui || !p || !open) return;
    if (*open && !p->was_open) {
        if (!p->scanned) {
            p->scanned = true;
            ps_scan_candidates(p);
        }
        ps_sync_selected(p);
        p->env_rev = 0;
        ps_poll_env(p);
    }
    p->was_open = *open;
    ps_poll_env(p);

    cui_sheet(ui, PY_PANEL_TITLE, open, .side = CUI_SIDE_RIGHT, .size = PY_PANEL_WIDTH,
              .description = "选择 Python DLL 后自动在 %LOCALAPPDATA%\\CIMTools\\script\\.venv\\<版本> "
                             "下创建虚拟环境并安装 pip。\n"
                             "该环境用于终端 python 命令与 Lua 的 python 模块；下方列出已安装的库及版本。") {
        cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .gap = 12) {
            ps_draw_interp(ui, p);
            ps_draw_venv(ui, p);
            ps_draw_packages(ui, p);
        }
    }
}
