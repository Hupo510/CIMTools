/* 布局树、flex 风格的布局与绘制阶段。
 *
 * 组件在帧内构建节点树。帧结束时，树经过若干趟测量与布局（宽度、文本折行、高度、
 * 位置），然后绘制进绘制列表。交互使用上一帧记录的矩形。 */
#include "cui_internal.h"

/* ------------------------------------------------------------------------ */
/* 节点 */
/* ------------------------------------------------------------------------ */

/**
 * @brief 按索引取得节点指针，不做越界检查。
 *
 * 返回的是 `ui->nodes` 内部地址。节点数组在构建期间会因
 * `CUI__GROW` 重新分配，指针只在相邻调用之间可靠；需要跨
 * 调用保留时请改为保存索引。
 *
 * @param ui 上下文，不可为 NULL
 * @param index 节点下标，取值 0..`ui->node_count`-1，由调用方保证有效
 * @return 指向该节点的借用指针，不转移所有权；非法下标为未定义行为
 * @note 只在构建或布局趟内使用，不要带到下一帧
 */
cui_node *cui__node(cui_ctx *ui, int index) { return &ui->nodes[index]; }

/**
 * @brief 返回当前打开的父节点索引。
 *
 * 父节点栈由 `cui__open` 压入、`cui__close` 弹出，新节点总是
 * 挂到栈顶之下。栈空时没有父节点，新节点会成为游离的根，
 * 由布局阶段单独处理。
 *
 * @param ui 上下文，不可为 NULL
 * @return 栈顶节点索引；栈空时为 -1
 * @note 只在构建阶段有意义，布局与绘制趟不读这个栈
 */
int cui__current(cui_ctx *ui) { return ui->parent_depth > 0 ? ui->parents[ui->parent_depth - 1] : -1; }

/**
 * @brief 追加一个节点，并挂到当前父节点子链的尾部。
 *
 * 整块清零后写入默认值：`opacity` 与 `scale` 为 1、
 * `line_height` 1.45、`max_w/max_h` 取 1e9（近似无限），
 * `first/last/next` 与 `abs_*` 全部置 -1。父节点通过 `last`
 * 串成单链，`child_count` 随之自增，`ui->last_node` 指向新
 * 节点。
 *
 * @param ui 上下文，不可为 NULL
 * @param id 节点标识；0 表示匿名节点（纯文本、间隔、分隔线）
 * @return 新节点下标，可直接用于 `ui->nodes`
 * @note 可能触发 `ui->nodes` 重分配，先前取得的节点指针随之失效
 */
int cui__node_new(cui_ctx *ui, cui_id id) {
    CUI__GROW(ui, ui->nodes, ui->node_count, ui->node_cap, 1);
    int idx = ui->node_count++;
    cui_node *n = &ui->nodes[idx];
    memset(n, 0, sizeof *n);
    n->id = id;
    n->parent = cui__current(ui);
    n->first = n->last = n->next = -1;
    n->abs_first = n->abs_last = -1;
    n->abs_anchor = -1;
    n->opacity = 1;
    n->scale = 1;
    n->line_height = 1.45f;
    n->max_w = n->max_h = 1e9f;
    if (n->parent >= 0) {
        cui_node *p = &ui->nodes[n->parent];
        if (p->last >= 0) ui->nodes[p->last].next = idx;
        else p->first = idx;
        p->last = idx;
        p->child_count++;
    }
    ui->last_node = idx;
    return idx;
}

/**
 * @brief 把节点压入父栈，之后的子节点都挂在它下面。
 *
 * 栈深度达到 `CUI_PARENT_STACK` 时静默丢弃这次压栈：后续
 * 节点会挂到原来的父节点上。这样超深嵌套只会让层级变平，
 * 不会写越界。
 *
 * @param ui 上下文，不可为 NULL
 * @param node 要作为父节点的索引，应指向已创建的节点
 * @return 原样返回 `node`，便于链式写法
 * @note 必须与 `cui__close` 成对，否则父栈会泄漏到下一个容器
 */
int cui__open(cui_ctx *ui, int node) {
    if (ui->parent_depth < CUI_PARENT_STACK) ui->parents[ui->parent_depth++] = node;
    return node;
}

/**
 * @brief 弹出父栈顶，结束当前容器的构建。
 *
 * @param ui 上下文，不可为 NULL
 * @note 栈空时为空操作；与 `cui__open` 数量不匹配会把兄弟节点
 * 挂到错误的父节点下，且这种错误在布局阶段才显现
 */
void cui__close(cui_ctx *ui) {
    if (ui->parent_depth > 0) ui->parent_depth--;
}

/**
 * @brief 为未指定 id 的容器生成稳定且唯一的自动 id。
 *
 * 把当前 id 深度上的自增计数和父节点 id 一起喂给
 * `cui__hash`，种子取自外层 id（最外层用固定常量）。因此同一
 * 位置上的容器每次重建都会得到相同 id，滚动与悬停状态得以
 * 延续。
 *
 * @param ui 上下文，不可为 NULL
 * @return 非零哈希 id；理论上可能碰撞，这里不做检查
 * @note 计数按 id 深度分桶，容器数量或顺序变化会改变后续 id
 */
static cui_id cui__auto_id(cui_ctx *ui) {
    int d = ui->id_depth;
    int c = ui->auto_counter[d < CUI_ID_STACK ? d : CUI_ID_STACK - 1]++;
    cui_id seed = d ? ui->id_stack[d - 1] : 0x51ED270Bu;
    int cur = cui__current(ui);
    uint32_t key[2] = { (uint32_t)c, cur >= 0 ? ui->nodes[cur].id : 0 };
    return cui__hash(key, sizeof key, seed);
}

/**
 * @brief 把公开的 `cui_box` 选项展开写入节点字段。
 *
 * 0 或负数一律视为未设置，所以无法用它把尺寸压到 0：单边
 * `pad_*` 覆盖 `pad_x/pad_y`，后者再覆盖 `pad`；单角圆角为 0
 * 时回退到统一 `radius`。`border_color` 缺省取主题 BORDER，
 * `opacity` 为 0 时保持默认 1。`wrap` 只在 `CUI_ROW` 下置
 * `CUI_NF_ROW_WRAP`，`clip` 置 `CUI_NF_CLIP`。
 *
 * @param ui 上下文，用于解析颜色与主题，不可为 NULL
 * @param n 目标节点，不可为 NULL，通常是刚创建的节点
 * @param b 选项，借用且不被修改；为 NULL 时直接返回，节点保持默认
 * @note 必须在节点入链之后、布局开始之前调用
 */
void cui__apply_box(cui_ctx *ui, cui_node *n, const cui_box *b) {
    if (!b) return;
    n->dir = (uint8_t)b->dir;
    n->direction = (uint8_t)b->direction;
    n->w = b->width;
    n->h = b->height;
    if (b->min_width > 0) n->min_w = b->min_width;
    if (b->max_width > 0) n->max_w = b->max_width;
    if (b->min_height > 0) n->min_h = b->min_height;
    if (b->max_height > 0) n->max_h = b->max_height;
    float px = b->pad_x > 0 ? b->pad_x : b->pad;
    float py = b->pad_y > 0 ? b->pad_y : b->pad;
    n->pad[0] = b->pad_top > 0 ? b->pad_top : py;
    n->pad[1] = b->pad_right > 0 ? b->pad_right : px;
    n->pad[2] = b->pad_bottom > 0 ? b->pad_bottom : py;
    n->pad[3] = b->pad_left > 0 ? b->pad_left : px;
    n->gap = b->gap;
    n->columns = b->columns;
    if (b->min_column_width > 0) n->col_min = b->min_column_width;
    if (b->wrap && b->dir == CUI_ROW) n->flags |= CUI_NF_ROW_WRAP;
    n->align = (uint8_t)b->align;
    n->justify = (uint8_t)b->justify;
    n->bg = cui_color_of(ui, b->bg);
    n->border = b->border;
    n->border_color = cui__color_set(b->border_color) ? cui_color_of(ui, b->border_color) : CUI_C(ui, BORDER);
    float r = b->radius;
    n->radius.tl = b->radius_tl > 0 ? b->radius_tl : r;
    n->radius.tr = b->radius_tr > 0 ? b->radius_tr : r;
    n->radius.br = b->radius_br > 0 ? b->radius_br : r;
    n->radius.bl = b->radius_bl > 0 ? b->radius_bl : r;
    n->elevation = b->elevation;
    n->elevation_alpha = 1;
    if (b->clip) n->flags |= CUI_NF_CLIP;
    if (b->opacity > 0) n->opacity = b->opacity;
}

/**
 * @brief 创建一个无子节点、给定尺寸的叶子节点。
 *
 * 尺寸原样存入 `n->w` / `n->h`，因此可以传 `CUI_FIT`、
 * `CUI_FILL`、`CUI_PCT` 这类语义尺寸，而不只是固定像素。
 * 内容留给后续的绘制回调或文本字段填充。
 *
 * @param ui 上下文，不可为 NULL
 * @param id 节点标识，0 表示匿名
 * @param w 宽度尺寸语义，四类 `cui_size` 均可
 * @param h 高度尺寸语义，同上
 * @return 新节点下标
 * @note 不改变父栈，节点挂在当前父节点尾部
 */
int cui__leaf(cui_ctx *ui, cui_id id, cui_size w, cui_size h) {
    int i = cui__node_new(ui, id);
    cui_node *n = &ui->nodes[i];
    n->w = w; n->h = h;
    return i;
}

/**
 * @brief 设定可收缩的首选宽度：有请求值照用，否则按内容定。
 *
 * `requested.kind` 非 0 时直接采用；为 0（即 `CUI_FIT`）时把
 * `def` 存进 `pref_hint`，并标记 `CUI__ALIGN_NOSTRETCH`，让该
 * 节点在交叉轴上不被拉伸，窄容器里向内容最小值收缩。
 *
 * @param n 目标节点，不可为 NULL
 * @param requested 调用方给的宽度语义；非 `CUI_SIZE_FIT` 时原样采用
 * @param def 首选宽度，逻辑点；仅在 fit 且大于 0 时生效
 * @note 须在其他宽度设置之后调用，否则会被覆盖
 */
void cui__soft_width(cui_node *n, cui_size requested, float def) {
    if (requested.kind) { n->w = requested; return; }
    n->w = CUI_FIT;
    n->pref_hint = def;
    n->self_align = CUI__ALIGN_NOSTRETCH;
}

/**
 * @brief 创建一个只含文本的叶子节点。
 *
 * 文本按 `len` 拷进帧内存池（`cui__frame_strdup`），调用方
 * 无需保证字符串活过本帧。`len` 为负时按 `strlen` 推导，
 * `text` 为 NULL 时写入空串。置 `CUI_NF_TEXT`，`wrap` 为真时
 * 再加 `CUI_NF_WRAP`。
 *
 * @param ui 上下文，不可为 NULL
 * @param text 源字符串，借用，仅在本调用内读取；可为 NULL
 * @param len 字节数，不含结尾 0；负数表示由 `strlen` 推导
 * @param font 字体句柄，可为内置角色或已加载字体
 * @param size 字号，逻辑点，应大于 0
 * @param color 文字颜色，经主题解析后存入 `text_color`
 * @param wrap 是否允许按最终宽度折行
 * @return 新节点下标，id 恒为 0，不参与状态查找
 * @note 折行与行数在第 3 趟 measure_h 中写入 `lines` 与 `text_lines`
 */
int cui__text_node(cui_ctx *ui, const char *text, int len, cui_font font, float size, cui_color color, bool wrap) {
    int i = cui__node_new(ui, 0);
    cui_node *n = &ui->nodes[i];
    if (len < 0) len = text ? (int)strlen(text) : 0;
    n->flags |= CUI_NF_TEXT | (wrap ? CUI_NF_WRAP : 0);
    n->text = cui__frame_strdup(ui, text ? text : "", len);
    n->text_len = len;
    n->font = font;
    n->font_size = size;
    n->text_color = cui_color_of(ui, color);
    return i;
}

/**
 * @brief 开始一个浮动根：脱离父容器布局，单独定位。
 *
 * 先临时清空父栈创建节点，再恢复并手动写回 `parent`。因此它
 * 记住父节点用于方向继承与裁剪，却不进入父节点的子链、不
 * 参与父容器的尺寸分配。置 `CUI_NF_FLOATING`，登记到
 * `ui->float_roots`，并压入 `layer_stack`、把 `current_layer`
 * 切到自身 id。
 *
 * @param ui 上下文，不可为 NULL
 * @param id 浮动根标识，用于锚点查找与状态存放
 * @param z 层叠顺序，越大越靠上；同值按创建顺序
 * @param anchor 定位参照的节点 id；0 表示视口
 * @param placement `cui_placement` 取值，或 `CUI__PLACE_*` 内部值
 * @param offset 与锚点的间距，逻辑点，可为负
 * @return 新节点下标，须由 `cui__float_end` 收尾
 * @note 浮动根在主体布局完成之后单独走一遍测量与定位
 */
