/* ============================================================================
 *  src/lexer_settings.c —— 词法渲染规则设置面板
 * ----------------------------------------------------------------------------
 *  一、界面
 * ----------------------------------------------------------------------------
 *  设置菜单 →「词法渲染规则…」打开右侧抽屉（cui_sheet）。抽屉里一行一条规则，
 *  从左到右：
 *
 *      ⠿  规则文本（等宽、字色=规则色）  [Aa|ab|.*]  [B|I|U]  [■|■]  🗑
 *
 *  第一组三个图标按钮依次是：区分大小写、全词匹配、使用正则表达式（图标与查找栏
 *  同一套，不写字，标签只出现在提示气泡里）。紧跟着的第二组是字形三连：粗体、
 *  斜体、下划线——三件事互相独立，用 cui_toggle_group 圈成一个圆角矩形，读起来
 *  是"同一个词的三种排法"，不是一个词三个无关开关。最后的前景、背景两个取色器
 *  用 cui_group 圈在同一个圆角矩形里：它们是同一条规则的两个颜色，分开画就成了
 *  两个孤立的色块。
 *
 *  行用 cui_reorder_item 构建，所以整行可以拖动排序：**越靠前优先级越高**。
 *  这是组件扫描器的实现约定（widget/cui_logview_scan.c）：规则按**倒序**应用，
 *  后画的覆盖先画的，所以下标最小的规则最后落笔、能压住所有重叠区域。
 *  拖动排序改的就是"谁最后落笔"。
 *
 *  二、为什么每行都是 30 点高
 * ----------------------------------------------------------------------------
 *  插件式控件很容易"一个大一个小"：输入框默认按行高撑（28.5），取色器以前写死
 *  36，切换组按 control_sm=30。这里统一用 LP_ROW_H = 30：输入框显式 `height`，
 *  取色器走 SM 紧凑形态并放进 cui_group（组高 = 控件高，成员扣掉 3+3 内边距），
 *  切换组与图标按钮用 CUI_SIZE_SM，行高就自然对齐了。
 *
 *  三、颜色预览
 * ----------------------------------------------------------------------------
 *  规则色直接画进输入框的颜色里（cui_input 的 font/color/background 选项），
 *  并且用组件那套主题换算先算一遍——面板里看到的颜色就是日志正文里会出现的
 *  颜色。两件事都要算，顺序也和正文一致：
 *      背景 = cui_logview_background_for_theme（深色下压明度）
 *           → 合成到日志画布上（半透明背景看到的也是合成后的实色）
 *      前景 = cui_logview_foreground_for_theme（按最终底色做对比度兜底）
 *  底色因此是"日志画布 + 换算后的规则底色"，而不是配置里那个原值：只换前景、
 *  背景留原色的话，深色主题下输入框里会浮着一块浅色底，字完全看不清。
 *  字体用 cui_logview_mono_font：和正文同一套 Consolas + NSimSun 与编辑器行框。
 *
 *  四、草稿与落盘
 * ----------------------------------------------------------------------------
 *  面板改的是本地草稿，去抖 250 ms 后：
 *      ① 先用 cui_logview_rules_create 试编译（拿到 PCRE2 的报错位置）
 *      ② 通过才 cim_config_set_rules 写配置 —— 正则写错时盘上仍是上一版好规则，
 *         正文不会突然变成一片单色；错误只显示在抽屉顶部。
 *  关闭抽屉时补一次应用，改完直接点关闭也不会丢。
 *
 *  规则文本输入框**不走按键即生效**：打字只改草稿，失焦或回车才提交（见规则行
 *  ① 号注释）。每按一个键就重编译整张规则表、重扫整屏，代价是正文不停地"失去
 *  高亮 → 补回来"，看起来就是改规则时日志一直在闪。
 *
 *  五、id 命名空间
 * ----------------------------------------------------------------------------
 *  cui_reorder_item 内部按"行下标"派生 id，删掉一行后同一个 id 会落到另一条规则
 *  上，输入框的撤销栈、光标位置就串了。所以每条规则带一个只增不复用的 uid，
 *  行内控件全部在 `cui_push_id_int(uid)` 下构建。
 * ==========================================================================*/

#include "lexer_settings.h"

