/* 绘制列表：每种形状都变成同一格式的顶点。圆角矩形与阴影是逐像素求值的符号距离
 * 场，因此任何尺寸与 DPI 下圆角都保持平滑。路径使用羽化几何。 */
#include "cui_internal.h"

/**
 * @brief 取当前可写入的绘制命令，纹理或裁剪变化时另起一条。
 *
 * 仅当上一条命令的纹理与裁剪矩形都一致时才复用；尚未写入索引
 * 的空命令就地改写头部，避免每帧堆积碎片。
 *
 * @param ui 上下文；`ui->dl` 已由 `cui__draw_reset` 初始化，
 *            且 `clip_depth` >= 1
 * @return 可追加索引的命令；`index_count` 由调用方累加，扩容后旧
 *         指针失效
 * @note 返回值不要跨 `cui__reserve` 保存，扩容会使它悬空
 */
static cui_draw_cmd *cui__cmd(cui_ctx *ui) {
    cui_draw_list *dl = &ui->dl;
    cui_rect clip = dl->clip_stack[dl->clip_depth - 1];
    if (dl->cmd_count > 0) {
        cui_draw_cmd *c = &dl->cmd[dl->cmd_count - 1];
        if (c->texture == dl->cur_tex && memcmp(&c->clip, &clip, sizeof clip) == 0) return c;
        if (c->index_count == 0) { c->texture = dl->cur_tex; c->clip = clip; return c; }
    }
    CUI__GROW(ui, dl->cmd, dl->cmd_count, dl->cmd_cap, 1);
    cui_draw_cmd *c = &dl->cmd[dl->cmd_count++];
    c->clip = clip;
    c->texture = dl->cur_tex;
    c->index_offset = (uint32_t)dl->idx_count;
    c->index_count = 0;
    return c;
}

/**
 * @brief 清空绘制列表并重置为满视口裁剪与单位变换。
 *
 * 每帧开始时调用：顶点、索引、命令计数归零，裁剪栈深度压回 1
 * （全屏，像素单位），变换栈压回恒等，当前纹理归 0。
 *
 * @param ui 上下文；`vw`/`vh`/`scale` 必须已是本帧尺寸
 * @note 依赖 `ui->scale` 算出全屏像素矩形，须在 DPI 与窗口尺寸
 *       确定之后调用
 */
void cui__draw_reset(cui_ctx *ui) {
    cui_draw_list *dl = &ui->dl;
    dl->vtx_count = dl->idx_count = dl->cmd_count = dl->scroll_blit_count = 0;
    dl->clip_depth = 1;
    dl->clip_overflow = 0;
    cui_rect full = { 0, 0, ui->vw * ui->scale, ui->vh * ui->scale };
    dl->clip_stack[0] = full;
    dl->xform_depth = 1;
    cui_xform id = { 1, 0, 0, 1, 0, 0 };
    dl->xform_stack[0] = id;
    dl->cur_tex = 0;
}

/**
 * @brief 压入一层缩放、平移与透明度的合成变换。
 *
 * 入参按逻辑点给出，内部乘 `ui->scale` 转成像素再与栈顶合成；结果
 * 满足 p' = p * scale + offset，透明度逐层相乘。
 *
 * @param ui 上下文
 * @param s 相对缩放，1 表示不缩放，须大于 0
 * @param ox 缩放原点 x，逻辑点，缩放围绕该点
 * @param oy 缩放原点 y，逻辑点
 * @param alpha 附加不透明度，0..1，与父层相乘
 * @param tx 平移 x，逻辑点
 * @param ty 平移 y，逻辑点
 * @note 深度上限 32，栈满时静默忽略；调用方须配对 `cui__pop_xform`
 */
void cui__push_xform(cui_ctx *ui, float s, float ox, float oy, float alpha, float tx, float ty) {
    cui_draw_list *dl = &ui->dl;
    if (dl->xform_depth >= 32) return;
    cui_xform p = dl->xform_stack[dl->xform_depth - 1];
    float sc = ui->scale;
    ox *= sc; oy *= sc; tx *= sc; ty *= sc;
    float bx = ox - ox * s + tx, by = oy - oy * s + ty;
    cui_xform n;
    n.scale = s * p.scale;
    n.ox = bx * p.scale + p.ox;
    n.oy = by * p.scale + p.oy;
    n.alpha = alpha * p.alpha;
    n.tx = n.ty = 0;
    dl->xform_stack[dl->xform_depth++] = n;
}

/**
 * @brief 弹出上一层合成变换。
 *
 * @param ui 上下文
 * @note 深度为 1 时不做任何操作，多余的弹出不会破坏恒等基态
 */
void cui__pop_xform(cui_ctx *ui) { if (ui->dl.xform_depth > 1) ui->dl.xform_depth--; }

/**
 * @brief 读取变换栈顶的当前合成变换。
 *
 * @param ui 上下文
 * @return 栈顶变换的副本；`xform_depth` 恒 >= 1，不会越界
 * @note 返回结构体而非指针，避免后续压栈导致指针失效
 */
static inline cui_xform cui__xf(cui_ctx *ui) { return ui->dl.xform_stack[ui->dl.xform_depth - 1]; }

/**
 * @brief 判断变换是否为恒等（无缩放、无偏移、不透明）。
 *
 * 热路径上的快速判据，用于跳过无意义的坐标换算。
 *
 * @param x 待检查的变换
 * @return scale 为 1、ox 与 oy 为 0、alpha 为 1 时为 true，
 *         否则 false
 */
static inline bool cui__xf_identity(cui_xform x) { return x.scale == 1 && x.ox == 0 && x.oy == 0 && x.alpha == 1; }

/**
 * @brief 把一个 0..1 的系数乘进颜色的 alpha 通道。
 *
 * @param c 源颜色，不会被修改
 * @param a 乘数，0..1；>= 1 时直接返回原色，省一次取整
 * @return 新颜色，alpha 四舍五入到最近整数，其余通道不变
 */
static inline cui_color cui__xa(cui_color c, float a) {
    if (a >= 1) return c;
    c.a = (uint8_t)(c.a * a + 0.5f);
    return c;
}

/**
 * @brief 把矩形与当前裁剪区求交后压入裁剪栈。
 *
 * 入参是逻辑点，先经变换栈与 `ui->scale` 换到像素，再向外吸附到
 * 整像素边界，最后与栈顶相交。
 *
 * @param ui 上下文
 * @param r 逻辑点的裁剪矩形，宽高可为 0（结果为空区）
 * @note 深度上限 64，栈满时静默丢弃；须与 `cui_pop_clip` 配对
 * @note 左/上向下取整、右/下向上取整，宁可多留一像素也不切掉抗
 *       锯齿边缘
 */
void cui_push_clip(cui_ctx *ui, cui_rect r) {
    cui_draw_list *dl = &ui->dl;
    cui_xform x = cui__xf(ui);
    float s = ui->scale;
    cui_rect px = { r.x * s * x.scale + x.ox, r.y * s * x.scale + x.oy, r.w * s * x.scale, r.h * s * x.scale };
    /* 向外吸附到整像素 */
    float x0 = floorf(px.x), y0 = floorf(px.y), x1 = ceilf(px.x + px.w), y1 = ceilf(px.y + px.h);
    px.x = x0; px.y = y0; px.w = x1 - x0; px.h = y1 - y0;
    cui_rect cur = dl->clip_stack[dl->clip_depth - 1];
    if (dl->clip_depth < CUI_COUNTOF(dl->clip_stack)) dl->clip_stack[dl->clip_depth++] = cui__rect_intersect(cur, px);
    else dl->clip_overflow++;   /* 绘制保持在父裁剪内直到匹配 pop（v1.6 10cefa6） */
}

/**
 * @brief 弹出上一层裁剪区，恢复到父级矩形。
 *
 * @param ui 上下文
 * @note 深度为 1 时忽略，基态是全视口，不会弹空
 */
void cui_pop_clip(cui_ctx *ui) {
    cui_draw_list *dl = &ui->dl;
    if (dl->clip_overflow > 0) dl->clip_overflow--;
    else if (dl->clip_depth > 1) dl->clip_depth--;
}

/**
 * @brief 切换后续图元写入的纹理。
 *
 * 纹理是命令切分的关键字之一：值变化会让 `cui__cmd` 另起一条命令，
 * 因此必须在预留顶点之前调用。
 *
 * @param ui 上下文
 * @param t 纹理句柄，0 表示字体图集
 */
static void cui__set_texture(cui_ctx *ui, cui_texture t) { ui->dl.cur_tex = t; }

