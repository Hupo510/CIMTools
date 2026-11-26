/*
 * CUI 组件实验室：把 cui_widgets.c 与 cui_textedit.c 中的所有组件，
 * 连同它们周围的控件、图表、浮层和加载类组件，陈列在一个可滚动页面上。
 * 它同时充当这棵最小 win32 目录树的冒烟测试：
 * 页面能渲染并响应，就说明整个组件层已经接通。
 *
 *   build.bat                          -> hello.exe        (DirectWrite text)
 *   build.bat fonts                    -> hello_fonts.exe  (embedded Inter/Geist)
 *   CUI_SCREENSHOT=shot.png CUI_SCREENSHOT_FRAMES=30 hello.exe
 */
#include <cui/cui.h>
#include <cui/cui_app.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------------------------------------------------------------- 状态 -- */

typedef struct lab {
    /* 标题栏 */
    bool dark;
    int accent;

    /* 按钮 */
    int clicks;
    bool busy;

    /* 选择 */
    bool newsletter, marketing, terms, wifi, bluetooth, airplane;
    bool check_a, check_b;
    int plan, group;
    float volume, brightness, lo, hi;
    int rating;
    bool chips[6];

    /* 文本输入 */
    char name[64], email[64], password[64], bio[512], search[64], alt[64];
    char price[32], note[64], size_sm[32], size_md[32], size_lg[32];
    double qty;

    /* 选择器 */
    int country, language;
    cui_date date;
    cui_color color;

    /* 导航 */
    int tab, tab2, seg, nav, page, step;

    /* 浮层 */
    bool dialog_open, confirm_open, sheet_open;

    /* 展示 */
    cui_texture tex;
    int canvas_clicks;
    float ratio;

    /* 图表 */
    bool grayscale;

    /* CUI_LAB_SCROLL：把页面停在这个偏移处，供截图运行使用 */
    float scroll;
} lab;

static lab L;

static void lab_init(void) {
    memset(&L, 0, sizeof L);
    snprintf(L.name, sizeof L.name, "Maya Okafor");
    snprintf(L.email, sizeof L.email, "maya@fieldwork.studio");
    snprintf(L.price, sizeof L.price, "120.00");
    snprintf(L.note, sizeof L.note, "Set when the project was created");
    snprintf(L.bio, sizeof L.bio, "Mathematician and writer. I like engines that compute and interfaces that stay out of the way.");
    L.qty = 3;
    L.date = (cui_date){ 2026, 11, 26 };
    L.color = CUI_RGB(0x7747ff);
    L.accent = CUI_ACCENT_VIOLET;
    L.newsletter = true;
    L.wifi = true;
    L.check_a = true;
    L.plan = 1;
    L.group = 0;
    L.volume = 64;
    L.brightness = 40;
    L.lo = 20;
    L.hi = 75;
    L.rating = 4;
    L.chips[0] = true;
    L.chips[2] = true;
    L.country = 2;
    L.language = -1;
    L.tab = 0;
    L.tab2 = 1;
    L.seg = 1;
    L.nav = 1;
    L.page = 2;
    L.step = 1;
    L.ratio = 0.38f;
    const char *sy = getenv("CUI_LAB_SCROLL");
    if (sy) L.scroll = (float)atof(sy);
    if (getenv("CUI_LAB_DARK")) L.dark = true;
}

/* -------------------------------------------------------------- 辅助 -- */

static void section(cui_ctx *ui, const char *title, const char *desc) {
    /* 标题上方留的空间比下方多，这样它读起来就是后续内容的开头 */
    cui_column(ui, .gap = 4, .pad_top = 18) {
        cui_heading(ui, title, 3);
        if (desc) cui_secondary(ui, desc);
    }
}

typedef struct swatch { cui_color color; bool selected; } swatch;

static void paint_swatch(cui_ctx *ui, cui_rect r, void *user) {
    swatch *s = user;
    cui_vec2 c = { r.x + r.w / 2, r.y + r.h / 2 };
    if (s->selected) cui_draw_circle(ui, c, r.w / 2, cui_color_of(ui, CUI_COLOR_FOREGROUND));
    cui_draw_circle(ui, c, r.w / 2 - (s->selected ? 2.0f : 0.0f), s->color);
}

/* 画布是裸绘制：框架只负责矩形区域和命中测试。 */
static void paint_bars(cui_ctx *ui, cui_rect r, void *user) {
    (void)user;
    static const float v[9] = { 0.35f, 0.52f, 0.44f, 0.71f, 0.58f, 0.83f, 0.66f, 0.92f, 0.74f };
    cui_color surface = cui_color_of(ui, CUI_COLOR_SURFACE_MUTED);
    cui_color accent = cui_color_of(ui, CUI_COLOR_ACCENT);
    cui_draw_rect(ui, r, CUI_CORNERS(10), surface);
    float pad = 14, gap = 6;
    float bw = (r.w - pad * 2 - gap * 8) / 9;
    if (bw < 2) bw = 2;
    float base = r.y + r.h - pad;
    for (int i = 0; i < 9; i++) {
        float h = (r.h - pad * 2) * v[i];
        cui_rect b = { r.x + pad + i * (bw + gap), base - h, bw, h };
        cui_draw_rect(ui, b, CUI_CORNERS(3), accent);
    }
}

/* 一张程序化生成的纹理，好让图片上传和着色有东西可展示。 */
#define TEX_N 96
static uint8_t tex_px[TEX_N * TEX_N * 4];

static void fill_texture(int shift) {
    for (int y = 0; y < TEX_N; y++) {
        for (int x = 0; x < TEX_N; x++) {
            int i = (y * TEX_N + x) * 4;
            int t = (x + shift * 8) % TEX_N;
            tex_px[i + 0] = (uint8_t)(40 + t * 200 / TEX_N);
            tex_px[i + 1] = (uint8_t)(90 + y * 120 / TEX_N);
            tex_px[i + 2] = (uint8_t)(200 - t * 120 / TEX_N);
            tex_px[i + 3] = (uint8_t)(((x / 12 + y / 12) & 1) ? 255 : 200);
        }
    }
}

/* --------------------------------------------------------------- 标题栏 -- */

