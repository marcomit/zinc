#ifndef ZABI_H
#define ZABI_H

#include "zinc/zinc.h"
#include "zmir.h"
#include "zgen.h"

typedef enum {
    Z_ARG_DIRECT,   // pass as-is (scalars, pointers)
    Z_ARG_EXTEND,   // small int, as-is + zeroext/signext
    Z_ARG_COERCE,   // reinterpret the bytes as `coerce`: i64, [2 x i64], [4 x float], {double, i64}
    Z_ARG_INDIRECT, // pointer to a copy; for a return value this means `sret`
    Z_ARG_IGNORE,   // zero-sized, not passed at all
} ZABIKind;

typedef struct {
    ZABIKind    kind;
    ZMIRTypeRef coerce;
    bool        flatten;
    bool        byval;
    bool        sext;
    usize       align;
} ZABIArg;

typedef struct { ZABIArg ret; ZABIArg *args; } ZABIFunc;

ZABIFunc zabiClassify(ZCodegen *, ZType *fnType);

#endif
