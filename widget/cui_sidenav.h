/*
 * cui_sidenav —— 双形态侧边栏导航（企业微信风格）
 *
 * 一个导航栏有两种形态，宽度连续可变，右侧有一条拖拽条在两者之间切换：
 *
 *   展开态（CUI_SIDENAV_EXPANDED，默认 216 点宽）
 *
 *     ┌────────────────────────────────┐
 *     │  [icon]  长文本            ③  │  ← 行高 34、图标 16、徽标贴右缘
 *     └────────────────────────────────┘
 *
 *   折叠态（CUI_SIDENAV_COMPACT，默认 68 点宽）
 *
 *     ┌────────┐
 *     │  [icon]│  ← 方形瓦片 56×58：上图标、下短文本
 *     │  短文本 │     计数徽标压在图标右上角
 *     └────────┘
 *
 * 两态之间不是「二选一瞬切」，所有几何都是插值出来的：拖拽右缘时图标从
 * 左侧滑到顶部居中、宽文本向右淡出、短文本从下方淡入、徽标从行右缘平移到
 * 图标右上角。插值因子 t 由面板宽度线性映射后做 smoothstep，见
 * cui_sidenav_measure()——它是个不依赖上下文的纯函数，宿主和测试都能直接
 * 调用来预估尺寸。
 *
 * 与 cui_nav 的关系
 * -----------------
 * 外观、悬停/按下反馈、焦点环、键盘可达性都与 cui_nav 保持一致，区别只在
 * 于：cui_nav 是「一列入口」，尺寸由内容决定；本组件是「一块面板」，宽度
 * 由自己和拖拽条决定，并且多了一个折叠态。因此它没有沿用 cui_nav 的滑动
 * 高亮——两种形态下图标位置差得太多，滑动高亮反而显得嘈杂，选中项改为
 * 自己的圆角底（强调色 + 明暗两档透明度 12% / 30%，深色主题下才看得见）。
 *
 * 底部固定区
 * ----------
 * 条目可以标 `.bottom = true`，它会脱离滚动列表、钉在面板底部——「设置」
 * 「账户」这种永远压在最下面的入口就是这种。被固定的条目按数组顺序排成一
 * 组，组与上面的滚动列表之间有一条 1 点分隔线；**数组下标不变**，所以
 * `selected` 的语义、宿主的页面路由表都不用改。
 *
 * 没有 `.bottom` 条目时整块区域根本不存在（连分隔线都不建），布局与老版本
 * 逐像素一致。分组标题（CUI_SIDENAV_SECTION）不参与固定，永远跟着列表滚。
 *
 * 操作型条目
 * ----------
 * `.kind = CUI_SIDENAV_ACTION` 的条目可点，但**不会被选中**（设置这类入口
 * 打开的是浮层，不是页面），点击经 `opts->activated` 回报。它与 `.bottom`
 * 互不依赖：ACTION 也可以放在滚动列表里，普通 ITEM 也可以钉在底部。
 *
 * 滚动与滚动条
 * ------------
 * 条目总高超过面板时，面板内部滚动（滚轮），滚动条是自绘的一条 3 点宽细条，
 * 右缘与右侧分割线严丝合缝地贴着，落在面板右侧 6 点留白里，不压图标与徽标。
 * 不用 CUI 内置滚动条的原因见 .c 里 sn_paint_panel 的注释：内置那根固定在
 * 滚动区右缘内侧 3~9 点，在 68 点宽的折叠栏里正好压在图标和徽标上。
 * 细条只在滚动后 0.9 秒内淡入（沿用 CUI 的可见度），静态画面是干净的；
 * 代价是它不能被拖动——68 点宽的栏上给一条 3 点宽的条子留可拖命中带，
 * 会把瓦片右缘的点击抢走，不划算。
 *
 * 高度
 * ----
 * 面板高度跟随父节点（CUI_FILL），但会上限到视口高：宿主若把它放进一个比
 * 窗口还高的行里（兄弟节点内容溢出撑高是常见成因），侧栏跟着长高的那部分
 * 永远滚不到，表现为「窗口一变矮，列表底部就被切了」。
 *
 * 实现依赖 cui_internal.h
 * -----------------------
 * 组件的节点、交互、弹簧与焦点环走的是 CUI 内部接口（与 cui_nav 同一套），
 * 因为公开 API 里的 cui_canvas 只能给整块画布一个命中矩形，做不出一行一个
 * 可 Tab 的入口。所以本文件配套的 .c 必须与 CUI 源码一起编译（本项目就是
 * 这么做的），升级 CUI 时留意 cui_nav_item_ex 所在的内部接口是否变动。
 *
 * 标识与状态
 * ----------
 * 每个实例用一个字符串 id（opts.id，默认 "#cui_sidenav"）派生全部子 id：
 * 面板宽度弹簧、折叠/展开状态、每个条目的悬停与按下动画都挂在它的子 id 上。
 * 因此同一页面上放多个实例必须给不同 id，否则它们会共用同一份状态。
 */
