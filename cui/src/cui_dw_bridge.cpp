/* 独立实现，未复制 Skia 代码。借鉴其 DirectWrite -> RGB 覆盖率 -> 图集流程。 */
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
/* IDWriteGeometrySink 继承自 ID2D1SimplifiedGeometrySink，必须先把 D2D 的
 * 类型定义引进来；这里只用类型，不创建任何 D2D 对象，因此无需链接 d2d1.lib。 */
#include <d2d1.h>
#include <dwrite_2.h>
#include <new>
#include <cstdlib>
#include <cmath>
#include <cwchar>
#include <cstring>
#include "cui_dw_bridge.h"

/* 每个字体持有自己的引用；DWRITE_FACTORY_TYPE_SHARED 由系统共享底层资源。 */
struct cui_dw_font {
    IDWriteFactory *factory = nullptr;
    IDWriteFontFace *face = nullptr;
    IDWriteFontFace1 *face1 = nullptr;
    IDWriteRenderingParams *params = nullptr;
    IDWriteFontFileLoader *loader = nullptr;
    bool registered = false;
    float upem = 1;
    /* 系统字体族名与字重：cui_dw_line_metrics 需要用它们重建 TextFormat。
     * 文件字体与内存字体没有族名，保留空串，此时 line metrics 返回 0。 */
    wchar_t family[64] = {};
    int weight = 400;
    /* 固定容量直接映射缓存：碰撞仅影响命中率，不会无限保留中文字符。 */
    struct IndexEntry { uint32_t key = 0; UINT16 value = 0; } indices[256];
    struct AdvanceEntry { uint32_t key = 0; float value = 0; } advances[256];
    struct KernEntry { uint32_t key = 0; float value = 0; bool valid = false; } kern[256];
};

/* 释放半初始化对象也安全，避免异常路径泄漏 COM 引用。 */
void cui_dw_close(cui_dw_font *f) {
    if (!f) return;
    if (f->params) f->params->Release();
    if (f->face1) f->face1->Release();
    if (f->face) f->face->Release();
    if (f->registered) f->factory->UnregisterFontFileLoader(f->loader);
    if (f->loader) f->loader->Release();
    if (f->factory) f->factory->Release();
    delete f;
}

/* 读取 OpenType 有符号大端整数，避免把负 descent 当作无符号数。 */
static int table_short(const unsigned char *p) {
    unsigned v=(static_cast<unsigned>(p[0])<<8)|p[1];
    return v>=32768 ? static_cast<int>(v)-65536 : static_cast<int>(v);
}

/* 读取 OpenType 无符号大端整数。OS/2 的 winAscent / winDescent 是无符号量，
 * 用 table_short 会把大于 32767 的设计单位读成负数。 */
static unsigned table_ushort(const unsigned char *p) {
    return (static_cast<unsigned>(p[0]) << 8) | p[1];
}

/* 读 OS/2 表的 typo / win 两组行度量。
 *
 * DWRITE_FONT_METRICS 只暴露 hhea 一组（ascent / descent / lineGap），但
 * 排版意图往往写在 OS/2：typo 三值描述设计者希望的行框，win 两值是
 * Windows 的裁剪界。CJK 字体的 hhea 常被拉到能容纳全部字形，直接用会
 * 带来多余行距；typo 更接近正文观感。只在字体加载期读一次，不进热路径。
 *
 * @param f   已创建的字体，`face` 必须非空
 * @param out 度量输出；写入 typo_* / win_* 与 has_typo
 * @note 表不存在或长度不足 78 字节时什么都不写，has_typo 保持 0
 */
static void os2_metrics(cui_dw_font *f, cui_dw_metrics *out) {
    const void *data = nullptr; void *context = nullptr; UINT32 bytes = 0; BOOL exists = FALSE;
    if (FAILED(f->face->TryGetFontTable(DWRITE_MAKE_OPENTYPE_TAG('O','S','/','2'),
                                        &data, &bytes, &context, &exists)) || !exists) return;
    if (data && bytes >= 78) {
        auto p = static_cast<const unsigned char *>(data);
        out->typo_ascent  = table_short(p + 68) / f->upem;
        out->typo_descent = -table_short(p + 70) / f->upem;
        out->typo_gap     = table_short(p + 72) / f->upem;
        out->win_ascent   = table_ushort(p + 74) / f->upem;
        out->win_descent  = table_ushort(p + 76) / f->upem;
        /* 两者同为正才算有效：部分旧字体把 typo 三值全填 0。 */
        out->has_typo = (out->typo_ascent > 0 && out->typo_descent > 0) ? 1u : 0u;
    }
    f->face->ReleaseFontTable(context);
}