static void header(cui_ctx *ui) {
    cui_row(ui, .width = CUI_FILL, .pad_x = 24, .pad_y = 12, .gap = 12, .align = CUI_ALIGN_CENTER, .bg = CUI_COLOR_SURFACE) {
        cui_box(ui, .width = CUI_PX(30), .height = CUI_PX(30), .radius = 9, .bg = CUI_COLOR_FOREGROUND,
                .dir = CUI_STACK, .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER) {
            cui_text(ui, "C", .font = CUI_FONT_DISPLAY, .size = 17, .color = CUI_COLOR_BACKGROUND, .line_height = 1.0f);
        }
        cui_column(ui, .gap = 0) {
            cui_text(ui, "CUI Component Lab", .font = CUI_FONT_MEDIUM, .size = 15, .nowrap = true);
            cui_muted(ui, "cui_widgets + cui_textedit: every component on one page");
        }
        cui_spacer(ui);
        char ver[24];
        snprintf(ver, sizeof ver, "v%s", CUI_VERSION_STRING);
        cui_badge(ui, ver, .size = CUI_SIZE_SM, .tone = CUI_TONE_ACCENT);
        for (int a = 0; a < CUI_ACCENT_COUNT; a++) {
            static const unsigned hex[CUI_ACCENT_COUNT] = { 0x555555, 0x7747ff, 0x0562ef, 0x00864b,
                                                            0xf3ad20, 0xc25300, 0xd1403a, 0xd23286 };
            swatch s = { CUI_RGB(hex[a]), L.accent == a };
            char id[24];
            snprintf(id, sizeof id, "accent-%d", a);
            cui_canvas_result cr = cui_canvas(ui, id, CUI_PX(18), CUI_PX(18), paint_swatch, &s, sizeof s);
            cui_tooltip(ui, cui_accent_name((cui_accent)a));
            if (cr.clicked) {
                L.accent = a;
                cui_set_accent(ui, (cui_accent)a);
            }
        }
        cui_separator(ui);
        const char *modes[2] = { "Light", "Dark" };
        const char *mode_icons[2] = { CUI_ICON_SUN, CUI_ICON_MOON };
        int mode = L.dark ? 1 : 0;
        if (cui_segmented(ui, "theme", modes, 2, &mode, .icons = mode_icons, .size = CUI_SIZE_SM)) {
            L.dark = mode == 1;
            cui_set_theme(ui, L.dark ? CUI_THEME_DARK : CUI_THEME_LIGHT);
        }
    }
}

/* ----------------------------------------------------------------- 文字 -- */

static void text_section(cui_ctx *ui) {
    section(ui, "Text", "cui_heading / cui_label / cui_secondary / cui_muted / cui_code / cui_kbd / cui_link / cui_text / cui_textf / cui_icon");
    cui_card(ui, .gap = 14) {
        cui_heading(ui, "Heading 1", 1);
        cui_heading(ui, "Heading 2", 2);
        cui_heading(ui, "Heading 3", 3);
        cui_heading(ui, "Heading 4", 4);
        cui_separator(ui);
        cui_label(ui, "Label: medium weight, for field names and short titles");
        cui_secondary(ui, "Secondary: the quieter voice, for descriptions and hints.");
        cui_muted(ui, "Muted: captions, timestamps and metadata.");
        cui_row(ui, .gap = 10, .wrap = true, .align = CUI_ALIGN_CENTER) {
            cui_text(ui, "Inline text with", .nowrap = true);
            cui_code(ui, "cui_button(ui, \"Save\")");
            cui_text(ui, "and a keycap", .color = CUI_COLOR_TEXT_SECONDARY, .nowrap = true);
            cui_kbd(ui, "Ctrl K");
            if (cui_link(ui, "a link returns a click")) cui_toast(ui, "Link clicked", .tone = CUI_TONE_INFO);
        }
        cui_box(ui, .dir = CUI_GRID, .columns = 2, .min_column_width = 240, .gap = 14) {
            cui_text(ui, "Centered, 22pt, one line.", .size = 22, .align = CUI_TEXT_CENTER, .nowrap = true);
            cui_text(ui, "Right aligned, tabular figures: 1,204 / 8,331 / 94.6%", .align = CUI_TEXT_RIGHT, .tabular = true);
            cui_text(ui, "A paragraph wraps at the width it is given and keeps a 1.6 line height, so long copy stays comfortable in a dense panel.", .line_height = 1.6f);
            cui_text(ui, "Nowrap: a name much too long for its box gets an ellipsis", .nowrap = true, .width = CUI_PX(250));
        }
        cui_textf(ui, "cui_textf formats: %d components, %.1f%% of them static, %s.", 48, 100.0, "no allocation per call");
        cui_row(ui, .gap = 16, .wrap = true, .align = CUI_ALIGN_CENTER) {
            static const struct { const char *icon, *name; } icons[] = {
                { CUI_ICON_HOUSE, "house" }, { CUI_ICON_SEARCH, "search" }, { CUI_ICON_SETTINGS, "settings" },
                { CUI_ICON_BELL, "bell" }, { CUI_ICON_USER, "user" }, { CUI_ICON_MAIL, "mail" },
                { CUI_ICON_CALENDAR, "calendar" }, { CUI_ICON_CLOCK, "clock" }, { CUI_ICON_STAR, "star" },
                { CUI_ICON_HEART, "heart" }, { CUI_ICON_LOCK, "lock" }, { CUI_ICON_FOLDER, "folder" },
            };
            for (int i = 0; i < (int)(sizeof icons / sizeof icons[0]); i++) {
                cui_column(ui, .gap = 4, .align = CUI_ALIGN_CENTER) {
                    cui_icon(ui, icons[i].icon, 18, CUI_COLOR_TEXT_SECONDARY);
                    cui_text(ui, icons[i].name, .size = 10, .color = CUI_COLOR_TEXT_MUTED, .nowrap = true);
                }
            }
        }
    }
}

/* -------------------------------------------------------------- 按钮 -- */

static void buttons_section(cui_ctx *ui) {
    section(ui, "Buttons", "cui_button / cui_icon_button: six variants, three sizes, icons, loading, disabled, selected");
    cui_card(ui, .gap = 18) {
        cui_label(ui, "Variants");
        cui_row(ui, .gap = 8, .wrap = true) {
            if (cui_button(ui, "Primary", .variant = CUI_BUTTON_PRIMARY)) L.clicks++;
            cui_button(ui, "Secondary");
            cui_button(ui, "Outline", .variant = CUI_BUTTON_OUTLINE);
            cui_button(ui, "Ghost", .variant = CUI_BUTTON_GHOST);
            cui_button(ui, "Danger", .variant = CUI_BUTTON_DANGER);
            cui_button(ui, "Link", .variant = CUI_BUTTON_LINK);
        }
        cui_label(ui, "Sizes and icon buttons");
        cui_row(ui, .gap = 8, .wrap = true, .align = CUI_ALIGN_CENTER) {
            cui_button(ui, "Small", .size = CUI_SIZE_SM);
            cui_button(ui, "Medium");
            cui_button(ui, "Large", .size = CUI_SIZE_LG);
            cui_separator(ui);
            cui_icon_button(ui, CUI_ICON_COPY, .tooltip = "Copy", .shortcut = "Ctrl C");
            cui_icon_button(ui, CUI_ICON_SHARE_2, .tooltip = "Share");
            cui_icon_button(ui, CUI_ICON_HEART, .tooltip = "Like", .variant = CUI_BUTTON_OUTLINE);
            cui_icon_button(ui, CUI_ICON_TRASH_2, .tooltip = "Delete", .variant = CUI_BUTTON_SECONDARY);
            cui_icon_button(ui, CUI_ICON_ELLIPSIS, .tooltip = "More", .variant = CUI_BUTTON_GHOST);
            cui_icon_button(ui, CUI_ICON_PLUS, .tooltip = "New", .variant = CUI_BUTTON_PRIMARY);
        }
        cui_label(ui, "Icons, loading, disabled, selected");
        cui_row(ui, .gap = 8, .wrap = true) {
            cui_button(ui, "New project", .variant = CUI_BUTTON_PRIMARY, .icon = CUI_ICON_PLUS);
            cui_button(ui, "Download", .icon = CUI_ICON_DOWNLOAD);
            cui_button(ui, "Continue", .variant = CUI_BUTTON_OUTLINE, .icon_right = CUI_ICON_ARROW_RIGHT);
            if (cui_button(ui, L.busy ? "Saving" : "Save changes", .variant = CUI_BUTTON_PRIMARY, .loading = L.busy)) L.busy = true;
            if (cui_button(ui, "Reset##busy", .disabled = !L.busy)) L.busy = false;
            cui_button(ui, "Disabled", .disabled = true);
            cui_button(ui, "Selected", .variant = CUI_BUTTON_GHOST, .selected = true, .icon = CUI_ICON_CHECK);
            cui_button(ui, "Accent icon", .icon = CUI_ICON_STAR, .color = CUI_COLOR_ACCENT);
        }
        cui_label(ui, "Full width");
        cui_button(ui, "A button that fills its row", .full_width = true, .variant = CUI_BUTTON_SECONDARY, .icon = CUI_ICON_CHECK_CHECK);
        cui_secondary(ui, "Hover the icon buttons for tooltips and shortcuts.");
        cui_textf(ui, "The primary button was clicked %d times.", L.clicks);
    }
}