#ifndef CUI_SIDENAV_H
#define CUI_SIDENAV_H

#include <cui/cui.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 两种形态。数值可直接存进 int，也可以按需强转。 */
typedef enum cui_sidenav_mode {
    CUI_SIDENAV_COMPACT = 0,   /* 折叠：方形瓦片，上图标下短文本 */
    CUI_SIDENAV_EXPANDED = 1   /* 展开：左图标、右长文本、行尾徽标 */
} cui_sidenav_mode;

/* 数组元素的类型。默认 0 = 普通条目，因此只写 .icon/.label 的初始化器
 * 就是一条普通入口；分组标题必须显式写 .kind = CUI_SIDENAV_SECTION。 */
typedef enum cui_sidenav_kind {
    CUI_SIDENAV_ITEM = 0,      /* 可点击的导航项：点击后写回 selected */
    CUI_SIDENAV_SECTION = 1,   /* 分组标题：展开态显示标题，折叠态退化成短分隔线 */
    CUI_SIDENAV_ACTION = 2     /* 可点击但**不参与选中**（设置这类入口打开的是
                                * 浮层而不是页面）：点击经 opts->activated 回报，
                                * selected 不动，也不画选中底 */
} cui_sidenav_kind;

/*
 * 一个条目。
 *
 * 文本有两份：label 是展开态的长文本，compact_label 是折叠态的短文本（企业
 * 微信里就是「智能助理 / 助理」「智能机器人 / 机器人」这种差别）。短文本留
 * NULL 时退回 label，但不建议——瓦片只有 56 点宽，长文本会被省略号截断。
 */
typedef struct cui_sidenav_entry {
    cui_sidenav_kind kind;      /* 默认 CUI_SIDENAV_ITEM */
    bool bottom;                /* true：钉在面板底部，不随列表滚动；分组标题忽略 */
    const char *icon;           /* Lucide 图标串（CUI_ICON_*）；分组标题忽略 */
    const char *label;          /* 展开态文本；分组标题即其标题文字 */
    const char *compact_label;  /* 折叠态短文本；NULL 表示复用 label */
    int badge;                  /* 计数徽标，<= 0 不显示；> 99 显示 "99+" */
} cui_sidenav_entry;

/*
 * 选项。全零即全部取默认值。
 *
 * mode 与 selected 都是「双向」指针：组件读它决定本帧的目标形态/选中项，
 * 用户拖拽或点击后又写回。传 NULL 表示不关心——此时组件用自己的内部状态，
 * 选中项的变化通过返回值告知（但拿不到具体索引，所以通常还是传指针）。
 */
typedef struct cui_sidenav_opts {
    int _;                      /* 具名参数宏的占位，永远不读 */
    const char *id;             /* 实例 id，默认 "#cui_sidenav"；多实例必须区分 */
    int *mode;                  /* CUI_SIDENAV_* 双向；NULL 用内部状态 */
    int *selected;              /* 选中项在 entries 中的下标，双向；-1 表示无选中 */
    int *activated;             /* 出参：本帧被点中的操作型条目下标（kind =
                                 * CUI_SIDENAV_ACTION），没点就是 -1。**不影响
                                 * selected**，宿主据此弹自己的浮层 */
    float compact_width;        /* 折叠宽度（点），默认 68 */
    float expanded_width;       /* 展开宽度（点），默认 216 */
    bool fixed_width;           /* true：不画拖拽条，宽度完全由 mode 决定 */
} cui_sidenav_opts;