int cui__float_begin(cui_ctx *ui, cui_id id, int z, cui_id anchor, int placement, float offset) {
    /* 为方向继承保留起始父节点，但不链接其布局。 */
    int saved_depth = ui->parent_depth;
    ui->parent_depth = 0;
    int i = cui__node_new(ui, id);
    ui->parent_depth = saved_depth;
    cui_node *n = &ui->nodes[i];
    n->parent = cui__current(ui);
    n->flags |= CUI_NF_FLOATING;
    n->z = z;
    n->anchor = anchor;
    n->placement = (uint8_t)placement;
    n->offset = offset;
    CUI__GROW(ui, ui->float_roots, ui->float_count, ui->float_cap, 1);
    n->root_index = ui->float_count;
    ui->float_roots[ui->float_count++] = i;
    cui__open(ui, i);
    if (ui->layer_depth < 32) ui->layer_stack[ui->layer_depth++] = ui->current_layer;
    ui->current_layer = id;
    return i;
}

/**
 * @brief 创建一个绝对定位子节点，脱离父容器的流式布局。
 *
 * 同样先脱离父栈创建、再写回 `parent`，但把它链进父节点的
 * `abs_first/abs_last` 绝对链而不是 `first/next` 子链。于是它
 * 不占兄弟的尺寸，却能继承父节点的坐标系、裁剪与滚动偏移。
 * 置 `CUI_NF_ABSOLUTE`，坐标相对父节点矩形左上角。
 *
 * @param ui 上下文，不可为 NULL
 * @param id 节点标识，0 表示匿名
 * @param x 相对父节点左边缘的横向偏移，逻辑点
 * @param y 相对父节点上边缘的纵向偏移，逻辑点
 * @param w 宽度，逻辑点，内部包成 `CUI_PX`
 * @param h 高度，逻辑点，内部包成 `CUI_PX`
 * @return 新节点下标
 * @note 不带 `CUI_NF_OVERLAY` 时，它在流式子节点之前绘制与命中
 */
int cui__absolute(cui_ctx *ui, cui_id id, float x, float y, float w, float h) {
    /* 分离创建，然后链接进父节点的绝对链 */
    int parent = cui__current(ui);
    int saved = ui->parent_depth;
    ui->parent_depth = 0;
    int i = cui__node_new(ui, id);
    ui->parent_depth = saved;
    cui_node *n = &ui->nodes[i];
    n->flags |= CUI_NF_ABSOLUTE;
    n->parent = parent;
    n->fx = x; n->fy = y;
    n->w = CUI_PX(w); n->h = CUI_PX(h);
    if (parent >= 0) {
        cui_node *p = &ui->nodes[parent];
        if (p->abs_last >= 0) ui->nodes[p->abs_last].next = i;
        else p->abs_first = i;
        p->abs_last = i;
    }
    return i;
}

/**
 * @brief 结束当前浮动根，恢复父栈与当前图层。
 *
 * 弹出 `cui__float_begin` 压入的节点，并把 `current_layer` 还原
 * 为进入浮动层之前的值；图层栈为空时保持当前层不变，避免
 * 写出界。
 *
 * @param ui 上下文，不可为 NULL
 * @note 必须与 `cui__float_begin` 严格配对，否则后续控件的命中会
 * 被记到错误的图层上
 */
void cui__float_end(cui_ctx *ui) {
    cui__close(ui);
    if (ui->layer_depth > 0) ui->current_layer = ui->layer_stack[--ui->layer_depth];
}

/* ------------------------------------------------------------------------ */
/* 公开容器 */
/* ------------------------------------------------------------------------ */

/**
 * @brief 开启一个通用容器，返回它的 id。
 *
 * 带 `scroll_x/scroll_y` 时改走滚动盒子路径：滚动状态需要一个
 * 非零 id 承载，缺省用 `cui__auto_id` 生成，然后交给
 * `cui__scroll_begin_ex` 建节点并压栈。否则新建节点、套用
 * `cui__apply_box`，再压入父栈。
 *
 * @param ui 上下文，不可为 NULL
 * @param b 容器选项，借用且不被修改；为 NULL 等价于全默认的列容器
 * @return 容器 id；非滚动盒子且未指定 id 时为 0（匿名）
 * @note 滚动盒子的返回值一定非零，普通盒子可能为 0
 */
cui_id cui_box_begin(cui_ctx *ui, const cui_box *b) {
    cui_id id = (b && b->id) ? cui_make_id(ui, b->id) : 0;
    bool scroll = b && (b->scroll_x || b->scroll_y);
    if (scroll) {
        if (!id) id = cui__auto_id(ui);
        cui__scroll_begin_ex(ui, id, b, b->scroll_x);
        return id;
    }
    int i = cui__node_new(ui, id);
    cui__apply_box(ui, &ui->nodes[i], b);
    cui__open(ui, i);
    return id;
}

/**
 * @brief 关闭由 `cui_box_begin` 打开的容器。
 *
 * 若当前父节点带滚动标志，交给 `cui__scroll_end_ex` 收尾，它还
 * 要写回内容尺寸、弹出裁剪状态；否则只需弹出父栈。
 *
 * @param ui 上下文，不可为 NULL
 * @note 必须与对应的 `cui_box_begin` 配对；关闭顺序错误会破坏父栈
 */
void cui_box_end(cui_ctx *ui) {
    int cur = cui__current(ui);
    if (cur >= 0 && (ui->nodes[cur].flags & (CUI_NF_SCROLL_X | CUI_NF_SCROLL_Y))) { cui__scroll_end_ex(ui); return; }
    cui__close(ui);
}

/**
 * @brief 以行方向开启容器，子节点沿水平主轴排列。
 *
 * 把 `b` 复制一份并强制 `dir = CUI_ROW` 后转交 `cui_box_begin`；
 * 传 NULL 等价于全默认的行容器。行容器的交叉轴默认居中对齐，
 * 见 `cui__eff_align`。
 *
 * @param ui 上下文，不可为 NULL
 * @param b 选项，按值复制，调用方无需保留；可为 NULL
 * @return 容器 id，规则与 `cui_box_begin` 相同
 * @note 收尾统一用 `cui_box_end`
 */
cui_id cui_row_begin(cui_ctx *ui, const cui_box *b) {
    cui_box o;
    if (b) o = *b; else memset(&o, 0, sizeof o);
    o.dir = CUI_ROW;
    return cui_box_begin(ui, &o);
}

/**
 * @brief 以列方向开启容器，子节点沿垂直主轴堆叠。
 *
 * 复制 `b` 并强制 `dir = CUI_COLUMN`；传 NULL 等价于全默认的
 * 列容器。列容器的交叉轴默认拉伸子项，所以未给宽度的子节点
 * 会自动撑满容器内宽。
 *
 * @param ui 上下文，不可为 NULL
 * @param b 选项，按值复制，调用方无需保留；可为 NULL
 * @return 容器 id，规则与 `cui_box_begin` 相同
 * @note 收尾统一用 `cui_box_end`
 */
cui_id cui_column_begin(cui_ctx *ui, const cui_box *b) {
    cui_box o;
    if (b) o = *b; else memset(&o, 0, sizeof o);
    o.dir = CUI_COLUMN;
    return cui_box_begin(ui, &o);
}

/**
 * @brief 插入一个吃掉剩余空间的弹性叶子。
 *
 * 父节点为行时宽 `CUI_FILL`、高 `CUI_FIT`，为列时反之。它没有
 * 内容，只用于把兄弟节点推向两端，是 `justify` 之外的局部
 * 排版手段，可以只用在一侧。
 *
 * @param ui 上下文，不可为 NULL
 * @note 父节点为 -1（顶层）时按列处理；节点 id 为 0，不留状态
 */
void cui_spacer(cui_ctx *ui) {
    int cur = cui__current(ui);
    bool row = cur >= 0 && ui->nodes[cur].dir == CUI_ROW;
    cui__leaf(ui, 0, row ? CUI_FILL : CUI_FIT, row ? CUI_FIT : CUI_FILL);
}

/**
 * @brief 插入固定尺寸的空白间隔。
 *
 * 行容器里宽 `size`、高 0，列容器里宽 0、高 `size`。与容器的
 * `gap` 选项不同，它只占一个子节点位置，可以随意穿插，并
 * 把自己对齐到交叉轴起点，不参与拉伸。
 *
 * @param ui 上下文，不可为 NULL
 * @param size 间隔长度，逻辑点，应大于等于 0
 * @note 单位是逻辑点，会随全局缩放一起缩放
 */
void cui_gap(cui_ctx *ui, float size) {
    int cur = cui__current(ui);
    bool row = cur >= 0 && ui->nodes[cur].dir == CUI_ROW;
    int i = cui__leaf(ui, 0, row ? CUI_PX(size) : CUI_PX(0), row ? CUI_PX(0) : CUI_PX(size));
    ui->nodes[i].self_align = CUI_ALIGN_START;
}

/**
 * @brief 插入一条分隔线。
 *
 * 行容器里是 1 逻辑点宽的竖线（高 `CUI_FILL`），列容器里是
 * 1 逻辑点高的横线（宽 `CUI_FILL`）；颜色取主题 BORDER，并在
 * 交叉轴上拉伸到容器内沿，从而贯穿整行或整列。
 *
 * @param ui 上下文，不可为 NULL
 * @note 线宽固定 1 逻辑点，不随 DPI 加粗，避免细线发虚
 */
void cui_separator_ex(cui_ctx *ui, cui_color color) {
    int cur = cui__current(ui);
    bool row = cur >= 0 && ui->nodes[cur].dir == CUI_ROW;
    /* 状态栏里的分隔线也占宽度（1 点线 + 两边的间距）。不记这笔账，栏就会在
     * "还剩一点点"的时候多放一条线，把最后一个条目挤到看不见的地方去。 */
    if (row && !cui__status_fits_sep(ui, cur)) return;
    int i = cui__leaf(ui, 0, row ? CUI_PX(1) : CUI_FILL, row ? CUI_FILL : CUI_PX(1));
    cui_node *n = &ui->nodes[i];
    n->bg = cui__color_set(color) ? cui_color_of(ui, color) : CUI_C(ui, BORDER);
    n->self_align = CUI_ALIGN_STRETCH;
}

void cui_separator(cui_ctx *ui) { cui_separator_ex(ui, CUI_TRANSPARENT); }

/* 虚线的参数与颜色。颜色存令牌、绘制时再解析：主题切了不用重建节点，下一帧
 * 自己就是新颜色。 */
typedef struct {
    cui_color color;
    float dash, gap;
    float inset;      /* 两端内缩（点），0 = 贯穿 */
} cui__sep_dash;

/**
 * @brief 把一条虚线分隔画到节点矩形里。
 *
 * 节点本身没有底色（`bg` 为 0），线全在这里画：竖线按 `inset` 上下各收一点、
 * 从中间往两端按 dash/gap 交替画小段，横线反之。三处细节都是为了让它在屏幕上
 * 是一条**干净的 1 像素线**而不是两列半透明的糊影：
 *
 * - 线宽取 `1 / dpi`，换算到物理像素正好 1；
 * - 中心对齐到像素中心（`floor(x*dpi) + 0.5`）。落在整数坐标上时，1 像素宽的
 *   线会被像素边界劈成两半，两边各 50% 透明度，看着既粗又虚；
 * - 段数按可用长度算整，余量两端均分——首末都落在实段上，不会一头顶着边框、
 *   另一头空一截。
 *
 * @param ui   上下文
 * @param n    分隔线节点（`rect` 已由布局算好）
 * @param data `cui__sep_dash *`，帧内有效
 */
static void cui__paint_dashed_sep(cui_ctx *ui, cui_node *n, void *data) {
    cui__sep_dash *p = data;
    cui_color c = cui_color_of(ui, p->color);
    cui_rect r = n->rect;
    float sc = ui->scale > 0 ? ui->scale : 1.0f;
    float th = 1.0f / sc;                 /* 物理 1 像素 */
    float period = p->dash + p->gap;
    if (period <= 0.01f || r.w <= 0 || r.h <= 0) return;
    bool vertical = r.w <= r.h;
    float len = (vertical ? r.h : r.w) - 2 * p->inset;
    if (len < p->dash) return;
    /* 能放几段完整的实段；余量（含两端的半个间隙）均分给两头 */
    int segs = (int)((len + p->gap) / period);
    if (segs < 1) segs = 1;
    float used = segs * p->dash + (segs - 1) * p->gap;
    float start = (vertical ? r.y : r.x) + p->inset + (len - used) * 0.5f;
    if (vertical) {
        float x = (floorf((r.x + r.w * 0.5f) * sc) + 0.5f) / sc;
        for (int k = 0; k < segs; k++) {
            float y = start + k * period;
            float y1 = (floorf((y + p->dash) * sc) + 0.5f) / sc;
            cui_draw_line(ui, (cui_vec2){ x, (floorf(y * sc) + 0.5f) / sc }, (cui_vec2){ x, y1 }, th, c);
        }
    } else {
        float y = (floorf((r.y + r.h * 0.5f) * sc) + 0.5f) / sc;
        for (int k = 0; k < segs; k++) {
            float x = start + k * period;
            float x1 = (floorf((x + p->dash) * sc) + 0.5f) / sc;
            cui_draw_line(ui, (cui_vec2){ (floorf(x * sc) + 0.5f) / sc, y }, (cui_vec2){ x1, y }, th, c);
        }
    }
}

