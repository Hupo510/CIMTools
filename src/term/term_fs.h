/* ============================================================================
 *  term_fs.h —— Lua 终端的"虚拟工作目录"与文件操作
 * ----------------------------------------------------------------------------
 *  终端里的 cd 只改这个模块里的一份字符串，**绝不调 _chdir / SetCurrentDirectory**。
 *  原因有两条：
 *
 *      ① 进程 cwd 是全程序共享的。终端里 cd 到别处，日志查看器的相对路径、
 *         脚本目录的解析、文件对话框的起始位置会一起跟着变——用户只是想在
 *         终端里看看文件，不该把整个程序的工作目录搬走。
 *      ② 进程 cwd 是唯一一份。两个终端标签同时开着，一个 cd 了，另一个也跟着
 *         变，这显然不是终端该有的行为。
 *
 *  所以每条终端自己持有一个 cwd 字符串，所有命令都走
 *  `term_fs_resolve(cwd, 用户输入, 绝对路径)` 再交给 Win32 的宽字符 API。
 *  路径对外一律 UTF-8（与脚本、日志、CUI 的文本一致），进 Win32 前转 UTF-16。
 *
 *  错误信息：每个可能失败的操作都收一个 (err, errcap)，失败时写一句中文原因
 *  （带系统错误号），调用方直接打到终端里给用户看。
 * ==========================================================================*/
#ifndef CIMTOOLS_TERM_FS_H
#define CIMTOOLS_TERM_FS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 路径缓冲的统一大小。Windows 的长路径上限是 32767，但终端里显示与补全都按
 * 一个屏幕宽度算，1 KB 够用；超出的按"路径太长"报错，而不是悄悄截断。 */
#define TERM_PATH_CAP 1024

typedef struct term_fs_entry {
    char name[256];       /* UTF-8 文件名（不含路径） */
    uint64_t size;        /* 字节数；目录为 0 */
    bool dir;
} term_fs_entry;

/* 把 in 接在 cwd 上并归一化：处理绝对路径、"."、".."、重复或混用的分隔符
 * （"/" 与 "\"），结果统一用反斜杠、不带结尾分隔符（盘符根除外）。
 *
 * in 为空串时返回 cwd 本身（"cd" 不带参数就是回主目录，由调用方决定）。
 * 归一化后若越过根（".." 在盘符根上）就停在根，与 cmd 的行为一致。 */
bool term_fs_resolve(const char *cwd, const char *in, char *out, size_t cap);

/* 存在性与类型。路径不存在时两者都是 false。 */
bool term_fs_exists(const char *path);
bool term_fs_is_dir(const char *path);

/* 列目录：目录在前、名字不区分大小写排序（与资源管理器一致）。
 * 返回条数；<0 表示打不开（err 里写原因）。ents 满了就停下并置 *truncated。 */
int term_fs_list(const char *path, term_fs_entry *ents, int cap, bool *truncated,
                 char *err, size_t errcap);

/* 读一个文本文件（最多 cap 字节）：返回 malloc 的 UTF-8 文本（调用方 free），
 * *len 为字节数。会去掉 UTF-8 BOM；带 UTF-16LE BOM 的文件就地转成 UTF-8
 * （记事本存过的脚本也能直接跑）。超过 cap 视为失败，不返回半份代码。 */
char *term_fs_read(const char *path, size_t cap, size_t *len, char *err, size_t errcap);

/* 写文本文件（覆盖）。UTF-8 原样落盘，不加 BOM。 */
bool term_fs_write(const char *path, const char *data, size_t len, char *err, size_t errcap);

bool term_fs_mkdir(const char *path, char *err, size_t errcap);

/* 删除。recursive 为 false 时只删空目录 / 单个文件。盘符根与只剩一段的路径
 * 一律拒绝——终端里手滑敲一个 `rm -r C:\` 不该真的把系统删了。 */
bool term_fs_remove(const char *path, bool recursive, char *err, size_t errcap);

/* 移动 / 改名。跨卷也能用（内部走 CopyFile + DeleteFile 的等价语义）。 */
bool term_fs_rename(const char *from, const char *to, char *err, size_t errcap);

/* 复制文件。目录请用 mv 或者自己进去复制：递归复制在这里没有使用场景，
 * 却要多写一套"半途失败怎么回滚"的逻辑。 */
bool term_fs_copy(const char *from, const char *to, char *err, size_t errcap);

/* 补全一个路径片段（token 是用户已经敲的那一段，可含目录部分）。
 *
 * 成功（至少一个候选）时把**补全后的片段**写进 out，*matches 给出候选数：
 *   matches == 1  → out 是完整名字，目录会补上结尾反斜杠；
 *   matches  > 1  → out 是公共前缀（可能等于 token，即"再按一次也没用"）。
 * 没有候选返回 false，out 不动。
 *
 * 大小写：比较不区分，结果沿用文件系统里的真实大小写。 */
bool term_fs_complete(const char *cwd, const char *token, char *out, size_t cap, int *matches);

/* 从完整路径里取最后一段（"C:\a\b.txt" → "b.txt"；"C:\" → "C:\"）。
 * 终端提示符用它显示"我在哪个目录"。 */
const char *term_fs_leaf(const char *path);

#ifdef __cplusplus
}
#endif

#endif /* CIMTOOLS_TERM_FS_H */