#include "appconfig.h"       /* 规则表（全局唯一一份） */
#include "cui_logview.h"     /* 规则结构、等宽字体、主题色换算 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* 行内控件的统一高度。与 CUI 的 control_sm 一致；取色器/输入框都按这个值走，
 * 否则会出现"输入框 28.5、取色器 30、删除按钮 26"的高低差。 */
#define LP_ROW_H 30.0f

/* 打字的去抖窗口：太短会在每个按键都编译一次 64 条正则，太长会觉得"卡"。 */
#define LP_DEBOUNCE 0.25

#define LP_TITLE "词法渲染规则"
#define LP_WIDTH 700.0f

/* 一条规则的草稿。`rule.pattern` 永远指向自己的 text，不指向配置缓冲区：
 * 草稿要能独立于配置存活（配置可能被别的实例改掉）。 */
typedef struct lp_slot {
    cui_logview_rule rule;
    char text[CIM_CONFIG_PATTERN_CAP];
    int uid;                    /* 只增不复用的 id 命名空间，见文件头第五节 */
} lp_slot;

struct lexer_panel {
    lp_slot slot[CIM_CONFIG_RULE_MAX];
    int order[CIM_CONFIG_RULE_MAX];   /* 显示顺序 → slot 下标 */
    int count;
    int next_uid;
    bool was_open;
    bool dirty;                       /* 有未落盘的修改 */
    /* 有"打了字但还没提交"的规则文本（焦点还在输入框里）。提交时机是失焦 /
     * 回车 / 关闭抽屉（见规则行 ① 号注释），提交后与其它改动一样走去抖落盘。 */
    bool text_pending;
    double touched_at;                /* 最后一次修改的时间戳 */
    bool error_valid;
    char error[192];
    /* 面板用的等宽字体在本上下文里只取一次。cui_logview_mono_font() 会新建
     * 两个 DirectWrite 字体对象（Consolas + NSimSun，各约 7 KB）；旧代码把它
     * 写在每帧路径的顶部，成了"每帧泄漏 15 KB"——挂机一晚就是几个 GB。 */
    cui_ctx *font_owner;
    cui_font font;
};

/* ----------------------------------------------------------------------------
 *  草稿维护
 * --------------------------------------------------------------------------*/

/* 结构体一移动（删行时的 memmove），内部 pattern 指针就失效了，统一重指一遍。 */
static void lp_repoint(lexer_panel *p) {
    for (int i = 0; i < p->count; i++) p->slot[i].rule.pattern = p->slot[i].text;
}

/* 正则模式下另外两个开关必须关（互斥）。数据层也归一化，否则 UI 显示"关"
 * 但扫描器仍按"区分大小写"走，面板和正文会各说一套。 */
static void lp_normalize(cui_logview_rule *r) {
    if (r->regex) { r->case_sensitive = false; r->whole_word = false; }
}

/* 从全局配置读一份草稿。打开抽屉时调一次：期间别的实例改了配置也不会把
 * 正在编辑的内容冲掉（只在打开那一刻同步）。 */
static void lp_load(lexer_panel *p) {
    size_t n = 0;
    const cui_logview_rule *rules = cim_config_rules(&n);
    p->count = (int)(n > CIM_CONFIG_RULE_MAX ? CIM_CONFIG_RULE_MAX : n);
    p->next_uid = 1;
    for (int i = 0; i < p->count; i++) {
        lp_slot *s = &p->slot[i];
        s->rule = rules[i];
        lp_normalize(&s->rule);
        snprintf(s->text, sizeof s->text, "%s", rules[i].pattern ? rules[i].pattern : "");
        s->rule.pattern = s->text;
        s->uid = p->next_uid++;
        p->order[i] = i;
    }
    p->dirty = false;
    p->text_pending = false;
    p->error_valid = false;
}

static void lp_add(lexer_panel *p) {
    if (p->count >= CIM_CONFIG_RULE_MAX) return;
    lp_slot *s = &p->slot[p->count];
    memset(s, 0, sizeof *s);
    s->rule.pattern = s->text;
    /* 新规则默认：字面量、不区分大小写、不整词、中性紫。日志里大小写混杂是常态，
     * 默认不区分更省事；灰/黑在深色和浅色下都容易被当成"没设颜色"，紫色一眼能
     * 看出这是新加的一条。 */
    s->rule.foreground = 0x8b5cf6;
    s->uid = p->next_uid++;
    p->order[p->count] = p->count;
    p->count++;
}