void cui_separator_dashed(cui_ctx *ui, cui_color color, float dash, float gap, float inset) {
    int cur = cui__current(ui);
    bool row = cur >= 0 && ui->nodes[cur].dir == CUI_ROW;
    if (row && !cui__status_fits_sep(ui, cur)) return;
    int i = cui__leaf(ui, 0, row ? CUI_PX(1) : CUI_FILL, row ? CUI_FILL : CUI_PX(1));
    cui_node *n = &ui->nodes[i];
    cui__sep_dash *p = cui__frame_alloc(ui, sizeof *p);
    p->color = cui__color_set(color) ? color : CUI_COLOR_BORDER;
    p->dash = dash > 0 ? dash : 2.0f;
    p->gap = gap > 0 ? gap : 2.0f;
    p->inset = inset > 0 ? inset : 0.0f;
    n->paint = cui__paint_dashed_sep;
    n->paint_data = p;
    n->self_align = CUI_ALIGN_STRETCH;
}

/* ------------------------------------------------------------------------ */
/* 布局 */
/* ------------------------------------------------------------------------ */

/**
 * @brief 把尺寸夹到 `[lo, hi]` 区间内。
 *
 * 先比上限再比下限，因此 `lo > hi` 时结果落在 `lo` 上（下限
 * 优先）。布局各趟都用它把算出的宽高收敛到 `min_*` / `max_*`
 * 之内，保证上下界冲突时不产生负尺寸。
 *
 * @param v 待夹取的尺寸，逻辑点
 * @param lo 下界，通常来自节点的 `min_w` 或 `min_h`
 * @param hi 上界，通常来自 `max_w` 或 `max_h`，默认 1e9
 * @return 夹取后的尺寸
 */
static float cui__clamp_size(float v, float lo, float hi) {
    if (v > hi) v = hi;
    if (v < lo) v = lo;
    return v;
}

/**
 * @brief 求子节点在交叉轴上实际生效的对齐方式。
 *
 * 父级 `align` 为 0 时按方向取默认：行居中、栈起点、其余拉伸。
 * 子级 `self_align` 为 0 表示继承；为 `CUI__ALIGN_NOSTRETCH`
 * 时继承但把拉伸降级为起点，使内容尺寸的组件不被拉宽。
 *
 * @param parent 父节点，不可为 NULL，只读 `align` 与 `dir`
 * @param child 子节点，不可为 NULL，只读 `self_align`
 * @return `cui_align` 取值之一，不会是 `CUI_ALIGN_DEFAULT`
 * @note 宽度与高度两趟都调用它，必须给出同一答案
 */
static int cui__eff_align(cui_node *parent, cui_node *child) {
    int pa = parent->align ? parent->align
           : (parent->dir == CUI_ROW ? CUI_ALIGN_CENTER : (parent->dir == CUI_STACK ? CUI_ALIGN_START : CUI_ALIGN_STRETCH));
    if (child->self_align == CUI__ALIGN_NOSTRETCH) return pa == CUI_ALIGN_STRETCH ? CUI_ALIGN_START : pa;
    if (child->self_align) return child->self_align;
    return pa;
}

/**
 * @brief 单行文本的行距高度，逻辑点。
 *
 * 取字号乘 `line_height` 与字体自身行高（含回退字形）的较大
 * 者，保证换字体或缺失字形时上下不被裁切。折行测量、高度
 * 计算与绘制都以此为准，三者必须一致。
 *
 * @param ui 上下文，用于查询字体度量，不可为 NULL
 * @param n 文本节点，读取 `font`、`font_size`、`line_height`
 * @return 行距，逻辑点，恒大于 0
 */
static float cui__text_line_px(cui_ctx *ui, cui_node *n) { return CUI_MAX(n->font_size * n->line_height, cui__font_line_height(ui,n->font,n->font_size)); }

/**
 * @brief 判断一段 UTF-8 文本是否含汉字/假名等表意字符。
 *
 * 只扫前 128 字节：这个函数用于给"一行标签"挑基线，标签不会有长段落；
 * 也避免为了一段正文在布局期遍历整串。
 *
 * @param text UTF-8 文本，可为 NULL
 * @param len 字节数；负数按 `strlen`
 * @return 含表意字符返回 true
 */
static bool cui__has_ideograph(const char *text, int len) {
    if (!text) return false;
    if (len < 0) len = (int)strlen(text);
    for (int i = 0; i < len && i < 128; ) {
        uint32_t cp = 0;
        int step = cui__utf8_decode(text + i, len - i, &cp);
        if (step <= 0) step = 1;
        /* 私用区（E000..F8FF）是图标码点，不是表意文字；这类文本另有
         * 图标分支处理，若在此判成汉字，整排都会被拉去按汉字字身框居中。 */
        if (cp >= 0xe000 && cp <= 0xf8ff) { i += step; continue; }
        if (cp >= 0x2e80) return true;   /* 部首、假名、汉字、全角标点、扩展区 */
        i += step;
    }
    return false;
}

/* 一行里参与基线选择的文本节点上限；超出的部分不参与决策，只继承结果。 */
#define CUI__BASELINE_SET 24

/**
 * @brief 收集一行内的文本节点（最多向下两层），可分选"图标文本"。
 *
 * 为什么不只看直接子节点：状态栏、工具栏、分段控件的实际结构是
 * "行 → 条目行 → 文本"，文字在第二层；只看第一层就只剩一堆容器，选不出
 * 基线。限制两层也避免了把整棵子树卷进来——列容器不会调用本函数，标题
 * 与正文不会互相牵连。
 *
 * 图标文本（私用区码点）**不参与投票**，只**继承**结论：图标按设计框对齐，
 * 不定义文字基线，参与投票会把纯西文行误判成表意式；但它同样需要知道
 * 这一排锚在哪，否则只能按自己那一串私用区码点去猜，结果一律猜成表意式。
 *
 * @param ui 上下文，不可为 NULL
 * @param node 当前节点下标
 * @param depth 已下探层数，入口传 0
 * @param icons true 只收图标文本，false 只收普通文本
 * @param out 输出数组，至少 `CUI__BASELINE_SET` 项
 * @param count 输入输出：已收集数量
 */
static void cui__collect_row_text(cui_ctx *ui, int node, int depth, bool icons,
                                  int *out, int *count) {
    for (int c = ui->nodes[node].first; c >= 0; c = ui->nodes[c].next) {
        cui_node *ch = &ui->nodes[c];
        if ((ch->flags & CUI_NF_TEXT) && ch->text && ch->text_len > 0) {
            if (cui__font_is_icon(ui, ch->font) == icons && *count < CUI__BASELINE_SET)
                out[(*count)++] = c;
        } else if (depth < 2 && ch->first >= 0) {
            cui__collect_row_text(ui, c, depth + 1, icons, out, count);
        }
    }
}

/**
 * @brief 给一行的文本与图标指定统一的垂直锚定。
 *
 * 目的：同一排里的"行1, 列1"和"15 px"不该各差 1 像素。逐条按内容选基线时，
 * 含汉字的那条走表意式、纯西文那条走字母式，两条基线差 (ideo−cap)/2
 * ≈ 0.08em，12px 下正好 1 像素——单看每一条都居中，并排看就是"参差"。
 *
 * 规则：在同一行内、**同字号**的文本之间投票——只要有一条含表意字符，
 * 整组都按表意式锚定；否则按字母式。按字号分组是为了让"40px 标题 + 12px
 * 副标题"这种并排布局各自保持自己的锚点，标题不会因为旁边有中文而下沉。
 * 图标不分字号分组，一律继承整排的结论：图标与旁边文字同处一条视觉中线，
 * 字号不同的图标（18px 关闭按钮）也应当跟着文字走，而不是自成一套。
 *
 * 由外向内生效：布局是先序（父节点先摆位，再递归子节点），外层容器先
 * 看到整排文字并写入锚点，内层条目行随后跳过已写过的节点。因此"整个
 * 状态栏共用一条基线"能压过"单个条目自己那条"。
 *
 * @param ui 上下文，不可为 NULL
 * @param row 行容器节点，不可为 NULL
 * @note 布局期调用；节点在创建时清零，所以"非 0"等价于"本帧已有外层结论"
 */
static void cui__row_baseline(cui_ctx *ui, cui_node *row) {
    int nodes[CUI__BASELINE_SET], icons[CUI__BASELINE_SET];
    int count = 0, icon_count = 0, here = (int)(row - ui->nodes);
    cui__collect_row_text(ui, here, 0, false, nodes, &count);
    cui__collect_row_text(ui, here, 0, true, icons, &icon_count);
    /* 整排的结论：任何一条同批文字含汉字，就全排按表意式。 */
    int row_mode = CUI_BASELINE_ALPHABETIC;
    for (int j = 0; j < count; j++)
        if (cui__has_ideograph(ui->nodes[nodes[j]].text, ui->nodes[nodes[j]].text_len)) {
            row_mode = CUI_BASELINE_IDEOGRAPHIC;
            break;
        }
    for (int k = 0; k < count; k++) {
        cui_node *a = &ui->nodes[nodes[k]];
        if (a->baseline) continue;   /* 外层已经决定，内层不覆盖 */
        int mode = CUI_BASELINE_ALPHABETIC;
        for (int j = 0; j < count; j++) {
            cui_node *b = &ui->nodes[nodes[j]];
            if (fabsf(b->font_size - a->font_size) > 0.01f) continue;
            if (cui__has_ideograph(b->text, b->text_len)) { mode = CUI_BASELINE_IDEOGRAPHIC; break; }
        }
        /* 存 `mode + 1`：0 必须留给"尚未决定"。ALPHABETIC 的枚举值就是 0，
         * 直接存 0 会与"没结论"混为一谈——读取端退回按文案自动判定，
         * 已经统一的整排又会被拆散。 */
        a->baseline = (uint8_t)(mode + 1);
    }
    for (int k = 0; k < icon_count; k++) {
        cui_node *a = &ui->nodes[icons[k]];
        if (a->baseline) continue;
        a->baseline = (uint8_t)(row_mode + 1);
    }
}

/**
 * @brief 网格当前实际使用的列数。
 *
 * 优先用第 2 趟按可用宽度算出的 `grid_cols`，没有则退回配置
 * 的 `columns`，最后兜底为 1。`col_min` 模式下实际列数可能
 * 少于配置值，所以不能直接读 `columns`。
 *
 * @param n 网格节点，不可为 NULL
 * @return 列数，至少为 1
 * @note 高度与位置两趟必须与宽度趟取同一列数，否则会错行
 */
static int cui__grid_cols(cui_node *n) { return n->grid_cols > 0 ? n->grid_cols : (n->columns > 0 ? n->columns : 1); }

/**
 * @brief 判断行容器是否真的折成了多行。
 *
 * 只有带 `CUI_NF_ROW_WRAP` 且已有子节点时才可能成立。扫描
 * 子链，若除首个子节点外出现带 `CUI_NF_LINE_START` 的节点，
 * 说明宽度趟已经分过行。高度趟据此选择逐行处理分支，位置趟
 * 据此逐行做轴对齐。
 *
 * @param ui 上下文，不可为 NULL
 * @param n 行容器节点，不可为 NULL
 * @return 已折成多行时为 true，单行或未折行时为 false
 * @note 依赖 `cui__resolve_w` 先运行并写好 `CUI_NF_LINE_START`
 */
static bool cui__multiline(cui_ctx *ui, cui_node *n) {
    if (!(n->flags & CUI_NF_ROW_WRAP) || n->first < 0) return false;
    for (int c = ui->nodes[n->first].next; c >= 0; c = ui->nodes[c].next)
        if (ui->nodes[c].flags & CUI_NF_LINE_START) return true;
    return false;
}

/**
 * @brief 数出从 `c` 起一个折行行的子节点个数。
 *
 * 从 `c` 沿 `next` 前进，遇到带 `CUI_NF_LINE_START` 的子节点即停，
 * 因此计数含起点、不含下一行行首。仅在 `CUI_NF_ROW_WRAP` 分好行后
 * 才有意义。
 *
 * @param ui 上下文，只读 `ui->nodes` 的 `next` 链与 `flags`
 * @param c 行首子节点下标；负数时直接返回 0
 * @return 该行的子节点数，可能为 0
 * @note 不校验 `c` 是否真带 `CUI_NF_LINE_START`，由调用方保证
 */