/**
 * @brief 在当前命令里预留顶点与索引空间。
 *
 * 顶点区被清零，交由调用方逐字段填充；索引数只累加到命令头部，
 * 索引本身要由 `cui__idx` 取得后写入。
 *
 * @param ui 上下文
 * @param nv 需要的顶点数，>= 0
 * @param ni 本条命令新增的索引数，>= 0，累加进 `index_count`
 * @param base 输出，首个顶点的绝对下标，可为 NULL
 * @return 指向首个新顶点的指针，连续 `nv` 个；容量不足时内部扩容
 * @note 返回值在下次预留后失效；索引须相对 `base` 编码
 */
static cui_vertex *cui__reserve(cui_ctx *ui, int nv, int ni, uint32_t *base) {
    cui_draw_list *dl = &ui->dl;
    cui_draw_cmd *c = cui__cmd(ui);
    CUI__GROW(ui, dl->vtx, dl->vtx_count, dl->vtx_cap, nv);
    CUI__GROW(ui, dl->idx, dl->idx_count, dl->idx_cap, ni);
    *base = (uint32_t)dl->vtx_count;
    cui_vertex *v = &dl->vtx[dl->vtx_count];
    memset(v, 0, sizeof(cui_vertex) * (size_t)nv);
    dl->vtx_count += nv;
    c->index_count += (uint32_t)ni;
    return v;
}

/**
 * @brief 从索引区尾部切出 `ni` 个槽位供写入。
 *
 * 本函数只分配不清零，索引值要自行加上 `cui__reserve` 给出的
 * `base`。
 *
 * @param ui 上下文
 * @param ni 需要的索引数，>= 0
 * @return 指向首个新索引的指针，连续 `ni` 个 `uint32_t`
 * @note 不扩容：容量须由此前 `cui__reserve` 的 `ni` 预留
 */
static uint32_t *cui__idx(cui_ctx *ui, int ni) {
    cui_draw_list *dl = &ui->dl;
    uint32_t *p = &dl->idx[dl->idx_count];
    dl->idx_count += ni;
    return p;
}

/**
 * @brief 判断像素矩形是否完全落在当前裁剪区之外。
 *
 * @param ui 上下文
 * @param x0 左边界，像素
 * @param y0 上边界，像素
 * @param x1 右边界，像素
 * @param y1 下边界，像素
 * @return 完全不可见或裁剪区为空时为 true，调用方可直接丢弃图元
 * @note 只做粗略剔除，仅相交的图元返回 false，交给后续裁剪处理
 */
static bool cui__clip_rejects(cui_ctx *ui, float x0, float y0, float x1, float y1) {
    cui_rect c = ui->dl.clip_stack[ui->dl.clip_depth - 1];
    return x1 < c.x || y1 < c.y || x0 > c.x + c.w || y0 > c.y + c.h || c.w <= 0 || c.h <= 0;
}

/**
 * @brief 发出一个由符号距离场求值的四边形图元。
 *
 * 坐标按变换前的像素给出，内部乘 `x.scale` 并加 `x.ox/oy`；圆角
 * 半径被夹到最短半边，阴影模式除外（模糊需要保留原始半径）。
 * 顶点携带中心相对坐标与半尺寸，供着色器还原 SDF。
 *
 * @param ui 上下文
 * @param cx 中心 x，像素（未乘变换）
 * @param cy 中心 y，像素（未乘变换）
 * @param hw 半宽，像素，> 0
 * @param hh 半高，像素，> 0
 * @param expand 向外扩张，像素；圆角与图像至少扩 1 像素
 * @param rad 四角半径，像素，内部按 `maxr` 夹紧
 * @param border 边框宽（RRECT）或模糊 sigma（SHADOW），像素
 * @param mode `CUI_SHADE_*` 之一，决定着色分支
 * @param c_tl 左上填充色
 * @param c_tr 右上填充色
 * @param c_br 右下填充色
 * @param c_bl 左下填充色
 * @param bc 边框或阴影颜色
 * @param tex 采样纹理，0 为字体图集
 * @param u0 纹理坐标左，0..1
 * @param v0 纹理坐标上，0..1
 * @param u1 纹理坐标右，0..1
 * @param v1 纹理坐标下，0..1
 * @note 扩张不足 1 像素时圆角与图像会被抬到 1 像素，否则 SDF 边缘
 *       没有空间做抗锯齿
 * @note 图像模式若有扩张，UV 按内外四边形比例重算，纹理不会被平移
 * @note 索引固定两个三角形：0-1-2 与 0-2-3
 */
static void cui__sdf_quad(cui_ctx *ui, float cx, float cy, float hw, float hh, float expand,
                          cui_corners rad, float border, int mode,
                          cui_color c_tl, cui_color c_tr, cui_color c_br, cui_color c_bl, cui_color bc,
                          cui_texture tex, float u0, float v0, float u1, float v1) {
    cui_xform x = cui__xf(ui);
    float s = x.scale;
    float ncx = cx * s + x.ox, ncy = cy * s + x.oy;
    float nhw = hw * s, nhh = hh * s, ne = expand * s;
    if (mode == CUI_SHADE_RRECT || mode == CUI_SHADE_IMAGE) ne = CUI_MAX(ne, 1.0f);
    float x0 = ncx - nhw - ne, y0 = ncy - nhh - ne, x1 = ncx + nhw + ne, y1 = ncy + nhh + ne;
    if (cui__clip_rejects(ui, x0, y0, x1, y1)) return;
    float a = x.alpha;
    cui__set_texture(ui, tex);
    uint32_t base;
    cui_vertex *v = cui__reserve(ui, 4, 6, &base);
    float px[4] = { x0, x1, x1, x0 }, py[4] = { y0, y0, y1, y1 };
    float uu[4] = { u0, u1, u1, u0 }, vv[4] = { v0, v0, v1, v1 };
    cui_color cc[4] = { c_tl, c_tr, c_br, c_bl };
    float maxr = CUI_MIN(nhw, nhh);
    for (int i = 0; i < 4; i++) {
        v[i].x = px[i]; v[i].y = py[i];
        v[i].lx = px[i] - ncx; v[i].ly = py[i] - ncy;
        v[i].hw = nhw; v[i].hh = nhh;
        v[i].r_tl = CUI_MIN(rad.tl * s, maxr); v[i].r_tr = CUI_MIN(rad.tr * s, maxr);
        v[i].r_br = CUI_MIN(rad.br * s, maxr); v[i].r_bl = CUI_MIN(rad.bl * s, maxr);
        if (mode == CUI_SHADE_SHADOW) { v[i].r_tl = rad.tl * s; v[i].r_tr = rad.tr * s; v[i].r_br = rad.br * s; v[i].r_bl = rad.bl * s; }
        v[i].border = border * s;
        v[i].mode = (float)mode;
        v[i].color = cui__xa(cc[i], a);
        v[i].border_color = cui__xa(bc, a);
        v[i].u = uu[i]; v[i].v = vv[i];
    }
    /* 上面的 uvs 映射到扩展后的四边形；对图像需做修正 */
    if (mode == CUI_SHADE_IMAGE && ne > 0) {
        float du = (u1 - u0) / (2 * nhw), dv = (v1 - v0) / (2 * nhh);
        for (int i = 0; i < 4; i++) {
            v[i].u = u0 + (v[i].lx + nhw) * du;
            v[i].v = v0 + (v[i].ly + nhh) * dv;
        }
    }
    uint32_t *ix = cui__idx(ui, 6);
    ix[0] = base; ix[1] = base + 1; ix[2] = base + 2; ix[3] = base; ix[4] = base + 2; ix[5] = base + 3;
}

/**
 * @brief 把四角半径统一乘以一个系数（通常是 DPI 缩放）。
 *
 * @param c 逻辑点的四角半径
 * @param s 缩放系数，通常为 `ui->scale`
 * @return 每角都乘过 `s` 的新值，入参不变
 */
static inline cui_corners cui__scale_corners(cui_corners c, float s) { c.tl *= s; c.tr *= s; c.br *= s; c.bl *= s; return c; }

/**
 * @brief 把"细线"矩形的短边贴到物理像素栅格上（原地修改）。
 *
 * 短边不足 1.5 个设备像素的矩形（1px 分隔线、光标、进度细条、图表网格线）
 * 走的是 SDF 抗锯齿路径：边沿落在半像素上时覆盖率被摊到相邻两列，
 * 一条 1px 的竖线就变成两条半透明的灰线，肉眼看是 2px 宽、还发虚。
 * 这类图形没有"半像素位置"的语义，取整到最近的像素边界才是它应有的样子。
 *
 * 只处理四角半径为 0 的矩形：圆角图形的位置偏移会改变轮廓形状。
 * 长边方向不动，因此不会影响布局坐标。
 *
 * @param ui 上下文，非空
 * @param r 待修正的矩形，逻辑点
 * @note 短边被固定为恰好 1 个设备像素；长边保持原值
 */
