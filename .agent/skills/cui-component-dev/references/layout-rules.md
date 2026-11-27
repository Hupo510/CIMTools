# 布局规则与尺寸推导

理解这一页，能解释 90% 的"位置不对/尺寸不对"。CUI 的布局是**单遍自顶向下 +
两遍测量**的混合体，没有约束求解，规则不多但都很硬。

## 1. 五趟

`cui__layout`（`cui_layout.c:1363`）：

| 趟 | 函数 | 做什么 |
|---|---|---|
| 0 | `cui__resolve_direction` | 解析 `AUTO` 方向，写 `rtl`；非文本节点的 `text_align` 换算成 `justify` |
| 1 | `cui__measure_w` | 自底向上算 `pref_w` / `minc_w` / `cmin_w`（内容宽） |
| 2 | `cui__resolve_w` | 自顶向下分配宽度，写 `rect.w`；网格算列数 |
| 3 | `cui__measure_h` | 自底向上算 `pref_h` / `minc_h`（此时宽度已定，可算折行） |
| 4 | `cui__resolve_h` | 自顶向下分配高度，写 `rect.h` |
| 5 | `cui__place` | 定位 `rect.x/y`、累计 `content_w/h`、回写滚动状态、RTL 镜像 |

根节点特殊：`rect.w = ui->vw`、`rect.h = ui->vh`，`dir = COLUMN`，带 `CLIP`。
所以任何"撑出窗口"的问题，都是根的子节点不愿缩小。

## 2. 尺寸类型的真实语义

| 类型 | 测量（pref） | 分配（rect） |
|---|---|---|
| `CUI_FIXED` (`CUI_PX`) | 值本身 | 值本身；不参与收缩 |
| `CUI_PERCENT` (`CUI_PCT`) | 0（父内容尺寸未知） | `inner * p / 100`；不参与收缩 |
| `CUI_FIT` | 由内容算 | 内容首选尺寸 |
| `CUI_GROW` (`CUI_FILL`/`CUI_GROW`) | 0，只累计权重 | 按权重分剩余空间，**触底/触顶即冻结** |

`cui__distribute`（`cui_layout.c:684`）的核心逻辑：

```
avail = inner - gaps
1) 非 GROW 子项：直接取值（clamp 到 min/max），used += v
2) remaining = max(0, avail - used)          ← 注意：不足时按 0 处理
3) 按权重把 remaining 分给 GROW 子项；
   若分配值 < mn 或 > mx，就夹到边界并"冻结"，把剩余额度再分给别人（最多 6 轮）
   mn = max(minc_h, min_h)                   ← 关键
4) 仍然 free_space < 0 且 can_shrink：
   把非 FIXED/PERCENT 的子项按比例压向 mn（最多 3 轮）
```

由此得到几条必须记住的推论：

- **`CUI_FILL` 的下限是 `max(minc, min)`**。父容器空间不够时，它不会缩到 0，
  而是保持"最小内容尺寸"——这就是撑高/溢出的来源。
- **固定与百分比尺寸永不收缩**，所以 `CUI_PX(216)` 的侧栏在 200 宽的窗口里
  就是会溢出。
- **滚动轴不收缩**：`cui__resolve_w` 里 `can_shrink = !(SCROLL_X)`；
  滚动列子项取自然高（`cui__resolve_h` 的 `sy` 分支）。这是滚动能工作的前提。

## 3. 最小内容尺寸 `minc_h` 怎么来的

`cui__measure_h`（`cui_layout.c:865`）：

```
TEXT 节点      : pref = minc = 行距高 × 行数
COLUMN         : pref = Σ 子 pref + gaps；minc = Σ 子 minc + gaps
ROW            : pref = max(子 pref)；    minc = max(子 minc)
GRID/折行      : 按行取最高后累加
再各自 + pad[0] + pad[2]
若节点是 SCROLL_Y：minc = pad[0] + pad[2]      ← 只剩内边距
若 h 是 FIXED   ：pref = minc = 固定值
最后 clamp 到 [min_h, max_h]
```

最后那条 `SCROLL_Y → minc = padding` 是"滚动区能救命"的全部原因：
它把子树对外的"最小高度要求"抹掉，祖先因此能老实等于窗口高。

## 4. 对齐

`cui__eff_align`（`cui_layout.c:512`）：

```
父 align == 0 时：ROW → CENTER，STACK → START，其余（COLUMN/GRID）→ STRETCH
子 self_align == 0        → 继承父
子 self_align == NOSTRETCH → 继承，但把 STRETCH 降级为 START
子 self_align != 0        → 用它
```

要点：
- **列默认拉伸子项宽度**，行默认把子项垂直居中（不是拉伸）。
  想让行里的子项撑满高度，要显式 `self_align = CUI_ALIGN_STRETCH`。
- `justify` 只在**有剩余空间**时生效（`free_space > 0`），空间不足时被忽略。
- 交叉轴尺寸来自 `rect.w/h`，不是 `pref`；所以 `FILL` 子项在 `justify` 之前就已定尺。

## 5. 滚动区

`cui__scroll_begin_ex`（`cui_widgets.c:1203`）每帧：