static int cui__line_count(cui_ctx *ui, int c) {
    int k = 0;
    for (int i = c; i >= 0 && (i == c || !(ui->nodes[i].flags & CUI_NF_LINE_START)); i = ui->nodes[i].next) k++;
    return k;
}

/**
 * @brief 第 1 趟：自底向上算出每个节点的内容宽度。
 *
 * 先递归子链与绝对定位子链，保证 `pref_w` / `minc_w` / `cmin_w`
 * 已就绪。文本节点取单行自然宽与可断行最小宽；容器按 `dir` 汇总
 * （行累加、网格按列、堆叠取最宽），再加左右内边距并套用
 * `min_w` / `max_w` 夹取。
 *
 * @param ui 上下文，递归读写 `ui->nodes` 中的尺寸字段
 * @param i 子树根下标，通常为 0；须在 `0..node_count-1` 内
 * @note 必须在确定 `rect.w` 之前调用；结果供 `cui__resolve_w` 使用
 */
static void cui__measure_w(cui_ctx *ui, int i) {
    cui_node *n = &ui->nodes[i];
    for (int c = n->first; c >= 0; c = ui->nodes[c].next) cui__measure_w(ui, c);
    for (int c = n->abs_first; c >= 0; c = ui->nodes[c].next) cui__measure_w(ui, c);
    n = &ui->nodes[i];
    float pref = 0, minc = 0;
    if (n->flags & CUI_NF_TEXT) {
#ifdef CUI_TEXT_SHAPING
        ui->text_direction = n->rtl ? CUI_DIRECTION_RTL : CUI_DIRECTION_LTR;
        if (cui__text_needs_shaping(ui, n->text, n->text_len)) {
            cui__text_intrinsics(ui, n->font, n->font_size, n->text, n->text_len, (n->flags & CUI_NF_TABULAR) != 0, &pref, &minc);
        } else
#endif
        {
            pref = cui__text_width(ui, n->font, n->font_size, n->text, n->text_len, (n->flags & CUI_NF_TABULAR) != 0);
            if (n->flags & CUI_NF_WRAP) minc = cui__text_min_width(ui, n->font, n->font_size, n->text, n->text_len);
        }
        if (!(n->flags & CUI_NF_WRAP)) minc = CUI_MIN(pref, n->font_size * 2.5f);   /* 单行可收缩并显示省略号 */
#ifdef CUI_TEXT_SHAPING
        ui->text_direction = 0;
#endif
        pref = ceilf(pref * 4) / 4;
        minc = ceilf(minc * 4) / 4;
    } else {
        int count = 0;
        float sum = 0, sum_min = 0, mx = 0, mx_min = 0, mx_cmin = 0;
        for (int c = n->first; c >= 0; c = ui->nodes[c].next) {
            cui_node *ch = &ui->nodes[c];
            if (ch->flags & CUI_NF_ABSOLUTE) continue;
            float cp, cm;
            if (ch->w.kind == CUI_SIZE_FIXED) { cp = cm = ch->w.value; }
            else if (ch->w.kind == CUI_SIZE_PERCENT) { cp = 0; cm = ch->minc_w; }
            else if (ch->w.kind == CUI_SIZE_GROW) { cp = ch->pref_w; cm = ch->minc_w; }
            else { cp = ch->pref_w; cm = ch->minc_w; }
            float cc = ch->w.kind == CUI_SIZE_FIXED ? cm : CUI_MIN(ch->cmin_w, ch->max_w);
            cp = cui__clamp_size(cp, ch->min_w, ch->max_w);
            cm = cui__clamp_size(cm, ch->min_w, ch->max_w);
            sum += cp; sum_min += cm;
            if (cp > mx) mx = cp;
            if (cm > mx_min) mx_min = cm;
            if (cc > mx_cmin) mx_cmin = cc;
            count++;
        }
        float gaps = count > 1 ? n->gap * (float)(count - 1) : 0;
        if (n->dir == CUI_ROW) {
            pref = sum + gaps;
            /* 折行行可收缩到其最宽子节点的宽度，每行一个。子节点的 min_width 决
             * 定换行位置；单独占一行时可收缩到其内容宽度，因此在平板上折行的卡
             * 片仍能适配手机 */
            minc = (n->flags & CUI_NF_ROW_WRAP) ? mx_cmin : sum_min + gaps;
        } else if (n->dir == CUI_GRID) {
            int cols = n->columns > 0 ? n->columns : 1;
            if (n->col_min > 0) {
                /* 自动列：最宽为全部列取最小值的叠加，最窄为一列 */
                cols = n->columns > 0 ? n->columns : (count > 0 ? count : 1);
                float cg = cols > 1 ? n->gap * (float)(cols - 1) : 0;
                pref = CUI_MAX(mx, n->col_min) * (float)cols + cg; minc = mx_min;
            } else {
                float cg = cols > 1 ? n->gap * (float)(cols - 1) : 0;
                pref = mx * (float)cols + cg; minc = mx_min * (float)cols + cg;
            }
        } else { pref = mx; minc = mx_min; }
        float padw = n->pad[1] + n->pad[3];
        pref += padw; minc += padw;
        if (n->flags & CUI_NF_SCROLL_X) minc = padw;
    }
    if (n->pref_hint > 0 && n->w.kind == CUI_SIZE_FIT) { pref = n->pref_hint; minc = CUI_MIN(minc, pref); }
    if (n->flags & CUI_NF_KEEP_W) minc = pref;
    if (n->flags & CUI_NF_ADAPTIVE) minc = CUI_MIN(minc, n->min_w);
    if (n->w.kind == CUI_SIZE_FIXED) { pref = minc = n->w.value; }
    n->cmin_w = CUI_MIN(minc, CUI_MIN(pref, n->max_w));
    if (n->flags & CUI_NF_ADAPTIVE) n->cmin_w = CUI_MAX(n->cmin_w, CUI_MIN(n->min_w, n->max_w));
    n->pref_w = cui__clamp_size(pref, n->min_w, n->max_w);
    n->minc_w = cui__clamp_size(CUI_MIN(minc, n->pref_w), n->min_w, n->max_w);
}

/**
 * @brief 沿主轴把可用空间分给子节点，含增长与收缩。
 *
 * 先在 `avail`（已扣 `gap`）上为每个子节点定基准尺寸，再按
 * `CUI_GROW` 权重分配剩余空间，触及 `min` / `max` 的子节点被冻结；
 * 空间不足且 `can_shrink` 为真时，把弹性子节点等比压到最小内容
 * 尺寸。固定与百分比尺寸不参与收缩。
 *
 * @param ui 上下文，用 `cui__frame_alloc` 分配冻结标记
 * @param n 容器节点，只读 `gap` 与子链，其自身 `rect` 不变
 * @param first 首个子节点下标，-1 表示空链
 * @param count 参与分配的子节点个数，须与子链长度一致
 * @param inner 主轴可用长度（逻辑点），已扣除本节点内边距
 * @param horizontal true 分宽度，false 分高度
 * @param can_shrink 空间不足时是否允许收缩；滚动轴应传 false
 * @note 结果写入子节点的 `rect.w` 或 `rect.h`，不改 `pref_w`
 */
static void cui__distribute(cui_ctx *ui, cui_node *n, int first, int count, float inner, bool horizontal, bool can_shrink) {
    if (count <= 0) return;
    float gaps = count > 1 ? n->gap * (float)(count - 1) : 0;
    float avail = inner - gaps;
    float used = 0, grow_total = 0;
#define CUI__SZ(ch) (horizontal ? (ch)->w : (ch)->h)
#define CUI__DST(ch) (horizontal ? &(ch)->rect.w : &(ch)->rect.h)
#define CUI__MIN(ch) (horizontal ? CUI_MAX((ch)->minc_w, (ch)->min_w) : CUI_MAX((ch)->minc_h, (ch)->min_h))
#define CUI__MAXV(ch) (horizontal ? (ch)->max_w : (ch)->max_h)
    for (int c = first, k_ = 0; c >= 0 && k_ < count; c = ui->nodes[c].next, k_++) {
        cui_node *ch = &ui->nodes[c];
        cui_size sz = CUI__SZ(ch);
        float v;
        switch (sz.kind) {
        case CUI_SIZE_FIXED: v = sz.value; break;
        case CUI_SIZE_PERCENT: v = inner * sz.value / 100.0f; break;
        case CUI_SIZE_GROW: v = 0; grow_total += sz.value > 0 ? sz.value : 1; break;
        default: v = horizontal ? ch->pref_w : ch->pref_h; break;
        }
        if (sz.kind != CUI_SIZE_GROW) v = cui__clamp_size(v, horizontal ? ch->min_w : ch->min_h, CUI__MAXV(ch));
        *CUI__DST(ch) = v;
        used += v;
    }
    float free_space = avail - used;
    if (grow_total > 0) {
        /* 按权重分配空闲空间；触及最小／最大值的子节点被冻结 */
        float remaining = free_space > 0 ? free_space : 0;
        uint8_t *frozen = cui__frame_alloc(ui, (size_t)count);
        for (int pass = 0; pass < 6; pass++) {
            float per = grow_total > 0 ? remaining / grow_total : 0;
            bool any = false;
            int k = 0;
            for (int c = first; c >= 0 && k < count; c = ui->nodes[c].next, k++) {
                cui_node *ch = &ui->nodes[c];
                cui_size sz = CUI__SZ(ch);
                if (sz.kind != CUI_SIZE_GROW || frozen[k]) continue;
                float wgt = sz.value > 0 ? sz.value : 1;
                float v = per * wgt, mn = CUI__MIN(ch), mx = CUI__MAXV(ch);
                if (v < mn || v > mx) {
                    v = v < mn ? mn : mx;
                    frozen[k] = 1; any = true;
                    remaining -= v; grow_total -= wgt;
                }
                *CUI__DST(ch) = v;
            }
            if (!any) break;
            if (remaining < 0) remaining = 0;
        }
        used = 0;
        for (int c = first, k_ = 0; c >= 0 && k_ < count; c = ui->nodes[c].next, k_++) used += *CUI__DST(&ui->nodes[c]);
        free_space = avail - used;
    }
    if (free_space < -0.01f && can_shrink) {
        /* 将弹性子节点收缩到其最小内容尺寸 */
        for (int pass = 0; pass < 3 && free_space < -0.01f; pass++) {
            float shrinkable = 0;
            for (int c = first, k_ = 0; c >= 0 && k_ < count; c = ui->nodes[c].next, k_++) {
                cui_node *ch = &ui->nodes[c];
                cui_size sz = CUI__SZ(ch);
                if (sz.kind == CUI_SIZE_FIXED || sz.kind == CUI_SIZE_PERCENT) continue;
                float cur = *CUI__DST(ch), mn = CUI__MIN(ch);
                if (cur > mn) shrinkable += cur - mn;
            }
            if (shrinkable <= 0) break;
            float k = CUI_MIN(1.0f, -free_space / shrinkable);
            for (int c = first, k_ = 0; c >= 0 && k_ < count; c = ui->nodes[c].next, k_++) {
                cui_node *ch = &ui->nodes[c];
                cui_size sz = CUI__SZ(ch);
                if (sz.kind == CUI_SIZE_FIXED || sz.kind == CUI_SIZE_PERCENT) continue;
                float *dst = CUI__DST(ch), mn = CUI__MIN(ch);
                if (*dst > mn) { float d = (*dst - mn) * k; *dst -= d; free_space += d; }
            }
        }
    }
#undef CUI__SZ
#undef CUI__DST
#undef CUI__MIN
#undef CUI__MAXV
}

/**
 * @brief 第 2 趟：自顶向下把最终宽度落到 `rect.w`。
 *
 * 用父矩形减左右内边距得 `inner`，按 `dir` 分派：折行先贪心分行再
 * 逐行 `cui__distribute`，单子行允许窄于 `min_w` 以适配窄屏；网格
 * 按列宽或最小列宽算 `grid_cols`；其余按 `self_align` 拉伸或取内容
 * 宽。分完再递归子链与绝对定位子链。
 *
 * @param ui 上下文，读写 `ui->nodes` 的 `rect` 与 `grid_cols`
 * @param i 当前节点下标，进入时其 `rect.w` 必须已确定
 * @note 依赖第 1 趟的 `pref_w` / `minc_w` / `cmin_w`
 */