static void cui__snap_thin(cui_ctx *ui, cui_rect *r) {
    cui_xform x = cui__xf(ui);
    float sx = ui->scale * x.scale;
    if (sx <= 0) return;
    float w = r->w * sx, h = r->h * sx;
    bool thin_w = w <= 1.5f, thin_h = h <= 1.5f;
    if (!thin_w && !thin_h) return;
    if (thin_w) {
        float left = roundf(r->x * sx + x.ox);
        r->x = (left - x.ox) / sx;
        r->w = 1.0f / sx;
    }
    if (thin_h) {
        float top = roundf(r->y * sx + x.oy);
        r->y = (top - x.oy) / sx;
        r->h = 1.0f / sx;
    }
}

/**
 * @brief 填充一个可带圆角的矩形。
 *
 * 先把颜色令牌解析成实际色值；alpha 为 0 或尺寸非正时直接丢弃，
 * 不产生任何顶点。形状走 `CUI_SHADE_RRECT`。
 *
 * @param ui 上下文
 * @param r 逻辑点矩形
 * @param rad 四角半径，逻辑点；超过半边长会被夹紧
 * @param fill 填充色，可为颜色令牌
 * @note 向外扩张 1 像素留给 SDF 抗锯齿，边缘不会硬切
 * @note 细线（短边 <= 1.5 设备像素且无圆角）会先对齐到物理像素栅格
 */
void cui_draw_rect(cui_ctx *ui, cui_rect r, cui_corners rad, cui_color fill) {
    fill = cui_color_of(ui, fill);
    if (fill.a == 0 || r.w <= 0 || r.h <= 0) return;
    if (rad.tl <= 0 && rad.tr <= 0 && rad.br <= 0 && rad.bl <= 0) cui__snap_thin(ui, &r);
    float s = ui->scale;
    cui__sdf_quad(ui, (r.x + r.w * 0.5f) * s, (r.y + r.h * 0.5f) * s, r.w * 0.5f * s, r.h * 0.5f * s, 1,
                  cui__scale_corners(rad, s), 0, CUI_SHADE_RRECT, fill, fill, fill, fill, fill, 0, 0, 0, 0, 0);
}

/**
 * @brief 填充矩形并沿内侧描一圈边框。
 *
 * 边框宽度至少保持一个设备像素，细线在高 DPI 下也不会消失；边框
 * 宽为 0 或边框色透明时退化为纯填充。
 *
 * @param ui 上下文
 * @param r 逻辑点矩形
 * @param rad 四角半径，逻辑点
 * @param fill 内部填充色，可为颜色令牌
 * @param border 边框色，可为颜色令牌
 * @param bw 边框宽，逻辑点，被抬到至少 1 像素
 * @note 边框画在形状内部，不改变外轮廓尺寸
 */
void cui_draw_rect_border(cui_ctx *ui, cui_rect r, cui_corners rad, cui_color fill, cui_color border, float bw) {
    fill = cui_color_of(ui, fill);
    border = cui_color_of(ui, border);
    if (r.w <= 0 || r.h <= 0) return;
    if (bw <= 0 || border.a == 0) { cui_draw_rect(ui, r, rad, fill); return; }
    float s = ui->scale;
    /* 细线至少保持一个设备像素宽 */
    float bpx = CUI_MAX(bw * s, 1.0f);
    cui__sdf_quad(ui, (r.x + r.w * 0.5f) * s, (r.y + r.h * 0.5f) * s, r.w * 0.5f * s, r.h * 0.5f * s, 1,
                  cui__scale_corners(rad, s), bpx, CUI_SHADE_RRECT, fill, fill, fill, fill, border, 0, 0, 0, 0, 0);
}

/**
 * @brief 上下两色的竖直渐变圆角矩形。
 *
 * 颜色只在上、下两对顶点间线性插值，中间行由光栅化插值得到；扩
 * 张量为 1 像素，渐变端点误差不可见。
 *
 * @param ui 上下文
 * @param r 逻辑点矩形
 * @param rad 四角半径，逻辑点
 * @param top 顶部颜色，可为颜色令牌
 * @param bottom 底部颜色，可为颜色令牌
 * @note 斜向或多色渐变请改用自定义网格
 */
void cui_draw_rect_gradient(cui_ctx *ui, cui_rect r, cui_corners rad, cui_color top, cui_color bottom) {
    top = cui_color_of(ui, top);
    bottom = cui_color_of(ui, bottom);
    if (r.w <= 0 || r.h <= 0) return;
    float s = ui->scale;
    /* 顶点颜色在扩展后的四边形上插值；扩展量为 1px，误差不可见 */
    cui__sdf_quad(ui, (r.x + r.w * 0.5f) * s, (r.y + r.h * 0.5f) * s, r.w * 0.5f * s, r.h * 0.5f * s, 1,
                  cui__scale_corners(rad, s), 0, CUI_SHADE_RRECT, top, top, bottom, bottom, top, 0, 0, 0, 0, 0);
}

/**
 * @brief 以 SDF 模糊绘制外阴影。
 *
 * sigma 取 `blur` 的一半且至少 0.5 像素；四边形向外扩 3 倍 sigma
 * 给衰减留余量，圆角也随 `spread` 一起放大。
 *
 * @param ui 上下文
 * @param r 逻辑点矩形，投影形状
 * @param rad 四角半径，逻辑点
 * @param blur 模糊半径，逻辑点，0 时取硬边
 * @param spread 外扩量，逻辑点，可为负以收缩
 * @param off 相对矩形的偏移，逻辑点
 * @param color 阴影色，可为颜色令牌；alpha 为 0 时整条丢弃
 * @note 若 `hw`/`hh` 因收缩变为非正，同样丢弃，不产生几何
 */
void cui_draw_shadow(cui_ctx *ui, cui_rect r, cui_corners rad, float blur, float spread, cui_vec2 off, cui_color color) {
    color = cui_color_of(ui, color);
    if (color.a == 0) return;
    float s = ui->scale;
    float sigma = CUI_MAX(blur * 0.5f, 0.5f) * s;
    float hw = (r.w * 0.5f + spread) * s, hh = (r.h * 0.5f + spread) * s;
    if (hw <= 0 || hh <= 0) return;
    cui_corners rr = cui__scale_corners(rad, s);
    rr.tl += spread * s; rr.tr += spread * s; rr.br += spread * s; rr.bl += spread * s;
    float cx = (r.x + r.w * 0.5f + off.x) * s, cy = (r.y + r.h * 0.5f + off.y) * s;
    cui__sdf_quad(ui, cx, cy, hw, hh, sigma * 3.0f, rr, sigma, CUI_SHADE_SHADOW, color, color, color, color, color, 0, 0, 0, 0, 0);
}

/**
 * @brief 画一个实心圆。
 *
 * 退化为四角半径等于半径的圆角矩形，与矩形共用同一条 SDF 路径，
 * 任意尺寸下都平滑。
 *
 * @param ui 上下文
 * @param c 圆心，逻辑点
 * @param radius 半径，逻辑点，<= 0 时被矩形的判空逻辑丢弃
 * @param color 填充色，可为颜色令牌
 */
void cui_draw_circle(cui_ctx *ui, cui_vec2 c, float radius, cui_color color) {
    cui_rect r = { c.x - radius, c.y - radius, radius * 2, radius * 2 };
    cui_draw_rect(ui, r, CUI_CORNERS(radius), color);
}

/**
 * @brief 把纹理的一块矩形区域画到界面上，可带圆角与着色。
 *
 * `uv` 以 0..1 归一化给出采样窗口；纹理为空或尺寸非正时丢弃。全透
 * 明的着色会被换成不透明白色，以免整图不可见。
 *
 * @param ui 上下文
 * @param tex 纹理句柄，0 视为无效并跳过
 * @param r 目标矩形，逻辑点
 * @param uv 归一化采样区，0..1，可为原图的子区域
 * @param rad 四角半径，逻辑点
 * @param tint 乘算色，可为颜色令牌；全透明时按白色处理
 * @note 扩张量传 0，`cui__sdf_quad` 会为图像抬到 1 像素，UV 随之
 *       重算，不会把纹理平移
 */
void cui_draw_image(cui_ctx *ui, cui_texture tex, cui_rect r, cui_rect uv, cui_corners rad, cui_color tint) {
    tint = cui_color_of(ui, tint);
    if (!tint.a && !cui__is_token(tint)) tint = cui__rgba(255, 255, 255, 255);
    if (!tex || r.w <= 0 || r.h <= 0) return;
    float s = ui->scale;
    cui__sdf_quad(ui, (r.x + r.w * 0.5f) * s, (r.y + r.h * 0.5f) * s, r.w * 0.5f * s, r.h * 0.5f * s, 0,
                  cui__scale_corners(rad, s), 0, CUI_SHADE_IMAGE, tint, tint, tint, tint, tint, tex,
                  uv.x, uv.y, uv.x + uv.w, uv.y + uv.h);
}

