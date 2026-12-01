// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2025, Marco Menegazzi

#include "base.h"
#include "zcolors.h"
#include "zinc/zinc.h"
#include "zinc/zstate.h"
#include "zmem.h"
#include "zvec.h"

#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <stdarg.h>
#include <sys/stat.h>

#define indent(t) for (u8 i = 0; i < (t); i++) printf("  ");

#define MANGLER_DEFAULT_PREFIX  "_ZN"
#define MANGLER_TYPE_PREFIX     "_ZNM"
#define MANGLER_ANON_PREFIX     "_ZNA"

static char *NodeLabels[] = {
#define X(name, masks) [name] = #name,
#define NODE_BASE

#include "znode.def"

#undef NODE_BASE
#undef X
};

u16 ZNodeMasks[NODE_TYPE_COUNT] = {
#define X(name, masks) [name] = masks,
#define NODE_BASE

#include "znode.def"

#undef NODE_BASE
#undef X
};

static char *levels[] = {
    "error",
    "warning",
    "info"
};
static char *colors[] = {
    "\033[38;2;220;53;69m",   // Error   (red)
    "\033[38;2;255;193;7m",   // Warning (yellow/orange)
    "\033[38;2;23;162;184m",  // Info    (cyan/blue)
};

static void printLog(ZState *, ZLog *);

static char *getHomePath(Allocator *);

#if defined(__linux__) || defined(__APPLE__)
#include <unistd.h>
#include <libgen.h>
#include <pwd.h>

static char *getHomePath(Allocator *allocator) {
    const char *home = getenv("HOME");
    if (!home || !*home) {
        struct passwd *pw = getpwuid(getuid());
        if (pw) home = pw->pw_dir;
    }
    if (!home) return NULL;
    return zstrdup(allocator, (char *)home);
}

#elif _WIN32
#include <windows.h>

static char *getHomePath(Allocator *allocator) {
    const char *home = getenv("USERPROFILE");
    if (!home || !*home) home = getenv("HOME");
    if (!home) return NULL;

    char *out = zstrdup(allocator, home);
    // Normalize to forward slashes to match the rest of the path handling.
    for (char *p = out; *p; p++) if (*p == '\\') *p = '/';
    return out;
}

#endif


static void _stype(ZType *type, char **buff) {
    if (!type) {
        vecunion(*buff, "unknown", 7);
        return;
    }

    switch (type->kind) {
    case Z_TYPE_POINTER:
        vecpush(*buff, '*');
        _stype(type->base, buff);
        break;
    case Z_TYPE_PRIMITIVE: {
        char *str = stoken(type->primitive.token);
        vecunion(*buff, str, strlen(str));
        break;
    }
    case Z_TYPE_FUNCTION:
        vecunion(*buff, "fn (", 4);
        for (usize i = 0; i < veclen(type->func.args); i++) {
            _stype(type->func.args[i], buff);
            if (i < veclen(type->func.args) - 1) vecunion(*buff, ", ", 2);
        }
        vecunion(*buff, ") ", 2);
        _stype(type->func.ret, buff);
        break;
    case Z_TYPE_STRUCT:
        vecunion(*buff, type->strct.name->str, strlen(type->strct.name->str));
        break;
    case Z_TYPE_ARRAY: {
        vecpush(*buff, '[');

        if (type->array.dynamic) {
            vecunion(*buff, "..", 2);
        } else if (type->array.size) {
            char num[32];
            usize len = snprintf(num, sizeof num, "%zu", type->array.size);
            vecunion(*buff, num, len);
        }

        vecpush(*buff, ']');
        _stype(type->array.base, buff);
        break;
    }
    case Z_TYPE_ENUM:
        vecunion(*buff, type->enm.name->str, strlen(type->enm.name->str));
        break;
    case Z_TYPE_TUPLE:
        vecpush(*buff, '(');
        for (usize i = 0; i < veclen(type->tuple); i++) {
            _stype(type->tuple[i], buff);
            if (i < veclen(type->tuple) - 1) vecpush(*buff, ',');
        }
        vecpush(*buff, ')');
        break;
    case Z_TYPE_SUM:
        vecpush(*buff, '(');
        for (usize i = 0; i < veclen(type->sumType); i++) {
            _stype(type->sumType[i], buff);
            if (i != veclen(type->sumType) - 1) {
                vecpush(*buff, ' ');
                vecpush(*buff, '|');
                vecpush(*buff, ' ');
            }
        }
        vecpush(*buff, ')');
        break;
    case Z_TYPE_FACET:
        vecunion(*buff, type->facet.name->str, strlen(type->facet.name->str));
        break;
    case Z_TYPE_OPTIONAL:
        vecpush(*buff, '?');
        _stype(type->optional, buff);
        break;

    case Z_TYPE_NONE:
        vecunion(*buff, "none", 4);
        break;

    case Z_TYPE_NAMESPACE:
        vecunion(*buff, "namespace", 9);
        break;

    case Z_TYPE_RESULT:
        _stype(type->result.success, buff);
        vecpush(*buff, '!');
        _stype(type->result.error, buff);
        break;
    case Z_TYPE_GENERIC:
        vecunion(*buff, "Generic", 7);
        break;

    case Z_TYPE_TYPE:
        vecunion(*buff, "type", 4);
        break;

    default:
        printf("Type %d not handled\n", type->kind);
        break;
    }
}