1. 从 `cui_scroll_state`（上一帧布局写的 `content_h/view_h`）算 `max_y`；
2. 若指针在区域内且本帧有滚轮，`ty -= dy * 44`；
3. 拖动内置滚动条（命中区是右缘 12 点宽，`CUI__BAR_ZONE`）；
4. `ty` 夹到 `[0, max_y]`，`y` 用 0.14s 指数逼近；
5. 可见度 `bar_t`：滚动后 0.9 秒内为 1，否则淡出（0.12s 进 / 0.3s 出），并
   `cui__wakeup_after` 安排一次唤醒；
6. 建节点，置 `SCROLL_Y`（+`SCROLL_X`），写 `scroll_x/scroll_y`（按 `ui->scale` 取整）。

第 5 步的 6 点、8 点、3 点这些数字就是内置滚动条的几何（`cui__paint_scrollbars`
`cui_widgets.c:1268`）：

```
thumb_h = max(28, view_h * view_h / content_h)
track   = view_h - thumb_h - 6
y       = rect.y + 3 + (scroll_y / max_y) * track
w       = hover||drag ? 8 : 6
x       = rect.x + rect.w - w - 3          ← 距右缘 3 点，向内占 6~9 点
颜色    = FOREGROUND @ (hover ? 0.38 : 0.26) * bar_t
```

`cui_scroll_opts` 没有任何样式字段，**这根条子关不掉也移不动**。窄组件要么
把滚动区加宽把它推出裁剪框（本例 +6），要么接受它压内容。完整做法见
`patterns.md` 第 7 节。

`cui_scroll_to` 只写 `ty`，钳制在下一帧的 begin 里做，且用的是**上一帧**的
`content_h`。所以：
- 首帧调用会被当成 0（`content_h` 还是 0）；
- 脚本化滚动要在第 2 帧之后设；
- 直接把 `ty` 设成 `1e9` 是安全的，会被夹到 `max_y`。

## 6. 绝对定位与浮动

| 方式 | 参与父布局 | 坐标参照 | 裁剪 | 用途 |
|---|---|---|---|---|
| `cui__absolute` | 否（走 `abs_*` 链） | 父节点内容盒 `(fx, fy)` | 受父级 clip | 滑动高亮、拖拽条、贴边滚动条 |
| `cui__float_begin` | 否（独立测量定位） | `anchor` 节点或视口 + `placement` | 不受祖先 clip | 菜单、气泡、对话框 |

`cui__absolute` 仍是父的子节点，所以 `parent` 链、方向继承、clip 都正常；
`abs_anchor` 可以指向任意节点，让子元素跟随锚点（`cui_nav_item_ex` 的高亮）。
`OVERLAY` 让它排在流式子节点之后绘制并命中，这是"浮在内容上"的正解。

## 7. 案例：窗口变矮，底部被切

**现象**：窗口 420 高，侧栏 `CUI_FILL` 却量出 505.5，滚到底也看不到最后一项。

**诊断打印**（一次性插在测试的 frame 里，查完删）：

```
DBG vw=1040.0 vh=420.0 scale=1.00
    panel_rect=(0,0 73x505.5) content_h=1362 view_h=489.5
```

**推导**：

```
右栏内容自然高 ≈ 505
→ 右栏 minc_h = 505
→ 外层行（h = FILL）在根里分高度：avail = 420 < 505
   distribute 把 remaining 当 0，GROW 子项被夹到 mn = max(minc_h, min_h) = 505
→ 行高 505 → 侧栏 h=FILL 跟着 505
→ 超出 420 的 85 点永远在窗口外，滚动区的 view_h 只有 489.5
```

**两个修法，缺一不可**：

1. **调用方**：给右栏套 `cui_scroll`。滚动区 `minc_h = padding`，行不再被撑高。
   ```c
   cui_scroll(ui, .width = CUI_FILL, .height = CUI_FILL, .pad = 0) {
       cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .pad = 28, .gap = 14) { ... }
   }
   ```
2. **组件自保**：外层行 `max_h = ui->vh`，宿主的其他错误不会再让侧栏超过视口。
   ```c
   if (ui->vh > 0 && rn->max_h > ui->vh) rn->max_h = ui->vh;
   ```

修后：窗口 420，最后一条文字落在 y=394..403，完整可见。

## 8. 布局调试清单

按顺序做，通常 2~3 步就能定位：

1. **打印矩形**：`cui__prev_rect(ui, id)`（构建期）或临时在 paint 里打 `n->rect`。
   同时打 `ui->vw/vh` 与 `content_h/view_h`。
2. **判断是"谁太大"**：比较 `rect.h` 与 `minc_h`。相等 → 被最小内容顶住了；
   大于 `minc_h` → 是分配问题（`FILL` 权重、`justify`）。
3. **往上找撑高源**：从出问题的节点沿 `parent` 链向上，找第一个 `minc_h`
   超过视口的祖先。改它的子结构（套滚动区）或加 `max_h`。
4. **确认没有 `FIXED` 参与收缩**：固定宽度在窄容器里不缩，是横向溢出的常见原因。
5. **确认 `pad` 顺序**：`pad[0..3] = 上右下左`。写成 CSS 顺序会导致左右/上下互换，
   表现是"内容偏了一点"。
6. **确认没有漏 `cui__close`**：漏关会把后续兄弟建成子节点，布局整体错位。