/* 保留 DirectWrite 原始排版度量，并补齐字形框的水平界。
 *
 * 符号约定（实测确认，勿凭文档推断）：
 *   glyphBoxTop    是基线以上的高度，**正值**，如 Segoe UI 为 1.298em；
 *   glyphBoxBottom 是基线以下的深度，同样是**正值**，如 0.411em。
 * CUI 的 line box 依赖「top 为正、bottom 为负」这一对相反符号来求上下界，
 * 因此 bottom 在这里取反。改动这两个符号会直接改变所有行高，进而整页重排。 */
static void layout_metrics(cui_dw_font *f, cui_dw_metrics *out) {
    out->top = out->ascent;
    out->bottom = -out->descent;
    out->has_glyph_box = 0;
    if (f->face1) {
        DWRITE_FONT_METRICS1 m; f->face1->GetMetrics(&m);
        if (m.glyphBoxTop || m.glyphBoxBottom) {
            out->top         =  static_cast<float>(m.glyphBoxTop) / f->upem;
            out->bottom      = -static_cast<float>(m.glyphBoxBottom) / f->upem;
            out->glyph_left  =  static_cast<float>(m.glyphBoxLeft) / f->upem;
            out->glyph_right =  static_cast<float>(m.glyphBoxRight) / f->upem;
            out->has_glyph_box = 1;
        }
    } else {
        const void *data=nullptr; void *context=nullptr; UINT32 bytes=0; BOOL exists=FALSE;
        if (SUCCEEDED(f->face->TryGetFontTable(DWRITE_MAKE_OPENTYPE_TAG('h','e','a','d'),
                                              &data,&bytes,&context,&exists)) && exists) {
            if (data && bytes>=44) {
                auto p=static_cast<const unsigned char *>(data);
                out->top=table_short(p+42)/f->upem; out->bottom=-table_short(p+38)/f->upem;
            }
            f->face->ReleaseFontTable(context);
        }
    }
    os2_metrics(f, out);
}

/* 系统、文件、内存三条打开路径共用的度量填充入口。
 * 先按 hhea 填基础五项，再交给 layout_metrics 覆盖字形框并补 OS/2。 */
static void fill_metrics(cui_dw_font *f, const DWRITE_FONT_METRICS &m, cui_dw_metrics *out) {
    memset(out, 0, sizeof *out);
    f->upem = static_cast<float>(m.designUnitsPerEm);
    out->upem     = f->upem;
    out->ascent   =  m.ascent    / f->upem;
    out->descent  = -m.descent   / f->upem;
    out->gap      =  m.lineGap   / f->upem;
    out->cap      =  m.capHeight / f->upem;
    out->x_height =  m.xHeight   / f->upem;
    layout_metrics(f, out);
}
/* DirectWrite1 提供原生等宽标记；旧系统回退到 post.isFixedPitch。
   系统、文件和内存字体共用此入口，仅在字体注册时执行。 */
int cui_dw_is_monospace(cui_dw_font *f) {
    if (!f) return 0;
    if (f->face1) return f->face1->IsMonospacedFont()!=FALSE;
    const void *data=nullptr;void *context=nullptr;UINT32 bytes=0;BOOL exists=FALSE;
    int fixed=0;
    if (SUCCEEDED(f->face->TryGetFontTable(DWRITE_MAKE_OPENTYPE_TAG('p','o','s','t'),
                                          &data,&bytes,&context,&exists)) && exists) {
        if (data && bytes>=16) {
            const auto p=static_cast<const unsigned char *>(data)+12;
            fixed=(p[0]|p[1]|p[2]|p[3])!=0;
        }
        f->face->ReleaseFontTable(context);
    }
    return fixed;
}

/* 使用系统字体集合，避免复制整个中文 TTC，也不依赖字体文件的安装路径。 */
cui_dw_font *cui_dw_open(const char *name, int weight, cui_dw_metrics *out) {
    if (!name || !out || weight < 100 || weight > 900) return nullptr;
    wchar_t family[256];
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, name, -1, family, 256)) return nullptr;
    auto f = new (std::nothrow) cui_dw_font;
    if (!f) return nullptr;
    IDWriteFontCollection *collection = nullptr;
    IDWriteFontFamily *fam = nullptr;
    IDWriteFont *font = nullptr;
    UINT32 index = 0; BOOL exists = FALSE;
    HRESULT hr = DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                    reinterpret_cast<IUnknown **>(&f->factory));
    if (SUCCEEDED(hr)) hr = f->factory->GetSystemFontCollection(&collection);
    if (SUCCEEDED(hr)) hr = collection->FindFamilyName(family, &index, &exists);
    if (SUCCEEDED(hr) && !exists) hr = E_FAIL;
    if (SUCCEEDED(hr)) hr = collection->GetFontFamily(index, &fam);
    if (SUCCEEDED(hr)) hr = fam->GetFirstMatchingFont(static_cast<DWRITE_FONT_WEIGHT>(weight),
                          DWRITE_FONT_STRETCH_NORMAL, DWRITE_FONT_STYLE_NORMAL, &font);
    if (SUCCEEDED(hr)) hr = font->CreateFontFace(&f->face);
    if (SUCCEEDED(hr)) hr = f->factory->CreateRenderingParams(&f->params);
    if (font) font->Release();
    if (fam) fam->Release();
    if (collection) collection->Release();
    if (FAILED(hr)) { cui_dw_close(f); return nullptr; }
    f->face->QueryInterface(__uuidof(IDWriteFontFace1), reinterpret_cast<void **>(&f->face1));
    /* 记下族名与字重，line_metrics 要用它们重建 TextFormat。
     * 手工拷贝而非 wcsncpy_s：这里只需截断到 63 个码元，不引入额外头。 */
    for (int i = 0; i < 63 && family[i]; ++i) f->family[i] = family[i];
    f->family[63] = 0;
    f->weight = weight;
    DWRITE_FONT_METRICS m; f->face->GetMetrics(&m);
    if (m.designUnitsPerEm == 0) { cui_dw_close(f); return nullptr; }
    fill_metrics(f, m, out);
    return f;
}