char *stype(ZType *type) {
    char *buff = vecnew(arenaAllocator, char);
    _stype(type, &buff);
    vecpush(buff, '\0');
    return buff;
}

static const u64 KIND_PRIME[] = {
    #define TYPE(name, prime, masks) [name] = prime,
    #include "ztype.def"
    #undef TYPE
};
_Static_assert(sizeof(KIND_PRIME) / sizeof(KIND_PRIME[0]) == Z_TYPE_COUNT,
               "KIND_PRIME must have exactly one entry per ZTypeKind");

const u16 ZTypeMasks[Z_TYPE_COUNT] = {
    #define TYPE(name, prime, masks) [name] = (masks),
    #include "ztype.def"
    #undef TYPE
};

inline u32 hashtoken(ZToken *tok) {
    char *str = stoken(tok);
    return hashStr(str, strlen(str));
}

u32 hashNode(ZNode *node) {
    return node->type;
}

NOSANITIZE("unsigned-integer-overflow")
static inline u32 hashMix(u32 h, u32 x) {
    return h ^ (x + 0x9e3779b9u + (h << 6) + (h >> 2));
}

static inline u32 hashTypeList(u32 h, ZType **types) {
    h = hashMix(h, (u32)veclen(types));
    for (usize i = 0; i < veclen(types); i++) {
        h = hashMix(h, hashType(types[i]));
    }
    return h;
}

NOSANITIZE("unsigned-integer-overflow")
u32 hashType(ZType *type) {
    if (!type || type->hash) return 0;

    u32 h = (u32)KIND_PRIME[type->kind];

    switch (type->kind) {
    case Z_TYPE_PRIMITIVE:
        h = hashMix(h, hashtoken(type->primitive.token));
        break;
    case Z_TYPE_POINTER:
        h = hashMix(h, hashType(type->base));
        break;
    case Z_TYPE_STRUCT:
        if (type->strct.name) h = hashMix(h, hashtoken(type->strct.name));
        break;
    case Z_TYPE_ARRAY:
        h = hashMix(h, hashType(type->array.base));
        break;
    case Z_TYPE_FUNCTION:
        h = hashMix(h, hashType(type->func.ret));
        h = hashTypeList(h, type->func.args);
        h = hashTypeList(h, type->func.capabilities);
        h = hashMix(h, (u32)veclen(type->func.generics));
        break;
    case Z_TYPE_TUPLE:
        h = hashTypeList(h, type->tuple);
        break;
    case Z_TYPE_GENERIC:
        if (type->generic.name) h = hashMix(h, hashtoken(type->generic.name));
        break;
    case Z_TYPE_FACET:
        if (type->facet.name) h = hashMix(h, hashtoken(type->facet.name));
        h = hashMix(h, (u32)veclen(type->facet.funcs));
        for (usize i = 0; i < veclen(type->facet.funcs); i++) {
            h = hashMix(h, hashType(type->facet.funcs[i]->resolved));
        }
        break;
    case Z_TYPE_ENUM:
        if (type->enm.name) h = hashMix(h, hashtoken(type->enm.name));
        break;
    case Z_TYPE_SUM: {
        u32 acc = 0;
        for (usize i = 0; i < veclen(type->sumType); i++) {
            acc += hashType(type->sumType[i]);
        }
        h = hashMix(h, (u32)veclen(type->sumType));
        h ^= acc;
        break;
    }
    case Z_TYPE_OPTIONAL:
        h = hashMix(h, hashType(type->optional));
        break;
    case Z_TYPE_RESULT:
        h = hashMix(h, hashType(type->result.success));
        h = hashMix(h, hashType(type->result.error));
        break;
    case Z_TYPE_TYPE:
    case Z_TYPE_NAMESPACE:
    case Z_TYPE_NONE:
    case Z_TYPE_COUNT:
        break;
    }

    return h;
}

void printDestructedVar(ZVarDestructPattern *pattern, u8 depth) {
    indent(depth);

    switch (pattern->type) {
    case Z_VAR_LIT:
    case Z_VAR_IDENT:
        printf("%s\n", stoken(pattern->tok));
        break;
    case Z_VAR_PAIR:
        printf("%s:\n", pattern->key->str);
        printDestructedVar(pattern->value, depth + 1);
        break;
    case Z_VAR_ENUM:
        printf("%s::%s\n", pattern->base->str, pattern->prop->str);
        for (usize i = 0; i < veclen(pattern->args); i++)
            printDestructedVar(pattern->args[i], depth + 1);
        break;
    case Z_VAR_SUM:
        printf("%s(\n", stype(pattern->sum.type));
        printDestructedVar(pattern->sum.child, depth + 1);
        indent(depth);
        printf(")\n");
        break;
    default: {
        bool isTuple = pattern->type == Z_VAR_TUPLE;
        ZVarDestructPattern **list = isTuple ?
            pattern->tuple :
            pattern->fields;

        printf("%c\n", isTuple ? '(' : '{');
        for (usize i = 0; i < veclen(list); i++) {
            printDestructedVar(list[i], depth + 1);
        }
        indent(depth);
        printf("%c\n", isTuple ? ')' : '}');
        break;
    }
    }
}

