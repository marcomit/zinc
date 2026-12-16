#ifndef ZTOK_H
#define ZTOK_H

#include "base.h"
#include "zmem.h"
#include "zforward.h"
#include "zconfig.h"
#include "zstr.h"
#include <assert.h>

typedef enum {

#define DEF(id, str, m) id,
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
    TOK_COUNT
} ZTokenType;
_Static_assert(TOK_COUNT < 256, "the token type is represented as an 8-bit integer, please upgrade it to u32.");

typedef struct ZToken ZToken;

typedef struct { u32 row, col; } ZTokenPosition;

struct ZToken {
    union { char *str; i64 integer; f64 floating; bool boolean; ZToken **stream; };
    u32 file_id, offset, len;
    u8  type;
    bool newlineBefore;
};

typedef struct ZTokenStream {
    ZToken **list;
    usize current;
    usize end;
    struct ZTokenStream *prev;
} ZTokenStream;

typedef enum {
    Z_ERROR,
    Z_WARNING,
    Z_INFO,
    Z_DEBUG
} ZLogLevel;

typedef enum {
    Z_PHASE_LEXICAL,
    Z_PHASE_SYNTAX,
    Z_PHASE_SEMANTIC,
    Z_PHASE_GENERATE
} ZPhase;

/* Stable diagnostic codes, generated from the catalog in zdiag.def.
 * Z_DIAG_NONE (0) marks a log created without a catalog entry. */
typedef enum {
    Z_DIAG_NONE = 0,

    #define DIAG(code, level, msg, hint) code,
    #include "zdiag.def"
    #undef DIAG

    Z_DIAG_COUNT
} ZDiagCode;

/* A secondary, located annotation attached to a diagnostic: the "cause"
 * chain ("previously defined here", "required by this bound", ...). Each note
 * carries its own optional span so it can point at a different token. */
typedef struct {
    char            *message;
    ZToken          *token;
} ZLogNote;

typedef struct {
    char            *filename;
    char            *message;
    ZToken          *token;
    ZLogLevel       level;
    ZPhase          phase;

    /* Catalog code (Z_DIAG_NONE when emitted via the raw error()/warning()
     * path). Drives `--explain` and stable, message-agnostic tests. */
    ZDiagCode       code;

    /* Single actionable suggestion. May be a static catalog default or a
     * formatted string produced by emitHint(). NULL when absent. */
    char            *hint;

    /* Cause chain, appended by emitNote(). vec (NULL == empty). */
    ZLogNote        **notes;

    const char      *src_file;
    int             src_line;
} ZLog;


ZToken **ztokenize(Allocator *, ZWorkspace *, ZFile *);
ZToken **ztokenizeSource(Allocator *, ZWorkspace *, char *);
ZToken *maketoken(Allocator *, ZTokenType, u32 file_id, u32 offset, u32 len);
ZToken *makeident(Allocator *, char *content, u32 file_id, u32 offset);
ZTokenStream *maketokstream(Allocator *, ZToken **, ZTokenStream *);
bool tokeneq(ZToken *, ZToken *);
bool tokmask(ZToken *, u16);

u32 hashStr(const char *, usize);
u32 hashtoken(ZToken *);

char *stoken(ZToken *);
char *tokname(ZTokenType);
ZFile *tokfile(ZWorkspace *, ZToken *);
const char *tokfilename(ZWorkspace *, ZToken *);
const char *toksource(ZWorkspace *, ZToken *);
const char *tokline(ZWorkspace *, ZToken *);
zsv toksv(ZWorkspace *, ZToken *);
u32 tokcol(ZToken *);
void printToken(ZToken *);
void printTokens(ZToken **);

#endif // ZTOK_H