static void cui__resolve_w(cui_ctx *ui, int i) {
    cui_node *n = &ui->nodes[i];
    float inner = n->rect.w - n->pad[1] - n->pad[3];
    if (inner < 0) inner = 0;
    if (n->dir == CUI_ROW && (n->flags & CUI_NF_ROW_WRAP)) {
        /* 贪心分行：每个子节点取其基准值（内容尺寸，或对增长子节点取最小值），
         * 然后每一行各自分配 */
        int c = n->first;
        while (c >= 0) {
            int start = c, count = 0;
            float used = 0;
            for (; c >= 0; c = ui->nodes[c].next) {
                cui_node *ch = &ui->nodes[c];
                ch->flags &= ~(uint32_t)CUI_NF_LINE_START;
                float b;
                switch (ch->w.kind) {
                case CUI_SIZE_FIXED: b = ch->w.value; break;
                case CUI_SIZE_PERCENT: b = inner * ch->w.value / 100.0f; break;
                case CUI_SIZE_GROW: b = CUI_MAX(ch->minc_w, ch->min_w); break;
                default: b = ch->pref_w; break;
                }
                b = cui__clamp_size(b, ch->min_w, ch->max_w);
                float need = count ? used + n->gap + b : b;
                if (count && need > inner + 0.01f) break;
                used = need; count++;
            }
            ui->nodes[start].flags |= CUI_NF_LINE_START;
            cui__distribute(ui, n, start, count, inner, true, true);
            /* 单独占一行时，窄于 min_width 允许值的子节点仍能放入该行 */
            if (count == 1) {
                cui_node *ch = &ui->nodes[start];
                if (ch->w.kind != CUI_SIZE_FIXED && ch->rect.w > inner + 0.01f) ch->rect.w = CUI_MAX(inner, ch->cmin_w);
            }
        }
    } else if (n->dir == CUI_ROW) {
        cui__distribute(ui, n, n->first, n->child_count, inner, true, !(n->flags & CUI_NF_SCROLL_X));
    } else if (n->dir == CUI_GRID) {
        int cols = n->columns > 0 ? n->columns : 1;
        if (n->col_min > 0) {
            int most = n->columns > 0 ? n->columns : (n->child_count > 0 ? n->child_count : 1);
            cols = (int)floorf((inner + n->gap) / (n->col_min + n->gap));
            if (cols > most) cols = most;
            if (cols < 1) cols = 1;
        }
        n->grid_cols = cols;
        float cell = (inner - n->gap * (float)(cols - 1)) / (float)cols;
        if (cell < 0) cell = 0;
        for (int c = n->first; c >= 0; c = ui->nodes[c].next) {
            cui_node *ch = &ui->nodes[c];
            if (ch->w.kind == CUI_SIZE_FIXED) ch->rect.w = ch->w.value;
            else if (ch->pref_hint > 0) ch->rect.w = CUI_MAX(ch->minc_w, CUI_MIN(ch->pref_w, cell));
            else ch->rect.w = cell;
        }
    } else {
        bool sx = (n->flags & CUI_NF_SCROLL_X) != 0;
        for (int c = n->first; c >= 0; c = ui->nodes[c].next) {
            cui_node *ch = &ui->nodes[c];
            int al = cui__eff_align(n, ch);
            float v;
            switch (ch->w.kind) {
            case CUI_SIZE_FIXED: v = ch->w.value; break;
            case CUI_SIZE_PERCENT: v = inner * ch->w.value / 100.0f; break;
            case CUI_SIZE_GROW: v = sx ? CUI_MAX(inner, ch->pref_w) : inner; break;
            default:
                if (al == CUI_ALIGN_STRETCH) v = sx ? CUI_MAX(inner, ch->pref_w) : inner;
                else v = sx ? ch->pref_w : CUI_MAX(ch->minc_w, CUI_MIN(ch->pref_w, inner));
                break;
            }
            ch->rect.w = cui__clamp_size(v, ch->min_w, ch->max_w);
        }
    }
    for (int c = n->first; c >= 0; c = ui->nodes[c].next) cui__resolve_w(ui, c);
    for (int c = n->abs_first; c >= 0; c = ui->nodes[c].next) {
        ui->nodes[c].rect.w = ui->nodes[c].w.kind == CUI_SIZE_FIXED ? ui->nodes[c].w.value : ui->nodes[c].pref_w;
        cui__resolve_w(ui, c);
    }
}

/**
 * @brief 第 3 趟：自底向上算出内容高度，文本在此折行。
 *
 * 文本节点按 `rect.w` 折行，得到行数并把断行表缓存进 `n->lines`，
 * 高度为行高乘行数；容器按 `dir` 汇总子节点 `pref_h`，网格与折行
 * 按行取最高。滚动轴把 `minc_h` 压到只剩内边距，允许内容溢出。
 *
 * @param ui 上下文；启用整形时会临时改写 `ui->text_direction`
 * @param i 当前节点下标，其 `rect.w` 须已由第 2 趟确定
 * @note 行数缓存在 `text_lines`，绘制阶段复用，勿在别处改写
 */
static void cui__measure_h(cui_ctx *ui, int i) {
    cui_node *n = &ui->nodes[i];
    for (int c = n->first; c >= 0; c = ui->nodes[c].next) cui__measure_h(ui, c);
    for (int c = n->abs_first; c >= 0; c = ui->nodes[c].next) cui__measure_h(ui, c);
    n = &ui->nodes[i];
    float pref = 0, minc = 0;
    if (n->flags & CUI_NF_TEXT) {
        int lines;
#ifdef CUI_TEXT_SHAPING
        ui->text_direction = n->rtl ? CUI_DIRECTION_RTL : CUI_DIRECTION_LTR;
#endif
        if (n->flags & CUI_NF_WRAP) {
            lines = cui__text_wrap(ui, n->font, n->font_size, n->text, n->text_len, n->rect.w + 0.5f, NULL, 0);
            if (lines < 1) lines = 1;
            n->lines = cui__frame_alloc(ui, sizeof(cui_text_layout_line) * (size_t)lines);
            cui__text_wrap(ui, n->font, n->font_size, n->text, n->text_len, n->rect.w + 0.5f, n->lines, lines);
        } else {
            lines = 1;
            for (int k = 0; k < n->text_len; k++) if (n->text[k] == '\n') lines++;
        }
#ifdef CUI_TEXT_SHAPING
        ui->text_direction = 0;
#endif
        n->text_lines = lines;
        pref = minc = cui__text_line_px(ui,n) * (float)lines;
    } else {
        int count = 0;
        float sum = 0, sum_min = 0, mx = 0, mx_min = 0;
        if (n->dir == CUI_GRID || cui__multiline(ui, n)) {
            bool grid = n->dir == CUI_GRID;
            int cols = cui__grid_cols(n);
            int k = 0;
            float row_max = 0;
            int rows = 0;
            for (int c = n->first; c >= 0; c = ui->nodes[c].next, k++) {
                cui_node *ch = &ui->nodes[c];
                float ph = ch->h.kind == CUI_SIZE_FIXED ? ch->h.value : ch->pref_h;
                if (ph > row_max) row_max = ph;
                bool end = grid ? (k % cols == cols - 1) : (ch->next >= 0 && (ui->nodes[ch->next].flags & CUI_NF_LINE_START));
                if (end || ch->next < 0) { sum += row_max; row_max = 0; rows++; }
            }
            pref = sum + (rows > 1 ? n->gap * (float)(rows - 1) : 0);
            minc = pref;
        } else {
            for (int c = n->first; c >= 0; c = ui->nodes[c].next) {
                cui_node *ch = &ui->nodes[c];
                if (ch->flags & CUI_NF_ABSOLUTE) continue;
                float cp, cm;
                if (ch->h.kind == CUI_SIZE_FIXED) { cp = cm = ch->h.value; }
                else if (ch->h.kind == CUI_SIZE_PERCENT) { cp = 0; cm = ch->min_h; }
                else { cp = ch->pref_h; cm = ch->minc_h; }
                cp = cui__clamp_size(cp, ch->min_h, ch->max_h);
                cm = cui__clamp_size(cm, ch->min_h, ch->max_h);
                sum += cp; sum_min += cm;
                if (cp > mx) mx = cp;
                if (cm > mx_min) mx_min = cm;
                count++;
            }
            float gaps = count > 1 ? n->gap * (float)(count - 1) : 0;
            if (n->dir == CUI_COLUMN) { pref = sum + gaps; minc = sum_min + gaps; }
            else { pref = mx; minc = mx_min; }
        }
        float padh = n->pad[0] + n->pad[2];
        pref += padh; minc += padh;
        if (n->flags & CUI_NF_SCROLL_Y) minc = padh;
    }
    if (n->h.kind == CUI_SIZE_FIXED) pref = minc = n->h.value;
    n->pref_h = cui__clamp_size(pref, n->min_h, n->max_h);
    n->minc_h = cui__clamp_size(CUI_MIN(minc, n->pref_h), n->min_h, n->max_h);
}

/**
 * @brief 第 4 趟：自顶向下把最终高度落到 `rect.h`。
 *
 * 列方向走 `cui__distribute`；滚动列保留自然高，仅当只有一个增长
 * 子节点时顶到视图高。网格按行统一取最高，折行按行取最高，其余
 * 按对齐拉伸或取内容高。最后递归子链与绝对定位子链。
 *
 * @param ui 上下文，读写 `ui->nodes` 的 `rect.h`
 * @param i 当前节点下标，其 `rect.h` 须已由 `cui__layout` 定好
 * @note 依赖第 3 趟的 `pref_h` / `minc_h`
 */
static void cui__resolve_h(cui_ctx *ui, int i) {
    cui_node *n = &ui->nodes[i];
    float inner = n->rect.h - n->pad[0] - n->pad[2];
    if (inner < 0) inner = 0;
    bool sy = (n->flags & CUI_NF_SCROLL_Y) != 0;
    if (n->dir == CUI_COLUMN) {
        if (sy) {
            /* 滚动区域的内容保持自然高度；增长则填满视图 */
            for (int c = n->first; c >= 0; c = ui->nodes[c].next) {
                cui_node *ch = &ui->nodes[c];
                float v = ch->h.kind == CUI_SIZE_FIXED ? ch->h.value : ch->pref_h;
                if (ch->h.kind == CUI_SIZE_GROW && n->child_count == 1) v = CUI_MAX(v, inner);
                ch->rect.h = cui__clamp_size(v, ch->min_h, ch->max_h);
            }
        } else {
            cui__distribute(ui, n, n->first, n->child_count, inner, false, true);
        }
    } else if (n->dir == CUI_GRID) {
        int cols = cui__grid_cols(n);
        int first_in_row = n->first;
        int k = 0;
        float row_max = 0;
        for (int c = n->first; c >= 0; c = ui->nodes[c].next, k++) {
            cui_node *ch = &ui->nodes[c];
            float ph = ch->h.kind == CUI_SIZE_FIXED ? ch->h.value : ch->pref_h;
            if (ph > row_max) row_max = ph;
            if (k % cols == cols - 1 || ch->next < 0) {
                for (int r = first_in_row; r >= 0; r = ui->nodes[r].next) {
                    cui_node *rc = &ui->nodes[r];
                    rc->rect.h = rc->h.kind == CUI_SIZE_FIXED ? rc->h.value : row_max;
                    if (r == c) break;
                }
                first_in_row = ch->next;
                row_max = 0;
            }
        }
    } else if (cui__multiline(ui, n)) {
        /* 每个折行的高度等于其最高子节点 */
        for (int c = n->first; c >= 0;) {
            int count = cui__line_count(ui, c);
            float line_h = 0;
            int k = 0;
            for (int child = c; k < count; child = ui->nodes[child].next, k++) {
                cui_node *ch = &ui->nodes[child];
                line_h = CUI_MAX(line_h, ch->h.kind == CUI_SIZE_FIXED ? ch->h.value : ch->pref_h);
            }
            for (k = 0; k < count; c = ui->nodes[c].next, k++) {
                cui_node *ch = &ui->nodes[c];
                float v;
                switch (ch->h.kind) {
                case CUI_SIZE_FIXED: v = ch->h.value; break;
                case CUI_SIZE_PERCENT: v = line_h * ch->h.value / 100.0f; break;
                case CUI_SIZE_GROW: v = line_h; break;
                default: v = cui__eff_align(n, ch) == CUI_ALIGN_STRETCH ? line_h : ch->pref_h; break;
                }
                ch->rect.h = cui__clamp_size(v, ch->min_h, ch->max_h);
            }
        }
    } else {
        for (int c = n->first; c >= 0; c = ui->nodes[c].next) {
            cui_node *ch = &ui->nodes[c];
            int al = n->dir == CUI_STACK ? (ch->self_align == CUI_ALIGN_STRETCH ? CUI_ALIGN_STRETCH : CUI_ALIGN_START)
                                         : cui__eff_align(n, ch);
            float v;
            switch (ch->h.kind) {
            case CUI_SIZE_FIXED: v = ch->h.value; break;
            case CUI_SIZE_PERCENT: v = inner * ch->h.value / 100.0f; break;
            case CUI_SIZE_GROW: v = sy ? CUI_MAX(inner, ch->pref_h) : inner; break;
            default: v = (al == CUI_ALIGN_STRETCH && !sy) ? inner : ch->pref_h; break;
            }
            ch->rect.h = cui__clamp_size(v, ch->min_h, ch->max_h);
        }
    }
    for (int c = n->first; c >= 0; c = ui->nodes[c].next) cui__resolve_h(ui, c);
    for (int c = n->abs_first; c >= 0; c = ui->nodes[c].next) {
        ui->nodes[c].rect.h = ui->nodes[c].h.kind == CUI_SIZE_FIXED ? ui->nodes[c].h.value : ui->nodes[c].pref_h;
        cui__resolve_h(ui, c);
    }
}