static void lp_delete(lexer_panel *p, int slot) {
    int pos = -1;
    for (int k = 0; k < p->count; k++) if (p->order[k] == slot) { pos = k; break; }
    if (pos < 0) return;
    memmove(&p->order[pos], &p->order[pos + 1], sizeof(int) * (size_t)(p->count - pos - 1));
    memmove(&p->slot[slot], &p->slot[slot + 1], sizeof(lp_slot) * (size_t)(p->count - slot - 1));
    p->count--;
    for (int k = 0; k < p->count; k++) if (p->order[k] > slot) p->order[k]--;
    lp_repoint(p);
}

static unsigned lp_pack(cui_color c) {
    return ((unsigned)c.r << 16) | ((unsigned)c.g << 8) | (unsigned)c.b;
}

/* ----------------------------------------------------------------------------
 *  写回配置
 * --------------------------------------------------------------------------*/

static void lp_fail(lexer_panel *p, const char *detail) {
    snprintf(p->error, sizeof p->error, "%s", detail && detail[0] ? detail : "规则无法编译");
    p->error_valid = true;
}

/* 试编译 → 通过才写盘。返回是否真的改了全局规则。 */
static bool lp_apply(lexer_panel *p) {
    cui_logview_rule list[CIM_CONFIG_RULE_MAX];
    size_t n = 0;
    for (int k = 0; k < p->count; k++) {
        lp_slot *s = &p->slot[p->order[k]];
        if (!s->text[0]) continue;          /* 空规则不参与：零长匹配会让扫描器判 INVALID */
        list[n] = s->rule;
        lp_normalize(&list[n]);
        list[n].pattern = s->text;
        n++;
    }
    if (!n) {
        lp_fail(p, "至少要有一条非空规则");
        return false;
    }
    cui_logview_rules *probe = NULL;
    char detail[160] = {0};
    cui_logview_status status = cui_logview_rules_create(list, n, &probe, detail, sizeof detail);
    if (status != CUI_LOGVIEW_OK) { lp_fail(p, detail); return false; }
    cui_logview_rules_destroy(probe);
    if (!cim_config_set_rules(list, n)) { lp_fail(p, "写配置失败"); return false; }
    p->error_valid = false;
    return true;
}

/* ----------------------------------------------------------------------------
 *  一行的构建
 * --------------------------------------------------------------------------*/

/* 日志画布。预览的底色必须取日志视图自己那套主题（深色 #151a22 / 浅色
 * #ffffff），不能拿面板的 BACKGROUND/SURFACE 顶替——两套底色亮度差一截，
 * 背景换算（深色压明度）和 4.5:1 兜底算出来的前景色都会跟着偏。
 * CUI 不对外暴露明暗模式，只能看背景令牌的亮度：深色 0.18、浅色 1.0，
 * 阈值取中间，以后再调主题也翻不过去。 */
static cui_color lp_canvas(cui_ctx *ui) {
    cui_color bg = cui_color_of(ui, CUI_COLOR_BACKGROUND);
    float lum = (0.2126f * bg.r + 0.7152f * bg.g + 0.0722f * bg.b) / 255.0f;
    cui_logview_theme t;
    if (lum >= 0.5f) cui_logview_theme_light(&t);
    else             cui_logview_theme_default(&t);
    return t.background;
}

/* 与组件里 lv_style_over 相同的整数 alpha 合成，结果不透明。 */
static cui_color lp_over(cui_color f, cui_color b) {
    unsigned a = f.a;
    return (cui_color){(uint8_t)((f.r * a + b.r * (255 - a) + 127) / 255),
                       (uint8_t)((f.g * a + b.g * (255 - a) + 127) / 255),
                       (uint8_t)((f.b * a + b.b * (255 - a) + 127) / 255), 255};
}

/* 规则色 → 面板里真正画出来的颜色。顺序与正文一致（见 widget/cui_logview_view.c
 * 的 lv_resolve_style）：背景先按主题换算、再合成到日志画布上，前景最后按这个
 * 最终底色做对比度修正。
 * 两边颜色都必须是**已适配**的：以前输入框底色填的是配置里的原值，深色主题下
 * 会露出一整块浅色底，而字又是按暗底算出来的亮色，压在浅底上几乎看不清。 */