/* --------------------------------------------------------------- 徽标 -- */

static void badges_section(cui_ctx *ui) {
    section(ui, "Badges and avatars", "cui_badge (tone, dot, solid, icon, size) / cui_avatar / cui_avatar_group");
    cui_card(ui, .gap = 18) {
        cui_row(ui, .gap = 8, .wrap = true, .align = CUI_ALIGN_CENTER) {
            cui_badge(ui, "Draft");
            cui_badge(ui, "Recommended", .tone = CUI_TONE_ACCENT);
            cui_badge(ui, "Active", .tone = CUI_TONE_SUCCESS, .dot = true);
            cui_badge(ui, "Pending", .tone = CUI_TONE_WARNING, .dot = true);
            cui_badge(ui, "Overdue", .tone = CUI_TONE_DANGER, .dot = true);
            cui_badge(ui, "Beta", .tone = CUI_TONE_VIOLET);
            cui_badge(ui, "Info", .tone = CUI_TONE_INFO, .dot = true);
            cui_badge(ui, "Teal", .tone = CUI_TONE_TEAL);
            cui_badge(ui, "Rose", .tone = CUI_TONE_ROSE);
            cui_badge(ui, "New", .tone = CUI_TONE_INFO, .solid = true);
            cui_badge(ui, "Shipped", .tone = CUI_TONE_SUCCESS, .solid = true, .icon = CUI_ICON_CHECK);
            cui_badge(ui, "Small", .size = CUI_SIZE_SM);
            cui_badge(ui, "Large", .size = CUI_SIZE_LG);
        }
        cui_row(ui, .gap = 16, .wrap = true, .align = CUI_ALIGN_CENTER) {
            cui_avatar(ui, "Sam Whitfield", .size = 24);
            cui_avatar(ui, "Sam Whitfield", .size = 40, .status = "online");
            cui_avatar(ui, "Daniel Mensah", .size = 40, .status = "busy");
            cui_avatar(ui, "Amara Osei", .size = 40, .status = "away");
            cui_avatar(ui, "Rosa Delgado", .size = 48, .square = true);
            static const char *team[] = { "Kwame Asante", "Hana Novak", "Elif Kaya", "Ben Carter", "Omar Haddad", "Felix Moreau", "Iris Coleman" };
            cui_avatar_group(ui, team, 7, 4, 32);
        }
    }
}

/* ------------------------------------------------------------ 选择 -- */

static void selection_section(cui_ctx *ui) {
    section(ui, "Selection", "cui_checkbox / cui_switch / cui_radio / cui_radio_group / cui_slider / cui_range_slider / cui_rating / cui_chip");
    cui_box(ui, .dir = CUI_GRID, .columns = 2, .min_column_width = 280, .gap = 16) {
        cui_card(ui, .gap = 14) {
            cui_label(ui, "Checkbox");
            cui_checkbox(ui, "Email notifications", &L.newsletter, .description = "Product news, at most once a month.");
            cui_checkbox(ui, "Marketing", &L.marketing, .description = "Offers from our partners.");
            cui_checkbox(ui, "Partially selected", &L.check_b, .indeterminate = true);
            cui_checkbox(ui, "Disabled option", &L.terms, .disabled = true);
            cui_separator(ui);
            cui_label(ui, "Switch");
            cui_switch(ui, "Wi-Fi", &L.wifi);
            cui_switch(ui, "Bluetooth", &L.bluetooth);
            cui_switch(ui, "Airplane mode", &L.airplane, .description = "Turns off all radios.");
            cui_switch(ui, "Switch disabled", &L.terms, .disabled = true);
        }
        cui_card(ui, .gap = 14) {
            cui_label(ui, "Radio: cui_radio (one option per call)");
            cui_radio(ui, "Every change", &L.plan, 0, .description = "Save as you type. Uses the most disk.");
            cui_radio(ui, "Every 5 minutes", &L.plan, 1, .description = "A good balance for most projects.");
            cui_radio(ui, "Only when I save", &L.plan, 2, .description = "Nothing is written until you press Ctrl S.");
            cui_separator(ui);
            cui_label(ui, "Radio group: cui_radio_group (a list at once)");
            static const char *plans[3] = { "Free", "Team", "Enterprise" };
            cui_radio_group(ui, "plan-group", plans, 3, &L.group);
        }
    }
    cui_card(ui, .gap = 20) {
        cui_label(ui, "Sliders");
        cui_slider(ui, "Volume", &L.volume, 0, 100, .show_value = true);
        cui_slider(ui, "Brightness", &L.brightness, 0, 100, .step = 10, .show_value = true, .format = "%.0f%%");
        cui_slider(ui, "Slider disabled", &L.volume, 0, 100, .show_value = true, .disabled = true);
        cui_range_slider(ui, "Price range", &L.lo, &L.hi, 0, 100);
    }
    cui_card(ui, .gap = 16) {
        cui_label(ui, "Chips and rating");
        cui_row(ui, .gap = 8, .wrap = true) {
            static const char *chips[6] = { "Design", "Engineering", "Marketing", "Sales", "Support", "Finance" };
            for (int i = 0; i < 6; i++) cui_chip(ui, chips[i], &L.chips[i]);
            cui_chip(ui, "With icon", &L.check_a, .icon = CUI_ICON_STAR);
            cui_chip(ui, "Chip disabled", &L.terms, .disabled = true);
        }
        cui_row(ui, .gap = 12, .align = CUI_ALIGN_CENTER) {
            cui_rating(ui, "rating", &L.rating, 5);
            cui_textf(ui, "%d / 5", L.rating);
        }
    }
}

/* ---------------------------------------------------------- 文本输入 -- */