/**
 * @brief 把节点本帧的矩形写进持久状态，供下帧命中测试。
 *
 * 命中测试发生在构建之前，只能查上一帧的记录，因此定位完成后必须
 * 逐节点落盘。没有 `id` 的匿名节点跳过，避免污染状态表。
 *
 * @param ui 上下文
 * @param n 刚定好位置的节点，读 `id` 与 `rect`；不可为 NULL
 * @note 在 `cui__place` 入口调用，早于任何子节点定位
 */
static void cui__record_rect(cui_ctx *ui, cui_node *n) {
    if (!n->id) return;
    cui_state_entry *e = cui__state_entry(ui, n->id);
    e->rect = n->rect;
    e->has_rect = true;
}


#ifdef CUI_TEXT_SHAPING
#include "cui_bidi.h"

/**
 * @brief 把码点归为强方向类别，中性字符视为无方向。
 *
 * 包装 `cui__bidi_strong_direction`，把其三态结果映射为
 * `CUI_DIRECTION_LTR` / `CUI_DIRECTION_RTL`，中性返回 0。
 *
 * @param cp Unicode 码点
 * @return 方向常量；0 表示该码点不携带强方向
 * @note 仅在定义 `CUI_TEXT_SHAPING` 时参与编译
 */
static int cui__strong_class(uint32_t cp) {
    int t = cui__bidi_strong_direction(cp);
    return t < 0 ? 0 : (t ? CUI_DIRECTION_RTL : CUI_DIRECTION_LTR);
}

/**
 * @brief 深度优先找出子树中第一个强方向字符的方向。
 *
 * 文本节点按 UTF-8 逐码点解码取首个强方向；图标字体跳过，因其码点
 * 不携带语义方向。已经显式设过 `direction` 的子节点不再下探。
 *
 * @param ui 上下文，只读 `ui->nodes`
 * @param i 起始子树根下标
 * @return 方向常量；整棵子树全为中性时返回 0
 * @note 仅在定义 `CUI_TEXT_SHAPING` 时参与编译
 */
static int cui__first_strong(cui_ctx *ui, int i) {
    cui_node *n = &ui->nodes[i];
    if ((n->flags & CUI_NF_TEXT) && n->font != CUI_FONT_ICONS) {
        for (int p = 0; p < n->text_len;) {
            uint32_t cp;
            p += cui__utf8_decode(n->text + p, n->text_len - p, &cp);
            int d = cui__strong_class(cp);
            if (d) return d;
        }
    }
    for (int c = n->first; c >= 0; c = ui->nodes[c].next) {
        if (ui->nodes[c].direction) continue;
        int d = cui__first_strong(ui, c);
        if (d) return d;
    }
    return 0;
}
#endif

/**
 * @brief 解析 `AUTO` 方向并向下传播，同时定下 `rtl` 与 `justify`。
 *
 * `AUTO` 用首个强方向字符推断，推断不出则继承父节点；设过
 * `text_align` 的非文本节点据此换算 `justify`，因为单元格内容的
 * 对齐需要已经解析好的方向，包括 `AUTO` 的情况。
 *
 * @param ui 上下文，读写节点的 `rtl` / `justify`
 * @param i 子树根下标
 * @param inherited 父节点的 `rtl`；根节点传 false
 * @note 必须在所有测量之前完成，布局与绘制都读 `rtl`
 */
static void cui__resolve_direction(cui_ctx *ui, int i, bool inherited) {
    cui_node *n = &ui->nodes[i];
    int d = n->direction;
#ifdef CUI_TEXT_SHAPING
    if (d == CUI_DIRECTION_AUTO) d = cui__first_strong(ui, i);
#endif
    n->rtl = d == CUI_DIRECTION_RTL || (!d && inherited);
    /* 单元格内容对齐需要已解析的方向，包括 AUTO。 */
    if (!(n->flags & CUI_NF_TEXT) && n->text_align != CUI_TEXT_START) {
        if (n->text_align == CUI_TEXT_CENTER) n->justify = CUI_JUSTIFY_CENTER;
        else if (n->text_align == CUI_TEXT_END) n->justify = CUI_JUSTIFY_END;
        else n->justify = (n->text_align == CUI_TEXT_RIGHT) != n->rtl ? CUI_JUSTIFY_END : CUI_JUSTIFY_START;
    }
    for (int c = n->first; c >= 0; c = ui->nodes[c].next) cui__resolve_direction(ui, c, n->rtl);
    for (int c = n->abs_first; c >= 0; c = ui->nodes[c].next) cui__resolve_direction(ui, c, n->rtl);
}

/**
 * @brief 第 5 趟：自顶向下定位子节点并记录命中矩形。
 *
 * 按 `dir` 把已定尺寸的子节点摆进父矩形：行与列用 `justify` 分配
 * 剩余空间、`align` 处理交叉轴；堆叠居中；网格按格摆放；折行逐行
 * 分散对齐。同时累计 `content_w` / `content_h`、回写滚动状态，
 * `rtl` 时水平镜像子节点。
 *
 * @param ui 上下文，读写 `rect`、`content_*` 与滚动状态
 * @param i 当前节点下标，`rect` 须已由第 2、4 趟定好
 * @note 入口先 `cui__record_rect`，故状态里存的是本帧结果
 */
static void cui__place(cui_ctx *ui, int i) {
    cui_node *n = &ui->nodes[i];
    cui__record_rect(ui, n);
    float ox = n->rect.x + n->pad[3] - n->scroll_x;
    float oy = n->rect.y + n->pad[0] - n->scroll_y;
    float iw = n->rect.w - n->pad[1] - n->pad[3];
    float ih = n->rect.h - n->pad[0] - n->pad[2];
    int count = n->child_count;
    float max_r = 0, max_b = 0;
    if (count > 0) {
        if (cui__multiline(ui, n)) {
            /* 折行：在每行内分散对齐，在其高度内对齐 */
            float y = 0;
            for (int c = n->first; c >= 0;) {
                int lc = cui__line_count(ui, c);
                float total = 0, line_h = 0;
                int k = 0;
                for (int child = c; k < lc; child = ui->nodes[child].next, k++) {
                    total += ui->nodes[child].rect.w;
                    line_h = CUI_MAX(line_h, ui->nodes[child].rect.h);
                }
                float gap = n->gap, pos = 0;
                total += lc > 1 ? gap * (float)(lc - 1) : 0;
                float free_space = iw - total;
                if (free_space > 0) {
                    switch (n->justify) {
                    case CUI_JUSTIFY_CENTER: pos = free_space * 0.5f; break;
                    case CUI_JUSTIFY_END: pos = free_space; break;
                    case CUI_JUSTIFY_BETWEEN: if (lc > 1) gap += free_space / (float)(lc - 1); break;
                    case CUI_JUSTIFY_AROUND: pos = free_space / (float)lc * 0.5f; gap += free_space / (float)lc; break;
                    default: break;
                    }
                }
                for (k = 0; k < lc; c = ui->nodes[c].next, k++) {
                    cui_node *ch = &ui->nodes[c];
                    int al = cui__eff_align(n, ch);
                    float cpos = 0;
                    if (al == CUI_ALIGN_CENTER) cpos = (line_h - ch->rect.h) * 0.5f;
                    else if (al == CUI_ALIGN_END) cpos = line_h - ch->rect.h;
                    ch->rect.x = ox + pos; ch->rect.y = oy + y + cpos;
                    pos += ch->rect.w + gap;
                }
                y += line_h + n->gap;
            }
        } else if (n->dir == CUI_ROW || n->dir == CUI_COLUMN) {
            bool row = n->dir == CUI_ROW;
            /* 行内文字先统一锚点，再摆位置：绘制期直接用这个结论，
             * 不再逐条按文案各算各的。 */
            if (row) cui__row_baseline(ui, n);
            float total = 0;
            for (int c = n->first; c >= 0; c = ui->nodes[c].next) total += row ? ui->nodes[c].rect.w : ui->nodes[c].rect.h;
            float gap = n->gap;
            total += count > 1 ? gap * (float)(count - 1) : 0;
            float free_space = (row ? iw : ih) - total;
            float pos = 0;
            if (free_space > 0) {
                switch (n->justify) {
                case CUI_JUSTIFY_CENTER: pos = free_space * 0.5f; break;
                case CUI_JUSTIFY_END: pos = free_space; break;
                case CUI_JUSTIFY_BETWEEN: if (count > 1) gap += free_space / (float)(count - 1); break;
                case CUI_JUSTIFY_AROUND: pos = free_space / (float)count * 0.5f; gap += free_space / (float)count; break;
                default: break;
                }
            }
            for (int c = n->first; c >= 0; c = ui->nodes[c].next) {
                cui_node *ch = &ui->nodes[c];
                int al = cui__eff_align(n, ch);
                float cross_avail = row ? ih : iw;
                float csize = row ? ch->rect.h : ch->rect.w;
                float cpos = 0;
                if (al == CUI_ALIGN_CENTER) cpos = (cross_avail - csize) * 0.5f;
                else if (al == CUI_ALIGN_END) cpos = cross_avail - csize;
                if (row) { ch->rect.x = ox + pos; ch->rect.y = oy + cpos; pos += ch->rect.w + gap; }
                else { ch->rect.x = ox + cpos; ch->rect.y = oy + pos; pos += ch->rect.h + gap; }
            }
        } else if (n->dir == CUI_STACK) {
            for (int c = n->first; c >= 0; c = ui->nodes[c].next) {
                cui_node *ch = &ui->nodes[c];
                int al = (ch->self_align && ch->self_align != CUI__ALIGN_NOSTRETCH) ? ch->self_align : (n->align ? n->align : CUI_ALIGN_START);
                float x = ox, y = oy;
                if (al == CUI_ALIGN_CENTER) x = ox + (iw - ch->rect.w) * 0.5f;
                else if (al == CUI_ALIGN_END) x = ox + iw - ch->rect.w;
                if (n->justify == CUI_JUSTIFY_CENTER) y = oy + (ih - ch->rect.h) * 0.5f;
                else if (n->justify == CUI_JUSTIFY_END) y = oy + ih - ch->rect.h;
                ch->rect.x = x; ch->rect.y = y;
            }
        } else if (n->dir == CUI_GRID) {
            int cols = cui__grid_cols(n);
            float cell = (iw - n->gap * (float)(cols - 1)) / (float)cols;
            int k = 0;
            float y = oy, row_h = 0;
            for (int c = n->first; c >= 0; c = ui->nodes[c].next, k++) {
                cui_node *ch = &ui->nodes[c];
                int col = k % cols;
                if (col == 0 && k > 0) { y += row_h + n->gap; row_h = 0; }
                ch->rect.x = ox + (cell + n->gap) * (float)col;
                ch->rect.y = y;
                if (ch->rect.h > row_h) row_h = ch->rect.h;
            }
        }
        for (int c = n->first; c >= 0; c = ui->nodes[c].next) {
            cui_node *ch = &ui->nodes[c];
            float r = ch->rect.x + ch->rect.w - ox, b = ch->rect.y + ch->rect.h - oy;
            if (r > max_r) max_r = r;
            if (b > max_b) max_b = b;
            if (n->rtl) ch->rect.x = n->rect.x + n->rect.w - (ch->rect.x - n->rect.x) - ch->rect.w;
        }
    }
    n->content_w = max_r + n->pad[1] + n->pad[3];
    n->content_h = max_b + n->pad[0] + n->pad[2];
    if (n->flags & (CUI_NF_SCROLL_X | CUI_NF_SCROLL_Y)) {
        cui_scroll_state *ss = cui_state(ui, n->id, sizeof(cui_scroll_state));
        ss->content_w = n->content_w;
        ss->content_h = n->content_h;
        ss->view_w = n->rect.w;
        ss->view_h = n->rect.h;
        ss->laid_y = ss->y;
    }
    for (int c = n->first; c >= 0; c = ui->nodes[c].next) cui__place(ui, c);
    for (int c = n->abs_first; c >= 0; c = ui->nodes[c].next) {
        cui_node *ab = &ui->nodes[c];
        if (ab->abs_anchor >= 0) {
            ab->rect.x = ui->nodes[ab->abs_anchor].rect.x + ab->fx;
            ab->rect.y = ui->nodes[ab->abs_anchor].rect.y + ab->fy;
        } else {
            ab->rect.x = n->rect.x + ab->fx - n->scroll_x;
            ab->rect.y = n->rect.y + ab->fy - n->scroll_y;
        }
        cui__place(ui, c);
    }
}

