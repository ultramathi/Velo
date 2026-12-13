/*
 * velo_lexer.c — Velo 1.0 Lexer (Keywords, Colors, Strings, Ranges, Operators)
 */
#include "velo_ast.h"
#include <ctype.h>

typedef struct {
    const char *name;
    VlTokKind kind;
} KwEntry;

static const KwEntry KWS[] = {
    {"app", TK_APP},
    {"enum", TK_ENUM},
    {"struct", TK_STRUCT},
    {"state", TK_STATE},
    {"mesh", TK_MESH},
    {"fn", TK_FN},
    {"on", TK_ON},
    {"ui", TK_UI},
    {"let", TK_LET},
    {"mut", TK_MUT},
    {"if", TK_IF},
    {"else", TK_ELSE},
    {"while", TK_WHILE},
    {"for", TK_FOR},
    {"in", TK_IN},
    {"break", TK_BREAK},
    {"continue", TK_CONTINUE},
    {"return", TK_RETURN},
    {"true", TK_TRUE},
    {"false", TK_FALSE},
};

static int hex_val(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
    return -1;
}

bool vl_lex_all(VlArena *arena, const char *path, const char *src, VlToken **out_toks, int *out_count) {
    int cap = 256, n = 0;
    VlToken *toks = (VlToken *)malloc((size_t)cap * sizeof(VlToken));
    if (!toks) return false;

    const char *p = src;
    int line = 1, col = 1;

    #define PUSH_TOK(tk) do { \
        if (n >= cap) { cap *= 2; toks = (VlToken *)realloc(toks, (size_t)cap * sizeof(VlToken)); } \
        toks[n++] = (tk); \
    } while (0)

    while (*p) {
        char c = *p;
        if (c == ' ' || c == '\t' || c == '\r') {
            p++; col++; continue;
        }
        if (c == '\n') {
            p++; line++; col = 1; continue;
        }
        if (c == '/' && p[1] == '/') {
            p += 2; col += 2;
            while (*p && *p != '\n') { p++; col++; }
            continue;
        }
        if (c == '/' && p[1] == '*') {
            int sl = line, sc = col;
            p += 2; col += 2;
            while (*p && !(p[0] == '*' && p[1] == '/')) {
                if (*p == '\n') { line++; col = 1; } else { col++; }
                p++;
            }
            if (!*p) {
                fprintf(stderr, "%s:%d:%d: error: unterminated block comment\n", path, sl, sc);
                free(toks);
                return false;
            }
            p += 2; col += 2;
            continue;
        }

        int sl = line, sc = col;

        /* Color literal #RRGGBB or #RRGGBBAA */
        if (c == '#') {
            p++; col++;
            const char *hs = p;
            int hlen = 0;
            while (isxdigit((unsigned char)p[hlen])) hlen++;
            if (hlen != 6 && hlen != 8) {
                fprintf(stderr, "%s:%d:%d: error: expected 6 or 8 hex digits in color literal\n", path, sl, sc);
                free(toks);
                return false;
            }
            uint32_t rgba = 0;
            for (int i = 0; i < hlen; i++) {
                rgba = (rgba << 4) | (uint32_t)hex_val(hs[i]);
            }
            if (hlen == 6) rgba = (rgba << 8) | 0xFFu;
            p += hlen; col += hlen;
            VlToken t = { .kind = TK_COLOR, .text = vl_arena_strdup_n(arena, hs - 1, (size_t)(hlen + 1)),
                          .text_len = hlen + 1, .u32_val = rgba, .line = sl, .col = sc };
            PUSH_TOK(t);
            continue;
        }

        /* String literal */
        if (c == '"') {
            p++; col++;
            size_t bcap = 128, blen = 0;
            char *buf = (char *)malloc(bcap);
            while (*p && *p != '"' && *p != '\n') {
                char ch = *p++; col++;
                if (ch == '\\') {
                    if (!*p || *p == '\n') {
                        fprintf(stderr, "%s:%d:%d: error: incomplete escape in string\n", path, sl, sc);
                        free(buf); free(toks);
                        return false;
                    }
                    char e = *p++; col++;
                    if (e == 'n') ch = '\n';
                    else if (e == 't') ch = '\t';
                    else if (e == 'r') ch = '\r';
                    else if (e == '"') ch = '"';
                    else if (e == '\\') ch = '\\';
                    else ch = e;
                }
                if (blen + 2 >= bcap) { bcap *= 2; buf = (char *)realloc(buf, bcap); }
                buf[blen++] = ch;
            }
            if (*p != '"') {
                fprintf(stderr, "%s:%d:%d: error: unterminated string literal\n", path, sl, sc);
                free(buf); free(toks);
                return false;
            }
            p++; col++;
            buf[blen] = '\0';
            VlToken t = { .kind = TK_STRING, .text = vl_arena_strdup_n(arena, buf, blen),
                          .text_len = (int)blen, .line = sl, .col = sc };
            free(buf);
            PUSH_TOK(t);
            continue;
        }

        /* Number literal (careful with 0..10 range!) */
        if (isdigit((unsigned char)c)) {
            const char *ns = p;
            bool is_float = false;
            if (c == '0' && (p[1] == 'x' || p[1] == 'X')) {
                p += 2; col += 2;
                while (isxdigit((unsigned char)*p)) { p++; col++; }
                size_t len = (size_t)(p - ns);
                char *txt = vl_arena_strdup_n(arena, ns, len);
                uint64_t uv = strtoull(txt, NULL, 16);
                VlToken t = { .kind = TK_INT, .text = txt, .text_len = (int)len,
                              .i_val = (int64_t)uv, .f_val = (double)uv, .line = sl, .col = sc };
                PUSH_TOK(t);
                continue;
            }
            while (isdigit((unsigned char)*p)) { p++; col++; }
            if (p[0] == '.' && isdigit((unsigned char)p[1])) {
                is_float = true;
                p++; col++;
                while (isdigit((unsigned char)*p)) { p++; col++; }
            }
            if ((p[0] == 'e' || p[0] == 'E') &&
                (isdigit((unsigned char)p[1]) || ((p[1] == '+' || p[1] == '-') && isdigit((unsigned char)p[2])))) {
                is_float = true;
                p++; col++;
                if (*p == '+' || *p == '-') { p++; col++; }
                while (isdigit((unsigned char)*p)) { p++; col++; }
            }
            size_t len = (size_t)(p - ns);
            char *txt = vl_arena_strdup_n(arena, ns, len);
            VlToken t = {
                .kind = is_float ? TK_FLOAT : TK_INT,
                .text = txt, .text_len = (int)len,
                .i_val = is_float ? (int64_t)strtod(txt, NULL) : strtoll(txt, NULL, 10),
                .f_val = strtod(txt, NULL),
                .line = sl, .col = sc
            };
            PUSH_TOK(t);
            continue;
        }

        /* Identifiers & Keywords */
        if (isalpha((unsigned char)c) || c == '_') {
            const char *is = p;
            while (isalnum((unsigned char)*p) || *p == '_') { p++; col++; }
            size_t len = (size_t)(p - is);
            char *txt = vl_arena_strdup_n(arena, is, len);
            VlTokKind kind = TK_IDENT;
            for (size_t k = 0; k < sizeof(KWS) / sizeof(KWS[0]); k++) {
                if (strcmp(txt, KWS[k].name) == 0) { kind = KWS[k].kind; break; }
            }
            VlToken t = { .kind = kind, .text = txt, .text_len = (int)len, .line = sl, .col = sc };
            PUSH_TOK(t);
            continue;
        }

        /* Two-character operators */
        VlTokKind ok = TK_EOF;
        int advance = 2;
        if (c == '.' && p[1] == '.') ok = TK_DOTDOT;
        else if (c == '-' && p[1] == '>') ok = TK_ARROW;
        else if (c == '=' && p[1] == '=') ok = TK_EQEQ;
        else if (c == '!' && p[1] == '=') ok = TK_NEQ;
        else if (c == '<' && p[1] == '=') ok = TK_LE;
        else if (c == '>' && p[1] == '=') ok = TK_GE;
        else if (c == '&' && p[1] == '&') ok = TK_ANDAND;
        else if (c == '|' && p[1] == '|') ok = TK_OROR;
        else if (c == '+' && p[1] == '=') ok = TK_PLUSEQ;
        else if (c == '-' && p[1] == '=') ok = TK_MINUSEQ;
        else if (c == '*' && p[1] == '=') ok = TK_STAREQ;
        else if (c == '/' && p[1] == '=') ok = TK_SLASHEQ;
        else {
            advance = 1;
            switch (c) {
                case '+': ok = TK_PLUS; break;
                case '-': ok = TK_MINUS; break;
                case '*': ok = TK_STAR; break;
                case '/': ok = TK_SLASH; break;
                case '%': ok = TK_PERCENT; break;
                case '=': ok = TK_EQ; break;
                case '<': ok = TK_LT; break;
                case '>': ok = TK_GT; break;
                case '!': ok = TK_BANG; break;
                case '?': ok = TK_QUESTION; break;
                case '(': ok = TK_LPAREN; break;
                case ')': ok = TK_RPAREN; break;
                case '{': ok = TK_LBRACE; break;
                case '}': ok = TK_RBRACE; break;
                case '[': ok = TK_LBRACK; break;
                case ']': ok = TK_RBRACK; break;
                case ':': ok = TK_COLON; break;
                case ';': ok = TK_SEMI; break;
                case ',': ok = TK_COMMA; break;
                case '.': ok = TK_DOT; break;
                default:
                    fprintf(stderr, "%s:%d:%d: error: unexpected character '%c'\n", path, sl, sc, c);
                    free(toks);
                    return false;
            }
        }
        VlToken t = { .kind = ok, .text = vl_arena_strdup_n(arena, p, (size_t)advance),
                      .text_len = advance, .line = sl, .col = sc };
        p += advance; col += advance;
        PUSH_TOK(t);
    }

    VlToken eof_t = { .kind = TK_EOF, .text = "<eof>", .text_len = 5, .line = line, .col = col };
    PUSH_TOK(eof_t);

    VlToken *arena_toks = (VlToken *)vl_arena_alloc(arena, (size_t)n * sizeof(VlToken));
    memcpy(arena_toks, toks, (size_t)n * sizeof(VlToken));
    free(toks);
    *out_toks = arena_toks;
    *out_count = n;
    return true;
}