/*
 * 画一帧侧边栏。返回 true 表示本帧发生了选中动作（点击或键盘 Enter /
 * 空格），新值已写进 *opts.selected——点已选中的那一项也会返回 true，宿主
 * 可以据此做「再次点击当前页」的响应（例如回到列表顶部）。
 *
 * 注意返回值只管「选中」；形态变化请自行比较 *opts.mode。组件在拖拽过程中
 * 一旦跨过阈值就会立即把新形态写回，宿主可以据此立刻切换右侧内容。
 * 操作型条目（CUI_SIDENAV_ACTION）被点亮时 selected 不变，激活的下标从
 * opts->activated 取。
 *
 * 布局行为：自身是「面板 + 拖拽条」的**叠层**，高度撑满父容器（FILL），
 * 总宽度就等于面板宽（compact_width / expanded_width）——拖拽条压在面板
 * 自己的右缘留白里，不额外占宽度，右边的控件可以紧贴分隔线。条目超出高度
 * 时面板内部滚动，滚轮与滚动条都由 CUI 的滚动区域负责；标了 .bottom 的
 * 条目不吃这套滚动，永远贴在面板底部。
 *
 * 浮层锚点：画完之后 `ui->last_id` 指向最后一个条目（若本实例有条目被激活
 * 过，则是那一条）。所以宿主可以紧接着调用 `cui_popover(...)`，浮层就会
 * 贴在侧栏那个条目旁边——这正是 `cui_popover` 「锚定上一个组件」的约定。
 */
bool cui_sidenav_ex(cui_ctx *ui, const cui_sidenav_entry *entries, int count,
                    const cui_sidenav_opts *opts);

/* ------------------------------------------------------------------------ */
/* 纯函数：几何与文本，供宿主与测试复用                                        */
/* ------------------------------------------------------------------------ */

/*
 * 由面板宽度推出的各项度量。
 *
 * t 是 0（完全折叠）到 1（完全展开）的插值因子，已经过 smoothstep 平滑，
 * 拖拽时用它驱动图标滑动、文本淡入淡出；其余字段都是 t 的线性插值结果。
 * 所有字号都是「逻辑点基准值」，实现里还要再乘一次用户的文本缩放
 * （cui__fs），宿主若要自己排版请照做。
 */
typedef struct cui_sidenav_metrics {
    float t;                    /* 0..1，已平滑的插值因子 */
    float item_h;               /* 条目高度：折叠 58 → 展开 34 */
    float icon_size;            /* 图标边长：折叠 22 → 展开 16 */
    float wide_text;            /* 展开态文本字号（基准 13） */
    float short_text;           /* 折叠态文本字号（基准 10.5） */
    float item_gap;             /* 条目之间的间距：折叠 6 → 展开 2 */
    float section_h;            /* 分组标题高度：折叠 18 → 展开 34 */
    float radius;               /* 条目圆角：折叠 12 → 展开 8 */
    float badge_h;              /* 徽标高度：折叠 15 → 展开 16 */
} cui_sidenav_metrics;

/* 按面板宽度算度量。宽度在两极之外会被夹住；三个参数单位都是逻辑点。 */
cui_sidenav_metrics cui_sidenav_measure(float width, float compact_width,
                                        float expanded_width);

/*
 * 把连续宽度量化成形态，带滞回（默认 8% 带宽），避免指针在阈值上抖动时
 * 形态来回跳。current_mode 传当前形态，返回值是应该采用的形态。
 *
 * 判定点落在两极的正中间（默认 68/216 → 142 点），滞回带两侧各 5.92 点：
 * 折叠态要拖过 147.9 才展开，展开态要缩到 136.1 以下才折叠。
 */
int cui_sidenav_mode_for_width(float width, float compact_width,
                               float expanded_width, int current_mode);

/*
 * 把计数写成徽标文本：0 或负数得到空串，1..99 是十进制，100 以上统一
 * "99+"。返回写入的字节数（不含结尾的 0）；buf 太小时按容量截断。
 */
int cui_sidenav_badge_text(char *buf, size_t cap, int badge);

/*
 * 当前面板宽度（逻辑点）。也就是组件占用的总宽度（不含任何额外边带）。
 *
 * 宽度是动画值，拖拽与折叠/展开过程中每帧都不同；宿主若要在侧栏上叠
 * 覆盖层（比如贴合右缘的分隔条），可以读它。实例还没画过时返回 0。
 * `id` 为 NULL 时读默认实例。
 */
float cui_sidenav_width(cui_ctx *ui, const char *id);

/* 具名参数入口：cui_sidenav(ui, entries, count, .mode = &m, .selected = &s) */
#define cui_sidenav(ui, entries, count, ...)                                  \
    cui_sidenav_ex((ui), (entries), (count),                                  \
                   CUI__OPTS(cui_sidenav_opts, __VA_ARGS__))

#ifdef __cplusplus
}
#endif

#endif /* CUI_SIDENAV_H */