/**
 * @brief 发出一个字形四边形，由一个像素矩形与 UV 定义。
 *
 * 坐标被视为已在像素空间，但仍会应用当前变换栈：非恒等时做缩放
 * 加平移并按 alpha 淡化。模式固定为 `CUI_SHADE_TEXT`，纹理置 0
 * 指向字体图集。
 *
 * @param ui 上下文
 * @param x0 左边界，像素（变换前）
 * @param y0 上边界，像素（变换前）
 * @param x1 右边界，像素（变换前）
 * @param y1 下边界，像素（变换前）
 * @param u0 图集 u 左，0..1
 * @param v0 图集 v 上，0..1
 * @param u1 图集 u 右，0..1
 * @param v1 图集 v 下，0..1
 * @param c 文字色，alpha 会乘上变换栈的 alpha
 * @note 逐字形调用，是全文件最热的路径，故先做恒等判断以省去四次
 *       乘加
 */
void cui__draw_glyph_quad(cui_ctx *ui, float x0, float y0, float x1, float y1,
                          float u0, float v0, float u1, float v1, cui_color c) {
    /* 坐标已在像素空间中 */
    cui_xform x = cui__xf(ui);
    if (!cui__xf_identity(x)) {
        x0 = x0 * x.scale + x.ox; y0 = y0 * x.scale + x.oy;
        x1 = x1 * x.scale + x.ox; y1 = y1 * x.scale + x.oy;
        c = cui__xa(c, x.alpha);
    }
    if (cui__clip_rejects(ui, x0, y0, x1, y1)) return;
    cui__set_texture(ui, 0);
    uint32_t base;
    cui_vertex *v = cui__reserve(ui, 4, 6, &base);
    float px[4] = { x0, x1, x1, x0 }, py[4] = { y0, y0, y1, y1 };
    float uu[4] = { u0, u1, u1, u0 }, vv[4] = { v0, v0, v1, v1 };
    for (int i = 0; i < 4; i++) {
        v[i].x = px[i]; v[i].y = py[i]; v[i].u = uu[i]; v[i].v = vv[i];
        v[i].mode = CUI_SHADE_TEXT; v[i].color = c;
    }
    uint32_t *ix = cui__idx(ui, 6);
    ix[0] = base; ix[1] = base + 1; ix[2] = base + 2; ix[3] = base; ix[4] = base + 2; ix[5] = base + 3;
}

/* ---- 路径（变换后的像素空间） ---- */

/**
 * @brief 写入一个实心顶点，只填位置、模式与颜色。
 *
 * 其余 SDF 字段（`lx`、`hw`、圆角、`border`）保持调用方
 * 预先清零的 0，实心与文本着色器都不会读取它们。
 *
 * @param v 目标顶点槽位，非空，须已由 `cui__reserve` 清空
 * @param x 横坐标，像素（已含缩放与变换，不是逻辑点）
 * @param y 纵坐标，像素
 * @param c 颜色，alpha 需由调用方事先乘上变换透明度
 *
 * @note 不申请也不预留容量，顶点与索引由调用方统一预留
 */
static void cui__solid_vertex(cui_vertex *v, float x, float y, cui_color c) {
    v->x = x; v->y = y; v->mode = CUI_SHADE_SOLID; v->color = c;
}

/**
 * @brief 画文本插入光标：固定一物理像素宽并整数像素对齐。
 *
 * 宽高先经完整变换换算到像素再取整，因此任意 DPI 与容器
 * 缩放下都恰好占一个物理像素，不会因舍入变成 0 或 2 像素。
 *
 * @param ui 上下文，非空
 * @param x 光标左缘，逻辑点
 * @param y 顶边，逻辑点
 * @param height 高度，逻辑点；<=0 时直接返回
 * @param color 颜色，可为主题 token；解析后 alpha 为 0 则返回
 *
 * @note 用实心四边形而非圆角 SDF，避免抗锯齿把细线糊到相邻列
 * @note 只经 `cui__clip_rejects` 早退，裁剪栈深度不变
 */
void cui__draw_caret(cui_ctx *ui, float x, float y, float height, cui_color color) {
    cui_xform xf = cui__xf(ui);
    float scale = ui->scale * xf.scale;
    color = cui__xa(cui_color_of(ui, color), xf.alpha);
    if (!color.a || height <= 0 || scale <= 0) return;
    /* 先应用完整变换再取整；在不同 DPI 和容器缩放下均保持一个物理像素。 */
    float left = roundf(x * scale + xf.ox);
    float top = roundf(y * scale + xf.oy);
    float bottom = CUI_MAX(top + 1, roundf((y + height) * scale + xf.oy));
    if (cui__clip_rejects(ui, left, top, left + 1, bottom)) return;
    cui__set_texture(ui, 0);
    uint32_t base;
    cui_vertex *v = cui__reserve(ui, 4, 6, &base);
    cui__solid_vertex(&v[0], left, top, color);
    cui__solid_vertex(&v[1], left + 1, top, color);
    cui__solid_vertex(&v[2], left + 1, bottom, color);
    cui__solid_vertex(&v[3], left, bottom, color);
    uint32_t *ix = cui__idx(ui, 6);
    ix[0] = base; ix[1] = base + 1; ix[2] = base + 2;
    ix[3] = base; ix[4] = base + 2; ix[5] = base + 3;
}

/**
 * @brief 在像素空间把折线展开成羽化的三角形带。
 *
 * 每个折点写 4 个顶点（外透明、内实心、内实心、外透明），
 * 相邻两点之间用 18 个索引连成三段四边形，靠透明侧边得到
 * 抗锯齿边缘；开放线条额外在两端各加 4 个顶点做柔化端帽。
 *
 * @param ui 上下文，非空
 * @param pts 顶点数组，像素坐标，借用，长度不少于 n
 * @param n 顶点数；小于 2 时直接返回
 * @param thick 线宽，像素；小于 1 时按比例压低 alpha 后撑到 1
 * @param col 颜色，alpha 已由调用方合成
 * @param closed 是否闭合：闭合时首尾相连且不加端帽
 *
 * @note 坐标必须已乘过 `ui->scale` 与变换，本函数不再缩放
 * @note 法线与端帽数组取自 `cui__frame_alloc`，本帧末失效
 */
static void cui__polyline_px(cui_ctx *ui, const cui_vec2 *pts, int n, float thick, cui_color col, bool closed) {
    if (n < 2) return;
    cui__set_texture(ui, 0);
    int segs = closed ? n : n - 1;
    float aa = 1.0f;
    float hw = thick * 0.5f;
    bool thin = hw < 0.5f;
    if (thin) { col.a = (uint8_t)(col.a * (thick > 0 ? thick : 1)); hw = 0.5f; }
    cui_color trans = col; trans.a = 0;
    /* 每点的法线 */
    cui_vec2 *nrm = cui__frame_alloc(ui, sizeof(cui_vec2) * (size_t)n);
    for (int i = 0; i < segs; i++) {
        int j = (i + 1) % n;
        float dx = pts[j].x - pts[i].x, dy = pts[j].y - pts[i].y;
        float l = sqrtf(dx * dx + dy * dy);
        if (l > 0) { dx /= l; dy /= l; }
        nrm[i].x = dy; nrm[i].y = -dx;
    }
    if (!closed) nrm[n - 1] = nrm[n - 2];
    uint32_t base;
    int caps = closed ? 0 : 2;   /* 开放线条的两端也带柔和边缘，使截断端不出现阶梯 */
    cui_vertex *v = cui__reserve(ui, n * 4 + caps * 4, segs * 18 + caps * 18, &base);
    for (int i = 0; i < n; i++) {
        cui_vec2 na = (i == 0 && !closed) ? nrm[0] : nrm[(i - 1 + n) % n];
        cui_vec2 nb = nrm[i];
        if (!closed && i == n - 1) nb = na;
        float mx = (na.x + nb.x) * 0.5f, my = (na.y + nb.y) * 0.5f;
        float d2 = mx * mx + my * my;
        if (d2 > 0.000001f) { float inv = 1.0f / d2; if (inv > 25.0f) inv = 25.0f; mx *= inv; my *= inv; }
        float p = hw, o = hw + aa;
        cui__solid_vertex(&v[i * 4 + 0], pts[i].x + mx * o, pts[i].y + my * o, trans);
        cui__solid_vertex(&v[i * 4 + 1], pts[i].x + mx * p, pts[i].y + my * p, col);
        cui__solid_vertex(&v[i * 4 + 2], pts[i].x - mx * p, pts[i].y - my * p, col);
        cui__solid_vertex(&v[i * 4 + 3], pts[i].x - mx * o, pts[i].y - my * o, trans);
    }
    uint32_t *ix = cui__idx(ui, segs * 18 + caps * 18);
    for (int i = 0; i < segs; i++) {
        uint32_t a = base + (uint32_t)i * 4, b = base + (uint32_t)((i + 1) % n) * 4;
        uint32_t q[18] = { a + 0, b + 0, b + 1, a + 0, b + 1, a + 1,
                           a + 1, b + 1, b + 2, a + 1, b + 2, a + 2,
                           a + 2, b + 2, b + 3, a + 2, b + 3, a + 3 };
        memcpy(ix + i * 18, q, sizeof q);
    }
    if (caps) {
        for (int e = 0; e < 2; e++) {
            int end = e == 0 ? 0 : n - 1;
            /* 此端的外向切线 */
            cui_vec2 tn = e == 0 ? (cui_vec2){ -nrm[0].y, nrm[0].x } : (cui_vec2){ nrm[n - 2].y, -nrm[n - 2].x };
            cui_vec2 t = { -tn.x * aa, -tn.y * aa };
            uint32_t a = base + (uint32_t)end * 4, c = base + (uint32_t)(n * 4 + e * 4);
            for (int k = 0; k < 4; k++) {
                cui_vertex *src = &v[end * 4 + k];
                cui__solid_vertex(&v[n * 4 + e * 4 + k], src->x + t.x, src->y + t.y, trans);
            }
            uint32_t q[18] = { a + 0, c + 0, c + 1, a + 0, c + 1, a + 1,
                               a + 1, c + 1, c + 2, a + 1, c + 2, a + 2,
                               a + 2, c + 2, c + 3, a + 2, c + 3, a + 3 };
            memcpy(ix + segs * 18 + e * 18, q, sizeof q);
        }
    }
}

