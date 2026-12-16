// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2025, Marco Menegazzi

#include "zinc/zfile.h"
#include "zinc/zinc.h"
#include "zmem.h"
#include <ctype.h>
#include <string.h>

typedef struct {
    Allocator   *allocator;
    ZWorkspace      *state;
    ZFile       *file;
    ZMap(zsv, zstr) ident_map;

    /* Pointer to the current text */
    char *current;

    /* List of generated tokens */
    ZToken **tokens;

    /* Pointer to the start of the current line */
    char *line;

    /* Current position of the text */
    u32 row, col;

    /* Track if newline was seen since last token */
    bool sawNewline;

    /* Track the depth of {} brackets, used for string interpolation. */
    i64 depth;
} ZLexer;

u16 ZTokenMask[] = {
#define DEF(name, n, masks) [name] = (u16)masks,

#define TOK_FLOWS
#define TOK_TYPES
#define TOK_DYN
#define TOK_SYMBOLS

#include "ztok.def"

#undef TOK_FLOWS
#undef TOK_TYPES
#undef TOK_DYN
#undef TOK_SYMBOLS

#undef DEF
};

static bool emitNextToken(ZLexer *, ZToken **);

inline bool tokmask(ZToken *tok, u16 mask) {
    return ZTokenMask[tok->type] & mask;
}

ZToken *tok_new(ZLexer *l, ZTokenType type, char *start, char *end) {
    return copy(l->allocator, ((ZToken){
        .type       = type,
        .file_id    = zfile_id(l->file),
        .offset     = (u32)(start - zfile_content(l->file)),
        .len        = (u32)(end - start)
    }));
}

ZTokenStream *maketokstream(Allocator *allocator, ZToken **tokens, ZTokenStream *prev) {
    ZTokenStream *self = zalloc(allocator, ZTokenStream);
    self->list = tokens;
    self->current = 0;
    self->prev = prev;
    self->end = veclen(tokens);
    return self;
}

// FNV-1a is defined to wrap modulo 2^32; the unsigned overflow is intentional
// (and legal C), so exempt it from -fsanitize=unsigned-integer-overflow.
NOSANITIZE("unsigned-integer-overflow")
u32 hashStr(const char *buff, size_t len) {
    return (u32)zs_hash(zsv_new(buff, len));
}

ZTokenType findKeyword(ZWorkspace *state, const char *ident, size_t len) {
    zsv sv = zsv_from(ident, len);
    ZTokenType *t = mapget(state->state->keywords, sv);
    return t ? *t : TOK_IDENT;
}

ZToken *maketoken(Allocator *allocator,
                  ZTokenType type,
                  u32 file_id,
                  u32 offset,
                  u32 len) {
    return copy(allocator, ((ZToken){
        .type = type,
        .file_id = file_id,
        .offset = offset,
        .len = len
    }));
}

ZToken *makeident(Allocator *allocator, char *name, u32 file_id, u32 offset) {
    ZToken *self = maketoken(allocator, TOK_IDENT, file_id, offset, strlen(name));
    self->str = name;
    return self;
}

static ZToken *makeinteger(Allocator *allocator,
                           i64 value,
                           u32 file_id,
                           u32 offset,
                           u32 len) {
    ZToken *self = maketoken(allocator, TOK_INT_LIT, file_id, offset, len);
    self->integer = value;
    return self;
}

static ZToken *makefloat(Allocator *allocator, double value, u32 file_id, u32 offset, u32 len) {
    ZToken *self = maketoken(allocator, TOK_FLOAT_LIT, file_id, offset, len);
    self->floating = value;
    return self;
}

static ZToken *makestring(Allocator *allocator,
                          char *str,
                          u32 file_id,
                          u32 offset,
                          u32 len) {
    ZToken *self = maketoken(allocator, TOK_STR_LIT, file_id, offset, len);
    self->str = str;
    return self;
}

bool tokeneq(ZToken *a, ZToken *b) {
    if (!a || !b) return false;
    if (a->type != b->type) return false;

    if (a->type == TOK_IDENT || tokmask(a, TOK_FLOWS_MASK)) {
        return a->str == b->str || strcmp(a->str, b->str) == 0;
    }

    return true;
}

static inline void setSourceLoc(ZLexer *l, ZToken *tok) {
    // tok->col = l->col;
    // tok->row = l->row;
    tok->file_id = zfile_id(l->file);
}

