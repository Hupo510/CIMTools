/* ============================================================================
 *  tv_aes.c —— AES 加解密工具（mbedtls AES，界面参照 Base64 编解码工具）
 * ----------------------------------------------------------------------------
 *  · 算法：Mbed TLS 4.3.0 底层 AES（mbedtls/private/aes.h，与 lua_crypto 相同），
 *    密钥 16 / 24 / 32 字节（AES-128/192/256），模式 CBC / ECB / CTR / CFB / OFB。
 *    CBC/ECB 为块模式，可选 PKCS7 填充（默认开）；CTR/CFB/OFB 为流模式，不填充。
 *    ECB 不使用 IV；其余模式使用 16 字节 IV。
 *  · 密钥 / IV 输入为 HEX（可带空格）；支持 0-9 a-f A-F。
 *  · 输入格式：自动 / ASCII / Hex / Base64（同 Base64 工具：自动优先 HEX，
 *    其次规范 Base64，否则 ASCII）；按所选字符编码转字节（共享 char_encoding）。
 *  · 输出显示：自动 / ASCII / Hex / Base64：
 *      - 自动：加密优先以 Hex 视图（cui_hex_view）显示；解密按编码解码，可打印则
 *        ASCII，否则回退 Hex 视图（不自动使用 Base64）；
 *      - ASCII：按所选编码解码并渲染（控制字符可转义、不可打印显示「·」）；
 *      - Hex：直接用 CUI 的 cui_hex_view 组件显示结果字节（复制结果按大写/空格生成 HEX）；
 *      - Base64：把结果字节编码为标准 Base64 文本。
 *  · 全部字符编码与 HEX/Base64 辅助均复用共享模块 src/char_encoding.c。
 * ==========================================================================*/
#include "toolview_internal.h"

#include "char_encoding.h"

#include <stdio.h>
#include <string.h>

#ifndef MBEDTLS_ALLOW_PRIVATE_ACCESS
#define MBEDTLS_ALLOW_PRIVATE_ACCESS
#endif
#include "mbedtls/private/aes.h"

#define TV_AES_BLK 16

static const char *const k_aes_modes[5] = { "CBC", "ECB", "CTR", "CFB", "OFB" };

/* ------------------------------------------------------------------------ */
/* PKCS7 填充 / 去填充（与 lua_crypto.c 相同语义）                           */
/* ------------------------------------------------------------------------ */

static bool tv_aes_pkcs7_pad(const uint8_t *in, size_t n, uint8_t *out, size_t cap,
                             size_t *outlen) {
    size_t total = (n / TV_AES_BLK + 1) * TV_AES_BLK;   /* 满块也补一整块 */
    if (total > cap) return false;
    if (n > 0 && in) memcpy(out, in, n);
    unsigned char pad = (unsigned char)(total - n);
    memset(out + n, pad, pad);
    if (outlen) *outlen = total;
    return true;
}

static bool tv_aes_pkcs7_strip(const uint8_t *p, size_t n, size_t *outlen) {
    if (n == 0 || n % TV_AES_BLK != 0) return false;
    unsigned char pad = p[n - 1];
    if (pad == 0 || pad > TV_AES_BLK || (size_t)pad > n) return false;
    for (size_t i = n - pad; i < n; i++) {
        if (p[i] != pad) return false;
    }
    if (outlen) *outlen = n - pad;
    return true;
}

/* ------------------------------------------------------------------------ */
/* 状态计算                                                                  */
/* ------------------------------------------------------------------------ */

static const char *tv_aes_in_name(int mode) {
    switch (mode) {
        case 1: return "ASCII";
        case 2: return "Hex";
        case 3: return "Base64";
        default: return "自动";
    }
}

static const char *tv_aes_out_name(int mode) {
    switch (mode) {
        case 1: return "ASCII";
        case 2: return "Hex";
        case 3: return "Base64";
        default: return "自动";
    }
}

static void tv_aes_append_status(char *buf, size_t cap, const char *msg) {
    if (!buf || cap == 0 || !msg) return;
    size_t n = strlen(buf);
    if (n > 0) snprintf(buf + n, cap - n, "；%s", msg);
    else snprintf(buf, cap, "%s", msg);
}