static void input_section(cui_ctx *ui) {
    section(ui, "Text input", "cui_textedit: cui_input (label, icon, hint, error, password, clearable, prefix, suffix, size) / cui_textarea / cui_search / cui_number");
    cui_card(ui, .gap = 16) {
        cui_box(ui, .dir = CUI_GRID, .columns = 2, .min_column_width = 260, .gap = 16) {
            cui_input(ui, "name", L.name, sizeof L.name, .label = "Full name", .placeholder = "Maya Okafor", .clearable = true);
            cui_input(ui, "email", L.email, sizeof L.email, .label = "Email", .icon = CUI_ICON_AT_SIGN, .hint = "We never share your email.");
            cui_input(ui, "password", L.password, sizeof L.password, .label = "Password", .password = true,
                      .placeholder = "At least 8 characters",
                      .error = (L.password[0] && strlen(L.password) < 8) ? "Use 8 or more characters." : NULL);
            cui_search(ui, "search", L.search, sizeof L.search, .label = "Search", .placeholder = "Search projects");
            cui_input(ui, "affix", L.price, sizeof L.price, .label = "Prefix and suffix", .prefix = "$", .suffix = "USD");
            cui_input(ui, "readonly", L.note, sizeof L.note, .label = "Read only", .read_only = true);
            cui_input(ui, "disabled", L.alt, sizeof L.alt, .label = "Disabled", .disabled = true, .placeholder = "Not editable");
            cui_number(ui, "qty", &L.qty, 0, 99, .label = "Seats", .step = 1, .suffix = "seats");
        }
        cui_label(ui, "Sizes");
        cui_row(ui, .gap = 12, .wrap = true, .align = CUI_ALIGN_END) {
            cui_box(ui, .width = CUI_PX(200)) {
                cui_input(ui, "sm", L.size_sm, sizeof L.size_sm, .size = CUI_SIZE_SM, .placeholder = "Small");
            }
            cui_box(ui, .width = CUI_PX(200)) {
                cui_input(ui, "md", L.size_md, sizeof L.size_md, .placeholder = "Medium");
            }
            cui_box(ui, .width = CUI_PX(200)) {
                cui_input(ui, "lg", L.size_lg, sizeof L.size_lg, .size = CUI_SIZE_LG, .placeholder = "Large");
            }
        }
        cui_label(ui, "Text area: wraps, scrolls its own text first, then the page");
        cui_textarea(ui, "bio", L.bio, sizeof L.bio, .label = "About", .height = 96, .hint = "Markdown is supported.");
        cui_textf(ui, "Name is %d characters, bio is %d.", (int)strlen(L.name), (int)strlen(L.bio));
    }
}

/* ------------------------------------------------------------- 选择器 -- */

static void picker_section(cui_ctx *ui) {
    section(ui, "Select, date and color", "cui_select (with a searchable combobox) / cui_date_picker / cui_calendar / cui_color_picker");
    cui_card(ui, .gap = 16) {
        cui_box(ui, .dir = CUI_GRID, .columns = 2, .min_column_width = 260, .gap = 16) {
            static const char *countries[] = { "Canada", "Denmark", "Germany", "Iran", "Japan", "Kenya", "Netherlands", "Portugal", "United States" };
            cui_select(ui, "country", countries, 9, &L.country, .label = "Country");
            static const char *langs[] = { "C99", "C11", "C17", "C23", "C++17", "Objective-C", "Zig", "Odin", "Rust" };
            static const char *lang_icons[] = { CUI_ICON_CODE, CUI_ICON_CODE, CUI_ICON_CODE, CUI_ICON_CODE, CUI_ICON_CODE,
                                               CUI_ICON_CODE, CUI_ICON_CODE, CUI_ICON_CODE, CUI_ICON_CODE };
            cui_select(ui, "language", langs, 9, &L.language, .label = "Language (searchable)", .searchable = true,
                       .placeholder = "Pick a language", .icons = lang_icons);
            cui_date_picker(ui, "due", &L.date, .label = "Due date");
            cui_column(ui, .gap = 6) {
                cui_label(ui, "Brand color");
                cui_color_picker(ui, "brand", &L.color);
            }
        }
        cui_label(ui, "Calendar");
        cui_calendar(ui, "calendar", &L.date);
        cui_textf(ui, "Selected %04d-%02d-%02d, color #%02X%02X%02X", L.date.year, L.date.month, L.date.day,
                  L.color.r, L.color.g, L.color.b);
    }
}

/* ---------------------------------------------------------- 导航 -- */

static void navigation_section(cui_ctx *ui) {
    section(ui, "Navigation", "cui_tabs (underline and pill) / cui_segmented / cui_nav_item / cui_nav_section / cui_breadcrumb / cui_pagination / cui_stepper");
    cui_card(ui, .gap = 16) {
        const char *tabs[4] = { "Overview", "Analytics", "Reports", "Settings" };
        cui_tabs(ui, "tabs", tabs, 4, &L.tab);
        const char *tabs2[3] = { "Account", "Password", "Billing" };
        const char *tab_icons[3] = { CUI_ICON_USER, CUI_ICON_LOCK, CUI_ICON_CREDIT_CARD };
        cui_tabs(ui, "tabs2", tabs2, 3, &L.tab2, .variant = CUI_TABS_PILL, .icons = tab_icons);
        cui_separator(ui);
        cui_label(ui, "Segmented control");
        const char *views[3] = { "List", "Board", "Timeline" };
        const char *view_icons[3] = { CUI_ICON_LIST, CUI_ICON_LAYOUT_DASHBOARD, CUI_ICON_HISTORY };
        cui_segmented(ui, "view", views, 3, &L.seg, .icons = view_icons);
        const char *ranges[4] = { "Day", "Week", "Month", "Year" };
        cui_segmented(ui, "range", ranges, 4, &L.seg, .size = CUI_SIZE_SM, .full_width = true);
    }
    cui_box(ui, .dir = CUI_GRID, .columns = 2, .min_column_width = 260, .gap = 16) {
        cui_card(ui, .gap = 2) {
            cui_column(ui, .width = CUI_FILL, .gap = 2) {
                cui_nav_section(ui, "Components");
                static const char *items[4] = { "Overview", "Buttons", "Inputs", "Charts" };
                static const char *item_icons[4] = { CUI_ICON_LAYOUT_DASHBOARD, CUI_ICON_ZAP, CUI_ICON_TYPE, CUI_ICON_CHART_LINE };
                for (int i = 0; i < 4; i++) {
                    if (cui_nav_item(ui, items[i], .icon = item_icons[i], .selected = L.nav == i, .group = "nav",
                                     .badge = i == 2 ? "12" : NULL)) L.nav = i;
                }
                cui_nav_section(ui, "Account");
                if (cui_nav_item(ui, "Settings", .icon = CUI_ICON_SETTINGS, .selected = L.nav == 4, .group = "nav")) L.nav = 4;
                if (cui_nav_item(ui, "Sign out", .icon = CUI_ICON_LOG_OUT, .selected = false, .group = "nav")) L.nav = 5;
            }
        }
        cui_card(ui, .gap = 18) {
            cui_label(ui, "Breadcrumb");
            const char *crumbs[4] = { "Home", "Projects", "CUI", "Settings" };
            int c = cui_breadcrumb(ui, crumbs, 4);
            if (c >= 0) cui_toast(ui, crumbs[c], .description = "Breadcrumb clicked", .tone = CUI_TONE_INFO);
            cui_label(ui, "Pagination");
            cui_pagination(ui, "pages", &L.page, 12);
            cui_label(ui, "Stepper");
            const char *steps[4] = { "Account", "Workspace", "Invite team", "Done" };
            cui_stepper(ui, steps, 4, L.step);
            cui_row(ui, .gap = 8, .wrap = true) {
                if (cui_button(ui, "Back", .disabled = L.step == 0)) L.step--;
                if (cui_button(ui, L.step >= 3 ? "Finish" : "Next", .variant = CUI_BUTTON_PRIMARY, .icon_right = CUI_ICON_ARROW_RIGHT)) {
                    if (L.step < 3) L.step++;
                    else cui_toast(ui, "All set", .tone = CUI_TONE_SUCCESS);
                }
            }
        }
    }
}