static void printAnnotation(ZAnnotation *arg) {
    switch (arg->kind) {
    case Z_ANN_IDENT:   printToken(arg->ident.tok); break;
    case Z_ANN_LIT:     printToken(arg->literal);   break;
    case Z_ANN_NESTED:
        printf("%s(", stoken(arg->tok));
        for (usize i = 0; i < veclen(arg->nested); i++) {
            printAnnotation(arg->nested[i]);
            if (i != veclen(arg->nested) - 1) printf(", ");
        }
        printf(")");
        break;
    case Z_ANN_ASSIGN:
        printf("%s = ", stoken(arg->assign.name));
        printAnnotation(arg->assign.value);
        break;
    }
}

void printNode(ZNode *node, u8 depth) {
    if (node == NULL) {
        printf("unknown");
        return;
    }

    indent(depth);

    if (node->type >= sizeof(NodeLabels) / sizeof(NodeLabels[0])) {
        printf("Node type '%d' doesn't have a label\n", node->type);
    }
    printf("[%s %s] ", NodeLabels[node->type], stype(node->resolved));

    depth++;
    switch (node->type) {
    case NODE_BREAK:
        if (node->breakStmt.expr) {
            printf("\n");
            printNode(node->breakStmt.expr, depth);
        }
    case NODE_CONTINUE:
        break;
    case NODE_LITERAL:
        printf("Value: ");
        printToken(node->tok);
        break;

    case NODE_IDENTIFIER:
        printf("Name: %s", node->tok->str);
        break;

    case NODE_BINARY:
        printf("Op: ");
        printToken(node->binary.op);
        if (node->binary.overload) printf(" overloaded");
        printf("\n");
        printNode(node->binary.left, depth);
        printNode(node->binary.right, depth);
        return; // Return early to avoid the double newline

    case NODE_VAR_DECL:
        printf("\n");
        printDestructedVar(node->varDecl.pattern, depth);
        if (node->varDecl.rvalue) {
            printf("\n");
            printNode(node->varDecl.rvalue, depth);
        }
        break;

    case NODE_BLOCK:
        printf(" %zu\n", veclen(node->block));
        for (usize i = 0; i < veclen(node->block); i++) {
            printNode(node->block[i], depth);
        }

        return;

    case NODE_FUNC:
        if (node->funcDef.pub) printf("pub ");
        if (node->funcDef.receiver) {
            printf("Receiver: %s", stype(node->funcDef.receiver->field.type));
            printf(" ");
            printToken(node->funcDef.receiver->field.identifier);
            printf(" ");
        } else if (node->funcDef.base) {
            printf("%s::", node->funcDef.base->primitive.token->str);
        }
        printf("%s, Type: %s", stoken(node->funcDef.name), stype(node->resolved->func.ret));
        printf("\n");
        for (usize i = 0; i < veclen(node->funcDef.generics); i++) {
            indent(depth);
            printf("%s", stype(node->funcDef.generics[i]));
            printf("\n");
        }
        indent(depth);
        for (usize i = 0; i < veclen(node->funcDef.annotations); i++) {
            printAnnotation(node->funcDef.annotations[i]);
            if (i != veclen(node->funcDef.annotations) - 1) printf(", ");
        }
        printf("\n");
        printNode(node->funcDef.body, depth);
        return;

    case NODE_CALL:
        printf("\n");
        printNode(node->call.callee, depth);
        for (usize i = 0; i < veclen(node->call.args); i++){
            printNode(node->call.args[i], depth);
        }
        return;

    case NODE_RETURN:
        printf("\n");
        if (node->returnStmt.expr) printNode(node->returnStmt.expr, depth);
        return;

    case NODE_IF:
        printf("Cond: \n");
        printNode(node->ifStmt.cond, depth);
        printNode(node->ifStmt.body, depth);
        if (node->ifStmt.elseBranch) {
            indent(depth - 1);
            printf("[ELSE]\n");
            printNode(node->ifStmt.elseBranch, depth);
        }
        break;
    case NODE_WHILE:
        printf("Cond: \n");
        printNode(node->whileStmt.cond, depth);
        printNode(node->whileStmt.branch, depth);
        break;
    case NODE_EMBED_FIELD:
        if (node->resolved) printf("%s\n", stype(node->resolved));
        break;
    case NODE_FIELD:
        if (node->resolved) printf("%s: ", stype(node->resolved));
        if (node->field.identifier) printf("%s" , node->field.identifier->str);
        break;
    case NODE_STRUCT:
        if (node->structDef.pub) printf("pub ");
        printf("%s[", node->structDef.ident->str);
        for (usize i = 0; i < veclen(node->structDef.generics); i++) {
            printf("%s", stype(node->structDef.generics[i]));
        }
        printf("]\n");
        for (usize i = 0; i < veclen(node->structDef.fields); i++) {
            printNode(node->structDef.fields[i], depth);
        }
        break;
    case NODE_UNARY:
        printf("Op: %s\n", stoken(node->unary.operat));
        printNode(node->unary.operand, depth);
        break;
    case NODE_MODULE:
        printf("Name: %s: %s\n", stoken(node->module.name), zfile_name(node->module.file));
        for (usize i = 0; i < veclen(node->module.root); i++) {
            printNode(node->module.root[i], depth);
        }
        break;

    case NODE_MEMBER: {
        for (usize i = 0; i < veclen(node->memberAccess.path); i++) {
            printf("%d ", node->memberAccess.path[i]);
        }
        printf("\n");
        printNode(node->memberAccess.object, depth);
        indent(depth);
        printToken(node->memberAccess.field);
        break;
    }
    case NODE_TYPEDEF:
        printf(" %s alias for %s",
            node->typeDef.alias->str,
            stype(node->typeDef.type));
        break;
    case NODE_FOREIGN:
        printf("%s\n", stoken(node->foreignDecl.name));
        break;
    case NODE_DEFER:
        printf("\n");
        printNode(node->deferStmt.expr, depth);
        break;
    case NODE_ARRAY_LIT:
        printf(" %zu\n", veclen(node->arraylit));
        for(usize i = 0; i < veclen(node->arraylit); i++) {
            printNode(node->arraylit[i], depth);
        }
        break;
    case NODE_STRUCT_LIT:
        printToken(veclast(node->structlit.chain));
        printf("\n");
        for (usize i = 0; i < veclen(node->structlit.fields); i++) {
            printNode(node->structlit.fields[i], depth);
        }
        break;
    case NODE_SUBSCRIPT:
        printf("\n");
        indent(depth);
        printf("array:\n");
        printNode(node->subscript.arr, depth);
        indent(depth);
        printf("index:\n");
        printNode(node->subscript.index, depth);
        break;
    case NODE_TUPLE_LIT:
        printf("\n");
        ZNode **fields = node->tuplelit;
        for (usize i = 0; i < veclen(fields); i++) {
            printNode(fields[i], depth);
        }
        break;
    case NODE_CAST:
        printf("\n");
        printNode(node->castExpr.expr, depth);
        indent(depth + 1);
        printf("as %s", stype(node->castExpr.info.to));
        break;
    case NODE_SIZEOF:
        printf("%s", stype(node->sizeofExpr.type));
        break;

    case NODE_ENUM:
        printf("%s\n", stoken(node->enumDef.name));

        for (usize i = 0; i < veclen(node->enumDef.fields); i++) {
            printNode(node->enumDef.fields[i], depth);
        }
        break;

    case NODE_ENUM_FIELD:
        printf("%s\n", stoken(node->enumField.name));
        break;

    case NODE_NAMESPACE:
        printf("%s\n", node->tok->str);
        for (usize i = 0; i < veclen(node->block); i++) {
            printNode(node->block[i], depth);
        }
        break;

    case NODE_SLICE:
        printf("\n");
        indent(depth);
        printf("base\n");
        printNode(node->slice.base, depth);
        if (node->slice.start) {
            indent(depth);
            printf("start\n");
            printNode(node->slice.start, depth);
        }
        if (node->slice.end) {
            indent(depth);
            printf("end\n");
            printNode(node->slice.end, depth);
        }
        break;
    case NODE_CAPABILITY:
        printf("\n");
        for (usize i = 0; i < veclen(node->capability.capabilities); i++) {
            printNode(node->capability.capabilities[i], depth);
        }
        printNode(node->capability.block, depth);
        break;
    case NODE_MATCH:
        printf("\n");
        printNode(node->match.cond, depth);
        for (usize i = 0; i < veclen(node->match.arms); i++) {
            printNode(node->match.arms[i], depth);
        }
        break;
    case NODE_ENUM_LIT:
        printf("\n");
        printNode(node->call.callee, depth);
        for (usize i = 0; i < veclen(node->call.args); i++) {
            printNode(node->call.args[i], depth);
        }
        break;
    case NODE_MATCH_ARM:
        printf("\n");
        printDestructedVar(node->matchArm.pattern, depth);
        printNode(node->matchArm.expr, depth);
        break;
    case NODE_FACET:
        printf("%s\n", stoken(node->facet.name));
        for (usize i = 0; i < veclen(node->facet.funcs); i++) {
            printNode(node->facet.funcs[i], depth);
        }
        break;
    case NODE_IMPL:
        printf("%s", stype(node->impl.base));
        printf("\n");

        for (usize i = 0; i < veclen(node->impl.funcs); i++) {
            printNode(node->impl.funcs[i], depth);
        }
        break;
    case NODE_FORIN:
        printf("\n");
        printDestructedVar(node->forin.binding, depth);
        printNode(node->forin.iter, depth);
        printNode(node->forin.body, depth);
        break;

    case NODE_UNWRAP:
        printf("\n");
        printNode(node->unwrap.base, depth);
        printNode(node->unwrap.orExpr, depth);
        break;

    case NODE_INTERPOLATION:
        printf("\n");
        for (usize i = 0; i < veclen(node->interpolation); i++) {
            switch (node->interpolation[i]->type) {
            case Z_INTERP_LIT:
                indent(depth);
                printf("%s\n", stoken(node->interpolation[i]->literal));
                break;
            case Z_INTERP_EXPR:
                printNode(node->interpolation[i]->expr, depth);
                break;
            }
        }
        break;

    default:
            printf("(details not implemented in printer for node %d)",
                    node->type);
            break;
    }
    printf("\n");
}

