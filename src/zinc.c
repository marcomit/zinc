// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2025, Marco Menegazzi

#include "zinc/zinc.h"
#include "zcli.h"
#include "zinc/zstate.h"

#include <time.h>
#include <stdlib.h>
#include <stdio.h>
#include <signal.h>
#include <time.h>

static ZState *state    = NULL;

static void handler(int sig) {
    void *array[20];
    size_t size;

    size = backtrace(array, 20);
    write(STDERR_FILENO, "Error: signal received\n", 23);
    backtrace_symbols_fd(array, size, STDERR_FILENO);

    if (state && state->options.debug)
        for (usize i = 0; i < veclen(state->workspaces); i++)
            printLogs(state->workspaces[i]);
    _exit(128 + sig);
}

int main(int argc, char **argv) {
#define err(code, ...) { fprintf(stderr, __VA_ARGS__); usage(program); return code; }

    init_allocators();

    char *program = *argv;

    if (argc < 2) err(Z_INVALID_COMMAND, "Invalid argument\n");

    signal(SIGSEGV, handler);
    signal(SIGTRAP, handler);

    ZArgs args;
    ZErrorCode res = parseArgs(argc, argv, &args);
    if (res != Z_OK) return res;

    state = makestate(&args.state);
    if (!state) {
        freeArgs(&args);
        err(Z_INVALID_STATE, "Invalid state\n");
    }

    useAllocator(state->allocator);

    ZWorkspace *workspace = create_workspace(state, "Target Program", &args.build);
    if (!workspace) {
        freestate(state);
        freeArgs(&args);
        err(Z_INVALID_STATE, "Invalid state\n");
    }

    res = args.cmd->callback(workspace, &args);

    ZState *done = state;
    state = NULL;
    freestate(done);
    freeArgs(&args);

    return res;
}