/* ------------------------------------------------------------- 浮层 -- */

static void overlay_section(cui_ctx *ui) {
    section(ui, "Menus, popovers, dialogs", "cui_menu / cui_context_menu / cui_popover / cui_tooltip / cui_dialog / cui_sheet / cui_toast / cui_alert");
    cui_card(ui, .gap = 16) {
        cui_row(ui, .gap = 8, .wrap = true, .align = CUI_ALIGN_CENTER) {
            cui_menu(ui, "Options", .icon = CUI_ICON_SETTINGS) {
                cui_menu_label(ui, "Project");
                cui_menu_item(ui, "Rename", .icon = CUI_ICON_PENCIL, .shortcut = "F2");
                cui_menu_item(ui, "Duplicate", .icon = CUI_ICON_COPY, .shortcut = "Ctrl D");
                cui_menu_item(ui, "Pinned", .icon = CUI_ICON_BOOKMARK, .checked = true);
                cui_menu_item(ui, "Archived", .icon = CUI_ICON_ARCHIVE, .disabled = true);
                cui_menu_separator(ui);
                if (cui_menu_item(ui, "Delete", .icon = CUI_ICON_TRASH_2, .danger = true)) L.confirm_open = true;
            }
            cui_menu(ui, "More actions", .icon_only = true, .icon = CUI_ICON_ELLIPSIS) {
                cui_menu_item(ui, "Archive", .icon = CUI_ICON_ARCHIVE);
                cui_menu_item(ui, "Export", .icon = CUI_ICON_DOWNLOAD);
                cui_menu_separator(ui);
                cui_menu_item(ui, "Delete", .icon = CUI_ICON_TRASH_2, .danger = true);
            }
            if (cui_button(ui, "Filters", .icon = CUI_ICON_FILTER)) cui_popover_toggle(ui, "filters");
            cui_popover(ui, "filters", .width = 280) {
                cui_label(ui, "Filter results");
                cui_checkbox(ui, "Only active", &L.newsletter);
                cui_checkbox(ui, "Include archived", &L.marketing);
                cui_slider(ui, "Minimum score", &L.brightness, 0, 100, .show_value = true);
                cui_row(ui, .gap = 8, .justify = CUI_JUSTIFY_END) {
                    if (cui_button(ui, "Apply", .variant = CUI_BUTTON_PRIMARY, .size = CUI_SIZE_SM)) cui_popover_close(ui, "filters");
                }
            }
            if (cui_button(ui, "Edit profile", .icon = CUI_ICON_PENCIL)) L.dialog_open = true;
            if (cui_button(ui, "Open sheet", .icon = CUI_ICON_PANEL_LEFT)) L.sheet_open = true;
            if (cui_button(ui, "Delete project", .variant = CUI_BUTTON_DANGER, .icon = CUI_ICON_TRASH_2)) L.confirm_open = true;
        }
        cui_card(ui, .muted = true, .id = "ctx-area", .pad = 24, .align = CUI_ALIGN_CENTER, .hoverable = true) {
            cui_icon(ui, CUI_ICON_ELLIPSIS, 18, CUI_COLOR_TEXT_MUTED);
            cui_text(ui, "Right click this area for a context menu", .color = CUI_COLOR_TEXT_SECONDARY, .align = CUI_TEXT_CENTER);
        }
        cui_context_menu(ui, "ctx") {
            cui_menu_item(ui, "Cut", .icon = CUI_ICON_SCISSORS, .shortcut = "Ctrl X");
            cui_menu_item(ui, "Copy", .icon = CUI_ICON_COPY, .shortcut = "Ctrl C");
            cui_menu_item(ui, "Paste", .icon = CUI_ICON_CLIPBOARD, .shortcut = "Ctrl V");
            cui_menu_separator(ui);
            cui_menu_item(ui, "Delete", .icon = CUI_ICON_TRASH_2, .danger = true);
        }
        cui_label(ui, "Toasts");
        cui_row(ui, .gap = 8, .wrap = true) {
            if (cui_button(ui, "Save profile")) cui_toast(ui, "Changes saved", .description = "Your profile is up to date.", .tone = CUI_TONE_SUCCESS);
            if (cui_button(ui, "Fail an upload")) cui_toast(ui, "Upload failed", .description = "The file is larger than 25 MB.", .tone = CUI_TONE_DANGER);
            if (cui_button(ui, "Archive a message")) cui_toast(ui, "Message archived", .action = "Undo", .show_timer = true);
            if (cui_button(ui, "Check for updates")) cui_toast(ui, "Update available", .description = "Version 1.5 is ready to install.", .tone = CUI_TONE_INFO);
            if (cui_button(ui, "Sticky toast")) cui_toast(ui, "Stays until dismissed", .tone = CUI_TONE_WARNING, .duration = -1);
        }
        cui_label(ui, "Alerts");
        cui_column(ui, .gap = 10) {
            cui_alert(ui, "A new version is available", .description = "Restart to update to 1.5.", .icon = CUI_ICON_INFO);
            cui_alert(ui, "Payment received", .description = "Your invoice was paid on November 5.", .tone = CUI_TONE_SUCCESS, .icon = CUI_ICON_CIRCLE_CHECK);
            cui_alert(ui, "Storage almost full", .description = "You have used 92% of your plan.", .tone = CUI_TONE_WARNING, .dismissible = true);
            cui_alert(ui, "Build failed", .description = "Missing symbol cui_frame in main.c line 42.", .tone = CUI_TONE_DANGER, .dismissible = true);
        }
    }
}

/* ------------------------------------------------------------- 反馈 -- */