static inline void sanitize(const char *source, char **buff) {
    while (*source) {
        if (isalnum(*source)) {
            vecpush(*buff, *source);
        } else {
            vecpush(*buff, '_');
            vecpush(*buff, '_');
        }
        source++;
    }
}

static char *_mangler(const char *segments[], const char *prefix) {
    char *mangled = NULL;

    vecunion(mangled, prefix, strlen(prefix));
    for (usize i = 0; segments[i] != NULL; i++) {
        int len = strlen(segments[i]);
        int tmp = len;
        while (tmp) {
            vecpush(mangled, ('0' + tmp % 10));
            tmp /= 10;
        }
        sanitize(segments[i], &mangled);
    }
    vecpush(mangled, '\0');
    return mangled;
}

char *manglerA(const char *segments[]) { return _mangler(segments, MANGLER_ANON_PREFIX); }
char *mangler(const char *segments[]) { return _mangler(segments, MANGLER_DEFAULT_PREFIX); }

/* Encode a ZType into a mangled name buffer.
 * Pointer types get a 'P' prefix; primitives get a length-prefixed name.
 * e.g. String -> "6String", *String -> "P6String" */
void encodeType(ZType *type, char **buf) {
    switch (type->kind) {
    case Z_TYPE_POINTER:
        vecpush(*buf, 'P');
        encodeType(type->base, buf);
        break;
    case Z_TYPE_TUPLE:
        vecpush(*buf, 'T');
        for (usize i = 0; i < veclen(type->tuple); i++) {
            encodeType(type->tuple[i], buf);
        }
        break;
    case Z_TYPE_PRIMITIVE: {
        const char *name = type->primitive.token->str;
        usize len = strlen(name);
        int tmp = len;
        while (tmp) {
            vecpush(*buf, '0' + tmp % 10);
            tmp /= 10;
        }
        vecunion(*buf, name, len);
        break;
    }
    case Z_TYPE_ARRAY:
        if (type->array.dynamic) {
            vecpush(*buf, 'D');
        } else {
            vecpush(*buf, 'A');
            if (type->array.size != 0)
                vecpush(*buf, '0');
        }
        encodeType(type->array.base, buf);
        break;
    case Z_TYPE_FUNCTION:
        vecpush(*buf, 'F');
        encodeType(type->func.ret, buf);
        for (usize i = 0; i < veclen(type->func.args); i++) {
            encodeType(type->func.args[i], buf);
        }
        break;
    case Z_TYPE_STRUCT: {
        vecpush(*buf, 'S');
        const char *name = type->strct.name->str;
        usize len = strlen(name);
        int tmp = len;
        while (tmp) {
            vecpush(*buf, '0' + tmp % 10);
            tmp /= 10;
        }
        vecunion(*buf, name, len);
        break;
    }
    case Z_TYPE_FACET:
        vecpush(*buf, 'I');
        vecunion(*buf, type->facet.name->str, strlen(type->facet.name->str));
        break;
    default: break;
    }
}

