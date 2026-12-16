#ifndef ZSTATE_H
#define ZSTATE_H

#define Z_IDENT_SHARDS (1 << 6)

#include "zforward.h"
#include <pthread.h>
#include <time.h>

#include "zmem.h"
#include "zconfig.h"
#include "ztok.h"
#include "znode.h"
#include "zmap.h"
#include "zvec.h"
#include "zstr.h"
#include "zpool.h"
#include "zfile.h"

typedef enum {
    Z_LTO_OFF = 0,
    Z_LTO_THIN,
    Z_LTO_FULL
} ZLTOMode;

typedef enum {
    Z_EMIT_EXE,
    Z_EMIT_OBJ,
    Z_EMIT_IR,
    Z_EMIT_ASM
} ZEmitMode;

static char sep = '/';

typedef struct {
    ZType *none;
    ZType *u0Type;
    ZType *charType;
    ZType *u1Type;
    ZType *u64Type;
    ZType *modType;
    ZType *strType;
    ZType *interpType;
    ZType *typeType;
    // ZRegion *rawRegion;

    bool initialized;
} ZConsts;

#define consts(state, var) ((state)->consts.var)

typedef struct {
    const char      *code;
    const char      *message;
    const char      *hint;
    const ZLogLevel level;
} ZDiagnostic;

typedef ZMap(zsv, ZTokenType) ZKeywordMap;
typedef struct {
    ZMap(zsv, zstr) keys;
    pthread_mutex_t mutex;
} ZTokenMap;

/* Options shared by every workspace of a ZState. Pass NULL to makestate for
 * the defaults (all zero). */
typedef struct {
    bool            debug;
    bool            noColor;

#if Z_COMPILER
    /* Print per-phase timings and memory usage. */
    bool            verbose;
#endif

    /* The number of concurrent jobs for the thread pool.
     * if 0 the pool fetches the number of cpu. Ignored when `pool` is set. */
    usize           jobs;

    /* Borrow an existing pool instead of creating one. The state does not
     * destroy a borrowed pool: its owner must outlive the state. */
    ZPool           *pool;
} ZStateOptions;

typedef struct {
    /* Options the frontend (lexer/parser/sem) reads: shared by every mode. */
    bool            unusedVar;
    bool            unusedFunc;
    bool            unusedStruct;

    bool            noInject;

#if Z_COMPILER
    char            *output;

    bool            skipLLVMValidation;
    bool            nostdlib;

    char            optimizationLevel;
    ZLTOMode        ltoMode;

    char            *targetTriple;
    char            *targetCPU;
    char            *targetFeatures;
    ZEmitMode       emit;
    ZMode           mode;

    /* Extra arguments should be passed in the linker. */
    char            **extraArgs;
#endif
} ZBuildOptions;

struct ZWorkspace {
    const char      *name;
    ZState          *state;
    Allocator       *allocator;
    int             group;

    ZFileTable      *fileTable;
    ZFile           *entryFile;
    vec(ZLog)       logs;
    ZPhase          currentPhase;
    bool            canAdvance;
    ZBuildOptions   options;
    ZConsts         consts;
    ZNode           *langItems[Z_LANG_COUNT];

#if Z_COMPILER
    /* Size of the pointer in bytes (used for usize/isize).
     * Initialized inside the code generator after creating the target.
     * */
    usize           pointerSize;

    /* opaque LLVMTargetMachineRef. */
    void            *targetMachine;

    /* Data layout string. */
    char            *dataLayout;

    /* Triple used for codegen. */
    char            *resolvedTriple;

    /* Indicates the start time of the current phase to calculate the diagnostics. */
    struct timespec phaseTime;
#endif
};

struct ZState {
    Allocator           *allocator;
    ZPool               *pool;
    bool                ownsPool;
    ZStateOptions       options;
    char                *homePath;
    ZKeywordMap         keywords;
    vec(ZTokenMap)      tokens;
    vec(ZWorkspace *)   workspaces;
};

#define ENTRY_IMPORT_FILE "lib"

extern _Thread_local ZWorkspace *zActiveState;

ZBuildOptions default_build_options(void);

ZWorkspace *create_workspace(ZState *, const char *name, const ZBuildOptions *options);
void free_workspace(ZWorkspace *);
ZState *makestate(const ZStateOptions *);
void freestate(ZState *);
bool canAdvance(ZWorkspace *);
void initPrimitiveTypes(ZWorkspace *);
zstr put_ident(ZState *, zsv, u64);

char *readfile(Allocator *, char *);
char *zstrdup(Allocator *, char *);
char *zstrndup(Allocator *, char *, usize);

char *mangler(const char *[]);
char *manglerA(const char *[]);

char *resolveImport(Allocator *, ZWorkspace *, char *, const char *);
// bool visit(ZState *, char *);
// void undoVisit(ZState *);

void _error  (ZWorkspace *, ZToken *, const char *, int, const char *, ...);
void _warning(ZWorkspace *, ZToken *, const char *, int, const char *, ...);
void _info   (ZWorkspace *, ZToken *, const char *, int, const char *, ...);
void _debug  (ZWorkspace *, ZToken *, const char *, int, const char *, ...);

#define error(state, tok, ...)   _error  (state, tok, __FILE__, __LINE__, __VA_ARGS__)
#define warning(state, tok, ...) _warning(state, tok, __FILE__, __LINE__, __VA_ARGS__)
#define info(state, tok, ...)    _info   (state, tok, __FILE__, __LINE__, __VA_ARGS__)
#define debug(state, tok, ...)   _debug  (state, tok, __FILE__, __LINE__, __VA_ARGS__)

ZLog *_log(ZWorkspace *, ZToken *, ZDiagCode, const char *, int, ...);
ZLog *emitHint  (ZLog *, const char *, ...);
ZLog *emitNote  (ZLog *, ZToken *, const char *, ...);

#define zlog(state, tok, code, ...) \
    _log(state, tok, code, __FILE__, __LINE__, ##__VA_ARGS__)

ZDiagnostic get_diagnostics(ZDiagCode code);
void printLogs(ZWorkspace *);
bool hasMask(ZNode *, u16);

#endif // ZSTATE_H