static inline void addToken(ZLexer *l, ZToken *token) {
    setSourceLoc(l, token);
    vecpush(l->tokens, token);
}

/* Last emitted token, or NULL when nothing has been emitted yet. */
static inline ZToken *lastToken(ZLexer *l) {
    return veclen(l->tokens) ? veclast(l->tokens) : NULL;
}

static void next(ZLexer *l) {
    if (!l || !l->current || !*l->current) return;
    if (*l->current == '\n') {
        l->row++;
        l->col = 0;
        l->line = l->current + 1;
        l->sawNewline = true;
    } else {
        l->col++;
    }
    l->current++;
}

static inline void skip(ZLexer *l, u8 chars) {
    while (chars-- > 0) next(l);
}

static u32 decodeUtf8(char **src) {
    u8 c = (u8)**src;
    if ((c & 0x80) == 0x00) {
        (*src)++;
        return c;
    } else if ((c & 0xE0) == 0xC0) {
        if (((u8)(*src)[1] & 0xC0) != 0x80) { (*src)++; return 0xFFFD; }
        u32 cp = c & 0x1F; (*src)++;
        cp = (cp << 6) | ((u8)**src & 0x3F); (*src)++;
        return cp;
    } else if ((c & 0xF0) == 0xE0) {
        if (((u8)(*src)[1] & 0xC0) != 0x80 ||
            ((u8)(*src)[2] & 0xC0) != 0x80) { (*src)++; return 0xFFFD; }
        u32 cp = c & 0x0F; (*src)++;
        cp = (cp << 6) | ((u8)**src & 0x3F); (*src)++;
        cp = (cp << 6) | ((u8)**src & 0x3F); (*src)++;
        return cp;
    } else if ((c & 0xF8) == 0xF0) {
        if (((u8)(*src)[1] & 0xC0) != 0x80 ||
            ((u8)(*src)[2] & 0xC0) != 0x80 ||
            ((u8)(*src)[3] & 0xC0) != 0x80) { (*src)++; return 0xFFFD; }
        u32 cp = c & 0x07; (*src)++;
        cp = (cp << 6) | ((u8)**src & 0x3F); (*src)++;
        cp = (cp << 6) | ((u8)**src & 0x3F); (*src)++;
        cp = (cp << 6) | ((u8)**src & 0x3F); (*src)++;
        return cp;
    }
    (*src)++;
    return 0xFFFD;
}