/* Mangle a receiver (non-static) method using the _ZNM prefix so it never
 * collides with a static function of the same name on the same type.
 * The full receiver type is encoded, so `for String self` and
 * `for *String self` produce distinct names. */
char *manglerM(ZType *recvType, ZToken *funcName) {
    char *mangled = NULL;
    vecunion(mangled, MANGLER_TYPE_PREFIX, strlen(MANGLER_TYPE_PREFIX));
    encodeType(recvType, &mangled);
    int len = strlen(funcName->str);
    int tmp = len;
    while (tmp) {
        vecpush(mangled, '0' + tmp % 10);
        tmp /= 10;
    }
    vecunion(mangled, funcName->str, (usize)len);
    vecpush(mangled, '\0');
    return mangled;
}

void printSymbol(ZSymbol *symbol) {
    switch (symbol->kind) {
    case Z_SYM_VAR:
        printf("Var(%s) ", symbol->name->str);
        printf("%s", stype(symbol->type));
        break;
    case Z_SYM_FUNC:
        printf("Func(%s)", symbol->name->str);
        printf("%s", stype(symbol->type));
        break;
    case Z_SYM_STRUCT:
        printf("Struct(%s)", symbol->name->str);
        printf("%s", stype(symbol->type));
        break;
    default: return;
    }
    printf("\n");
}

static void _ssymbol(ZSymbol *symbol, char **buff) {
    if (!symbol) return;
    char *i = stoken(symbol->name);
    const char *type = "";
    switch (symbol->kind) {
    case Z_SYM_VAR:     type = "Var";       break;
    case Z_SYM_FUNC:    type = "Func";      break;
    case Z_SYM_STRUCT:  type = "Struct";    break;
    default: return;
    }
    vecunion(*buff, type, strlen(type));
    vecunion(*buff, i, strlen(i));
    vecunion(*buff, ") ", 2);
    i = stype(symbol->type);
    vecunion(*buff, i, strlen(i));
}