/* 一个字体一个有界内存流，不写临时文件，不复制调用者已持有的字体字节。
 * loader/stream 使用同一引用计数，face 销毁后才注销，避免悬挂回调。 */
class MemoryFont final : public IDWriteFontFileLoader, public IDWriteFontFileStream {
    LONG refs = 1;
    const unsigned char *bytes;
    UINT64 length;
public:
    /* 保存借用缓冲区；缓冲区所有权由 CUI 的 copy/owned 规则管理。 */
    MemoryFont(const void *data, size_t size) : bytes(static_cast<const unsigned char *>(data)), length(size) {}
    /* 多接口使用 loader 作为统一的 IUnknown 身份。 */
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void **out) override {
        if (!out) return E_POINTER;
        *out = nullptr;
        if (iid == __uuidof(IUnknown) || iid == __uuidof(IDWriteFontFileLoader))
            *out = static_cast<IDWriteFontFileLoader *>(this);
        else if (iid == __uuidof(IDWriteFontFileStream)) *out = static_cast<IDWriteFontFileStream *>(this);
        else return E_NOINTERFACE;
        AddRef(); return S_OK;
    }
    /* COM 在不同线程释放缓存引用时也安全。 */
    ULONG STDMETHODCALLTYPE AddRef() override { return static_cast<ULONG>(InterlockedIncrement(&refs)); }
    /* 最后一个引用释放包装对象，不释放外部字体字节。 */
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG count = static_cast<ULONG>(InterlockedDecrement(&refs));
        if (!count) delete this;
        return count;
    }
    /* 独立 loader 只接受自身唯一的固定键，拒绝错误大小和未知键。 */
    HRESULT STDMETHODCALLTYPE CreateStreamFromKey(const void *key, UINT32 size, IDWriteFontFileStream **out) override {
        if (!out) return E_POINTER;
        *out = nullptr; UINT32 id = 0;
        if (!key || size != sizeof id) return E_INVALIDARG;
        std::memcpy(&id,key,sizeof id);
        if (id != 1) return E_INVALIDARG;
        *out = static_cast<IDWriteFontFileStream *>(this); AddRef(); return S_OK;
    }
    /* 减法形式的边界检查防止 offset + size 溢出。 */
    HRESULT STDMETHODCALLTYPE ReadFileFragment(const void **out, UINT64 offset, UINT64 size, void **context) override {
        if (!out || !context) return E_POINTER;
        *out = nullptr; *context = nullptr;
        if (offset > length || size > length-offset) return E_FAIL;
        *out = bytes + static_cast<size_t>(offset); return S_OK;
    }
    /* 字节直接来自借用缓冲区，不需要分片释放。 */
    void STDMETHODCALLTYPE ReleaseFileFragment(void *) override {}
    /* 向 DirectWrite 报告已验证的缓冲区长度。 */
    HRESULT STDMETHODCALLTYPE GetFileSize(UINT64 *out) override { if (!out) return E_POINTER; *out=length; return S_OK; }
    /* 内存字体没有文件修改时间，零时间戳即可。 */
    HRESULT STDMETHODCALLTYPE GetLastWriteTime(UINT64 *out) override { if (!out) return E_POINTER; *out=0; return S_OK; }
};

/* 使用 DirectWrite 验证 TTF/OTF/TTC，并沿用原 API 的集合中第一个字体。 */
static cui_dw_font *finish_file(cui_dw_font *f, IDWriteFontFile *file, cui_dw_metrics *out) {
    BOOL supported=FALSE; DWRITE_FONT_FILE_TYPE file_type; DWRITE_FONT_FACE_TYPE face_type; UINT32 count=0;
    HRESULT hr=file->Analyze(&supported,&file_type,&face_type,&count);
    if (SUCCEEDED(hr) && (!supported || !count)) hr=E_FAIL;
    if (SUCCEEDED(hr)) hr=f->factory->CreateFontFace(face_type,1,&file,0,DWRITE_FONT_SIMULATIONS_NONE,&f->face);
    file->Release();
    if (SUCCEEDED(hr)) hr=f->factory->CreateRenderingParams(&f->params);
    if (FAILED(hr)) { cui_dw_close(f); return nullptr; }
    f->face->QueryInterface(__uuidof(IDWriteFontFace1),reinterpret_cast<void **>(&f->face1));
    DWRITE_FONT_METRICS m; f->face->GetMetrics(&m);
    if (m.designUnitsPerEm == 0) { cui_dw_close(f); return nullptr; }
    fill_metrics(f,m,out);
    return f;
}