static const cui_spinner_style spinner_styles[15] = {
    CUI_SPINNER_ARC, CUI_SPINNER_COMET, CUI_SPINNER_DOT_MATRIX, CUI_SPINNER_FILL_DRAIN,
    CUI_SPINNER_RADAR, CUI_SPINNER_RIPPLE, CUI_SPINNER_UPLOAD, CUI_SPINNER_DOWNLOAD,
    CUI_SPINNER_TRANSFER, CUI_SPINNER_ORBIT, CUI_SPINNER_BOUNCE, CUI_SPINNER_SCAN,
    CUI_SPINNER_PULSE, CUI_SPINNER_SPIRAL, CUI_SPINNER_PLASMA,
};
static const char *spinner_names[15] = {
    "arc", "comet", "dot matrix", "fill drain", "radar", "ripple", "upload", "download",
    "transfer", "orbit", "bounce", "scan", "pulse", "spiral", "plasma",
};

static void feedback_section(cui_ctx *ui) {
    section(ui, "Feedback", "cui_progress (determinate, dither, indeterminate) / cui_meter / cui_spinner (all 15 styles) / cui_skeleton");
    cui_box(ui, .dir = CUI_GRID, .columns = 2, .min_column_width = 280, .gap = 16, .align = CUI_ALIGN_START) {
        cui_card(ui, .gap = 18) {
            cui_heading(ui, "Progress", 4);
            cui_progress(ui, 0.68f, .label = "Uploading assets", .show_value = true);
            cui_progress(ui, 0.42f, .label = "Exporting clip.mp4", .show_value = true, .dither = true);
            cui_progress(ui, 1.0f, .label = "Complete", .show_value = true, .tone = CUI_TONE_SUCCESS);
            cui_progress(ui, 0.30f, .label = "Warning tone", .show_value = true, .tone = CUI_TONE_WARNING);
            cui_progress(ui, 0.0f, .label = "Indexing", .indeterminate = true);
            cui_progress(ui, 0.0f, .label = "Syncing library", .indeterminate = true, .dither = true);
            cui_progress(ui, 0.55f, .height = 14, .tone = CUI_TONE_ACCENT);
            cui_separator(ui);
            cui_heading(ui, "Meter", 4);
            cui_meter(ui, "Storage", 18.4f, 20, "GB");
            cui_meter(ui, "Seats", 3, 12, "used");
            cui_separator(ui);
            cui_heading(ui, "Inline spinners", 4);
            cui_row(ui, .gap = 10, .wrap = true, .align = CUI_ALIGN_CENTER) {
                cui_row(ui, .gap = 8, .align = CUI_ALIGN_CENTER, .pad_x = 14, .pad_y = 8, .radius = 10, .bg = CUI_COLOR_FOREGROUND) {
                    cui_spinner(ui, 14, .style = CUI_SPINNER_COMET, .color = CUI_COLOR_BACKGROUND);
                    cui_text(ui, "Saving", .font = CUI_FONT_MEDIUM, .color = CUI_COLOR_BACKGROUND);
                }
                cui_row(ui, .gap = 8, .align = CUI_ALIGN_CENTER, .pad_x = 11, .pad_y = 6, .radius = 999, .border = 1, .bg = CUI_COLOR_SURFACE) {
                    cui_spinner(ui, 14, .style = CUI_SPINNER_ORBIT);
                    cui_text(ui, "Syncing 24 files", .color = CUI_COLOR_TEXT_SECONDARY);
                }
                cui_row(ui, .gap = 8, .align = CUI_ALIGN_CENTER, .pad_x = 11, .pad_y = 6, .radius = 999, .border = 1, .bg = CUI_COLOR_SURFACE) {
                    cui_spinner(ui, 14, .style = CUI_SPINNER_RIPPLE);
                    cui_text(ui, "Connecting", .color = CUI_COLOR_TEXT_SECONDARY);
                }
            }
        }
        cui_card(ui, .gap = 14) {
            cui_heading(ui, "Skeleton", 4);
            cui_row(ui, .gap = 12, .wrap = true) {
                cui_skeleton(ui, CUI_PX(40), 40);
                cui_column(ui, .gap = 8, .width = CUI_FILL) {
                    cui_skeleton(ui, CUI_PCT(70), 12);
                    cui_skeleton(ui, CUI_PCT(45), 12);
                }
            }
            cui_skeleton(ui, CUI_FILL, 72);
            cui_skeleton(ui, CUI_PCT(90), 12);
            cui_skeleton(ui, CUI_PCT(60), 12);
            cui_label(ui, "Skeleton group: one shine passes over all of it");
            cui_skeleton_group(ui, .dither = true, .gap = 10) {
                cui_row(ui, .gap = 12, .align = CUI_ALIGN_CENTER, .width = CUI_FILL) {
                    cui_skeleton(ui, CUI_PX(32), 32);
                    cui_column(ui, .gap = 8, .width = CUI_FILL) {
                        cui_skeleton(ui, CUI_PCT(60), 8);
                        cui_skeleton(ui, CUI_PCT(40), 8);
                    }
                }
                cui_skeleton(ui, CUI_FILL, 8);
            }
        }
    }
    cui_card(ui, .gap = 16) {
        cui_label(ui, "Every spinner style");
        cui_box(ui, .dir = CUI_GRID, .min_column_width = 84, .gap = 12, .width = CUI_FILL) {
            for (int i = 0; i < 15; i++) {
                cui_column(ui, .gap = 8, .align = CUI_ALIGN_CENTER) {
                    cui_spinner(ui, 34, .style = spinner_styles[i]);
                    cui_text(ui, spinner_names[i], .size = 10, .color = CUI_COLOR_TEXT_MUTED, .nowrap = true);
                }
            }
        }
    }
}

/* --------------------------------------------------------------- 图表 -- */

static void charts_section(cui_ctx *ui) {
    section(ui, "Charts", "cui_line_chart / cui_bar_chart / cui_donut_chart / cui_sparkline / cui_gauge / cui_pattern_meter");
    static const char *months[12] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };
    static const float revenue[12] = { 18, 22, 21, 27, 31, 29, 36, 41, 39, 46, 52, 58 };
    static const float costs[12] = { 12, 13, 15, 14, 18, 19, 21, 22, 24, 25, 27, 29 };
    cui_card(ui) {
        cui_series s[2] = { { "Revenue", revenue, 12, { 0 } }, { "Costs", costs, 12, { 0 } } };
        cui_line_chart(ui, "revenue", s, 2, .labels = months, .label_count = 12, .area = true, .smooth = true, .height = 220, .format = "$%.0fk");
    }
    cui_box(ui, .dir = CUI_GRID, .columns = 2, .min_column_width = 280, .gap = 16) {
        cui_card(ui) {
            static const float a[6] = { 42, 51, 38, 64, 58, 71 };
            static const float b[6] = { 28, 33, 30, 41, 46, 49 };
            static const char *weeks[6] = { "W1", "W2", "W3", "W4", "W5", "W6" };
            cui_series s[2] = { { "Desktop", a, 6, { 0 } }, { "Mobile", b, 6, { 0 } } };
            cui_bar_chart(ui, "visits", s, 2, .labels = weeks, .label_count = 6, .height = 190);
        }
        cui_card(ui, .align = CUI_ALIGN_CENTER) {
            static const float shares[4] = { 46, 27, 17, 10 };
            static const char *labels[4] = { "Windows", "macOS", "Linux", "Other" };
            cui_donut_chart(ui, "platforms", shares, labels, 4, .height = 170, .format = "%.0f%%");
        }
    }
    cui_box(ui, .dir = CUI_GRID, .columns = 2, .min_column_width = 280, .gap = 16) {
        cui_card(ui, .gap = 20) {
            cui_label(ui, "Sparkline");
            static const float spark[24] = { 12, 14, 13, 16, 18, 17, 20, 22, 21, 24, 23, 26,
                                             25, 28, 27, 30, 29, 33, 32, 35, 34, 37, 36, 40 };
            cui_sparkline(ui, spark, 24, CUI_FILL, 44, CUI_COLOR_ACCENT);
            cui_label(ui, "Gauges");
            cui_row(ui, .gap = 24, .wrap = true, .justify = CUI_JUSTIFY_AROUND) {
                cui_gauge(ui, "CPU", 0.42f, 120);
                cui_gauge(ui, "Memory", 0.81f, 120);
                cui_gauge(ui, "Disk", 0.23f, 120);
            }
        }
        cui_card(ui, .gap = 20) {
            cui_label(ui, "Pattern meter");
            static const cui_meter_part parts[] = { { "Photos", 81 }, { "Video", 58 }, { "Apps", 41 }, { "Docs", 32 } };
            cui_pattern_meter(ui, "storage", parts, 4, .total = 256, .label = "Storage", .unit = "GB", .grayscale = L.grayscale);
            cui_checkbox(ui, "Grayscale: density only", &L.grayscale);
        }
    }
}