/**
 * @brief 取锚点元素上一帧的矩形，用于浮动体定位。
 *
 * 锚点可能在本帧还没布局，因此读持久状态而不是节点；未记录时返回
 * 零值矩形，浮动体随后会被视口安全边距夹住兜底。
 *
 * @param ui 上下文
 * @param anchor 锚点元素的 `cui_id`
 * @return 该元素上一帧的 `rect`；尚未记录时为零值
 * @note 只在 `cui__layout_float` 里、主树布局之后调用
 */
static cui_rect cui__anchor_rect(cui_ctx *ui, cui_id anchor) {
    cui_state_entry *e = cui__state_entry(ui, anchor);
    return e->rect;
}

/**
 * @brief 对单个浮动根做完整的测量、定尺寸、定位与子树布局。
 *
 * 浮动体不在主树流里，必须自己走一遍各趟。尺寸按 `placement` 与
 * 视口解算（全屏、居中、指定点、贴锚点），贴边空间不足时翻到
 * 另一侧，最终夹进视口内缩 8 点的安全区并取整坐标。
 *
 * @param ui 上下文，读 `ui->vw` / `ui->vh`
 * @param i 浮动根下标，须带 `CUI_NF_FLOATING`
 * @note 由 `cui__layout` 在主树之后按创建顺序逐个调用
 */
static void cui__layout_float(cui_ctx *ui, int i) {
    cui_node *n = &ui->nodes[i];
    float vw = ui->vw, vh = ui->vh, margin = 8;
    cui__measure_w(ui, i);
    n = &ui->nodes[i];
    if (n->placement == CUI__PLACE_FULL) n->rect.w = vw;
    else if (n->w.kind == CUI_SIZE_FIXED) n->rect.w = n->w.value;
    else if (n->w.kind == CUI_SIZE_PERCENT) n->rect.w = vw * n->w.value / 100.0f;
    else if (n->w.kind == CUI_SIZE_GROW) n->rect.w = vw;
    else n->rect.w = CUI_MIN(n->pref_w, vw - 2 * margin);
    n->rect.w = cui__clamp_size(n->rect.w, n->min_w, CUI_MIN(n->max_w, n->placement == CUI__PLACE_FULL ? vw : vw - 2 * margin));
    cui__resolve_w(ui, i);
    cui__measure_h(ui, i);
    n = &ui->nodes[i];
    if (n->placement == CUI__PLACE_FULL) n->rect.h = vh;
    else if (n->h.kind == CUI_SIZE_FIXED) n->rect.h = n->h.value;
    else if (n->h.kind == CUI_SIZE_PERCENT) n->rect.h = vh * n->h.value / 100.0f;
    else if (n->h.kind == CUI_SIZE_GROW) n->rect.h = vh;
    else n->rect.h = n->pref_h;
    if (n->placement != CUI__PLACE_FULL) n->rect.h = CUI_MIN(n->rect.h, CUI_MIN(n->max_h, vh - 2 * margin));
    float W = n->rect.w, H = n->rect.h, off = n->offset;
    float x = 0, y = 0;
    if (n->placement == CUI__PLACE_FULL) { x = 0; y = 0; }
    else if (n->placement == CUI__PLACE_CENTER) { x = (vw - W) * 0.5f; y = (vh - H) * 0.5f; }
    else if (n->placement == CUI__PLACE_POINT) { x = n->fx; y = n->fy; }
    else {
        cui_rect A = cui__anchor_rect(ui, n->anchor);
        switch (n->placement) {
        case CUI_PLACE_BOTTOM_START: case CUI_PLACE_BOTTOM: case CUI_PLACE_BOTTOM_END:
            y = A.y + A.h + off;
            if (y + H > vh - margin && A.y - off - H >= margin) y = A.y - off - H;
            break;
        case CUI_PLACE_TOP_START: case CUI_PLACE_TOP: case CUI_PLACE_TOP_END:
            y = A.y - off - H;
            if (y < margin && A.y + A.h + off + H <= vh - margin) y = A.y + A.h + off;
            break;
        case CUI_PLACE_RIGHT_START: case CUI_PLACE_RIGHT:
            x = A.x + A.w + off;
            if (x + W > vw - margin && A.x - off - W >= margin) x = A.x - off - W;
            break;
        case CUI_PLACE_LEFT_START: case CUI_PLACE_LEFT:
            x = A.x - off - W;
            if (x < margin && A.x + A.w + off + W <= vw - margin) x = A.x + A.w + off;
            break;
        }
        switch (n->placement) {
        case CUI_PLACE_BOTTOM_START: case CUI_PLACE_TOP_START: x = A.x; break;
        case CUI_PLACE_BOTTOM: case CUI_PLACE_TOP: x = A.x + (A.w - W) * 0.5f; break;
        case CUI_PLACE_BOTTOM_END: case CUI_PLACE_TOP_END: x = A.x + A.w - W; break;
        case CUI_PLACE_RIGHT_START: case CUI_PLACE_LEFT_START: y = A.y; break;
        case CUI_PLACE_RIGHT: case CUI_PLACE_LEFT: y = A.y + (A.h - H) * 0.5f; break;
        }
    }
    if (n->placement != CUI__PLACE_FULL) {
        x = cui__clampf(x, margin, CUI_MAX(margin, vw - margin - W));
        y = cui__clampf(y, margin, CUI_MAX(margin, vh - margin - H));
    }
    n->rect.x = roundf(x);
    n->rect.y = roundf(y);
    cui__resolve_h(ui, i);
    cui__place(ui, i);
}

/**
 * @brief 帧末驱动整棵树与所有浮动体完成五趟布局。
 *
 * 顺序固定：方向解析、宽度测量、根宽置为视口宽、宽度解算、高度
 * 测量、根高置为视口高、高度解算、定位，最后逐个排浮动根。根节点
 * 被强制铺满视口，页面本身无需声明尺寸。
 *
 * @param ui 上下文；`node_count` 为 0 时直接返回，不报错
 * @note 每帧只调用一次，且必须在全部控件构建之后、绘制之前
 */
void cui__layout(cui_ctx *ui) {
    if (ui->node_count == 0) return;
    cui_node *root = &ui->nodes[0];
    cui__resolve_direction(ui, 0, false);
    for (int k = 0; k < ui->float_count; k++) {
        int i = ui->float_roots[k], parent = ui->nodes[i].parent;
        cui__resolve_direction(ui, i, parent >= 0 ? ui->nodes[parent].rtl : root->rtl);
    }
    cui__measure_w(ui, 0);
    root = &ui->nodes[0];
    root->rect.x = 0; root->rect.y = 0;
    root->rect.w = ui->vw;
    cui__resolve_w(ui, 0);
    cui__measure_h(ui, 0);
    root = &ui->nodes[0];
    root->rect.h = ui->vh;
    cui__resolve_h(ui, 0);
    cui__place(ui, 0);
    for (int k = 0; k < ui->float_count; k++) cui__layout_float(ui, ui->float_roots[k]);
}

/* ------------------------------------------------------------------------ */
/* 绘制 */
/* ------------------------------------------------------------------------ */

/**
 * @brief 向本帧命中表追加一个可交互矩形。
 *
 * 宽或高非正的矩形被丢弃，避免零面积命中挡住下层元素。同时记录
 * 当前图层与递增序号，供后续按图层和顺序排出命中优先级。
 *
 * @param ui 上下文，必要时增长 `ui->hits`
 * @param id 被命中的元素 id
 * @param r 矩形（逻辑点），一般已与裁剪区求交
 * @param flags 节点标志，低 20 位与 `CUI_HIT_*` 共用位域
 * @note 表每帧重建：绘制阶段追加，下一帧构建期查询
 */
static void cui__add_hit(cui_ctx *ui, cui_id id, cui_rect r, uint32_t flags) {
    if (r.w <= 0 || r.h <= 0) return;
    CUI__GROW(ui, ui->hits, ui->hit_count, ui->hit_cap, 1);
    cui_hit *h = &ui->hits[ui->hit_count++];
    h->id = id; h->rect = r; h->flags = flags; h->layer = ui->current_layer; h->order = ui->hit_count;
}

/**
 * @brief 把矩形经栈顶变换换算回命中用逻辑坐标。
 *
 * 变换含缩放与平移，恒等时原样返回以省算。缩放在外层已按
 * `ui->scale` 归一，这里再除一次，保证命中表与指针坐标落在同一
 * 空间。
 *
 * @param ui 上下文，只读绘制列表的变换栈顶
 * @param r 待换算的矩形（逻辑点）
 * @return 换算后的矩形；栈顶为恒等时与 `r` 逐分量相同
 * @note 调用前 `xform_depth` 必须大于 0，否则读越界
 */
cui_rect cui__xform_rect(cui_ctx *ui, cui_rect r) {
    cui_xform x = ui->dl.xform_stack[ui->dl.xform_depth - 1];
    if (x.scale == 1 && x.ox == 0 && x.oy == 0) return r;
    float s = ui->scale;
    cui_rect o = { (r.x * s * x.scale + x.ox) / s, (r.y * s * x.scale + x.oy) / s, r.w * x.scale, r.h * x.scale };
    return o;
}

void cui__paint_scrollbars(cui_ctx *ui, cui_node *n, cui_rect clip);

static void cui__paint_text_lines(cui_ctx *ui, cui_node *n);

/**
 * @brief 为文本节点装好逐字形效果与整形上下文，再交给行绘制。
 *
 * 把节点的 `text_fx` / `text_fx_data` 暂存到上下文供底层字形回调
 * 读取；启用整形时设好方向与段落。结束后一并清空，否则会串到
 * 下一个文本节点。
 *
 * @param ui 上下文，临时改写 `text_fx*` 与整形字段
 * @param n 文本节点，`text` / `font` / `rect` 须已就绪
 * @note 不改节点自身字段；仅在 `CUI_NF_TEXT` 分支内调用
 */
static void cui__paint_text(cui_ctx *ui, cui_node *n) {
    ui->text_fx = n->text_fx;
    ui->text_fx_data = n->text_fx_data;
    ui->text_baseline = n->baseline;   /* 行内图标与文字共用同一锚点 */
#ifdef CUI_TEXT_SHAPING
    ui->text_direction = n->rtl ? CUI_DIRECTION_RTL : CUI_DIRECTION_LTR;
    ui->text_paragraph_len = n->text_len;
    ui->text_paragraph = cui__text_needs_shaping(ui, n->text, n->text_len) ? n->text : NULL;
#endif
    cui__paint_text_lines(ui, n);
#ifdef CUI_TEXT_SHAPING
    ui->text_direction = 0; ui->text_paragraph = NULL;
#endif
    ui->text_fx = NULL;
    ui->text_fx_base = 0;
    ui->text_baseline = 0;
}

/**
 * @brief 按缓存的行信息把文本逐行画出，含对齐与省略号。
 *
 * 行高取 `line_height` 与字体回退行高的较大值，单行控件另做视觉
 * 居中；`START` / `END` 依 `rtl` 换成左或右。折行文本按 `n->lines`
 * 逐行绘制，单行或硬换行则整段交给带省略号的绘制。
 *
 * @param ui 上下文，写 `text_fx_base` 与 `text_fx_line_y`
 * @param n 文本节点；折行时依赖第 3 趟缓存的 `lines`
 * @note `rtl` 或右对齐比例数字时行宽须重算，不能用缓存值
 */
static void cui__paint_text_lines(cui_ctx *ui, cui_node *n) {
    float lh = cui__text_line_px(ui,n);
    float fh = cui__font_line_height(ui, n->font, n->font_size);
    float top_pad = (lh - fh) * 0.5f;
    /* 仅单行控件/标签视觉居中；多行正文共用稳定排版基线。
     * 图标字体跳过：图标是图形，按 cap/汉字字身框居中会让它随字体度量偏移，
     * 交给绘制端用字形设计框中心定位，才与同行文字共用一条线。
     * 锚点优先用行容器指定的那个（同一排条目共用一条基线），没有才按内容判。 */
    if (n->text && n->text_len>0 && (!n->lines || n->text_lines<=1) &&
        !memchr(n->text,'\n',(size_t)n->text_len) && !cui__font_is_icon(ui, n->font))
        top_pad += cui__text_center_offset_ex(ui, n->font, n->font_size, n->text, n->text_len,
                                              n->baseline ? (cui_baseline)(n->baseline - 1) : CUI_BASELINE_AUTO);
    bool tab = (n->flags & CUI_NF_TABULAR) != 0;
    int align = n->text_align;
    if (align == CUI_TEXT_START) align = n->rtl ? CUI_TEXT_RIGHT : CUI_TEXT_LEFT;
    else if (align == CUI_TEXT_END) align = n->rtl ? CUI_TEXT_LEFT : CUI_TEXT_RIGHT;
    if (n->flags & CUI_NF_WRAP && n->lines) {
        for (int k = 0; k < n->text_lines; k++) {
            cui_text_layout_line *L = &n->lines[k];
            float x = n->rect.x;
            /* 行宽来自折行，折行测量的是比例数字 */
            float lw = n->rtl || (tab && align != CUI_TEXT_LEFT) ? cui__text_width(ui, n->font, n->font_size, n->text + L->start, L->end - L->start, tab) : L->width;
            if (align == CUI_TEXT_CENTER) x += (n->rect.w - lw) * 0.5f;
            else if (align == CUI_TEXT_RIGHT) x += n->rect.w - lw;
            ui->text_fx_base = L->start;
            ui->text_fx_line_y = n->rect.y + lh * (float)k;
            cui__draw_text_line(ui, n->font, n->font_size, x, n->rect.y + top_pad + lh * (float)k, n->text_color,
                                n->text + L->start, L->end - L->start, tab);
        }
        return;
    }
    /* 单行（或硬换行），过窄时显示省略号 */
    int start = 0, k = 0;
    for (int p = 0; p <= n->text_len; p++) {
        if (p == n->text_len || n->text[p] == '\n') {
            int len = p - start;
            float w = cui__text_width(ui, n->font, n->font_size, n->text + start, len, tab);
            float x = n->rect.x;
            if (w < n->rect.w) {
                if (align == CUI_TEXT_CENTER) x += (n->rect.w - w) * 0.5f;
                else if (align == CUI_TEXT_RIGHT) x += n->rect.w - w;
            }
            ui->text_fx_base = start;
            ui->text_fx_line_y = n->rect.y + lh * (float)k;
            cui__draw_text_ellipsis(ui, n->font, n->font_size, x, n->rect.y + top_pad + lh * (float)k, n->rect.w,
                                    n->text_color, n->text + start, len, tab);
            start = p + 1;
            k++;
        }
    }
}