/* 自定义内存流兼容基础 DirectWrite API，不依赖 Windows 10 新增的 Factory5。 */
cui_dw_font *cui_dw_open_memory(const void *data,size_t size,cui_dw_metrics *out) {
    if (!data || size<12 || !out) return nullptr;
    auto f=new (std::nothrow) cui_dw_font;
    if (!f) return nullptr;
    HRESULT hr=DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED,__uuidof(IDWriteFactory),reinterpret_cast<IUnknown **>(&f->factory));
    if (SUCCEEDED(hr)) { f->loader=new (std::nothrow) MemoryFont(data,size); if (!f->loader) hr=E_OUTOFMEMORY; }
    if (SUCCEEDED(hr)) { hr=f->factory->RegisterFontFileLoader(f->loader); f->registered=SUCCEEDED(hr); }
    IDWriteFontFile *file=nullptr; UINT32 key=1;
    if (SUCCEEDED(hr)) hr=f->factory->CreateCustomFontFileReference(&key,sizeof key,f->loader,&file);
    if (FAILED(hr)) { cui_dw_close(f); return nullptr; }
    return finish_file(f,file,out);
}

/* 直接打开 UTF-8 路径对应的系统文件映射，避免整块复制大型 TTC。 */
cui_dw_font *cui_dw_open_file(const char *path,cui_dw_metrics *out) {
    if (!path || !out) return nullptr;
    int n=MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,path,-1,nullptr,0);
    if (!n) return nullptr;
    auto wide=new (std::nothrow) wchar_t[n];
    if (!wide) return nullptr;
    MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,path,-1,wide,n);
    /* 公开 CUI API 接受相对路径；DW 要求绝对路径，先规范化而不改变工作目录。 */
    DWORD capacity=GetFullPathNameW(wide,0,nullptr,nullptr);
    if (!capacity) { delete[] wide; return nullptr; }
    auto absolute=new (std::nothrow) wchar_t[capacity];
    if (!absolute) { delete[] wide; return nullptr; }
    DWORD used=GetFullPathNameW(wide,capacity,absolute,nullptr);
    delete[] wide;
    if (!used || used>=capacity) { delete[] absolute; return nullptr; }
    auto f=new (std::nothrow) cui_dw_font;
    if (!f) { delete[] absolute; return nullptr; }
    HRESULT hr=DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED,__uuidof(IDWriteFactory),reinterpret_cast<IUnknown **>(&f->factory));
    IDWriteFontFile *file=nullptr;
    if (SUCCEEDED(hr)) hr=f->factory->CreateFontFileReference(absolute,nullptr,&file);
    delete[] absolute;
    if (FAILED(hr)) { cui_dw_close(f); return nullptr; }
    return finish_file(f,file,out);
}

/* DirectWrite 原生支持非 BMP 字符，不把 UTF-16 代理项当成独立字符。 */
int cui_dw_index(cui_dw_font *f, uint32_t cp) {
    if (!f) return 0;
    auto &entry = f->indices[cp & 255];
    if (entry.key == cp + 1) return entry.value;
    UINT16 id = 0;
    if (FAILED(f->face->GetGlyphIndices(&cp, 1, &id))) return 0;
    entry.key = cp + 1; entry.value = id;
    return id;
}

/* 测量和栅格化使用同一字体；保留浮点自然宽度，避免累计取整误差。 */
float cui_dw_advance(cui_dw_font *f, int id) {
    if (!f) return 0;
    auto &entry = f->advances[id & 255];
    if (entry.key == static_cast<uint32_t>(id)+1) return entry.value;
    UINT16 gi = static_cast<UINT16>(id); DWRITE_GLYPH_METRICS m = {};
    if (FAILED(f->face->GetDesignGlyphMetrics(&gi, 1, &m))) return 0;
    entry.key = static_cast<uint32_t>(id)+1; entry.value = m.advanceWidth / f->upem;
    return entry.value;
}

/* 等宽模式由 CUI 调用端禁用 kerning。此接口不等同完整 HarfBuzz shaping。 */
float cui_dw_kern(cui_dw_font *f, int a, int b) {
    if (!f || !f->face1) return 0;
    uint32_t key = (static_cast<uint32_t>(a)<<16) | static_cast<uint32_t>(b);
    auto &entry = f->kern[((key>>16)*31 + key) & 255];
    if (entry.valid && entry.key == key) return entry.value;
    UINT16 ids[2] = {static_cast<UINT16>(a), static_cast<UINT16>(b)};
    INT32 values[2] = {};
    if (FAILED(f->face1->GetKerningPairAdjustments(2, ids, values))) return 0;
    entry.valid = true; entry.key = key; entry.value = values[0] / f->upem;
    return entry.value;
}