char *ssymbol(Allocator *a, ZSymbol *symbol) {
    char *buff = vecnew(a, char);
    _ssymbol(symbol, &buff);
    return buff;
}

void printScope(ZScope *scope) {
    if (!scope) return;
    printf("\n\n==== Scope(len: %zu, depth: %d) ====\n",
            veclen(scope->symbols), scope->depth);

    for (usize i = 0; i < veclen(scope->symbols); i++) {
        printSymbol(scope->symbols[i]);
    }
    printf("\n==== End scope ====\n");
    printScope(scope->parent);
}
extern ZNode *LangItems[Z_LANG_COUNT];

typedef struct {
    const char *key;
    ZTokenType type;
} KeywordEntry;

static const KeywordEntry Keywords[] = {
    #define DEF(id, str, _) { str, id },

    #define TOK_FLOWS
    #define TOK_TYPES

    #include "ztok.def"

    #undef TOK_TYPES
    #undef TOK_FLOWS

    #undef DEF
    { NULL, 0 }
};

static void init_keywords(ZState *state) {
    mapinitzsv(state->keywords, state->allocator);
    const KeywordEntry *entry = Keywords;
    while (entry->key) {
        zsv sv = zsv_from(entry->key, strlen(entry->key));
        mapput(state->keywords, sv, entry->type);
        entry++;
    }
}

static void init_shards(ZState *state) {
    state->tokens = NULL;
    vecreserve(state->tokens, Z_IDENT_SHARDS);
    for (usize i = 0; i < Z_IDENT_SHARDS; i++) {
        vecpush(state->tokens, ((ZTokenMap){
            .keys   = NULL,
        }));
        ZTokenMap *map = state->tokens + i;
        mapinitzsv(map->keys, state->allocator);
        pthread_mutex_init(&map->mutex, NULL);
    }
}

/* Everything a compilation allocates lives in its own arena (plus one arena per
 * module, see ZModuleAllocator), so freestate releases it all at once. */
ZState *zActiveState = NULL;

ZState *makestate() {
    memset(LangItems, 0, sizeof(LangItems));
    Allocator *allocator        = getArenaAllocator();
    if (!allocator) return NULL;

    ZState *self                = zalloc(heapAllocator, ZState);
    *self                       = (ZState){ 0 };

    self->currentPhase          = Z_PHASE_LEXICAL;
    self->homePath              = getHomePath(allocator);
    self->canAdvance            = true;
    self->allocator             = allocator;
    self->fileTable             = ft_create();
    self->tokens                = NULL;

    init_keywords(self);
    init_shards(self);

#if Z_COMPILER
    self->cli.emit              = Z_EMIT_EXE;
    self->cli.optimizationLevel = '2';
    self->cli.ltoMode           = Z_LTO_OFF;
    self->cli.mode              = Z_MODE_RELEASE;
#endif

    zActiveState                = self;
    return self;
}

void freestate(ZState *state) {
    if (!state) return;
    if (zActiveState == state) zActiveState = NULL;

    /* Don't leave this thread's default pointing at an arena about to be freed. */
    if (vecDefaultAllocator == state->allocator) useAllocator(NULL);

#if Z_COMPILER
    disposeTargetMachine(state);
#endif

    ft_destroy(state->fileTable);
    adestroy(state->allocator);
    afree(heapAllocator, state);
}

/* Format a printf-style message into a freshly allocated, NUL-terminated
 * string. Does not consume `args` destructively beyond a single pass. */
static char *vformat(Allocator *a, const char *fmt, va_list args) {
    va_list copy;
    va_copy(copy, args);
    int len = vsnprintf(NULL, 0, fmt, copy);
    va_end(copy);
    if (len < 0) return NULL;

    char *out = aalloc(a, (size_t)len + 1);
    if (out) vsnprintf(out, (size_t)len + 1, fmt, args);
    return out;
}

static _Thread_local ZLog **logSink = NULL;

ZLog **setLogSink(ZLog **sink) {
    ZLog **prev = logSink;
    logSink = sink;
    return prev;
}

ZLog *vmakelog( ZState *state,
                ZLogLevel level,
                char *filename,
                ZToken *tok,
                const char *src_file,
                int src_line,
                const char *fmt,
                va_list args) {
    ZLog log = { 0 };// zalloc(state->allocator, ZLog);

    log.filename    = filename;
    log.level       = level;
    log.token       = tok;
    log.src_file    = src_file;
    log.src_line    = src_line;

    log.code        = Z_DIAG_NONE;
    log.hint        = NULL;
    log.notes       = NULL;

    log.message     = vformat(state->allocator, fmt, args);
    log.phase       = state->currentPhase;
    ZLog *res       = NULL;
    if (logSink) {
        vecpush(*logSink, log);
        res = &veclast(*logSink);
    } else {
        vecpush(state->logs, log);
        res = &veclast(state->logs);
    }

    return res;
}

static pthread_mutex_t logLock = PTHREAD_MUTEX_INITIALIZER;

