#ifndef ZPOOL_H
#define ZPOOL_H

#include "zmem.h"

#define POOL_NOGROUP ((int)0x21092005)

typedef struct {
    void        *ctx;
    usize       worker;
    Allocator   *allocator;
} ZTaskCtx;

typedef void (*ZTaskFn)(ZTaskCtx *);
typedef struct ZPool ZPool;

ZPool *pool_create(Allocator *allocator, usize threads);
int pool_create_group(ZPool *);
void pool_submit(ZPool *pool, int group, ZTaskFn fn, void *ctx);
void pool_wait(ZPool *pool, int group);
void pool_destroy(ZPool *pool);
void pool_allocator_stats(ZPool *pool, usize *used, usize *size);

#endif // ZPOOL_H