static void tv_aes_decode_error(char *status, size_t cap, int derr, const char *enc) {
    if (derr == CE_ERR_ENCODING)
        snprintf(status, cap, "不支持的字符编码：%s。", enc);
    else if (derr == CE_ERR_INVALID)
        snprintf(status, cap, "按 %s 解码失败：输入含无效的 %s 字节序列。", enc, enc);
    else if (derr == CE_ERR_OVERFLOW)
        snprintf(status, cap, "解码结果超过缓冲区上限。");
    else
        snprintf(status, cap, "按 %s 解码失败。", enc);
}

static void tv_aes_run(tv_aes_state *st) {
    if (!st) return;
    st->in_status[0] = 0;
    st->out_status[0] = 0;
    st->param_status[0] = 0;
    st->in_err = false;
    st->out_err = false;
    st->param_err = false;
    st->resolved_in = 0;
    st->resolved_out = 0;
    st->has_result = false;
    st->nbytes = 0;
    st->cipher_len = 0;
    st->text_len = 0;
    st->text[0] = 0;
    st->output[0] = 0;
    if (st->encoding < 0 || st->encoding >= CE_ENCODING_COUNT) st->encoding = 0;
    const char *enc = ce_encoding_iconv_name(st->encoding);

    /* ---- 1) 参数校验：密钥 / IV ---- */
    uint8_t key[32], iv[TV_AES_BLK];
    size_t klen = 0, ivlen = 0;
    memset(key, 0, sizeof key);
    memset(iv, 0, sizeof iv);
    char pm[sizeof st->param_status];
    pm[0] = 0;
    bool pbad = false;
    int key_bits = 0;
    bool key_missing = false, iv_missing = false;

    if (ce_is_blank(st->key_hex)) {
        key_missing = true;
        tv_aes_append_status(pm, sizeof pm, "请输入密钥（HEX，16 / 24 / 32 字节）");
    } else {
        int kp = ce_hex_parse(st->key_hex, key, sizeof key, &klen);
        if (kp) {
            pbad = true;
            tv_aes_append_status(pm, sizeof pm,
                                 "密钥 HEX 格式有误（仅允许 0-9 A-F 与空白，长度须为偶数）");
        } else if (klen != 16 && klen != 24 && klen != 32) {
            pbad = true;
            char m[128];
            snprintf(m, sizeof m,
                     "密钥长度必须为 16 / 24 / 32 字节（当前 %d 字节，对应 AES-128/192/256）",
                     (int)klen);
            tv_aes_append_status(pm, sizeof pm, m);
        } else {
            key_bits = (int)klen * 8;
        }
    }

    bool need_iv = st->mode != 1;   /* ECB 不使用 IV */
    if (need_iv) {
        if (ce_is_blank(st->iv_hex)) {
            iv_missing = true;
            tv_aes_append_status(pm, sizeof pm, "当前模式需要 16 字节 IV（HEX）");
        } else {
            int ip = ce_hex_parse(st->iv_hex, iv, sizeof iv, &ivlen);
            if (ip) {
                pbad = true;
                tv_aes_append_status(pm, sizeof pm,
                                     "IV HEX 格式有误（仅允许 0-9 A-F 与空白，长度须为偶数）");
            } else if (ivlen != TV_AES_BLK) {
                pbad = true;
                char m[96];
                snprintf(m, sizeof m, "IV 长度必须为 16 字节（当前 %d 字节）", (int)ivlen);
                tv_aes_append_status(pm, sizeof pm, m);
            }
        }
    }
    bool params_ok = key_bits > 0 && !pbad && !key_missing && !iv_missing;

    const char *mode_name = k_aes_modes[st->mode >= 0 && st->mode < 5 ? st->mode : 0];
    bool is_block = st->mode == 0 || st->mode == 1;
    if (params_ok) {
        snprintf(st->param_status, sizeof st->param_status,
                 "AES-%d · %s · %s · %s", key_bits, mode_name,
                 is_block ? (st->padding ? "PKCS7 填充" : "不填充") : "流模式不填充",
                 st->mode == 1 ? "ECB 不使用 IV" : "IV 16 字节");
        st->param_err = false;
    } else {
        snprintf(st->param_status, sizeof st->param_status, "%s", pm);
    }

    /* ---- 2) 输入为空：仅显示参数提示 ---- */
    if (ce_is_blank(st->input)) {
        snprintf(st->in_label, sizeof st->in_label, "%s", tv_aes_in_name(st->in_mode));
        snprintf(st->out_label, sizeof st->out_label, "%s", tv_aes_out_name(st->out_mode));
        st->param_err = false;
        return;
    }
    st->param_err = !params_ok;

    /* ---- 3) 解析输入文本为字节 ---- */
    int fmt;
    if (st->in_mode == 1) fmt = 1;
    else if (st->in_mode == 2) fmt = 2;
    else if (st->in_mode == 3) fmt = 3;
    else if (ce_looks_like_hex(st->input)) fmt = 2;
    else if (ce_looks_like_base64(st->input)) fmt = 3;
    else fmt = 1;
    st->resolved_in = fmt;
    snprintf(st->in_label, sizeof st->in_label, "%s（%s）",
             fmt == 1 ? "ASCII" : fmt == 2 ? "Hex" : "Base64",
             st->in_mode == 0 ? "自动识别" : "手动");
    snprintf(st->out_label, sizeof st->out_label, "%s", tv_aes_out_name(st->out_mode));

    int inerr = 0;
    if (fmt == 1) {
        inerr = ce_encode_text(st->input, strlen(st->input), st->encoding,
                               st->bytes, sizeof st->bytes, &st->nbytes);
        if (inerr) {
            if (inerr == CE_ERR_ENCODING)
                snprintf(st->in_status, sizeof st->in_status,
                         "不支持的字符编码：%s。", enc);
            else if (inerr == CE_ERR_INVALID)
                snprintf(st->in_status, sizeof st->in_status,
                         "按 %s 编码失败：输入含无法用 %s 表示的字符。", enc, enc);
            else if (inerr == CE_ERR_OVERFLOW)
                snprintf(st->in_status, sizeof st->in_status,
                         "ASCII 文本按 %s 编码后超过字节缓冲区上限。", enc);
            else
                snprintf(st->in_status, sizeof st->in_status, "按 %s 编码失败。", enc);
        }
    } else if (fmt == 2) {
        int perr = ce_hex_parse(st->input, st->bytes, sizeof st->bytes, &st->nbytes);
        if (perr) {
            inerr = 1;
            snprintf(st->in_status, sizeof st->in_status, "%s",
                     perr == 1 ? "HEX 长度必须为偶数（每两个字符表示一个字节）。"
                               : "输入包含非 HEX 字符（仅允许 0-9 a-f A-F）。");
        }
    } else {
        int derr = ce_base64_decode(st->input, st->bytes, sizeof st->bytes, &st->nbytes);
        if (derr) {
            inerr = 1;
            if (derr == 1)
                snprintf(st->in_status, sizeof st->in_status,
                         "输入包含非法 Base64 字符（仅允许 A-Z a-z 0-9 + / =，空白会被忽略）。");
            else if (derr == 2)
                snprintf(st->in_status, sizeof st->in_status,
                         "Base64 长度或填充不合法（显式 = 只能在末尾 1~2 位，长度应为 4 的倍数）。");
            else if (derr == 3)
                snprintf(st->in_status, sizeof st->in_status,
                         "Base64 解码结果超过字节缓冲区上限。");
            else
                snprintf(st->in_status, sizeof st->in_status, "Base64 解码失败。");
        }
    }
    if (inerr) {
        st->in_err = true;
        st->nbytes = 0;
        return;
    }
    if (!params_ok) {
        st->out_err = true;
        snprintf(st->out_status, sizeof st->out_status,
                 "AES 参数有误，请先修正上方密钥 / IV 提示。");
        return;
    }

    /* ---- 4) AES 运算 ---- */
    bool pad_active = is_block && st->padding;
    if (is_block && !pad_active && st->nbytes % TV_AES_BLK != 0) {
        st->out_err = true;
        snprintf(st->out_status, sizeof st->out_status,
                 "当前为块模式且未启用 PKCS7 填充，输入字节数必须是 16 的倍数（当前 %d 字节）。",
                 (int)st->nbytes);
        return;
    }

    size_t inlen = st->nbytes;
    const uint8_t *src = st->bytes;
    if (st->op == 0 && pad_active) {
        if (!tv_aes_pkcs7_pad(st->bytes, st->nbytes, st->work, sizeof st->work, &inlen)) {
            st->out_err = true;
            snprintf(st->out_status, sizeof st->out_status, "PKCS7 填充后超过缓冲区上限。");
            return;
        }
        src = st->work;
    } else {
        if (inlen > 0) memcpy(st->work, st->bytes, inlen);
        src = st->work;
    }
    if (inlen > sizeof st->cipher) {
        st->out_err = true;
        snprintf(st->out_status, sizeof st->out_status, "AES 输出超过缓冲区上限。");
        return;
    }

    mbedtls_aes_context ctx;
    mbedtls_aes_init(&ctx);
    int rc = (!is_block || st->op == 0)
             ? mbedtls_aes_setkey_enc(&ctx, key, (unsigned)key_bits)
             : mbedtls_aes_setkey_dec(&ctx, key, (unsigned)key_bits);
    if (rc != 0) {
        mbedtls_aes_free(&ctx);
        st->out_err = true;
        snprintf(st->out_status, sizeof st->out_status,
                 "AES 设置密钥失败（mbedtls 错误码 %d）。", rc);
        return;
    }

    unsigned char ivv[TV_AES_BLK];
    memcpy(ivv, iv, TV_AES_BLK);
    if (st->mode == 1) {
        /* ECB：逐块 */
        for (size_t off = 0; off < inlen; off += TV_AES_BLK) {
            rc = mbedtls_aes_crypt_ecb(&ctx,
                                       st->op == 0 ? MBEDTLS_AES_ENCRYPT : MBEDTLS_AES_DECRYPT,
                                       src + off, st->cipher + off);
            if (rc != 0) break;
        }
    } else if (st->mode == 0) {
        /* CBC */
        rc = mbedtls_aes_crypt_cbc(&ctx,
                                   st->op == 0 ? MBEDTLS_AES_ENCRYPT : MBEDTLS_AES_DECRYPT,
                                   inlen, ivv, src, st->cipher);
    } else {
        /* 流模式：CTR / CFB128 / OFB，均使用加密方向密钥表 */
        size_t off = 0;
        unsigned char stream[TV_AES_BLK];
        memset(stream, 0, sizeof stream);
        if (st->mode == 2) {
            rc = mbedtls_aes_crypt_ctr(&ctx, inlen, &off, ivv, stream, src, st->cipher);
        } else if (st->mode == 3) {
            rc = mbedtls_aes_crypt_cfb128(&ctx,
                                          st->op == 0 ? MBEDTLS_AES_ENCRYPT : MBEDTLS_AES_DECRYPT,
                                          inlen, &off, ivv, src, st->cipher);
        } else {
            rc = mbedtls_aes_crypt_ofb(&ctx, inlen, &off, ivv, src, st->cipher);
        }
    }
    mbedtls_aes_free(&ctx);
    if (rc != 0) {
        st->out_err = true;
        snprintf(st->out_status, sizeof st->out_status,
                 "AES 计算失败（mbedtls 错误码 %d）。", rc);
        return;
    }

    size_t outlen = inlen;
    if (st->op == 1 && pad_active) {
        if (!tv_aes_pkcs7_strip(st->cipher, inlen, &outlen)) {
            st->out_err = true;
            snprintf(st->out_status, sizeof st->out_status,
                     "PKCS7 填充校验失败（请检查密钥、IV、模式或填充选项是否正确）。");
            return;
        }
    }
    st->cipher_len = outlen;
    st->has_result = true;
    memset(&st->hex_sel, 0, sizeof st->hex_sel);

    /* ---- 5) 输出显示 ---- */
    if (st->out_mode == 1) {
        st->resolved_out = 1;
        snprintf(st->out_label, sizeof st->out_label, "ASCII");
        int derr = ce_decode_bytes(st->cipher, st->cipher_len, st->encoding,
                                   st->text, sizeof st->text, &st->text_len);
        if (derr) {
            st->out_err = true;
            tv_aes_decode_error(st->out_status, sizeof st->out_status, derr, enc);
            return;
        }
        int printable = 0;
        bool unp = false;
        (void)ce_render_ascii(st->text, st->text_len, st->escape,
                              st->output, sizeof st->output, &printable, &unp);
        if (unp)
            snprintf(st->out_status, sizeof st->out_status,
                     "共 %d 字节，可打印 %d 个。（不可打印字符以 · 显示）",
                     (int)st->cipher_len, printable);
        else
            snprintf(st->out_status, sizeof st->out_status,
                     "共 %d 字节，可打印 %d 个。", (int)st->cipher_len, printable);
        return;
    }
    if (st->out_mode == 2) {
        st->resolved_out = 2;
        snprintf(st->out_label, sizeof st->out_label, "Hex");
        (void)ce_hex_format(st->cipher, st->cipher_len, st->upper, st->spaced,
                            st->output, sizeof st->output);   /* 供复制结果使用 */
        snprintf(st->out_status, sizeof st->out_status,
                 "共 %d 字节（cui_hex_view 显示；复制结果为 HEX）。", (int)st->cipher_len);
        return;
    }
    if (st->out_mode == 3) {
        st->resolved_out = 3;
        snprintf(st->out_label, sizeof st->out_label, "Base64");
        if (!ce_base64_encode(st->cipher, st->cipher_len, st->output, sizeof st->output)) {
            st->out_err = true;
            snprintf(st->out_status, sizeof st->out_status, "Base64 输出超过缓冲区上限。");
            return;
        }
        snprintf(st->out_status, sizeof st->out_status,
                 "共 %d 字节，编码为 Base64（共 %d 字符）。",
                 (int)st->cipher_len, (int)strlen(st->output));
        return;
    }

    /* 自动输出：加密优先以 Hex 视图显示；解密 → ASCII（不可打印/无法解码回退 Hex 视图） */
    if (st->op == 0) {
        st->resolved_out = 2;
        snprintf(st->out_label, sizeof st->out_label, "Hex（自动）");
        (void)ce_hex_format(st->cipher, st->cipher_len, st->upper, st->spaced,
                            st->output, sizeof st->output);   /* 供复制结果使用 */
        snprintf(st->out_status, sizeof st->out_status,
                 "共 %d 字节（cui_hex_view 显示；复制结果为 HEX）。", (int)st->cipher_len);
        return;
    }
    int derr = ce_decode_bytes(st->cipher, st->cipher_len, st->encoding,
                               st->text, sizeof st->text, &st->text_len);
    if (derr == CE_OK) {
        int printable = 0;
        bool unp = false;
        (void)ce_render_ascii(st->text, st->text_len, false,
                              st->output, sizeof st->output, &printable, &unp);
        if (!unp) {
            st->resolved_out = 1;
            snprintf(st->out_label, sizeof st->out_label, "ASCII（自动）");
            snprintf(st->out_status, sizeof st->out_status,
                     "共 %d 字节，可打印 %d 个。", (int)st->cipher_len, printable);
            return;
        }
    }
    st->resolved_out = 2;
    snprintf(st->out_label, sizeof st->out_label, "Hex（自动回退）");
    (void)ce_hex_format(st->cipher, st->cipher_len, st->upper, st->spaced,
                        st->output, sizeof st->output);   /* 供复制结果使用 */
    snprintf(st->out_status, sizeof st->out_status,
             "共 %d 字节（ASCII 不可打印/无法解码，自动以 Hex 视图显示）。",
             (int)st->cipher_len);
}