static void lp_ink(cui_color canvas, const cui_logview_rule *r, cui_color *ink, cui_color *back) {
    cui_color bg = r->background_set ? CUI_RGB(r->background) : CUI_TRANSPARENT;
    /* fixed_background 表示"不要适配"，组件那边同样跳过 ADAPT_BACKGROUND。 */
    if (bg.a && !r->fixed_background) bg = cui_logview_background_for_theme(bg, canvas);
    cui_color layer = bg.a ? lp_over(bg, canvas) : canvas;
    *back = layer;
    *ink = cui_logview_foreground_for_theme(CUI_RGB(r->foreground), layer, canvas);
}

/* 三个互斥选项。返回是否变化。
 * 图标与查找栏完全一致（Aa / 带框 ab / .*），不写字，省下来的宽度留给规则文本；
 * 标签只在提示气泡里出现。
 * 规则：正则开启 ⇒ 大小写/整词强制关闭；大小写或整词开启 ⇒ 正则关闭；
 * 大小写与整词可以同时开。 */
static bool lp_flags(cui_ctx *ui, cui_logview_rule *rule) {
    static const char *const icons[3] = { CUI_CODICON_CASE_SENSITIVE, CUI_CODICON_WHOLE_WORD, CUI_CODICON_REGEX };
    /* 提示文案随模式变：正则接管后前两项不生效，"关着"不等于"不区分大小写"，
     * 得在模式里自己写 (?i) / \b。否则用户会以为开了正则就自动忽略大小写。 */
    const char *labels[3] = { "区分大小写", "全词匹配", "使用正则表达式" };
    if (rule->regex) {
        labels[0] = "区分大小写（正则模式下不生效，用 (?i) 表示不区分）";
        labels[1] = "全词匹配（正则模式下不生效，用 \\b 自己写边界）";
    }
    /* 正则模式下另两个强制显示为关：它们决定的是"非正则"的匹配方式。 */
    bool prev[3] = { rule->case_sensitive && !rule->regex,
                     rule->whole_word && !rule->regex,
                     rule->regex };
    bool vals[3] = { prev[0], prev[1], prev[2] };
    if (!cui_toggle_group(ui, "flags", labels, 3, vals,
                          .icons = icons, .icon_only = true, .size = CUI_SIZE_SM)) return false;
    if (vals[2] && !prev[2]) { vals[0] = false; vals[1] = false; }            /* 刚打开正则 */
    else if ((vals[0] && !prev[0]) || (vals[1] && !prev[1])) vals[2] = false; /* 刚打开另两个之一 */
    rule->regex = vals[2];
    /* 正则在位时以"大小写关"为准（= 不区分大小写），退出正则后沿用这个状态。 */
    rule->case_sensitive = !vals[2] && vals[0];
    rule->whole_word = !vals[2] && vals[1];
    return true;
}

/* 字形三连：粗体 / 斜体 / 下划线。三者互相独立，可以任意组合。
 * 用 cui_toggle_group：外框一个圆角矩形、组内三项各自带选中底色，和左边那组
 * 匹配选项（也是 toggle group）读起来是同一种控件；若换成三个散按钮，视觉上会和
 * 右边的前景/背景色块混成一片。
 * 只放 B / I / U 三个字形图标，不写字——它们是排版里的通用记号，一眼就认得，
 * 省下来的宽度留给规则文本（这一行已经挤了六个控件）。中文名在提示气泡里。 */
static bool lp_style(cui_ctx *ui, cui_logview_rule *rule) {
    static const char *const icons[3] = { CUI_ICON_BOLD, CUI_ICON_ITALIC, CUI_ICON_UNDERLINE };
    static const char *const labels[3] = { "粗体", "斜体", "下划线" };
    bool vals[3] = { rule->bold, rule->italic, rule->underline };
    if (!cui_toggle_group(ui, "style", labels, 3, vals,
                          .icons = icons, .icon_only = true, .size = CUI_SIZE_SM)) return false;
    rule->bold = vals[0];
    rule->italic = vals[1];
    rule->underline = vals[2];
    return true;
}

