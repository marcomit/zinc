#ifndef ZCLI_H
#define ZCLI_H

#include "zinc/zforward.h"
#include "zinc/zinc.h"

typedef enum {
    Z_OK = 0,
    Z_INVALID_COMMAND,
    Z_INVALID_STATE,
    Z_LEXICAL_ERROR,
    Z_SYNTAX_ERROR,
    Z_SEMANTIC_ERROR,
    Z_CODEGEN_ERROR,
} ZErrorCode;

typedef enum {
    Z_CMD_NEEDS_INPUT = 1 << 0x00
} ZCliFlags;

typedef struct ZArgs ZArgs;
typedef ZErrorCode (*ZCliCallback)(ZWorkspace *, const ZArgs *);
typedef struct ZCliCommand ZCliCommand;
struct ZCliCommand {
    const char      *name;
    const char      *summary;
    struct option   *options;

    int minArgs;
    int maxArgs;

    ZCliCallback    callback;
    ZCliCommand     *subcommand;

    /* The number of arguments this command expect.
     * e.g. the command build needs the file as input. */
    int             argc;
};


/* The command line, parsed before any ZState exists, so the state and the
 * workspace are created already configured. */
struct ZArgs {
    /* Owns what parsing allocates (inputs, -l/-L/-Xlinker strings). `build`
     * borrows from it, so free the args after the workspace. */
    Allocator           *allocator;
    char                *entry_file;
    const ZCliCommand   *cmd;

    ZStateOptions       state;
    ZBuildOptions       build;

    /* Positional arguments (e.g. the entry file). */
    vec(char *)         inputs;
    bool                dumpAst;
};

/* Fills `out` from argv. On failure prints the reason and usage, and returns
 * the exit code (Z_INVALID_COMMAND); `out` then needs no freeArgs. */
ZErrorCode parseArgs(int argc, char **argv, ZArgs *out);
void freeArgs(ZArgs *);

const ZCliCommand *getCmd(int *, char ***);
void usage(char *);

#endif //!ZCLI_H