static bool logAcquire(void) {
    if (logSink) return false;
    pthread_mutex_lock(&logLock);
    return true;
}

static void logRelease(bool locked) {
    if (locked) pthread_mutex_unlock(&logLock);
}

#define LOG_FUNC(name, level)                                                   \
void name(ZState *state, ZToken *tok, const char *src_file,                     \
            int src_line, const char *fmt, ...) {                               \
    bool locked = logAcquire();                                                 \
    va_list args;                                                               \
    va_start(args, fmt);                                                        \
                                                                                \
    vmakelog(state, level,                                                      \
        tok ? (char *)tokfilename(state, tok) : NULL,                           \
        tok,                                                                    \
        src_file,                                                               \
        src_line,                                                               \
        fmt,                                                                    \
        args);                                                                  \
                                                                                \
    va_end(args);                                                               \
    logRelease(locked);                                                         \
}

LOG_FUNC(_error,    Z_ERROR)
LOG_FUNC(_warning,  Z_WARNING)
LOG_FUNC(_info,     Z_INFO)
LOG_FUNC(_debug,    Z_DEBUG)

static const ZDiagnostic ZDiagnostics[] = {
    [Z_DIAG_NONE] = (ZDiagnostic){ NULL, NULL, NULL, 0 },
    #define DIAG(code, level, msg, hint) [code] = (ZDiagnostic){ #code, msg, hint, level },
    #include "zdiag.def"
    #undef DIAG
};

ZLog *_log(ZState *state, ZToken *tok, ZDiagCode code,
                 const char *src_file, int src_line, ...) {
    bool locked = logAcquire();

    va_list args;
    va_start(args, src_line);
    ZLog *log = vmakelog(state, ZDiagnostics[code].level,
                         tok ? (char *)tokfilename(state, tok) : NULL,
                         tok, src_file, src_line,
                         ZDiagnostics[code].message, args);
    va_end(args);

    log->code = code;
    log->hint = (char *)ZDiagnostics[code].hint;

    logRelease(locked);
    return log;
}

void flushLogs(ZState *state, ZLog *logs) {
    if (veclen(logs) == 0) return;
    pthread_mutex_lock(&logLock);
    for (usize i = 0; i < veclen(logs); i++)
        vecpushwith(state->logs, logs[i], state->allocator);
    pthread_mutex_unlock(&logLock);
}

ZLog *emitHint(ZLog *log, const char *fmt, ...) {
    if (!log) return log;
    bool locked = logAcquire();

    va_list args;
    va_start(args, fmt);
    log->hint = vformat(heapAllocator, fmt, args);
    va_end(args);

    logRelease(locked);
    return log;
}

ZLog *emitNote(ZLog *log, ZToken *tok, const char *fmt, ...) {
    if (!log) return log;
    bool locked = logAcquire();

    va_list args;
    va_start(args, fmt);
    char *message = vformat(heapAllocator, fmt, args);
    va_end(args);

    ZLogNote *note = zalloc(heapAllocator, ZLogNote);
    note->token = tok;
    note->message = message;
    vecpush(log->notes, note);

    logRelease(locked);
    return log;
}