/* 与 Skia 一样读取 gasp v1 的对称平滑标志；没有表时按字号选择自然模式。 */
static DWRITE_RENDERING_MODE rendering_mode(cui_dw_font *f, float size) {
    const void *data = nullptr; UINT32 bytes = 0; void *context = nullptr; BOOL exists = FALSE;
    bool symmetric = size > 20;
    if (SUCCEEDED(f->face->TryGetFontTable(DWRITE_MAKE_OPENTYPE_TAG('g','a','s','p'),
                                         &data, &bytes, &context, &exists)) && exists) {
        const auto p = static_cast<const unsigned char *>(data);
        if (bytes >= 4 && ((p[0] << 8) | p[1]) >= 1) {
            unsigned count = (p[2] << 8) | p[3];
            for (unsigned i = 0; i < count && 8 + i * 4 <= bytes; ++i) {
                const auto q = p + 4 + i * 4;
                if (size <= ((q[0] << 8) | q[1])) { symmetric = (q[3] & 8) != 0; break; }
            }
        }
        f->face->ReleaseFontTable(context);
    }
    return symmetric ? DWRITE_RENDERING_MODE_NATURAL_SYMMETRIC : DWRITE_RENDERING_MODE_NATURAL;
}

/* 生成 3 通道掩码，大小受限；位图只在图集缓存未命中时分配。 */

/* ------------------------------------------------------------------------ */
/* 字形墨迹包围盒：走轮廓几何，不用 DWRITE_GLYPH_METRICS                      */
/* ------------------------------------------------------------------------ */

/* 为什么不用 DWRITE_GLYPH_METRICS 的 topSideBearing / verticalOriginY：
 * 那两个字段是**竖排**语义（相对竖排行顶），横排字形按它算出的下沿恒等于
 * 基线（实测所有字形 bottom 都是 0），上沿则偏差随字形而异。以 Lucide 的
 * X（U+E1B2）为例：这样算出的中心是 0.396em，而实际栅格化墨迹中心是
 * 0.54em，13px 下差 1.85px——正是"图标明显偏高"的来源。
 *
 * 轮廓几何与排版方向无关，是唯一可靠来源。GetGlyphRunOutline 走一次设计
 * 单位的路径，下面这个 sink 顺手记下包围盒；每个字形只算一次，结果进缓存。 */

/* 三次贝塞尔在单轴上的极值：端点 + 导数零点，避免用控制点凸包近似。 */
static void add_cubic_extent(float p0, float p1, float p2, float p3,
                             float *lo, float *hi) {
    auto eval = [&](float t) {
        float u = 1 - t;
        return u*u*u*p0 + 3*u*u*t*p1 + 3*u*t*t*p2 + t*t*t*p3;
    };
    /* 端点单独展开，不依赖 initializer_list 的 range-for：
     * 工程未包含 <initializer_list> 时，`for (float v : {p0, p3})` 会被
     * MSVC 判为非法（C3312 后级联一串语法错误）。 */
    if (p0 < *lo) *lo = p0;
    if (p0 > *hi) *hi = p0;
    if (p3 < *lo) *lo = p3;
    if (p3 > *hi) *hi = p3;
    /* u'(t)/3 = c + b t + a t²，其中 a = -p0+3p1-3p2+p3 等 */
    float a = -p0 + 3*p1 - 3*p2 + p3;
    float b = 2*(p0 - 2*p1 + p2);
    float c = p1 - p0;
    float roots[2]; int n = 0;
    if (std::fabs(a) < 1e-6f) {
        if (std::fabs(b) > 1e-6f) roots[n++] = -c / b;
    } else {
        float d = b*b - 4*a*c;
        if (d >= 0) {
            float sq = std::sqrt(d);
            roots[n++] = (-b + sq) / (2*a);
            roots[n++] = (-b - sq) / (2*a);
        }
    }
    for (int i = 0; i < n; ++i) {
        if (!(roots[i] > 0 && roots[i] < 1)) continue;
        float v = eval(roots[i]);
        if (v < *lo) *lo = v;
        if (v > *hi) *hi = v;
    }
}

/* 极简几何 sink：只为统计包围盒，不保存路径，也不做任何渲染。 */
struct InkSink final : IDWriteGeometrySink {
    LONG ref = 1;
    float minx = 1e30f, miny = 1e30f, maxx = -1e30f, maxy = -1e30f;
    D2D1_POINT_2F cur = {0, 0};