/**
 * @brief 把逻辑点数组批量映射到变换后的像素空间。
 *
 * 对新数组逐点施加 `p * scale + 偏移`，其中 scale 已含
 * `ui->scale` 与当前变换的 scale，故结果与 SDF 顶点同坐标系。
 *
 * @param ui 上下文，非空
 * @param pts 源数组，逻辑点，借用，长度不少于 n
 * @param n 点数；为 0 时仍会走一次分配
 *
 * @return 指向帧分配器内新数组的指针，长度 n；仅在当前帧
 * 有效，调用方不得释放，也不得跨帧保存
 *
 * @note 函数会写满全部 n 项，不会留下未初始化的尾部
 */
static cui_vec2 *cui__xf_points(cui_ctx *ui, const cui_vec2 *pts, int n) {
    cui_xform x = cui__xf(ui);
    float s = ui->scale * x.scale;
    cui_vec2 *o = cui__frame_alloc(ui, sizeof(cui_vec2) * (size_t)n);
    for (int i = 0; i < n; i++) { o[i].x = pts[i].x * s + x.ox; o[i].y = pts[i].y * s + x.oy; }
    return o;
}

/**
 * @brief 按逻辑点绘制折线，线宽随缩放一起放大。
 *
 * 接口层负责解析主题色、乘变换透明度，并把点与线宽统一换算
 * 到像素，再交给像素空间的 `cui__polyline_px`。
 *
 * @param ui 上下文，非空
 * @param pts 顶点数组，逻辑点，借用，长度不少于 n
 * @param n 顶点数；小于 2 或颜色 alpha 为 0 时静默返回
 * @param thick 线宽，逻辑点，会乘 `ui->scale` 与变换 scale
 * @param col 颜色，可为主题 token
 * @param closed 是否闭合
 *
 * @note 线宽为 0 时不报错，仍会画出一条 1 像素的抗锯齿细线
 */
void cui_draw_polyline(cui_ctx *ui, const cui_vec2 *pts, int n, float thick, cui_color col, bool closed) {
    col = cui_color_of(ui, col);
    if (n < 2 || col.a == 0) return;
    cui_xform x = cui__xf(ui);
    col = cui__xa(col, x.alpha);
    cui__polyline_px(ui, cui__xf_points(ui, pts, n), n, thick * ui->scale * x.scale, col, closed);
}

/**
 * @brief 按整数物理像素坐标批量填充 1×1 实心像素方块。
 *
 * 用于自绘单像素细线：每个采样点对应一个物理像素格，坐标不再经 UI 缩放
 * 或变换取整，直接输出整数像素边界上的实心四边形，因此不会产生位置模糊；
 * 不做羽化扩展，coverage 仅乘到颜色 alpha 上做像素级覆盖率（1 时按原色
 * 输出，不通过整体降 alpha 把线压细）。重复/相邻像素由调用方自行合并。
 *
 * @param ui 上下文，非空
 * @param samples 像素采样点数组，物理像素坐标，借用，长度不少于 count
 * @param count 采样点数；<= 0 时返回
 * @param color 颜色，可为主题 token；会被全局变换透明度合成
 * @note 会跳过与当前裁剪区不相交的采样点；裁剪坐标同样是物理像素
 */
void cui_draw_pixel_samples(cui_ctx *ui, const cui_pixel_sample *samples, int count, cui_color col) {
    if (count <= 0) return;
    col = cui_color_of(ui, col);
    if (col.a == 0) return;
    cui_xform x = cui__xf(ui);
    col = cui__xa(col, x.alpha);
    if (col.a == 0) return;
    /* 先统计可见点，再一次性预留，避免为裁剪外像素占顶点。 */
    int vis = 0;
    for (int i = 0; i < count; i++) {
        float cov = samples[i].coverage;
        if (cov <= 0.0f) continue;
        if (cov < 0.999f && (uint8_t)((float)col.a * (cov > 1.0f ? 1.0f : cov) + 0.5f) == 0) continue;
        float fx = (float)samples[i].x, fy = (float)samples[i].y;
        if (cui__clip_rejects(ui, fx, fy, fx + 1.0f, fy + 1.0f)) continue;
        vis++;
    }
    if (vis <= 0) return;
    cui__set_texture(ui, 0);
    uint32_t base;
    cui_vertex *v = cui__reserve(ui, vis * 4, vis * 6, &base);
    uint32_t *ix = cui__idx(ui, vis * 6);
    int out = 0;
    for (int i = 0; i < count; i++) {
        float cov = samples[i].coverage;
        if (cov <= 0.0f) continue;
        if (cov > 1.0f) cov = 1.0f;
        float fx = (float)samples[i].x, fy = (float)samples[i].y;
        if (cui__clip_rejects(ui, fx, fy, fx + 1.0f, fy + 1.0f)) continue;
        cui_color c = col;
        if (cov < 0.999f) {
            /* 仅边缘覆盖率做平滑；整数覆盖率保持原色字节不变。 */
            c.a = (uint8_t)((float)col.a * cov + 0.5f);
        }
        cui_vertex *q = &v[out * 4];
        cui__solid_vertex(&q[0], fx,        fy,        c);
        cui__solid_vertex(&q[1], fx + 1.0f, fy,        c);
        cui__solid_vertex(&q[2], fx + 1.0f, fy + 1.0f, c);
        cui__solid_vertex(&q[3], fx,        fy + 1.0f, c);
        uint32_t b = base + (uint32_t)out * 4;
        ix[out * 6 + 0] = b;     ix[out * 6 + 1] = b + 1; ix[out * 6 + 2] = b + 2;
        ix[out * 6 + 3] = b;     ix[out * 6 + 4] = b + 2; ix[out * 6 + 5] = b + 3;
        out++;
    }
}

/**
 * @brief 画两点之间的线段，是折线在 n=2 时的特例。
 *
 * @param ui 上下文，非空
 * @param a 起点，逻辑点
 * @param b 终点，逻辑点
 * @param thick 线宽，逻辑点
 * @param col 颜色，可为主题 token；alpha 为 0 时不绘制
 *
 * @note 端点带柔化端帽，因此首尾不是硬切的方角
 * @note 两点重合时退化为零长度，抗锯齿边仍会留下一个点
 */
void cui_draw_line(cui_ctx *ui, cui_vec2 a, cui_vec2 b, float thick, cui_color col) {
    cui_vec2 p[2] = { a, b };
    cui_draw_polyline(ui, p, 2, thick, col, false);
}

/**
 * @brief 用三角扇填充凸多边形，轮廓带半像素羽化。
 *
 * 按相邻边法线的均值把每个顶点内外各扩 0.5 像素：外层顶点
 * 完全透明、内层不透明，形成窄边抗锯齿带；中间做扇三角化
 * 填充。有符号面积决定法线朝向，顺逆时针都取到外向法线。
 *
 * @param ui 上下文，非空
 * @param pts 顶点数组，逻辑点，借用，长度不少于 n
 * @param n 顶点数；小于 3 或颜色 alpha 为 0 时返回
 * @param col 颜色，可为主题 token
 *
 * @note 仅对凸多边形正确；凹或自交多边形会出现重叠与空洞
 * @note 不校验点序，环绕方向由面积符号自动判定
 */