/* 前景/背景两个紧凑取色器，圈在同一个圆角矩形里（cui_group）：它们是"同一条规则
 * 的两个颜色"，分开画就是两个孤零零的色块，看不出是一对。组内取色器自动收成贴边
 * 色块，外框由组画，和右邻的字形组、左邻的匹配组是同一套外壳。 */
static bool lp_colors(cui_ctx *ui, cui_logview_rule *rule) {
    bool changed = false;
    cui_color fg = CUI_RGB(rule->foreground);
    cui_color bg = rule->background_set ? CUI_RGB(rule->background) : CUI_TRANSPARENT;
    cui_group(ui, CUI_SIZE_SM) {
        if (cui_color_picker_ex(ui, "fg", &fg, &(cui_color_picker_opts){
                .size = CUI_SIZE_SM, .compact = true })) {
            rule->foreground = lp_pack(fg);
            changed = true;
        }
        cui_tooltip(ui, "前景颜色（文字颜色）");

        if (cui_color_picker_ex(ui, "bg", &bg, &(cui_color_picker_opts){
                .size = CUI_SIZE_SM, .compact = true, .allow_clear = true })) {
            if (!bg.a) {                        /* 透明 = 没有背景 */
                rule->background = 0;
                rule->background_set = false;
            } else {
                rule->background = lp_pack(bg);
                rule->background_set = true;
                rule->fixed_background = false; /* 跟随主题做明度适配，别锁死原色 */
            }
            changed = true;
        }
        cui_tooltip(ui, "背景颜色（弹层里可设为透明）");
    }
    return changed;
}

/* ----------------------------------------------------------------------------
 *  面板
 * --------------------------------------------------------------------------*/

lexer_panel *lexer_panel_create(void) {
    lexer_panel *p = (lexer_panel *)calloc(1, sizeof *p);
    return p;
}

void lexer_panel_destroy(lexer_panel *p) { free(p); }