static u32 decodeHexCode(ZLexer *l, char **src, int len) {
    (*src)++;
    u32 cp = 0;

    for (int i = 0; i < len; i++) {
        char c = **src;
        if (!c) {
            zlog(l->state, lastToken(l), Z1001);
            return 0xFFFD;
        }
        if      (c >= '0' && c <= '9') cp = (cp << 4) | (u32)(c - '0');
        else if (c >= 'a' && c <= 'f') cp = (cp << 4) | (u32)(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') cp = (cp << 4) | (u32)(c - 'A' + 10);
        else {
            zlog(l->state, lastToken(l), Z1002);
            return 0xFFFD;
        }
        (*src)++;
    }

    return cp;
}

static u32 scanEscapeChar(ZLexer *l, char **src) {
    switch (**src) {
    case 'n':  (*src)++; return '\n';
    case 't':  (*src)++; return '\t';
    case 'r':  (*src)++; return '\r';
    case '\\': (*src)++; return '\\';
    case '"':  (*src)++; return '"';
    case '\'': (*src)++; return '\'';
    case '0':  (*src)++; return '\0';
    case 'u': return decodeHexCode(l, src, 4);
    case 'U': return decodeHexCode(l, src, 8);
    default: {
        u32 cp = (u8)**src;
        (*src)++;
        return cp;
    }
    }
}

static void pushCodepointUtf8(char **buff, u32 cp) {
    if (cp < 0x80) { // starts with 0
        vecpush(*buff, (char)cp);
    } else if (cp < 0x800) { // starts with 110
        vecpush(*buff, (char)(0xC0 | (cp >> 6)));
        vecpush(*buff, (char)(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) { // starts with 1110
        vecpush(*buff, (char)(0xE0 | (cp >> 12)));
        vecpush(*buff, (char)(0x80 | ((cp >> 6) & 0x3F)));
        vecpush(*buff, (char)(0x80 | (cp & 0x3F)));
    } else { // starts with 11110
        vecpush(*buff, (char)(0xF0 | (cp >> 18)));
        vecpush(*buff, (char)(0x80 | ((cp >> 12) & 0x3F)));
        vecpush(*buff, (char)(0x80 | ((cp >> 6) & 0x3F)));
        vecpush(*buff, (char)(0x80 | (cp & 0x3F)));
    }
}

static ZToken **scanInterpolatedString(ZLexer *l) {
    if (*l->current != '{') return NULL;
    ZToken **list = NULL;
    i64 baseDepth = l->depth;

    ZToken *startInterp = tok_new(
        l, TOK_STR_START, l->current, l->current+1
    );
    next(l);
    l->depth++;
    vecpush(list, startInterp);

    ZToken *curr = NULL;
    while (emitNextToken(l, &curr)) {
        if (!curr) break;
        setSourceLoc(l, curr);
        if (curr->type == TOK_RBRACKET && l->depth == baseDepth) {
            curr->type = TOK_STR_END;
            vecpush(list, curr);
            break;
        }
        vecpush(list, curr);
    }
    return list;
}

static ZToken *_scanString(ZLexer *l, const char *begin, const char *end, bool nl_check) {
    Allocator *a = l->allocator;
    usize blen = strlen(begin), elen = strlen(end);
    bool interpolated = *l->current == '#';
    if (interpolated) next(l);
    if (strncmp(l->current, begin, blen) != 0) return NULL;
    for (usize i = 0; i < blen; i++) next(l);

    char *start = l->current;
    ZLexer src  = *l;
    char *buff  = NULL;

    ZToken **list = NULL;
    while (*src.current && strncmp(src.current, end, elen) != 0) {
        u32 cp;
        if (*src.current == '\r' && (src.current[1] == '\n')) {
            next(&src);
            continue;
        }

        if (*src.current == '\n') {
            src.col = 0;
            src.row++;
            src.sawNewline = true;
            src.line = src.current + 1;
            if (nl_check) printf("Unterminated string literal\n");
        }
        if (*src.current == '\\' && *(src.current + 1)) {
            next(&src);
            cp = scanEscapeChar(l, &src.current);
        } else if (interpolated && *src.current == '{') {
            vecpush(buff, '\0');
            ZToken *lit = makestring(
                a, zstrdup(a, buff), zfile_id(l->file),
                (u32)(start - zfile_content(l->file)),
                (u32)(src.current - start)
            );
            setSourceLoc(l, lit);
            vecpush(list, lit);
            l->col          += src.col;
            l->current      = src.current;
            ZToken **stream = scanInterpolatedString(l);
            vecunion(list, stream, veclen(stream));
            src = *l;
            vecsetlen(buff, 0);
            continue;
        } else {
            cp = decodeUtf8(&src.current);
        }
        pushCodepointUtf8(&buff, cp);
    }

    if (strncmp(src.current, end, elen) == 0) {
        for (usize i = 0; i < elen; i++) next(&src);
    }
    else {
        ZToken *tok = tok_new(l, TOK_STR_LIT, start - 1, l->current);
        // tok->row    = l->row;
        // tok->col    = l->col;
        zlog(l->state, tok, Z1003);
        return NULL;
    }
    vecpush(buff, '\0');
    *l = src;

    char *litStart = start - blen - (interpolated ? 1 : 0);
    ZToken *lit = makestring(
        a, buff, zfile_id(l->file),
        (u32)(litStart - zfile_content(l->file)),
        (u32)(l->current - litStart)
    );
    if (interpolated) {
        // Push the last literal
        if (veclen(buff) > 1) vecpush(list, lit);

        ZToken *stream = maketoken(
            a, TOK_STREAM, zfile_id(l->file),
            (start - 1) - zfile_content(l->file),
            l->current - (start - 1)
        );
        stream->stream = list;
        return stream;
    } else return lit;

    return NULL;
}

static inline ZToken *scanString(ZLexer *l) {
    return _scanString(l, "\"", "\"", false);
}

static inline ZToken *scanMultiLineString(ZLexer *l) {
    return _scanString(l, "\"\"\"", "\"\"\"", false);
}

static ZToken *makeRune(ZLexer *l, u32 codepoint, char *start, char *end) {
    ZToken *self = maketoken(
        l->allocator, TOK_RUNE_LIT, zfile_id(l->file),
        (u32)(start - zfile_content(l->file)),
        (u32)(end - start)
    );
    self->integer = (i64)codepoint;
    return self;
}

static ZToken *scanRune(ZLexer *l) {
    if (*l->current != '\'') return NULL;
    char *start = l->current;
    char *src = l->current + 1;

    if (!*src) return NULL;

    u32 cp;
    if (*src == '\\' && *(src + 1)) {
        src++;
        cp = scanEscapeChar(l, &src);
    } else {
        cp = decodeUtf8(&src);
    }

    if (*src != '\'') return NULL;
    src++;

    l->current = src;
    return makeRune(l, cp, start, src);
}

static bool match(ZLexer *l, char c) {
    if (*l->current == c) {
        next(l);
        return true;
    }
    return false;
}
static inline ZTokenType _scanSymbol(ZLexer *l) {
    char c = *l->current;
    ZLexer prev = *l;
    next(l);
    switch (c) {
    case '^':   return TOK_CAP;
    case '%':   return TOK_MOD;
    case '\'':  return TOK_QUOTE;
    case '(':   return TOK_LPAREN;
    case ')':   return TOK_RPAREN;
    case '[':   return TOK_LSBRACKET;
    case ']':   return TOK_RSBRACKET;
    case '{':   return TOK_LBRACKET;
    case '}':   return TOK_RBRACKET;
    case ';':   return TOK_SEMICOLON;
    case '?':   return TOK_OPT;
    case '@':   return TOK_AT;
    case ',':   return TOK_COMMA;
    case '-':
        if (match(l, '>')) return TOK_ARROW;
        if (match(l, '=')) return TOK_SELF_MINUS;
        return TOK_MINUS;
    case '+':
        if (match(l, '=')) return TOK_SELF_PLUS;
        return TOK_PLUS;
    case '*':
        if (match(l, '=')) return TOK_SELF_MUL;
        return TOK_STAR;
    case '/':
        if (match(l, '=')) return TOK_SELF_DIV;
        return TOK_DIV;
    case '|':
        if (match(l, '=')) return TOK_SELF_BITOR;
        return TOK_BITOR;
    case '&':
        if (match(l, '=')) return TOK_SELF_BITAND;
        return TOK_REF;
    case '~':
        if (match(l, '=')) return TOK_SELF_BITXOR;
        return TOK_BITNOT;
    case '>':
        if (match(l, '=')) return TOK_GTE;
        if (match(l, '>')) return match(l, '=') ? TOK_SELF_BITR : TOK_BITR;
        return TOK_GT;
    case '!':
        if (match(l, '=')) return TOK_NOTEQ;
        return TOK_ESCL;
    case '.':
        if (match(l, '.')) return TOK_DOUBLE_DOT;
        return TOK_DOT;
    case '<':
        if (match(l, '=')) return TOK_LTE;
        if (match(l, '-')) return TOK_LARROW;
        if (match(l, '<')) {
            if (match(l, '=')) return TOK_SELF_BITL;
            return TOK_BITL;
        }
        return TOK_LT;
    case '=':
        if (match(l, '=')) return TOK_EQEQ;
        return TOK_EQ;
    case ':':
        if (match(l, ':')) return TOK_DOUBLE_COLON;
        if (match(l, '=')) return TOK_ASSIGN;
        return TOK_COLON;
    case '#':
        if (strncmp(l->current, "import", 6) == 0) {
            skip(l, 6);
            return TOK_IMPORT;
        }
        return TOK_HASHTAG;
    default:
        *l = prev;
        return TOK_COUNT;
    }
}

/*TODO: Replace the else-if chain with the trie. */
static ZToken *scanSymbol(ZLexer *l) {
    Allocator *a = l->allocator;
    ZToken *sym = NULL;
    const char *curr = l->current;
    u32 offset = (u32)(l->current - zfile_content(l->file));
    u32 file_id = zfile_id(l->file);

    ZTokenType type = _scanSymbol(l);

    if (type == TOK_COUNT) {
        zlog(l->state, lastToken(l), Z1004);
        return NULL;
    } else {
        usize len = l->current - curr;
        sym = maketoken(a, type, file_id, offset, (u32)len);
    }

    if      (sym->type == TOK_LBRACKET) l->depth++;
    else if (sym->type == TOK_RBRACKET) l->depth--;
    return sym;
}

static ZToken *scanHexNumber(ZLexer *l) {
    if (strncmp(l->current, "0x", 2) != 0) return NULL;
    next(l); next(l);
    char *start = l->current;
    while (isdigit(*l->current) ||
            (tolower(*l->current) >= 'a' &&
             tolower(*l->current) <= 'f')) next(l);

    errno = 0;
    unsigned long long value = strtoull(start, NULL, 16);
    if (errno == ERANGE) zlog(l->state, lastToken(l), Z1005, start);

    char *lit   = start - 2;
    u32 len     = (u32)(l->current - lit);
    u32 file_id = zfile_id(l->file);
    u32 offset  = (u32)(lit - zfile_content(l->file));
    return makeinteger(l->allocator, (i64)value, file_id, offset, len);
}

static ZToken *scanBinNumber(ZLexer *l) {
    if (strncmp(l->current, "0b", 2) != 0) return NULL;
    next(l); next(l);
    char *start = l->current;

    Allocator *a = l->allocator;
    while (*l->current == '0' || *l->current == '1') next(l);
    if (start == l->current) {
        u32 offset      = (u32)(start - 2 - zfile_content(l->file));
        u32 len         = (u32)(l->current - (start - 2));
        ZToken *tok     = maketoken(
            a, TOK_INT_LIT, zfile_id(l->file), offset, len
        );
        // tok->row = l->row;
        // tok->col = l->col;
        error(
            l->state, tok,
            "Invalid binary literal"
        );
    }

    errno = 0;
    unsigned long long value = strtoull(start, NULL, 2);
    if (errno == ERANGE) zlog(l->state, lastToken(l), Z1005, start);

    return makeinteger(
        a, (i64)value,
        zfile_id(l->file),
        (u32)(start - 2 - zfile_content(l->file)),
        (u32)(l->current - (start - 2))
    );
}

static ZToken *scanNumber(ZLexer *l) {
    char *start = l->current;
    if (strncmp(start, "0x", 2) == 0) {
        return scanHexNumber(l);
    } else if (strncmp(start, "0b", 2) == 0) {
        return scanBinNumber(l);
    }

    if (!isdigit(*l->current)) return NULL;

    while (isdigit(*l->current)) next(l);

    bool isFloat = false;
    if (*l->current == '.' && isdigit(*(l->current + 1))) {
        isFloat = true;
        next(l);  // consume '.'
        while (isdigit(*l->current)) next(l);
    }

    // Handle scientific notation (e.g., 1e10, 1.5e-3)
    if (*l->current == 'e' || *l->current == 'E') {
        isFloat = true;
        next(l);  // consume 'e' or 'E'
        if (*l->current == '+' || *l->current == '-') next(l);
        if (!isdigit(*l->current)) {
            zlog(l->state, lastToken(l), Z1006);
            return NULL;
        }
        while (isdigit(*l->current)) next(l);
    }

    if (isFloat) {
        errno = 0;
        double value = strtod(start, NULL);
        if (errno == ERANGE) zlog(l->state, lastToken(l), Z1007, start);

        return makefloat(
            l->allocator, value, zfile_id(l->file),
            (u32)(start - zfile_content(l->file)),
            (u32)(l->current - start)
        );
    }

    errno = 0;
    long long value = strtoll(start, NULL, 10);
    if (errno == ERANGE) zlog(l->state, lastToken(l), Z1005, start);

    return makeinteger(
        l->allocator, value, zfile_id(l->file),
        (u32)(start - zfile_content(l->file)),
        (u32)(l->current - start)
    );
}

/* The local lexer table is dropped for now.
 * It takes +1% of extra memory with the version without the global table
 * */
zstr get_ident_cached(ZLexer *l, const char *ptr, usize len) {
    zsv sv  = zsv_new(ptr, len);
    u64 h   = zs_hash(sv);
    // zstr *c = mapget(l->ident_map, sv);
    // if (c) return *c;
    zstr s  = put_ident(l->state->state, sv, h);
    // mapput(l->ident_map, sv, s);
    return s;
}

static ZToken *scanLiteral(ZLexer *l) {
    if (!isalpha(*l->current) && *l->current != '_') return NULL;

    char *start = l->current;
    while (isalnum(*l->current) || *l->current == '_') next(l);

    size_t len = l->current - start;
    ZTokenType type = findKeyword(l->state, start, len);

    if (type == TOK_IDENT) {
        return makeident(
            l->allocator, get_ident_cached(l, start, len),
            zfile_id(l->file), start - zfile_content(l->file)
        );
    }

    // Also set str field for keywords so getMacroByName can compare them
    ZToken *tok = maketoken(
        l->allocator, type, zfile_id(l->file),
        (u32)(start - zfile_content(l->file)),
        (u32)(l->current - start)
    );

    tok->str = zstrndup(l->allocator, start, len);
    return tok;
}

static inline void skipSpaces(ZLexer *l) {
    while (*l->current && isspace(*l->current)) next(l);
}

static void skipInlineComments(ZLexer *l) {
    if (!*l->current || !*(l->current + 1)) return;
    if (*l->current != '/' || *(l->current + 1) != '/') return;

    while (*l->current && *l->current != '\n') next(l);
    if (*l->current) next(l);

}

static void skipMultilineComments(ZLexer *l) {
    if (!*l->current || !*(l->current + 1)) return;
    if (*l->current != '/' || *(l->current + 1) != '*') return;

#if Z_LSP
    char *start = l->current;
#endif

    next(l); next(l);
    while (*l->current && l->current + 1) {
        if (*l->current == '*' && *(l->current + 1) == '/') break;
        next(l);
    }
    if (!l->current[0] || !l->current[1]) {
        zlog(l->state, lastToken(l), Z1008);
        return;
    }

#if Z_LSP
    char *end = l->current;
#endif

#if Z_LSP
    addToken(l, maketoken(
        l->allocator, TOK_COMMENT, zfile_id(l->file),
        (u32)(start - zfile_content(l->file)), (u32)(end - start)
    ));
#endif

    next(l); next(l);
}

ZLexer *makelexer(Allocator *allocator, ZWorkspace *state, ZFile *file) {
    ZLexer *self    = zalloc(allocator, ZLexer);
    char *program   = zfile_content(file);
    usize len       = strlen(program);

    self->allocator     = allocator;
    self->row           = 1;
    self->col           = 0;
    self->tokens        = NULL;
    self->file          = file;
    self->current       = program;
    self->line          = program;
    self->state         = state;
    self->sawNewline    = true;  // First token is "after" a newline
    self->depth         = 0;

    vecreservewith(self->tokens, len >> 2, allocator);
    mapinitzsv(self->ident_map, allocator);

    return self;
}

static bool emitNextToken(ZLexer *l, ZToken **curr) {
    while (true) {
        char *start = l->current;
        skipSpaces(l);
        skipInlineComments(l);
        skipMultilineComments(l);
        if (l->current == start) break;
    }

    if (!*l->current) return false;

    char *s = l->current;
    if (*s == '#') s++;
    if (strncmp(s, "\"\"\"", 3) == 0) {
        *curr = scanMultiLineString(l);
    } else if (*s == '"') {
        *curr = scanString(l);
    } else if (*l->current == '\'') {
        *curr = scanRune(l);
        if (!*curr) *curr = scanSymbol(l);
    } else if (isalpha(*l->current) || *l->current == '_') {
        *curr = scanLiteral(l);
    } else if (isdigit(*l->current)) {
        *curr = scanNumber(l);
    } else {
        *curr = scanSymbol(l);
    }

    if (*curr) {
        (*curr)->newlineBefore = l->sawNewline;
        l->sawNewline       = false;
    }

    return true;
}

static vec(u32) scanLineStarts(Allocator *allocator, const char *content) {
    vec(u32) line_starts = NULL;
    usize len = strlen(content);
    vecreservewith(line_starts, len / 30 + 1, allocator);
    vecpush(line_starts, 0);

    for (const char *cur = content; (cur = strchr(cur, '\n')); cur++)
        vecpush(line_starts, (u32)(cur + 1 - content));

    return line_starts;
}

static ZToken **scanFile(Allocator *allocator, ZWorkspace *state, ZFile *f) {
    ZLexer *l = makelexer(allocator, state, f);
    ZToken *curr;

    while (emitNextToken(l, &curr)) {
        if (!curr) {
            zlog(l->state, lastToken(l), Z1004);
            next(l);
        } else {
            addToken(l, curr);
        }

    }
    vec(u32) line_starts = scanLineStarts(allocator, zfile_content(f));
    zfile_set_line_starts(f, line_starts);
    return l->tokens;
}

ZToken **ztokenizeSource(Allocator *allocator, ZWorkspace *state, char *source) {
    state->currentPhase = Z_PHASE_LEXICAL;
    ZFile *f = zfile_create(allocator, NULL, source);
    return scanFile(allocator, state, f);
}

ZToken **ztokenize(Allocator *allocator, ZWorkspace *state, ZFile *f) {
    return scanFile(allocator, state, f);
}