void cui_draw_polygon(cui_ctx *ui, const cui_vec2 *pts, int n, cui_color col) {
    col = cui_color_of(ui, col);
    if (n < 3 || col.a == 0) return;
    cui_xform x = cui__xf(ui);
    col = cui__xa(col, x.alpha);
    cui_vec2 *p = cui__xf_points(ui, pts, n);
    cui__set_texture(ui, 0);
    cui_color trans = col; trans.a = 0;
    /* 朝向使法线指向外侧 */
    float area = 0;
    for (int i = 0; i < n; i++) { int j = (i + 1) % n; area += p[i].x * p[j].y - p[j].x * p[i].y; }
    float sign = area < 0 ? -1.0f : 1.0f;
    cui_vec2 *nrm = cui__frame_alloc(ui, sizeof(cui_vec2) * (size_t)n);
    for (int i = 0; i < n; i++) {
        int j = (i + 1) % n;
        float dx = p[j].x - p[i].x, dy = p[j].y - p[i].y;
        float l = sqrtf(dx * dx + dy * dy);
        if (l > 0) { dx /= l; dy /= l; }
        nrm[i].x = dy * sign; nrm[i].y = -dx * sign;
    }
    uint32_t base;
    cui_vertex *v = cui__reserve(ui, n * 2, (n - 2) * 3 + n * 6, &base);
    for (int i = 0; i < n; i++) {
        cui_vec2 na = nrm[(i - 1 + n) % n], nb = nrm[i];
        float mx = (na.x + nb.x) * 0.5f, my = (na.y + nb.y) * 0.5f;
        float d2 = mx * mx + my * my;
        if (d2 > 0.000001f) { float inv = 1.0f / d2; if (inv > 25.0f) inv = 25.0f; mx *= inv; my *= inv; }
        cui__solid_vertex(&v[i * 2 + 0], p[i].x - mx * 0.5f, p[i].y - my * 0.5f, col);
        cui__solid_vertex(&v[i * 2 + 1], p[i].x + mx * 0.5f, p[i].y + my * 0.5f, trans);
    }
    uint32_t *ix = cui__idx(ui, (n - 2) * 3 + n * 6);
    int k = 0;
    for (int i = 2; i < n; i++) { ix[k++] = base; ix[k++] = base + (uint32_t)(i - 1) * 2; ix[k++] = base + (uint32_t)i * 2; }
    for (int i = 0; i < n; i++) {
        uint32_t a = base + (uint32_t)i * 2, b = base + (uint32_t)((i + 1) % n) * 2;
        ix[k++] = a; ix[k++] = b; ix[k++] = b + 1;
        ix[k++] = a; ix[k++] = b + 1; ix[k++] = a + 1;
    }
}

/**
 * @brief 用折线近似圆弧，段数随弧长自适应。
 *
 * @param ui 上下文，非空
 * @param c 圆心，逻辑点
 * @param r 半径，逻辑点，需大于 0
 * @param a0 起始角，弧度
 * @param a1 终止角，弧度；小于 a0 时沿反方向绘制
 * @param thick 线宽，逻辑点
 * @param col 颜色，可为主题 token
 *
 * @note 段数取 `|a1-a0| * r * scale / 3`，夹在 8..256 之间
 * @note 跨度接近 2π 时转成闭合折线，接缝处不重复顶点
 */
void cui_draw_arc(cui_ctx *ui, cui_vec2 c, float r, float a0, float a1, float thick, cui_color col) {
    float span = fabsf(a1 - a0);
    if (span <= 0.0001f) return;
    int seg = (int)CUI_CLAMP(span * r * ui->scale / 3.0f, 8, 256);
    cui_vec2 *p = cui__frame_alloc(ui, sizeof(cui_vec2) * (size_t)(seg + 1));
    for (int i = 0; i <= seg; i++) {
        float a = a0 + (a1 - a0) * (float)i / (float)seg;
        p[i].x = c.x + cosf(a) * r;
        p[i].y = c.y + sinf(a) * r;
    }
    bool closed = span >= 2 * CUI_PI - 0.001f;
    cui_draw_polyline(ui, p, closed ? seg : seg + 1, thick, col, closed);
}

/* ---- 组件使用的合成辅助函数 ---- */

/**
 * @brief 用十层描边叠出深色控件上沿的受光高光。
 *
 * 每层先压入一个自上沿向下逐渐变高的裁剪矩形，画一遍 1 像素
 * 白色描边，再弹出裁剪。靠层数叠加而非逐层透明度插值得到
 * 平滑渐变，避免低透明度量化出的可见色阶。
 *
 * @param ui 上下文，非空
 * @param r 目标矩形，逻辑点；宽或高小于 4 时跳过
 * @param rad 圆角，逻辑点
 * @param alpha 总强度 0..1；<=0 时跳过
 *
 * @note 内部成对调用 `cui_push_clip` / `cui_pop_clip`，返回时
 * 裁剪栈深度与进入时一致
 * @note 每层 alpha 约为总量的十分之一，光晕高度上限 60 点
 */
void cui__draw_top_light(cui_ctx *ui, cui_rect r, cui_corners rad, float alpha) {
    if (r.w < 4 || r.h < 4 || alpha <= 0) return;
    /* 十层嵌套色带，使光晕平滑变淡，而非呈现可见的台阶 */
    enum { B = 10 };
    float reach = CUI_MIN(r.h * 0.5f, 60.0f);
    for (int k = 1; k <= B; k++) {
        cui_push_clip(ui, (cui_rect){ r.x - 1, r.y - 1, r.w + 2, reach * (float)k / B + 1 });
        cui_draw_rect_border(ui, r, rad, cui__rgba(0, 0, 0, 0), cui__rgba(255, 255, 255, (int)(255 * alpha / B + 0.5f)), 1);
        cui_pop_clip(ui);
    }
}

/**
 * @brief 用八层描边叠出实心控件上半部的高光。
 *
 * 与顶缘高光同法，但裁剪高度按矩形高度的 42% 递减，且强度
 * 挂在固定的 0.16 基线上，由 k 线性缩放。
 *
 * @param ui 上下文，非空
 * @param r 目标矩形，逻辑点；宽或高小于 2 时跳过
 * @param rad 圆角，逻辑点
 * @param k 强度系数；<=0 时跳过，通常取 0..1
 *
 * @note 裁剪栈成对压弹，不改变调用方看到的深度
 * @note 描边沿圆角走，因此高光会随圆角自然收口
 */
void cui__draw_sheen(cui_ctx *ui, cui_rect r, cui_corners rad, float k) {
    if (r.w < 2 || r.h < 2 || k <= 0) return;
    /* 受光边缘沿两侧淡出，而非在一条线处截断 */
    enum { B = 8 };
    for (int i = 1; i <= B; i++) {
        cui_push_clip(ui, (cui_rect){ r.x - 1, r.y - 1, r.w + 2, r.h * 0.42f * (float)i / B + 1 });
        cui_draw_rect_border(ui, r, rad, cui__rgba(0, 0, 0, 0), cui__rgba(255, 255, 255, (int)(255 * 0.16f * k / B + 0.5f)), 1);
        cui_pop_clip(ui);
    }
}


/**
 * @brief 按进度 t 逐段画出对勾的两笔折线。
 *
 * 三个折点取矩形内的固定比例位置，总长按 t 线性截断：未过
 * 第一段时只画 a→b 的一部分，过了就补上 b→d 的一部分，
 * 因此动画中间态不会出现跳变。
 *
 * @param ui 上下文，非空
 * @param r 容纳对勾的矩形，逻辑点
 * @param t 进度 0..1；<=0.001 时跳过，超界按 1 处理
 * @param thick 线宽，逻辑点
 * @param c 颜色，可为主题 token
 *
 * @note 两段共用一条折线，截点处由折线羽化自然衔接
 * @note 进度为 0 时不写顶点，勾选框可省掉一次绘制
 */
void cui__draw_check(cui_ctx *ui, cui_rect r, float t, float thick, cui_color c) {
    if (t <= 0.001f) return;
    cui_vec2 a = { r.x + r.w * 0.22f, r.y + r.h * 0.53f };
    cui_vec2 b = { r.x + r.w * 0.42f, r.y + r.h * 0.72f };
    cui_vec2 d = { r.x + r.w * 0.78f, r.y + r.h * 0.32f };
    float l1 = hypotf(b.x - a.x, b.y - a.y), l2 = hypotf(d.x - b.x, d.y - b.y);
    float len = (l1 + l2) * cui__clampf(t, 0, 1);
    cui_vec2 pts[3] = { a, b, d };
    int n = 3;
    if (len < l1) {
        float k = len / l1;
        pts[1].x = a.x + (b.x - a.x) * k; pts[1].y = a.y + (b.y - a.y) * k;
        n = 2;
    } else {
        float k = (len - l1) / l2;
        pts[2].x = b.x + (d.x - b.x) * k; pts[2].y = b.y + (d.y - b.y) * k;
    }
    cui_draw_polyline(ui, pts, n, thick, c, false);
}