    void add(float x, float y) {
        if (x < minx) minx = x;
        if (x > maxx) maxx = x;
        if (y < miny) miny = y;
        if (y > maxy) maxy = y;
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void **obj) override {
        if (!obj) return E_POINTER;
        if (iid == __uuidof(IUnknown) || iid == __uuidof(IDWriteGeometrySink)) {
            *obj = static_cast<IDWriteGeometrySink *>(this);
            AddRef();
            return S_OK;
        }
        *obj = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override {
        return static_cast<ULONG>(InterlockedIncrement(&ref));
    }
    ULONG STDMETHODCALLTYPE Release() override {
        LONG left = InterlockedDecrement(&ref);
        if (!left) delete this;
        return static_cast<ULONG>(left);
    }
    void STDMETHODCALLTYPE SetFillMode(D2D1_FILL_MODE) override {}
    void STDMETHODCALLTYPE SetSegmentFlags(D2D1_PATH_SEGMENT) override {}
    void STDMETHODCALLTYPE BeginFigure(D2D1_POINT_2F p, D2D1_FIGURE_BEGIN) override {
        add(p.x, p.y);
        cur = p;
    }
    void STDMETHODCALLTYPE AddLines(const D2D1_POINT_2F *pts, UINT32 n) override {
        if (!pts) return;
        for (UINT32 i = 0; i < n; ++i) add(pts[i].x, pts[i].y);
        if (n) cur = pts[n - 1];
    }
    void STDMETHODCALLTYPE AddBeziers(const D2D1_BEZIER_SEGMENT *segs, UINT32 n) override {
        if (!segs) return;
        for (UINT32 i = 0; i < n; ++i) {
            const D2D1_BEZIER_SEGMENT &s = segs[i];
            add_cubic_extent(cur.x, s.point1.x, s.point2.x, s.point3.x, &minx, &maxx);
            add_cubic_extent(cur.y, s.point1.y, s.point2.y, s.point3.y, &miny, &maxy);
            cur = s.point3;
        }
    }
    void STDMETHODCALLTYPE EndFigure(D2D1_FIGURE_END) override {}
    HRESULT STDMETHODCALLTYPE Close() override { return S_OK; }
};

/* 单字形墨迹范围用于控件视觉居中，不能用整个字体的极限包围盒替代。
 * 返回值沿用"上负下正"的有符号约定：top 是墨迹上沿的 y（基线上方为负），
 * bottom 是下沿的 y（基线下方为正），两者相减即为墨迹高度。 */
int cui_dw_ink_bounds(cui_dw_font *f, int glyph, float *top, float *bottom) {
    if (!f || glyph <= 0 || f->upem <= 0) return 0;
    UINT16 index = static_cast<UINT16>(glyph);
    InkSink *sink = new (std::nothrow) InkSink();
    if (!sink) return 0;
    /* emSize 直接给 upem，得到的坐标就是设计单位；trueType 的 y 向下为正。 */
    HRESULT hr = f->face->GetGlyphRunOutline(f->upem, &index, nullptr, nullptr, 1,
                                             FALSE, FALSE, sink);
    int ok = 0;
    if (SUCCEEDED(hr) && sink->maxx >= sink->minx && sink->maxy >= sink->miny) {
        if (top) *top = sink->miny / f->upem;
        if (bottom) *bottom = sink->maxy / f->upem;
        ok = 1;
    }
    sink->Release();
    return ok;
}

/* 用系统排版器自己排一遍，取它算出的行基线。
 *
 * 手推的 ascent 只是「hhea 值 × 字号 + 1」，而系统排版还会叠加行距分配、
 * 网格拟合与 CJK 字体的额外行高，两者的差就是"算出来的居中与实际观感
 * 不一致"的来源。这个接口把真实基线暴露出来，供 --metrics 探针做对照。
 * 每次调用都会新建 TextFormat / TextLayout 对象，只用于诊断与验收。
 *
 * @param f        已打开的系统字体；族名为空（文件/内存字体）时返回 0
 * @param utf16    UTF-16 文本
 * @param units    UTF-16 码元数，必须 > 0
 * @param size     字号，逻辑点（DIP）
 * @param baseline 输出：行顶到基线的距离，可为 NULL
 * @param height   输出：行高，可为 NULL
 * @return 成功 1，失败 0
 * @note 不换行（NO_WRAP），宽度给足 1e6，确保单行结果
 */
int cui_dw_line_metrics(cui_dw_font *f, const void *utf16, int units, float size,
                        float *baseline, float *height) {
    if (!f || !f->factory || !utf16 || units <= 0 || size <= 0) return 0;
    if (!f->family[0]) return 0;
    IDWriteTextFormat *format = nullptr;
    IDWriteTextLayout *layout = nullptr;
    int ok = 0;
    HRESULT hr = f->factory->CreateTextFormat(f->family, nullptr,
        static_cast<DWRITE_FONT_WEIGHT>(f->weight), DWRITE_FONT_STYLE_NORMAL,
        DWRITE_FONT_STRETCH_NORMAL, size, L"zh-cn", &format);
    if (SUCCEEDED(hr)) {
        format->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        hr = f->factory->CreateTextLayout(static_cast<const WCHAR *>(utf16),
                                          static_cast<UINT32>(units), format,
                                          1.0e6f, size * 4.0f, &layout);
    }
    if (SUCCEEDED(hr)) {
        DWRITE_LINE_METRICS lm = {};
        UINT32 count = 0;
        if (SUCCEEDED(layout->GetLineMetrics(&lm, 1, &count)) && count > 0) {
            if (baseline) *baseline = lm.baseline;
            if (height)   *height   = lm.height;
            ok = 1;
        }
    }
    if (layout) layout->Release();
    if (format) format->Release();
    return ok;
}
static unsigned char *bitmap_impl(cui_dw_font *f, int id, float size, float shift,
                            int *x, int *y, int *w, int *h, bool icon) {
    *x = *y = *w = *h = 0;
    if (!f || !(size > 0) || size > 1024) return nullptr;
    UINT16 gi = static_cast<UINT16>(id); float advance = 0;
    DWRITE_GLYPH_OFFSET offset = {};
    DWRITE_GLYPH_RUN run = {f->face, size, 1, &gi, &advance, &offset, FALSE, 0};
    IDWriteGlyphRunAnalysis *analysis = nullptr;
    HRESULT hr = E_NOINTERFACE;
    bool grayscale = false;
    if (icon) {
        /* 图标直接请求 A8 抗锯齿：不经过 ClearType，也不受显示器 RGB/BGR 设置影
           响。关闭文字网格拟合，保持 Lucide 曲线和斜线的几何形状。仅图集未命中
           时调用。 */
        IDWriteFactory2 *factory2 = nullptr;
        if (SUCCEEDED(f->factory->QueryInterface(__uuidof(IDWriteFactory2),
                                                reinterpret_cast<void **>(&factory2)))) {
            hr = factory2->CreateGlyphRunAnalysis(&run, nullptr,
                DWRITE_RENDERING_MODE_NATURAL_SYMMETRIC, DWRITE_MEASURING_MODE_NATURAL,
                DWRITE_GRID_FIT_MODE_DISABLED, DWRITE_TEXT_ANTIALIAS_MODE_GRAYSCALE,
                shift, 0, &analysis);
            factory2->Release();
            grayscale = SUCCEEDED(hr);
        }
    }
    /* 旧系统缺少 DirectWrite2 时保留原有兼容路径；现代 Windows 图标使用原生
     * 灰度。 */
    if (!grayscale)
        hr = f->factory->CreateGlyphRunAnalysis(&run, 1, nullptr, rendering_mode(f, size),
                            DWRITE_MEASURING_MODE_NATURAL, shift, 0, &analysis);
    DWRITE_TEXTURE_TYPE texture = grayscale ? DWRITE_TEXTURE_ALIASED_1x1 : DWRITE_TEXTURE_CLEARTYPE_3x1;
    if (FAILED(hr)) return nullptr;
    RECT r = {};
    hr = analysis->GetAlphaTextureBounds(texture, &r);
    int width = r.right - r.left, height = r.bottom - r.top;
    unsigned char *bits = nullptr;
    if (SUCCEEDED(hr) && width > 0 && height > 0 && width <= 4094 && height <= 4094) {
        UINT32 n = static_cast<UINT32>(width * height * 3);
        bits = static_cast<unsigned char *>(std::malloc(n));
        if (bits && FAILED(analysis->CreateAlphaTexture(texture, &r, bits, grayscale ? n / 3 : n))) {
            std::free(bits); bits = nullptr;
        }
        if (bits && grayscale) {
            /* 在同一临时缓冲区倒序展开，复用现有图集接口，不增加分配或图集空
             * 间。 */
            for (UINT32 i = n / 3; i > 0; --i)
                bits[(i-1)*3] = bits[(i-1)*3+1] = bits[(i-1)*3+2] = bits[i-1];
        }
        if (bits && !grayscale && !icon) {
            float level = f->params->GetClearTypeLevel();
            auto geometry = f->params->GetPixelGeometry();
            if (geometry == DWRITE_PIXEL_GEOMETRY_FLAT) level = 0;
            for (UINT32 i = 0; i < n; i += 3) {
                /* 图集存原始覆盖率；颜色相关校正在合成时进行，避免字色复制缓
                 * 存。 */
                unsigned char rgb[3] = {bits[i], bits[i+1], bits[i+2]};
                float gray = (rgb[0] + rgb[1] + rgb[2]) / 3.0f;
                for (int c = 0; c < 3; ++c) {
                    int k = geometry == DWRITE_PIXEL_GEOMETRY_BGR ? 2-c : c;
                    bits[i+c] = static_cast<unsigned char>(gray + level * (rgb[k] - gray) + 0.5f);
                }
            }
        }
        if (bits) { *x = r.left; *y = r.top; *w = width; *h = height; }
    }
    analysis->Release();
    return bits;
}

/* 正文保持既有 ClearType 覆盖率和显示器参数。 */
unsigned char *cui_dw_bitmap(cui_dw_font *f, int id, float size, float shift,
                            int *x, int *y, int *w, int *h) {
    return bitmap_impl(f,id,size,shift,x,y,w,h,false);
}

/* 图标直接输出灰度覆盖率，不做文本 gamma 或对比度增强。 */
unsigned char *cui_dw_icon_bitmap(cui_dw_font *f, int id, float size, float shift,
                                 int *x, int *y, int *w, int *h) {
    return bitmap_impl(f,id,size,shift,x,y,w,h,true);
}

/* 与分配端配对，防止跨 CRT 堆释放。 */
void cui_dw_free_bitmap(unsigned char *p) { std::free(p); }

/* 转换编码颜色与线性光强；gamma=0 使用 sRGB 的分段传递函数。 */
static float to_linear(float x, float gamma) {
    return gamma > 0 ? std::pow(x,gamma) : x <= 0.04045f ? x/12.92f : std::pow((x+0.055f)/1.055f,2.4f);
}
/* 线性结果转回目标编码颜色。 */
static float from_linear(float x, float gamma) {
    return gamma > 0 ? std::pow(x,1/gamma) : x <= 0.0031308f ? 12.92f*x : 1.055f*std::pow(x,1/2.4f)-0.055f;
}

/* 一次初始化、之后不可变，多个软件渲染工作线程共享 2 KiB。 */
struct GammaTables {
    float gamma=0, contrast=0.5f;
    unsigned char values[8][256];
    GammaTables() {
        /* 与 Chromium 参数策略对齐：仅用户配置过主屏时采用 DWrite 参数。
         * 没有配置时用 sRGB / 0.5，而非 DWrite 不同的系统默认数值。 */
        DISPLAY_DEVICEW device={}; device.cb=sizeof(device);
        for (DWORD i=0;EnumDisplayDevicesW(nullptr,i,&device,0);++i) {
            if (!(device.StateFlags & DISPLAY_DEVICE_PRIMARY_DEVICE)) continue;
            const wchar_t *name=std::wcsrchr(device.DeviceName,L'\\');
            wchar_t path[256];
            swprintf_s(path,L"SOFTWARE\\Microsoft\\Avalon.Graphics\\%s",name ? name+1 : device.DeviceName);
            HKEY key=nullptr;
            if (RegOpenKeyExW(HKEY_CURRENT_USER,path,0,KEY_READ,&key)==ERROR_SUCCESS) {
                RegCloseKey(key);
                IDWriteFactory *factory=nullptr; IDWriteRenderingParams *params=nullptr;
                if (SUCCEEDED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED,__uuidof(IDWriteFactory),
                                                 reinterpret_cast<IUnknown **>(&factory)))) {
                    if (SUCCEEDED(factory->CreateRenderingParams(&params))) {
                        gamma=params->GetGamma(); contrast=params->GetEnhancedContrast();
                        if (gamma>=4) gamma=3.984375f;
                        if (contrast>1) contrast=1;
                        params->Release();
                    }
                    factory->Release();
                }
            }
            break;
        }
        /* 与 Skia 的缓存键精度一致：gamma 6 位小数、contrast 8 位。 */
        gamma=std::floor(gamma*64)/64;
        contrast=std::floor(contrast*255+0.5f)/255;
        /* 求理想线性混合结果，再反解普通 source-over 所需覆盖率。
         * 背景使用源颜色的感知反色估计；该近似与 Skia preblend 的设计一致。 */
        for (int c=0;c<8;++c) {
            /* 3 bit 亮度扩展至 8 bit，与 Skia CanonicalColor 一致。 */
            int canonical=(c<<5)|(c<<2)|(c>>1);
            float src=canonical/255.0f,dst=1-src,ls=to_linear(src,gamma),ld=to_linear(dst,gamma);
            for (int i=0;i<256;++i) {
                float a=i/255.0f;
                a+=contrast*ld*a*(1-a);
                float corrected=a;
                if (std::fabs(src-dst)>=1/256.0f)
                    corrected=(from_linear(ls*a+ld*(1-a),gamma)-dst)/(src-dst);
                if (corrected<0) corrected=0;
                if (corrected>1) corrected=1;
                values[c][i]=static_cast<unsigned char>(corrected*255+0.5f);
            }
            values[c][0]=0; values[c][255]=255;
        }
    }
};

/* C++ 静态局部初始化保证线程安全，避免每帧计算 pow 或分配 LUT。 */
const unsigned char *cui_dw_gamma_lut(float *gamma, float *contrast) {
    static const GammaTables tables;
    if (gamma) *gamma=tables.gamma;
    if (contrast) *contrast=tables.contrast;
    return &tables.values[0][0];
}