bool lexer_panel_draw(cui_ctx *ui, lexer_panel *p, bool *open) {
    if (!p || !ui || !open) return false;

    if (*open && !p->was_open) lp_load(p);
    bool changed = false;

    /* 关闭时补一次应用：用户可能刚输完就点 ×，不能等去抖。打了字还没失焦的
     * 也算改动——输入框跟着抽屉一起消失，不会再收到 BLURRED。 */
    if (!*open && p->text_pending) { p->text_pending = false; p->dirty = true; }
    if (!*open && p->dirty) { changed |= lp_apply(p); p->dirty = false; }

    bool touched = false;
    int drop = -1;
    bool add = false, reset = false;

    cui_sheet(ui, LP_TITLE, open, .side = CUI_SIDE_RIGHT, .size = LP_WIDTH,
              .description = "越靠前优先级越高：靠前的规则会覆盖靠后的规则的重叠部分。") {
        /* 字体在 body 里取，不是函数顶部：cui_sheet 的 body 只在抽屉真正绘制时
         * 才执行（关闭且收尾动画结束后 begin 返回 false，整个 body 都不跑），
         * 所以抽屉关着时连取字体这一步都没有。取到之后缓存在面板里，之后每帧
         * 只是一次指针比较。 */
        if (p->font_owner != ui) { p->font_owner = ui; p->font = cui_logview_mono_font(ui); }
        cui_font mono = p->font;
        /* 预览基准色：一帧一次就够（每条规则都要用，但它只跟明暗有关）。 */
        cui_color canvas = lp_canvas(ui);
        /* ---- 工具行 ---- */
        cui_row(ui, .gap = 8) {
            if (cui_button(ui, "新增规则", .icon = CUI_ICON_PLUS, .size = CUI_SIZE_SM,
                           .disabled = p->count >= CIM_CONFIG_RULE_MAX,
                           .tooltip = p->count >= CIM_CONFIG_RULE_MAX ? "已达上限" : "在末尾加一条规则")) {
                add = true;
            }
            if (cui_button(ui, "恢复默认", .icon = CUI_ICON_ROTATE_CCW, .size = CUI_SIZE_SM,
                           .variant = CUI_BUTTON_GHOST, .tooltip = "换回内置的 11 条规则")) {
                reset = true;
            }
            char count[64];
            snprintf(count, sizeof count, "共 %d 条 / 上限 %d", p->count, CIM_CONFIG_RULE_MAX);
            cui_text(ui, count, .size = 12, .color = CUI_COLOR_TEXT_MUTED, .nowrap = true);
        }

        if (p->error_valid) {
            cui_alert(ui, "规则还没有生效", .description = p->error, .tone = CUI_TONE_DANGER);
        }

        /* ---- 规则列表 ----
         * 行外壳压紧（内边距 6/10/4、行内间距 6）：一行就是一条规则，内容全是
         * 30 点高的紧凑控件，按默认的 10/14/8 会显得空。行高因此是 30+6+6+边框，
         * 一屏能多放两条。 */
        cui_reorder_begin(ui, "lexer/rules", p->order, p->count,
                          .gap = 6, .pad = 6, .pad_left = 10, .pad_right = 4);
        for (int k = 0; k < p->count; k++) {
            const int slot = p->order[k];
            lp_slot *s = &p->slot[slot];
            bool row_dirty = false;

            cui_reorder_item(ui, k) {
                cui_push_id_int(ui, s->uid);

                /* ① 规则文本：等宽、字色/底色就是规则色，高度与右侧控件一致。
                 * 打字只改草稿（cui_input 直接写 s->text），不提交：每按一个键就
                 * 重编译一遍正则表、重扫整屏，既白烧 CPU，也会让正文反复失去高亮
                 * ——那正是"改规则时日志闪个不停"的来源。焦点离开或回车才提交。 */
                cui_color ink, back;
                lp_ink(canvas, &s->rule, &ink, &back);
                int flags = cui_input(ui, "pattern", s->text, sizeof s->text,
                                      .placeholder = "要着色的文本或正则",
                                      .size = CUI_SIZE_SM,
                                      .width = CUI_FILL,
                                      .height = LP_ROW_H,
                                      .font = mono,
                                      .color = ink,
                                      .background = back);
                if (flags & CUI_CHANGED) p->text_pending = true;
                /* 只有"确实改过、且这次要点火"才提交：没改过就失焦（对着输入框
                 * 点一下再点开）不该触发一次重编规则。 */
                if (p->text_pending && (flags & (CUI_SUBMITTED | CUI_BLURRED))) {
                    p->text_pending = false;
                    row_dirty = true;
                }

                /* ② 三个匹配选项（互斥逻辑见 lp_flags） */
                if (lp_flags(ui, &s->rule)) row_dirty = true;

                /* ③ 字形三连：粗体 / 斜体 / 下划线（独立开关） */
                if (lp_style(ui, &s->rule)) row_dirty = true;

                /* ④ 前景 / 背景 */
                if (lp_colors(ui, &s->rule)) row_dirty = true;

                /* ⑤ 删除 */
                if (cui_icon_button(ui, CUI_ICON_TRASH_2, .size = CUI_SIZE_SM,
                                    .color = CUI_COLOR_TEXT_MUTED,
                                    .tooltip = "删除这条规则")) {
                    drop = slot;
                }

                cui_pop_id(ui);
            }
            if (row_dirty) touched = true;
        }
        if (cui_reorder_end(ui)) touched = true;

        if (!p->count) {
            cui_text(ui, "还没有规则。点上面的「新增规则」加一条。",
                     .size = 12, .color = CUI_COLOR_TEXT_MUTED, .nowrap = true);
        }
    }

    /* ---- 结构变化（增/删/恢复默认）必须放在列表之后处理 ---- */
    if (add) { lp_add(p); touched = true; }
    if (drop >= 0) { lp_delete(p, drop); touched = true; }
    if (reset) {
        cim_config_reset_rules();
        lp_load(p);
        changed = true;          /* 配置已换，页面要重载 */
        touched = false;
    }

    /* ---- 去抖落盘 ---- */
    if (touched) {
        p->dirty = true;
        p->touched_at = cui_time(ui);
        /* 用户停手后还要出一帧才能跑完去抖；不排唤醒的话窗口静止就不再出帧了。 */
        cui_request_wakeup(ui, (float)LP_DEBOUNCE + 0.02f);
    }
    if (p->dirty && cui_time(ui) - p->touched_at >= LP_DEBOUNCE) {
        changed |= lp_apply(p);
        p->dirty = false;
    }
    /* 抽屉是在这一帧里被用户在内部关掉的：下一次 draw 开头会补应用，
     * 这里只记状态，避免同一帧重复写盘。 */
    p->was_open = *open;
    return changed;
}