/* -------------------------------------------------------------- 展示 -- */

static void display_section(cui_ctx *ui) {
    section(ui, "Data display", "cui_metric / cui_card / cui_empty_state / cui_image (+create/update/destroy) / cui_canvas / cui_focused_id");
    static const float sp1[16] = { 8, 9, 11, 10, 13, 14, 13, 16, 18, 17, 20, 19, 22, 24, 23, 26 };
    static const float sp2[16] = { 40, 38, 39, 36, 35, 33, 34, 31, 30, 28, 29, 26, 25, 24, 22, 21 };
    cui_box(ui, .dir = CUI_GRID, .columns = 3, .min_column_width = 200, .gap = 16) {
        cui_metric(ui, "Requests / min", "12,480", .delta = 4.2f, .spark = sp1, .spark_count = 16, .icon = CUI_ICON_ACTIVITY);
        cui_metric(ui, "p95 latency", "182 ms", .delta = -8.5f, .spark = sp2, .spark_count = 16, .icon = CUI_ICON_CLOCK, .lower_is_better = true);
        cui_metric(ui, "Error rate", "0.4%", .delta = 6.0f, .delta_label = "+0.1 pts", .icon = CUI_ICON_CIRCLE_ALERT);
    }
    cui_label(ui, "Card: default, hoverable (returns a click), muted, selected");
    cui_box(ui, .dir = CUI_GRID, .columns = 4, .min_column_width = 160, .gap = 12) {
        cui_card(ui, .gap = 6) {
            cui_label(ui, "Default");
            cui_muted(ui, "A bordered surface.");
        }
        {
            bool clicked = cui_card_begin(ui, &(cui_card_opts){ ._ = 0, .id = "card-hover", .gap = 6, .hoverable = true });
            cui_label(ui, "Hoverable");
            cui_muted(ui, "Lifts on hover.");
            cui_card_end(ui);
            if (clicked) cui_toast(ui, "Hoverable card clicked");
        }
        cui_card(ui, .gap = 6, .muted = true) {
            cui_label(ui, "Muted");
            cui_muted(ui, "No border, tinted fill.");
        }
        cui_card(ui, .gap = 6, .selected = true) {
            cui_label(ui, "Selected");
            cui_muted(ui, "Accent border.");
        }
    }
    cui_box(ui, .dir = CUI_GRID, .columns = 2, .min_column_width = 280, .gap = 16, .align = CUI_ALIGN_START) {
        cui_card(ui, .pad = 0) {
            if (cui_empty_state(ui, "No projects yet", .icon = CUI_ICON_FOLDER_OPEN,
                                .description = "A project holds your screens, their builds and who can see them.",
                                .action = "New project"))
                cui_toast(ui, "Project created", .tone = CUI_TONE_SUCCESS);
        }
        cui_card(ui, .gap = 16) {
            cui_label(ui, "cui_image: a procedural RGBA texture");
            if (!L.tex) {
                fill_texture(0);
                L.tex = cui_image_create(ui, TEX_N, TEX_N, tex_px);
            }
            cui_row(ui, .gap = 16, .wrap = true, .align = CUI_ALIGN_CENTER) {
                cui_image(ui, L.tex, .width = CUI_PX(96), .height = CUI_PX(96), .radius = 12);
                cui_image(ui, L.tex, .width = CUI_PX(96), .height = CUI_PX(96), .radius = 48, .tint = CUI_RGB(0xC9B8FF));
                cui_column(ui, .gap = 8) {
                    if (cui_button(ui, "cui_image_update", .size = CUI_SIZE_SM, .icon = CUI_ICON_REFRESH_CW)) {
                        static int shift;
                        fill_texture(++shift);
                        cui_image_update(ui, L.tex, 0, 0, TEX_N, TEX_N, tex_px, 0);
                    }
                    cui_muted(ui, "Left: as uploaded.\nRight: tinted and round.");
                }
            }
        }
    }
    cui_card(ui, .gap = 16) {
        cui_label(ui, "cui_canvas: raw drawing with a hit rectangle");
        cui_canvas_result cr = cui_canvas(ui, "bars", CUI_FILL, CUI_PX(140), paint_bars, NULL, 0);
        if (cr.clicked) L.canvas_clicks++;
        cui_textf(ui, "hovered: %s, pressed: %s, clicks: %d, pointer: %.0f, %.0f",
                  cr.hovered ? "yes" : "no", cr.pressed ? "yes" : "no", L.canvas_clicks, cr.mouse.x, cr.mouse.y);
    }
    /* 自定义绘制器在画自己的焦点圈之前要问的正是 cui_focused_id /
     * cui_focus_visible：
     * 聚焦与可见的焦点圈并不是一回事。 */
    cui_card(ui, .gap = 6) {
        cui_label(ui, "cui_focused_id / cui_focus_visible: who owns the keyboard");
        cui_id fid = cui_focused_id(ui);
        cui_textf(ui, "focused id: %u   ring: %s", (unsigned)fid,
                  cui_focus_visible(ui, fid) ? "visible" : "hidden");
        cui_muted(ui, "Tab onto any control to see the id and the ring come alive; a mouse click focuses without the ring.");
    }
}

/* --------------------------------------------------------------- 布局 -- */