/**
 * @brief 画转动的弧形加载指示器，运动时请求下一帧。
 *
 * 先画一圈 18% 透明度的轨道，再画一段随 `ui->time` 旋转、长度
 * 在 1.2 到 2.1 弧度间呼吸的亮弧。
 *
 * @param ui 上下文，非空
 * @param c 圆心，逻辑点
 * @param radius 半径，逻辑点
 * @param thick 线宽，逻辑点
 * @param col 颜色，可为主题 token
 *
 * @note `theme.motion` 为 0 时相位固定为 0 且不置 `animating`，
 * 静态帧可停更；开启运动时置 `ui->animating` 拖住帧循环
 * @note 依赖 `ui->time` 单调推进，同一帧内多次调用相位相同
 */
void cui__draw_spinner(cui_ctx *ui, cui_vec2 c, float radius, float thick, cui_color col) {
    bool motion = ui->theme.motion > 0;
    float t = motion ? (float)ui->time : 0;
    col = cui_color_of(ui, col);
    cui_color track = cui_alpha(col, 0.18f);
    cui_draw_arc(ui, c, radius, 0, 2 * CUI_PI, thick, track);
    float head = t * 5.2f;
    float len = 1.2f + 0.9f * sinf(t * 2.4f);
    cui_draw_arc(ui, c, radius, head, head + len, thick, col);
    if (motion) ui->animating = true;
}

/**
 * @brief 在控件外侧画一圈 2 点宽的焦点环。
 *
 * @param ui 上下文，非空
 * @param r 控件矩形，逻辑点
 * @param rad 控件圆角，逻辑点；环的圆角按外扩量同步放大
 * @param alpha 透明度 0..1；<=0.01 时跳过
 *
 * @note 环向外扩 3 点，与控件边框留出间隙，避免糊在一起
 * @note 颜色取主题 `FOCUS_RING`，填充全透明只保留描边
 */
void cui__draw_focus_ring(cui_ctx *ui, cui_rect r, cui_corners rad, float alpha) {
    if (alpha <= 0.01f) return;
    float o = 3;
    cui_rect rr = { r.x - o, r.y - o, r.w + 2 * o, r.h + 2 * o };
    cui_corners cr = { rad.tl + o, rad.tr + o, rad.br + o, rad.bl + o };
    cui_color c = cui_alpha(CUI_C(ui, FOCUS_RING), alpha);
    cui_draw_rect_border(ui, rr, cr, cui__rgba(0, 0, 0, 0), c, 2);
}

/**
 * @brief 按海拔等级叠画两层阴影。
 *
 * 参数取自 `ui->theme` 里对应等级的 `shadow_*` 数组；按索引
 * 1、0 的顺序绘制，即外层先画、内层压上。
 *
 * @param ui 上下文，非空
 * @param r 投影形状，逻辑点
 * @param rad 圆角，逻辑点
 * @param e 海拔等级；`CUI_ELEVATION_NONE` 时直接返回
 * @param alpha 额外整体透明度 0..1；<=0 时返回，乘到各层
 *
 * @note 每层走 `cui_draw_shadow`，alpha 为 0 的那层被跳过
 * @note 偏移只取 y 分量，x 恒为 0，保证光从正上方来
 */
void cui__draw_elevation(cui_ctx *ui, cui_rect r, cui_corners rad, cui_elevation e, float alpha) {
    if (e == CUI_ELEVATION_NONE || alpha <= 0) return;
    cui_theme *t = &ui->theme;
    const cui_shadow *sh = e == CUI_ELEVATION_RESTING ? t->shadow_resting : e == CUI_ELEVATION_RAISED ? t->shadow_raised : t->shadow_floating;
    for (int i = 1; i >= 0; i--) {
        if (sh[i].alpha <= 0) continue;
        cui_vec2 off = { 0, sh[i].y };
        cui_draw_shadow(ui, r, rad, sh[i].blur, sh[i].spread, off, cui__rgba(0, 0, 0, (int)(255 * sh[i].alpha * alpha)));
    }
}

/**
 * @brief 提交任意三角形网格，顶点为逻辑点加颜色。
 *
 * @param ui 上下文，非空
 * @param src 顶点数组，逻辑点，借用，长度不少于 nv
 * @param nv 顶点数；<=0 时返回
 * @param idx 索引数组，相对 `src`，借用，长度不少于 ni
 * @param ni 索引数；<=0 时返回，应为 3 的倍数
 *
 * @note 索引会整体加上本次预留的顶点基址，调用方给相对值即可
 * @note 颜色经 `cui_color_of` 解析主题 token，再乘变换 alpha
 */
void cui__draw_triangles(cui_ctx *ui, const cui_cvert *src, int nv, const uint32_t *idx, int ni) {
    if (nv <= 0 || ni <= 0) return;
    cui_xform x = cui__xf(ui);
    float s = ui->scale * x.scale;
    cui__set_texture(ui, 0);
    uint32_t base;
    cui_vertex *v = cui__reserve(ui, nv, ni, &base);
    for (int i = 0; i < nv; i++) {
        v[i].x = src[i].x * s + x.ox;
        v[i].y = src[i].y * s + x.oy;
        v[i].mode = CUI_SHADE_SOLID;
        v[i].color = cui__xa(cui_color_of(ui, src[i].c), x.alpha);
    }
    uint32_t *ix = cui__idx(ui, ni);
    for (int i = 0; i < ni; i++) ix[i] = base + idx[i];
}

/* ---- 有序抖动 ---- */

/* 每个抖动顶点共有的数据：以像素计的网格、分界、点颜色与基底 */
typedef struct { float cell, gx, gy, phx, phy, cx, cy, hw, hh, fl; cui_corners rr; cui_color c; } cui__dither_px;

/**
 * @brief 把抖动参数从逻辑点换算成整像素网格并输出共享数据。
 *
 * 单元格边长与网格原点都取整到整像素，使像素中心永不落在
 * 格子边界上：两个后端逐像素都会选中同一格，抖动图案不会
 * 出现一像素错位。
 *
 * @param ui 上下文，非空
 * @param d 抖动描述，借用，非空
 * @param g 输出，写入网格、分界、颜色与 floor，调用方提供存储
 * @param x 输出当前变换的副本，供后续换算使用
 *
 * @return 颜色解析后 alpha 为 0 时返回 false，调用方应放弃绘制；
 * 否则返回 true，此时已把当前纹理切到 0
 *
 * @note 形状尺寸为零时不裁剪，半尺寸填一个极大值
 * @note 圆角被夹到短边一半以内，与 SDF 四边形的处理一致
 */
static bool cui__dither_setup(cui_ctx *ui, const cui__dither *d, cui__dither_px *g, cui_xform *x) {
    g->c = cui_color_of(ui, d->color);
    if (g->c.a == 0) return false;
    *x = cui__xf(ui);
    float s = ui->scale * x->scale;
    /* 整像素的单元格配整像素原点：像素中心永不落在单元格边界上，因此两个渲染器
     * 对每个像素都选中同一单元格 */
    g->cell = CUI_MAX(1.0f, roundf((d->cell > 0 ? d->cell : 2.0f) * s));
    g->gx = roundf(d->origin.x * s + x->ox); g->gy = roundf(d->origin.y * s + x->oy);
    g->phx = roundf(d->phase.x); g->phy = roundf(d->phase.y);
    g->cx = 0; g->cy = 0; g->hw = 1e6f; g->hh = 1e6f;
    g->rr = (cui_corners){ 0, 0, 0, 0 };
    if (d->shape.w > 0 && d->shape.h > 0) {
        g->hw = d->shape.w * 0.5f * s; g->hh = d->shape.h * 0.5f * s;
        g->cx = (d->shape.x + d->shape.w * 0.5f) * s + x->ox; g->cy = (d->shape.y + d->shape.h * 0.5f) * s + x->oy;
        float m = CUI_MIN(g->hw, g->hh);
        g->rr.tl = CUI_MIN(d->radius.tl * s, m); g->rr.tr = CUI_MIN(d->radius.tr * s, m);
        g->rr.br = CUI_MIN(d->radius.br * s, m); g->rr.bl = CUI_MIN(d->radius.bl * s, m);
    }
    g->c = cui__xa(g->c, x->alpha);
    g->fl = cui__clampf(d->floor, 0, 1);
    cui__set_texture(ui, 0);
    return true;
}