static bool fileExists(const char *path) {
    struct stat st;
    return stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

static bool isAbsolutePath(const char *path) {
    if (path[0] == sep) return true;
    // Windows absolute path: "C:/..." or "C:\..."
    return path[0] && path[1] == ':' && (path[2] == '/' || path[2] == '\\');
}

static char *joinPath(Allocator *a, ZState *state, const char *dir, const char *module, const char *suffix) {
    usize len = strlen(dir) + 1 + strlen(module) + strlen(suffix) + 1;
    char *out = znalloc(a, char, len);
    if (*dir)   snprintf(out, len, "%s%c%s%s", dir, sep, module, suffix);
    else        snprintf(out, len, "%s%s", module, suffix);
    return out;
}

static char *packagesDir(Allocator *a, ZState *state) {
    return joinPath(a, state, state->homePath ? state->homePath : "", ".zinc", "/packages");
}

/* Tries <dir>/<module>/lib.zn, then <dir>/<module>.zn. */
static char *resolveIn(Allocator *a, ZState *state, const char *dir, const char *module) {
    char *path = joinPath(a, state, dir, module, "/" ENTRY_IMPORT_FILE ".zn");
    if (fileExists(path)) return path;

    path = joinPath(a, state, dir, module, ".zn");
    if (fileExists(path)) return path;
    return NULL;
}

/* Resolves an import string (e.g. "std/list") to a file path.
 * The lookup is relative to the importing file first, then the package directory:
 *   1. <dir>/<module>/lib.zn
 *   2. <dir>/<module>.zn
 *   3. ~/.zinc/packages/<module>/lib.zn or ~/.zinc/packages/<module>.zn
 * It returns null if none of them exists.
 * */
char *resolveImport(Allocator *a, ZState *state, char *filename, const char *module) {
    if (isAbsolutePath(module)) return resolveIn(a, state, "", module);

    char *dir = ".";
    if (filename) {
        dir = zstrdup(a, filename);
        char *slash = strrchr(dir, sep);
        if (!slash) dir = ".";
        else if (slash == dir) slash[1] = 0;
        else slash[0] = 0;
    }

    char *path = resolveIn(a, state, dir, module);
    if (path) return path;

    return resolveIn(a, state, packagesDir(a, state), module);
}

static void printLineHighlight(ZState *state, ZToken *tok, const char *color) {
    if (!tok) return;
    const char *lineStart = tokline(state, tok);
    if (!lineStart) return;

    char num[32];

    ZFile *f = zfile_get(state->fileTable, tok->file_id);
    ZTokenPosition pos = zfile_getpos(f, tok->offset);

    snprintf(num, sizeof(num), "%u", pos.row);
    usize numlen = strlen(num);

    u8 padding = 0;
    if (numlen < 6) {
        while(6 - numlen >= padding) {
            putchar(' ');
            padding++;
        }
    } else putchar(' ');

    printf("%s |", num);

    while (*lineStart && *lineStart != '\n') {
            putchar(*lineStart);
            lineStart++;
    }
    lineStart = tokline(state, tok);
    putchar('\n');


    padding = numlen < 6 ? 8 : numlen + 1;
    while (padding-- > 0) putchar(' ');
    putchar('|');
    printf("%s", color);
    u32 i = 1;
    zsv tt = toksv(state, tok);
    while (lineStart++ != tt.ptr) {
        putchar(' ');
        i++;
    }
    putchar('^');
    i++;

    for (; i < pos.col + tok->len; i++) {
        putchar('~');
    }

    printf("%s\n", COLOR_RESET(state));
}

ZDiagnostic get_diagnostics(ZDiagCode code) {
    return ZDiagnostics[code];
}

static void printLog(ZState *state, ZLog *log) {
    if (log->filename) printf("  %s", log->filename);
    if (state->cli.debug) {
        printf("[%s:%d]", log->src_file, log->src_line);
    }
    printf(":");

    ZToken *t = log->token;
    if (t) {
        ZFile *f = zfile_get(state->fileTable, t->file_id);
        ZTokenPosition pos = zfile_getpos(f, t->offset);
        printf("%u:%u: ", pos.row, pos.col);
    }

    printf("\n  %s%s%s%s",
        COLOR_BOLD(state),
        state->cli.noColor ? "" : colors[log->level],
        levels[log->level],
        COLOR_RESET(state));

    if (log->code != Z_DIAG_NONE)
        printf(
            "%s[%s]%s",
            COLOR_BOLD(state),
            ZDiagnostics[log->code].code,
            COLOR_RESET(state));
    printf(": %s\n", log->message);

    if (log->token) printLineHighlight(state, log->token, state->cli.noColor ? "" : colors[log->level]);

    /* Cause chain: each note may point at its own span. */
    for (usize i = 0; i < veclen(log->notes); i++) {
        ZLogNote *note = log->notes[i];
        printf("  %snote%s: %s\n",
           COLOR_BOLD(state), COLOR_RESET(state), note->message
        );
        if (note->token) printLineHighlight(state, note->token, COLOR_BOLD(state));
    }

    if (log->hint)
        printf(
            "  %shint%s: %s\n",
            COLOR_BOLD(state), COLOR_RESET(state),
            log->hint);
}

bool canAdvance(ZState *state) {
    bool advance = true;
    for (usize i = 0; i < veclen(state->logs) && advance; i++) {
        advance = state->logs[i].level != Z_ERROR;
    }
    return advance;
}

void printLogs(ZState *state) {
    for (usize i = 0; i < veclen(state->logs); i++) {
        printLog(state, state->logs + i);
    }
}

/*
ZType *none         = NULL;
ZType *u0Type       = NULL;
ZType *charType     = NULL;
ZType *u1Type       = NULL;
ZType *u64Type      = NULL;
ZType *modType      = NULL;
ZType *strType      = NULL;
ZType *interpType   = NULL;
ZRegion *rawRegion  = NULL;
*/

void initPrimitiveTypes(ZState *state) {
    if (state->consts.initialized) return;
    state->consts.initialized = true;
    /* Cached in globals and reused by every later state (the LSP makes one per
     * request), so they must outlive any single state's arena. */
    Allocator *allocator    = arenaAllocator;
    state->consts.none      = maketype          (allocator, Z_TYPE_NONE);
    state->consts.u0Type    = makePrimitiveType (allocator, TOK_VOID);
    state->consts.charType  = makePrimitiveType (allocator, TOK_CHAR);
    state->consts.u1Type    = makePrimitiveType (allocator, TOK_BOOL);
    state->consts.u64Type   = makePrimitiveType (allocator, TOK_U64);
    state->consts.modType   = maketype          (allocator, Z_TYPE_NAMESPACE);
    state->consts.strType               = maketype(allocator, Z_TYPE_ARRAY);
    state->consts.strType->array.base   = state->consts.charType;
    state->consts.strType->array.size   = 0;
    state->consts.typeType      = maketype(allocator, Z_TYPE_TYPE);
    // state->consts.rawRegion     = copy(allocator, ZRegion, ((ZRegion){
    //     .depth  = 0,
    //     .name   = "raw",
    //     .origin = NULL
    // }));
}