static void layout_section(cui_ctx *ui) {
    section(ui, "Layout", "cui_grid / cui_row / cui_column / cui_separator / cui_spacer / cui_split / cui_scroll");
    cui_card(ui, .gap = 14) {
        cui_label(ui, "cui_split: drag the divider, the ratio is kept between frames");
        cui_box(ui, .width = CUI_FILL, .height = CUI_PX(180), .clip = true, .radius = 10) {
            cui_split(ui, "split", &L.ratio, .min_first = 120, .min_second = 200) {
                cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .pad = 14, .gap = 4, .bg = CUI_COLOR_SURFACE_MUTED) {
                    cui_label(ui, "Left pane");
                    for (int i = 0; i < 3; i++) {
                        const char *label = i == 0 ? "Inbox" : i == 1 ? "Starred" : "Archive";
                        const char *icon = i == 0 ? CUI_ICON_INBOX : i == 1 ? CUI_ICON_STAR : CUI_ICON_ARCHIVE;
                        if (cui_nav_item(ui, label, .icon = icon, .selected = i == 0, .group = "split")) { }
                    }
                }
                cui_split_next(ui);
                cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .pad = 14, .gap = 10) {
                    cui_label(ui, "Right pane");
                    cui_secondary(ui, "The divider keeps both minimums.");
                    cui_progress(ui, L.ratio, .label = "Divider ratio", .show_value = true);
                    cui_skeleton(ui, CUI_FILL, 10);
                    cui_skeleton(ui, CUI_PCT(70), 10);
                }
            }
        }
    }
    cui_card(ui, .gap = 10) {
        cui_label(ui, "cui_row with wrap, cui_spacer at the end");
        cui_row(ui, .gap = 8, .wrap = true, .pad = 10, .bg = CUI_COLOR_SURFACE_MUTED, .radius = 8) {
            for (int i = 0; i < 10; i++) cui_badge(ui, i % 2 ? "wrapped" : "row", .tone = i % 2 ? CUI_TONE_INFO : CUI_TONE_NEUTRAL);
            cui_spacer(ui);
            cui_muted(ui, "pushed to the end");
        }
    }
}

/* -------------------------------------------------------------- 对话框 -- */

static void dialogs(cui_ctx *ui) {
    cui_dialog(ui, "Edit profile", &L.dialog_open, .description = "Changes are visible to your team.", .draggable = true, .resizable = true) {
        cui_input(ui, "dlg-name", L.name, sizeof L.name, .label = "Name");
        cui_input(ui, "dlg-email", L.email, sizeof L.email, .label = "Email", .icon = CUI_ICON_MAIL);
        cui_switch(ui, "Public profile", &L.wifi);
        cui_dialog_footer(ui) {
            if (cui_button(ui, "Cancel")) L.dialog_open = false;
            if (cui_button(ui, "Save changes", .variant = CUI_BUTTON_PRIMARY)) {
                L.dialog_open = false;
                cui_toast(ui, "Profile updated", .tone = CUI_TONE_SUCCESS);
            }
        }
    }
    cui_dialog(ui, "Delete this project?", &L.confirm_open, .description = "This removes the project and its history for everyone. You cannot undo this.", .width = 400) {
        cui_dialog_footer(ui) {
            if (cui_button(ui, "Cancel##confirm")) L.confirm_open = false;
            if (cui_button(ui, "Delete project", .variant = CUI_BUTTON_DANGER)) {
                L.confirm_open = false;
                cui_toast(ui, "Project deleted", .tone = CUI_TONE_DANGER, .action = "Undo");
            }
        }
    }
    cui_sheet(ui, "Notifications", &L.sheet_open, .description = "Choose what we tell you about.") {
        cui_switch(ui, "Comments", &L.newsletter, .description = "When someone replies to you.");
        cui_switch(ui, "Mentions", &L.wifi, .description = "When someone mentions you.");
        cui_switch(ui, "Weekly digest", &L.bluetooth, .description = "A summary every Monday.");
        cui_separator(ui);
        cui_label(ui, "Snooze");
        cui_radio(ui, "For an hour", &L.plan, 0);
        cui_radio(ui, "Until tomorrow", &L.plan, 1);
        cui_radio(ui, "Until I turn it back on", &L.plan, 2);
    }
}

/* ----------------------------------------------------------------- 帧 -- */

static void frame(cui_ctx *ui, void *user) {
    (void)user;
    if (!cui_wants_keyboard(ui)) {
        if (cui_shortcut(ui, CUI_MOD_PRIMARY, CUI_KEY_J)) {
            L.dark = !L.dark;
            cui_set_theme(ui, L.dark ? CUI_THEME_DARK : CUI_THEME_LIGHT);
        }
    }
    cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .bg = CUI_COLOR_BACKGROUND) {
        cui_id_scope(ui, "header") { header(ui); }
        cui_separator(ui);
        cui_scroll(ui, .id = "page", .height = CUI_FILL, .fade_edges = true) {
            cui_row(ui, .justify = CUI_JUSTIFY_CENTER, .align = CUI_ALIGN_START) {
                cui_column(ui, .width = CUI_FILL, .max_width = 1040, .pad = 28, .gap = 16, .pad_bottom = 80) {
                    /* 每个分区一个 id 作用域：组件的标签同时也是它的身份，
                     * 两个标签相同的控件会共用同一个状态块。 */
                    cui_id_scope(ui, "text") { text_section(ui); }
                    cui_id_scope(ui, "buttons") { buttons_section(ui); }
                    cui_id_scope(ui, "badges") { badges_section(ui); }
                    cui_id_scope(ui, "selection") { selection_section(ui); }
                    cui_id_scope(ui, "input") { input_section(ui); }
                    cui_id_scope(ui, "picker") { picker_section(ui); }
                    cui_id_scope(ui, "navigation") { navigation_section(ui); }
                    cui_id_scope(ui, "overlay") { overlay_section(ui); }
                    cui_id_scope(ui, "feedback") { feedback_section(ui); }
                    cui_id_scope(ui, "display") { display_section(ui); }
                    cui_id_scope(ui, "charts") { charts_section(ui); }
                    cui_id_scope(ui, "layout") { layout_section(ui); }
                    cui_column(ui, .gap = 4, .pad_top = 24) {
                        cui_separator(ui);
                        cui_muted(ui, "cui_widgets, cui_textedit, cui_controls, cui_charts, cui_overlay and cui_loading, built from the minimal win32 tree in cuiwin/.");
                    }
                }
            }
        }
    }
    if (L.scroll > 0) cui_scroll_to(ui, "page", L.scroll);
    cui_id_scope(ui, "dialogs") { dialogs(ui); }
}

int main(void) {
    lab_init();
    cui_app *app = cui_app_create(&(cui_app_desc){
        .title = "CUI Component Lab",
        .width = 1160,
        .height = 860,
        .min_width = 720,
        .min_height = 520,
        .theme = L.dark ? CUI_THEME_DARK : CUI_THEME_LIGHT,
        .accent = CUI_ACCENT_VIOLET,
    });
    if (!app) return 1;
    cui_ctx *ui = cui_app_ui(app);
    while (cui_app_frame(app)) frame(ui, NULL);
    /* 纹理驻留在 GPU 上：趁设备还在时就释放它。 */
    if (L.tex) cui_image_destroy(ui, L.tex);
    cui_app_destroy(app);
    return 0;
}