/**
 * @brief 递归把一个节点及其子树绘制进绘制列表。
 *
 * 顺序为：视口剔除、压变换、登记命中、阴影、背景与边框、自定义
 * 绘制、文本、子节点（普通子节点后再补 `ON_TOP` 与 `OVERLAY`
 * 两轮）、滚动条、弹变换。带裁剪的节点把边框留到子节点之后画，
 * 避免表头或行背景盖住边缘。
 *
 * @param ui 上下文，读写绘制列表与 `current_layer`
 * @param i 节点下标
 * @param clip 父级裁剪矩形（逻辑点），根节点传全视口
 * @note 浮动节点不做剔除，其位置可能与主树任意重叠
 */
static void cui__paint_node(cui_ctx *ui, int i, cui_rect clip) {
    cui_node *n = &ui->nodes[i];
    cui_rect r = n->rect;
    /* 剔除裁剪区域外的节点（及其子树） */
    if (!(n->flags & CUI_NF_FLOATING)) {
        cui_rect vis = cui__rect_intersect(cui__xform_rect(ui, r), clip);
        if ((vis.w <= 0 || vis.h <= 0) && !(r.w == 0 || r.h == 0)) return;
    }
    bool xf = n->opacity < 0.999f || n->scale != 1.0f || n->tx != 0 || n->ty != 0;
    if (xf) cui__push_xform(ui, n->scale, r.x + r.w * 0.5f, r.y + r.h * 0.5f, n->opacity, n->tx, n->ty);
    if (n->flags & (CUI_NF_INTERACTIVE | CUI_NF_BLOCKER | CUI_NF_HIT_OPAQUE | CUI_NF_SCROLL_X | CUI_NF_SCROLL_Y)) {
        cui_rect hr = (n->flags & CUI_NF_BLOCKER) ? r : cui__rect_intersect(cui__xform_rect(ui, r), clip);
        cui__add_hit(ui, n->id, hr, n->flags);
    }
    if (n->elevation) cui__draw_elevation(ui, r, n->radius, n->elevation, n->elevation_alpha);
    /* 裁剪框在其子节点之上绘制轮廓，因此其内部的表头或行背景永远不会遮住边缘 */
    bool border_after = (n->flags & CUI_NF_CLIP) && n->border > 0 && n->border_color.a;
    if (border_after) { if (n->bg.a) cui_draw_rect(ui, r, n->radius, n->bg); }
    else if (n->bg.a || (n->border > 0 && n->border_color.a)) cui_draw_rect_border(ui, r, n->radius, n->bg, n->border_color, n->border);
    if (n->elevation && n->bg.a > 200 && ui->mode == CUI_THEME_DARK) cui__draw_top_light(ui, r, n->radius, n->elevation == CUI_ELEVATION_RESTING ? 0.045f : 0.085f);
    if (n->paint && !(n->flags & CUI_NF_PAINT_AFTER)) n->paint(ui, n, n->paint_data);
    if (n->flags & CUI_NF_TEXT) {
        const char *text = n->text;
        if (n->rtl && n->font == CUI_FONT_ICONS) {
            static const char *pairs[][2] = {
                {CUI_ICON_CHEVRON_LEFT, CUI_ICON_CHEVRON_RIGHT},
                {CUI_ICON_CHEVRONS_LEFT, CUI_ICON_CHEVRONS_RIGHT},
                {CUI_ICON_ARROW_LEFT, CUI_ICON_ARROW_RIGHT}
            };
            for (int k = 0; k < CUI_COUNTOF(pairs); k++) {
                if (!strcmp(text, pairs[k][0])) n->text = pairs[k][1];
                else if (!strcmp(text, pairs[k][1])) n->text = pairs[k][0];
            }
        }
        cui__paint_text(ui, n);
        n->text = text;
    }
    bool clips = (n->flags & (CUI_NF_CLIP | CUI_NF_SCROLL_X | CUI_NF_SCROLL_Y)) != 0;
    cui_rect child_clip = clip;
    if (clips) {
        cui_push_clip(ui, r);
        child_clip = cui__rect_intersect(clip, cui__xform_rect(ui, r));
    }
    bool any_overlay = false;
    for (int c = n->abs_first; c >= 0; c = ui->nodes[c].next) {
        if (ui->nodes[c].flags & CUI_NF_OVERLAY) { any_overlay = true; continue; }
        cui__paint_node(ui, c, child_clip);
    }
    bool any_top = false;
    for (int c = n->first; c >= 0; c = ui->nodes[c].next) {
        if (ui->nodes[c].flags & CUI_NF_ON_TOP) { any_top = true; continue; }
        cui__paint_node(ui, c, child_clip);
    }
    if (any_top)
        for (int c = n->first; c >= 0; c = ui->nodes[c].next)
            if (ui->nodes[c].flags & CUI_NF_ON_TOP) cui__paint_node(ui, c, child_clip);
    if (any_overlay)
        for (int c = n->abs_first; c >= 0; c = ui->nodes[c].next)
            if (ui->nodes[c].flags & CUI_NF_OVERLAY) cui__paint_node(ui, c, child_clip);
    if (clips) cui_pop_clip(ui);
    n = &ui->nodes[i];
    if (border_after) cui_draw_rect_border(ui, r, n->radius, cui__rgba(0, 0, 0, 0), n->border_color, n->border);
    if (n->paint && (n->flags & CUI_NF_PAINT_AFTER)) n->paint(ui, n, n->paint_data);
    if (n->flags & (CUI_NF_SCROLL_X | CUI_NF_SCROLL_Y)) cui__paint_scrollbars(ui, n, clip);
    if (xf) cui__pop_xform(ui);
}

/**
 * @brief 供外部绘制回调登记命中矩形的薄封装。
 *
 * 原样转给 `cui__add_hit`，让自定义 `paint` 回调也能参与命中，无需
 * 访问内部命中表。
 *
 * @param ui 上下文
 * @param id 元素 id
 * @param r 矩形（逻辑点）
 * @param flags 节点标志
 * @note 与 `cui__add_hit` 完全等价，只是对外可见
 */
void cui__paint_add_hit(cui_ctx *ui, cui_id id, cui_rect r, uint32_t flags) { cui__add_hit(ui, id, r, flags); }

#define CUI__WHEEL_XFORM 0x5E1F0A2Du   /* 为滚轮区域记录变换的 id 加盐 */

/**
 * @brief 登记一个吞掉滚轮的区域，并记住变换供下帧反算指针。
 *
 * 把内容虚拟尺寸设成远大于视图，使滚轮永远停在此处而不再传给
 * 页面；同时按 `id` 加盐把绘制时的变换存进状态，供
 * `cui__wheel_point` 把屏幕指针逆变换回区域坐标。
 *
 * @param ui 上下文，读写滚动状态与命中表
 * @param id 区域 id，同时作为变换缓存的键
 * @param r 区域矩形（逻辑点），绘制时坐标
 * @note 变换按 `id ^ CUI__WHEEL_XFORM` 存放，避免与滚动状态撞键
 */
void cui__paint_wheel_hit(cui_ctx *ui, cui_id id, cui_rect r) {
    cui_rect clip = ui->dl.clip_stack[ui->dl.clip_depth - 1];
    float s = ui->scale;
    cui_rect cp = { clip.x / s, clip.y / s, clip.w / s, clip.h / s };
    /* 它总能滚动，因此滚轮停在此处而不继续传给页面 */
    cui_scroll_state *ss = cui_state(ui, id, sizeof *ss);
    ss->view_w = r.w; ss->view_h = r.h;
    ss->content_w = r.w + 1e6f; ss->content_h = r.h + 1e6f;
    cui__add_hit(ui, id, cui__rect_intersect(cui__xform_rect(ui, r), cp), CUI_NF_SCROLL_X | CUI_NF_SCROLL_Y);
    /* 绘制时所用的变换，供下一帧处理滚轮时的 cui__wheel_point 使用 */
    cui_xform x = ui->dl.xform_stack[ui->dl.xform_depth - 1];
    cui_xform *wx = cui_state(ui, id ^ CUI__WHEEL_XFORM, sizeof *wx);
    *wx = (cui_xform){ .scale = x.scale, .ox = x.ox / s, .oy = x.oy / s };
}

/**
 * @brief 把指针位置反算到该滚轮区域的局部坐标。
 *
 * 先取本帧指针（构建期用快照，否则问平台），再用绘制时缓存的
 * 变换做逆变换。区域尚未绘制过就没有缓存，此时原样返回屏幕坐标。
 *
 * @param ui 上下文，只读 `ui->building` 与状态表
 * @param id 区域 id，须与登记时一致
 * @return 区域局部坐标（逻辑点）；无缓存时为指针屏幕坐标
 */
cui_vec2 cui__wheel_point(cui_ctx *ui, cui_id id) {
    cui_vec2 p = ui->building.screen_pointer ? *ui->building.screen_pointer : cui_mouse_pos(ui);
    const cui_xform *wx = cui_state(ui, id ^ CUI__WHEEL_XFORM, sizeof *wx);
    if (!(wx->scale > 0)) return p;   /* 尚未绘制：未知变换 */
    return (cui_vec2){ (p.x - wx->ox) / wx->scale, (p.y - wx->oy) / wx->scale };
}

/**
 * @brief 公开接口：把一个矩形声明为可接收滚轮的区域。
 *
 * 禁用的控件不登记，让滚轮继续传给页面；其余直接转给
 * `cui__paint_wheel_hit`。
 *
 * @param ui 上下文
 * @param id 区域 id，调用方须保证各帧稳定
 * @param rect 区域矩形（逻辑点）
 * @note 必须在绘制阶段调用，通常写在自定义 `paint` 回调里
 */
void cui_wheel_region(cui_ctx *ui, cui_id id, cui_rect rect) {
    if (!cui_is_disabled(ui)) cui__paint_wheel_hit(ui, id, rect);   /* 禁用的画布把滚轮让给页面 */
}

/**
 * @brief 帧末把整棵树与浮动层绘制进绘制列表。
 *
 * 先清 `current_layer` 再绘主树；浮动根按 `z` 稳定排序后逐个绘制，
 * 每个浮动根自成一层，使用户看到的层序与命中优先级一致。
 *
 * @param ui 上下文；`node_count` 为 0 时直接返回，不报错
 * @note 必须在 `cui__layout` 之后调用，命中表在此阶段重建
 */
void cui__paint(cui_ctx *ui) {
    if (ui->node_count == 0) return;
    cui_rect full = { 0, 0, ui->vw, ui->vh };
    ui->current_layer = 0;
    cui__paint_node(ui, 0, full);
    /* 浮动图层，先按 z 再按创建顺序 */
    int n = ui->float_count;
    int *order = cui__frame_alloc(ui, sizeof(int) * (size_t)(n > 0 ? n : 1));
    for (int k = 0; k < n; k++) order[k] = ui->float_roots[k];
    for (int a = 1; a < n; a++) {
        int v = order[a], b = a - 1;
        while (b >= 0 && ui->nodes[order[b]].z > ui->nodes[v].z) { order[b + 1] = order[b]; b--; }
        order[b + 1] = v;
    }
    for (int k = 0; k < n; k++) {
        ui->current_layer = ui->nodes[order[k]].id;
        cui__paint_node(ui, order[k], full);
    }
    ui->current_layer = 0;
}