/**
 * @brief 写一个抖动顶点：像素位置换成网格 UV 并带上裁剪形状。
 *
 * @param v 目标顶点槽位，非空，须已清零
 * @param g `cui__dither_setup` 填好的共享参数，借用，非空
 * @param px 横坐标，像素
 * @param py 纵坐标，像素
 * @param density 阈值字节 0..255，写入 `color.a` 供渲染器比较
 *
 * @note `u`/`v` 是相对网格原点的格子计数加相位，渲染器据此
 * 查 8x8 Bayer 表，故相位变化等价于平移图案
 * @note `border` 字段承载 floor，圆角与半尺寸用于把点裁进形状
 */
static void cui__dither_vert(cui_vertex *v, const cui__dither_px *g, float px, float py, int density) {
    v->x = px; v->y = py;
    v->u = (px - g->gx) / g->cell + g->phx; v->v = (py - g->gy) / g->cell + g->phy;
    v->lx = px - g->cx; v->ly = py - g->cy; v->hw = g->hw; v->hh = g->hh;
    v->r_tl = g->rr.tl; v->r_tr = g->rr.tr; v->r_br = g->rr.br; v->r_bl = g->rr.bl;
    v->border = g->fl;
    v->mode = CUI_SHADE_DITHER;
    v->color = cui__rgba(255, 255, 255, density);
    v->border_color = g->c;
}

/**
 * @brief 把 0..1 的密度量化成 0..255 的阈值字节。
 *
 * @param density 密度，0..1；超界先被夹取到闭区间
 *
 * @return 四舍五入后的整数，0..255，可直接与 Bayer 阈值比较
 */
static int cui__dither_byte(float density) { return (int)(cui__clampf(density, 0, 1) * 255.0f + 0.5f); }

/**
 * @brief 提交逐顶点带密度的抖动网格。
 *
 * @param ui 上下文，非空
 * @param d 抖动描述，借用，非空
 * @param src 顶点数组：逻辑点加密度，借用，长度不少于 nv
 * @param nv 顶点数；<=0 时返回
 * @param idx 索引数组，相对 `src`，借用，长度不少于 ni
 * @param ni 索引数；<=0 时返回，应为 3 的倍数
 *
 * @note 依赖 `cui__dither_setup` 成功；失败时不写顶点，
 * 当前纹理也不切换，调用方无需回滚
 * @note 密度在顶点间线性插值，故一条渐变带只需少量四边形
 */
void cui__draw_dither_mesh(cui_ctx *ui, const cui__dither *d, const cui__dvert *src, int nv, const uint32_t *idx, int ni) {
    cui__dither_px g;
    cui_xform x;
    if (nv <= 0 || ni <= 0 || !cui__dither_setup(ui, d, &g, &x)) return;
    float s = ui->scale * x.scale;
    uint32_t base;
    cui_vertex *v = cui__reserve(ui, nv, ni, &base);
    for (int i = 0; i < nv; i++) cui__dither_vert(&v[i], &g, src[i].x * s + x.ox, src[i].y * s + x.oy, cui__dither_byte(src[i].density));
    uint32_t *ix = cui__idx(ui, ni);
    for (int i = 0; i < ni; i++) ix[i] = base + idx[i];
}

/**
 * @brief 按逐格密度表绘制单元格，同一行连续等值格合并。
 *
 * 先扫一遍数出非零段数以精确预留顶点，再扫第二遍写入，
 * 避免边写边扩容导致顶点指针失效。
 *
 * @param ui 上下文，非空
 * @param d 抖动描述，借用，非空
 * @param i0 起始列号，网格单位，可为负
 * @param j0 起始行号，网格单位，可为负
 * @param cols 列数；<=0 时返回
 * @param rows 行数；<=0 时返回
 * @param density 行优先密度表，长度 cols*rows，借用
 *
 * @note 全为 0 时连顶点都不预留，直接返回
 * @note 单元格在任意缩放下都是网格的精确正方形
 */
void cui__draw_dither_cells(cui_ctx *ui, const cui__dither *d, int i0, int j0, int cols, int rows, const float *density) {
    cui__dither_px g;
    cui_xform x;
    if (cols <= 0 || rows <= 0 || !cui__dither_setup(ui, d, &g, &x)) return;
    /* 一行中密度相同的连续单元格合成一个四边形：先计数，再发出 */
    int quads = 0;
    for (int j = 0; j < rows; j++)
        for (int i = 0; i < cols;) {
            int a = cui__dither_byte(density[j * cols + i]), e = i + 1;
            while (e < cols && cui__dither_byte(density[j * cols + e]) == a) e++;
            quads += a > 0;
            i = e;
        }
    if (!quads) return;
    uint32_t base;
    cui_vertex *v = cui__reserve(ui, quads * 4, quads * 6, &base);
    uint32_t *ix = cui__idx(ui, quads * 6);
    int q = 0;
    for (int j = 0; j < rows; j++) {
        float y0 = g.gy + (float)(j0 + j) * g.cell, y1 = y0 + g.cell;
        for (int i = 0; i < cols;) {
            int a = cui__dither_byte(density[j * cols + i]), e = i + 1;
            while (e < cols && cui__dither_byte(density[j * cols + e]) == a) e++;
            if (a > 0) {
                float x0 = g.gx + (float)(i0 + i) * g.cell, x1 = g.gx + (float)(i0 + e) * g.cell;
                cui__dither_vert(&v[q * 4 + 0], &g, x0, y0, a);
                cui__dither_vert(&v[q * 4 + 1], &g, x1, y0, a);
                cui__dither_vert(&v[q * 4 + 2], &g, x1, y1, a);
                cui__dither_vert(&v[q * 4 + 3], &g, x0, y1, a);
                uint32_t b = base + (uint32_t)(q * 4);
                ix[q * 6 + 0] = b; ix[q * 6 + 1] = b + 1; ix[q * 6 + 2] = b + 2;
                ix[q * 6 + 3] = b; ix[q * 6 + 4] = b + 2; ix[q * 6 + 5] = b + 3;
                q++;
            }
            i = e;
        }
    }
}

/**
 * @brief 画密度从 d0 线性变到 d1 的抖动矩形。
 *
 * 只是四个顶点的网格特例，索引固定为两个三角形。
 *
 * @param ui 上下文，非空
 * @param d 抖动描述，借用，非空
 * @param r 矩形，逻辑点；宽或高非正时返回
 * @param d0 首端密度 0..1
 * @param d1 末端密度 0..1；d0 与 d1 同时 <=0 时返回
 * @param vertical true 时密度自上而下变化，false 时自左向右
 *
 * @note 顶点顺序保证两个三角形同向，背面剔除的后端不漏画
 * @note 只画一层，斜向渐变请改用网格版本
 */
void cui__draw_dither_rect(cui_ctx *ui, const cui__dither *d, cui_rect r, float d0, float d1, bool vertical) {
    if (r.w <= 0 || r.h <= 0 || (d0 <= 0 && d1 <= 0)) return;
    cui__dvert v[4] = { { r.x, r.y, d0 }, { r.x + r.w, r.y, vertical ? d0 : d1 },
                        { r.x + r.w, r.y + r.h, d1 }, { r.x, r.y + r.h, vertical ? d1 : d0 } };
    static const uint32_t idx[6] = { 0, 1, 2, 0, 2, 3 };
    cui__draw_dither_mesh(ui, d, v, 4, idx, 6);
}

/**
 * @brief 按锚点绘制单行文本，x 为左、中或右边缘，y 为中线。
 *
 * 锚点先换算成左上角：居中去半个宽度、右对齐去整个宽度；
 * 纵向用行高与字体中心偏移折算中线，再交给
 * `cui__draw_text_line` 输出字形四边形。
 *
 * @param ui 上下文，非空
 * @param font 字体句柄
 * @param size 字号，逻辑点
 * @param x 锚点横坐标，逻辑点
 * @param y 垂直中线，逻辑点
 * @param anchor 对齐方式：左、中、右
 * @param color 颜色，可为主题 token
 * @param s 以 NUL 结尾的单行字符串，借用，非空
 * @param tab 是否启用等宽数字，影响宽度测量与字形选择
 *
 * @note 不做裁剪、换行或省略推导；超宽请用带省略号的变体
 * @note 宽度与行高各算一次，二者必须用同一字号才对齐
 */
void cui__draw_text_at(cui_ctx *ui, cui_font font, float size, float x, float y, cui__text_anchor anchor, cui_color color, const char *s, bool tab) {
    float w = cui__text_width(ui, font, size, s, -1, tab);
    float fh = cui__font_line_height(ui, font, size);
    float tx = anchor == CUI__AT_CENTER ? x - w * 0.5f : anchor == CUI__AT_RIGHT ? x - w : x;
    cui__draw_text_line(ui, font, size, tx, y - fh * 0.5f + cui__text_center_offset(ui,font,size,s,-1), color, s, -1, tab);
}