/* ------------------------------------------------------------------------ */
/* 界面                                                                      */
/* ------------------------------------------------------------------------ */

static void tv_aes_status_line(cui_ctx *ui, const char *msg, cui_color color) {
    cui_box(ui, .width = CUI_FILL, .height = CUI_PX(20.0f)) {
        if (msg && msg[0])
            cui_text(ui, msg, .size = 12.0f, .color = color, .nowrap = true);
    }
}

void tv_aes_draw(cui_ctx *ui, tv_page *p) {
    if (!ui || !p) return;
    tv_aes_state *st = &p->aes;
    if (!st->inited) {
        memset(st, 0, sizeof *st);
        st->op = 0;            /* 加密 */
        st->mode = 0;          /* CBC */
        st->padding = true;    /* PKCS7 */
        st->in_mode = 0;       /* 自动 */
        st->out_mode = 0;      /* 自动 */
        st->encoding = 0;      /* UTF-8 */
        st->upper = true;
        st->spaced = true;
        st->escape = false;
        st->inited = true;
        tv_aes_run(st);
    }

    tv_draw_tool_header(ui, p, TV_TOOL_AES);

    static const char *const k_ops[2] = { "加密", "解密" };
    static const char *const k_in_modes[4] = { "自动", "ASCII", "Hex", "Base64" };
    static const char *const k_out_modes[4] = { "自动", "ASCII", "Hex", "Base64" };
    bool rerun = false;
    bool clear_clicked = false;
    bool paste_clicked = false;
    int r_in = 0, r_key = 0, r_iv = 0;

    cui_scroll(ui, .id = "tv.aes.scroll", .width = CUI_FILL, .height = CUI_FILL) {
        /* 高度 CUI_FILL：滚动区只有这一个子项时会被撑到视口高，内部两张卡片按 GROW 均分剩余高度 */
        cui_column(ui, .width = CUI_FILL, .height = CUI_FILL,
                   .pad_left = 16, .pad_right = 16, .pad_top = 12, .pad_bottom = 16, .gap = 12) {

            /* ---- AES 参数卡片 ---- */
            cui_box(ui, .width = CUI_FILL, .height = CUI_FIT, .radius = 10.0f, .border = 1,
                    .border_color = CUI_COLOR_BORDER, .pad = 12, .gap = 8) {
                cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 12,
                        .align = CUI_ALIGN_CENTER, .wrap = true) {
                    cui_text(ui, "操作", .size = 12.0f,
                             .color = CUI_COLOR_TEXT_SECONDARY, .nowrap = true);
                    int op = st->op;
                    if (op < 0 || op >= 2) op = 0;
                    if (cui_segmented(ui, "tv.aes.op", k_ops, 2, &op, .size = CUI_SIZE_SM)) {
                        if (op != st->op) {
                            st->op = op;
                            rerun = true;
                        }
                    }
                    cui_text(ui, "模式", .size = 12.0f,
                             .color = CUI_COLOR_TEXT_SECONDARY, .nowrap = true);
                    int mode = st->mode;
                    if (mode < 0 || mode >= 5) mode = 0;
                    if (cui_select(ui, "tv.aes.mode", k_aes_modes, 5, &mode,
                                   .width = CUI_PX(112.0f))) {
                        if (mode != st->mode) {
                            st->mode = mode;
                            rerun = true;
                        }
                    }
                    bool is_block = st->mode == 0 || st->mode == 1;
                    if (cui_checkbox(ui, "PKCS7 填充", &st->padding,
                                     .disabled = !is_block))
                        rerun = true;
                }

                /* 密钥 */
                cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 8,
                        .align = CUI_ALIGN_CENTER) {
                    cui_text(ui, "密钥（HEX）", .size = 12.0f,
                             .color = CUI_COLOR_TEXT_SECONDARY,
                             .width = CUI_PX(88.0f), .nowrap = true);
                    r_key = cui_input(ui, "tv.aes.key", st->key_hex, sizeof st->key_hex,
                                      .placeholder = "16 / 24 / 32 字节 HEX（32 / 48 / 64 个十六进制字符，可带空格）",
                                      .width = CUI_GROW(1), .font = CUI_FONT_MONO,
                                      .size = CUI_SIZE_SM, .clearable = true);
                    if (r_key & CUI_CHANGED) rerun = true;
                }

                /* IV */
                bool ecb = st->mode == 1;
                cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 8,
                        .align = CUI_ALIGN_CENTER) {
                    cui_text(ui, "IV（HEX）", .size = 12.0f,
                             .color = CUI_COLOR_TEXT_SECONDARY,
                             .width = CUI_PX(88.0f), .nowrap = true);
                    r_iv = cui_input(ui, "tv.aes.iv", st->iv_hex, sizeof st->iv_hex,
                                     .placeholder = ecb
                                         ? "ECB 模式不使用 IV"
                                         : "16 字节 HEX（32 个十六进制字符；CBC / CTR / CFB / OFB 必需）",
                                     .width = CUI_GROW(1), .font = CUI_FONT_MONO,
                                     .size = CUI_SIZE_SM, .clearable = true,
                                     .disabled = ecb);
                    if (r_iv & CUI_CHANGED) rerun = true;
                }

                if (st->param_status[0])
                    cui_text(ui, st->param_status, .size = 12.0f,
                             .color = st->param_err ? CUI_COLOR_DANGER
                                                    : CUI_COLOR_TEXT_SECONDARY,
                             .nowrap = false);
            }

            /* ---- 选项 + 字符编码（同一行：选项靠左，编码选择靠右） ---- */
            cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 18,
                    .align = CUI_ALIGN_CENTER, .wrap = true) {
                if (cui_checkbox(ui, "HEX 输出大写", &st->upper)) rerun = true;
                if (cui_checkbox(ui, "HEX 输出带空格", &st->spaced)) rerun = true;
                if (cui_checkbox(ui, "控制字符显示为转义符", &st->escape)) rerun = true;
                cui_spacer(ui);
                cui_text(ui, "字符编码：", .size = 12.0f,
                         .color = CUI_COLOR_TEXT_SECONDARY, .nowrap = true);
                if (ce_encoding_select(ui, "tv.aes.encoding", &st->encoding, CUI_PX(280.0f)))
                    rerun = true;
            }

            /* ---- 输入区 ---- */
            cui_box(ui, .width = CUI_FILL, .height = CUI_GROW(1), .min_height = 220.0f, .radius = 10.0f, .border = 1,
                    .border_color = CUI_COLOR_BORDER, .pad = 12, .gap = 8) {
                cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 8,
                        .align = CUI_ALIGN_CENTER) {
                    cui_text(ui, "输入区", .font = CUI_FONT_MEDIUM, .size = 14.0f,
                             .color = CUI_COLOR_FOREGROUND, .nowrap = true);
                    cui_text(ui, "输入格式", .size = 12.0f,
                             .color = CUI_COLOR_TEXT_SECONDARY, .nowrap = true);
                    int in_mode = st->in_mode;
                    if (in_mode < 0 || in_mode >= 4) in_mode = 0;
                    if (cui_segmented(ui, "tv.aes.inmode", k_in_modes, 4, &in_mode,
                                      .size = CUI_SIZE_SM)) {
                        if (in_mode != st->in_mode) {
                            st->in_mode = in_mode;
                            rerun = true;
                        }
                    }
                    cui_text(ui, "当前输入：", .size = 12.0f,
                             .color = CUI_COLOR_TEXT_SECONDARY, .nowrap = true);
                    cui_text(ui, st->in_label, .font = CUI_FONT_MEDIUM, .size = 12.0f,
                             .color = CUI_COLOR_ACCENT, .nowrap = true);
                    cui_spacer(ui);
                    if (cui_button(ui, "清空", .size = CUI_SIZE_SM, .variant = CUI_BUTTON_OUTLINE,
                                   .icon = CUI_ICON_TRASH_2)) {
                        clear_clicked = true;
                    }
                    if (cui_button(ui, "粘贴", .size = CUI_SIZE_SM, .variant = CUI_BUTTON_OUTLINE,
                                   .icon = CUI_ICON_CLIPBOARD)) {
                        paste_clicked = true;
                    }
                }
                r_in = cui_textarea(ui, "tv.aes.input", st->input, sizeof st->input,
                                    .placeholder = "在此输入明文 / 密文：ASCII 文本、HEX 字节串或 Base64（自动忽略空白）",
                                    .height = -1.0f, .min_height = 130.0f, .font = CUI_FONT_MONO, .width = CUI_FILL);
                if (r_in & CUI_CHANGED) rerun = true;
                tv_aes_status_line(ui, st->in_status,
                                   st->in_err ? CUI_COLOR_DANGER : CUI_COLOR_TEXT_SECONDARY);
            }

            /* 在画输出区前处理输入动作与转换，保证输出当帧同步 */
            if (clear_clicked) {
                st->input[0] = 0;
                st->in_status[0] = 0;
                st->out_status[0] = 0;
                rerun = true;
            }
            if (paste_clicked) {
                const char *clip = cui_get_clipboard_text(ui);
                if (clip && clip[0]) {
                    size_t n = strlen(clip);
                    if (n > sizeof st->input - 1) {
                        n = sizeof st->input - 1;
                        while (n > 0 && ((unsigned char)clip[n] & 0xC0) == 0x80) n--;
                    }
                    memcpy(st->input, clip, n);
                    st->input[n] = 0;
                    rerun = true;
                } else {
                    cui_toast(ui, "剪贴板为空", .tone = CUI_TONE_WARNING);
                }
            }
            if (rerun) tv_aes_run(st);

            /* ---- 输出区 ---- */
            cui_box(ui, .width = CUI_FILL, .height = CUI_GROW(1), .min_height = 220.0f, .radius = 10.0f, .border = 1,
                    .border_color = CUI_COLOR_BORDER, .pad = 12, .gap = 8) {
                cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 8,
                        .align = CUI_ALIGN_CENTER) {
                    cui_text(ui, "输出区", .font = CUI_FONT_MEDIUM, .size = 14.0f,
                             .color = CUI_COLOR_FOREGROUND, .nowrap = true);
                    cui_text(ui, "输出显示", .size = 12.0f,
                             .color = CUI_COLOR_TEXT_SECONDARY, .nowrap = true);
                    int out_mode = st->out_mode;
                    if (out_mode < 0 || out_mode >= 4) out_mode = 0;
                    if (cui_segmented(ui, "tv.aes.outmode", k_out_modes, 4, &out_mode,
                                      .size = CUI_SIZE_SM)) {
                        if (out_mode != st->out_mode) {
                            st->out_mode = out_mode;
                            rerun = true;
                        }
                    }
                    cui_text(ui, "当前输出：", .size = 12.0f,
                             .color = CUI_COLOR_TEXT_SECONDARY, .nowrap = true);
                    cui_text(ui, st->out_label, .font = CUI_FONT_MEDIUM, .size = 12.0f,
                             .color = CUI_COLOR_ACCENT, .nowrap = true);
                    cui_spacer(ui);
                    if (cui_button(ui, "复制结果", .size = CUI_SIZE_SM,
                                   .variant = CUI_BUTTON_OUTLINE, .icon = CUI_ICON_COPY)) {
                        if (st->output[0]) {
                            cui_set_clipboard_text(ui, st->output);
                            cui_toast(ui, "已复制转换结果", .tone = CUI_TONE_SUCCESS);
                        }
                    }
                }
                if (rerun) {
                    tv_aes_run(st);
                    cui_textarea_scroll_to(ui, "tv.aes.output", 0.0f);
                }
                if (st->resolved_out == 2) {
                    if (st->has_result && st->cipher_len > 0) {
                        cui_box(ui, .width = CUI_FILL, .height = CUI_FILL, .min_height = 130.0f,
                                .radius = 8.0f, .border = 1,
                                .border_color = CUI_COLOR_BORDER,
                                .bg = CUI_COLOR_SURFACE_MUTED, .clip = true) {
                            cui_hex_view(ui, "tv.aes.hexview", st->cipher, st->cipher_len,
                                         &st->hex_sel, .width = CUI_FILL, .height = -1.0f,
                                         .size = 12.0f, .base = 0);
                        }
                    } else {
                        cui_box(ui, .width = CUI_FILL, .height = CUI_FILL, .min_height = 130.0f,
                                .radius = 8.0f, .border = 1,
                                .border_color = CUI_COLOR_BORDER,
                                .bg = CUI_COLOR_SURFACE_MUTED) {
                            cui_row(ui, .width = CUI_FILL, .height = CUI_FILL,
                                    .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER) {
                                cui_text(ui, "（无输出，Hex 将在此显示字节）",
                                         .size = 12.0f, .color = CUI_COLOR_TEXT_MUTED);
                            }
                        }
                    }
                } else {
                    (void)cui_textarea(ui, "tv.aes.output", st->output, sizeof st->output,
                                       .placeholder = "加解密结果将显示在这里…",
                                       .height = -1.0f, .min_height = 130.0f, .read_only = true,
                                       .font = CUI_FONT_MONO, .width = CUI_FILL);
                }
                tv_aes_status_line(ui, st->out_status,
                                   st->out_err ? CUI_COLOR_DANGER : CUI_COLOR_SUCCESS);
            }

            cui_text(ui, "AES-128/192/256 · mbedtls · 模式 CBC / ECB / CTR / CFB / OFB · 密钥/IV 为 HEX · 输出 Hex 用 cui_hex_view 显示",
                     .size = 11.5f, .color = CUI_COLOR_TEXT_MUTED, .nowrap = false);
        }
    }
}
