// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2025, Marco Menegazzi

#include "zinc/zinc.h"

struct ZAnnotationSpec {
    const char          *name;
    u32                 spec;
    ZLangItemType       langItem;
    ZAnnotationTarget   targetMask;
    u8                  minArg, maxArg;
    bool                repeatable;
    ZAnnotationSpec     *args;
};

struct ZAnnotationQuery {
    const char *name;
    ZAnnotationQuery *args;
};


static const ZAnnotationSpec Literal = {
    NULL, Z_ANN_LIT, 0, Z_TRG_ANY, 0, 0, true, NULL
};

#define None { NULL, 0, 0, 0, 0, 0, false, NULL }
#define ANNOTATION_LIT(l) (ZAnnotationSpec){ l, Z_ANN_IDENT, 0, Z_TRG_FUNC, 0, 0, true, NULL }

static ZAnnotationSpec LangItemsSpec[] = {
    #define LANG(id, name, type, func, valid) { name, Z_ANN_IDENT, id, Z_TRG_##type, 0, 0, false, NULL },
    #include "zlang.def"
    #undef LANG
    None,
};

static ZAnnotationSpec InlineArgs[] = {
    ANNOTATION_LIT("always"),
    ANNOTATION_LIT("never"),
    None
};

static ZAnnotationSpec Annotations[] = {
    { "lang",           Z_ANN_NESTED,               0,              Z_TRG_ANY,      1, 1, false, LangItemsSpec  },
    { "here",           Z_ANN_IDENT,                Z_LANG_HERE,    Z_TRG_VAR,      0, 0, false, NULL           },
    { "export",         Z_ANN_IDENT | Z_ANN_ASSIGN, 0,              Z_TRG_FUNC,     0, 0, true,
        (ZAnnotationSpec[]){ Literal, None }
    },

    { "inline",         Z_ANN_IDENT | Z_ANN_NESTED, 0,              Z_TRG_FUNC,     1, 1, true, InlineArgs      },

    { "packed",         Z_ANN_IDENT,                0,              Z_TRG_STRUCT,   0, 0, false, NULL           },
    { "cold",           Z_ANN_IDENT,                0,              Z_TRG_FUNC,     0, 0, false, NULL           },

    { "overload",       Z_ANN_NESTED,               0,              Z_TRG_FUNC,     1, 1, true,
        (ZAnnotationSpec[]){ Literal, None }
    },

    { "allow_empty",    Z_ANN_IDENT,                0,              Z_TRG_FUNC,     0, 0, true, NULL            },
    { "print_ast",      Z_ANN_IDENT,                0,              Z_TRG_ANY,      0, 0, true, NULL            },
    { "maybe_unused",   Z_ANN_IDENT,                0,              Z_TRG_STMT,     0, 0, true, NULL,           },
    { "sealed",         Z_ANN_IDENT,                0, Z_TRG_ENUM | Z_TRG_STRUCT,   0, 0, true, NULL            },
    { "deprecated",     Z_ANN_NESTED,               0,              Z_TRG_FUNC,     1, 1, true,
        (ZAnnotationSpec[]){ Literal, None }
    },

    { "callconv",       Z_ANN_NESTED,               0, Z_TRG_FUNC,                  1, 1, true,
        (ZAnnotationSpec[]){
            ANNOTATION_LIT("c"),
            ANNOTATION_LIT("tail"),
            None
        }
    },

    None
};

typedef void (*AnnotationFunc)(ZWorkspace *, ZNode *, ZAnnotation *);

#define FLAG(flag, mask) (((flag) & (mask)) != 0)

static void analyzeAnnotation(
    ZWorkspace *state, ZNode *node, ZAnnotation *annotation,
    ZAnnotationSpec *spec, u16 targetMask) {
    ZAnnotationSpec *item   = NULL;
    bool mistargeted        = false;

    for (; spec->spec; spec++) {
        if (spec->name) {
            if (strcmp(spec->name, stoken(annotation->tok)) != 0)    continue;
        } else if (!FLAG(annotation->kind, spec->spec))              continue;

        if (!FLAG(spec->targetMask, Z_TRG_ANY | targetMask)) {
            mistargeted = true;
            continue;
        }

        if (!FLAG(annotation->kind, spec->spec)) {
            zlog(state, annotation->tok, Z5001);
            return;
        }
        item = spec;
        break;
    }

    if (!item) {
        if (mistargeted) {
            zlog(state, annotation->tok, Z5002, stoken(annotation->tok));
        } else {
            zlog(state, annotation->tok, Z5003, stoken(annotation->tok));
        }
        return;
    }
    if (item->langItem) {
        if (state->langItems[item->langItem]) {
            zlog(state, annotation->tok, Z5004, stoken(state->langItems[item->langItem]->tok));
            return;
        }
        annotation->ident.li = item->langItem;
        state->langItems[item->langItem] = node;
    }

    if (annotation->kind == Z_ANN_NESTED) {
        usize len = veclen(annotation->nested);
        if (len < item->minArg || len > item->maxArg) {
            zlog(state, annotation->tok,
                Z5005,
                item->minArg, item->maxArg, len
            );
            return;
        }
        for (usize i = 0; i < veclen(annotation->nested); i++) {
            analyzeAnnotation(
                state, node, annotation->nested[i], item->args, targetMask
            );
        }
    } else if (annotation->kind == Z_ANN_ASSIGN) {
        analyzeAnnotation(
            state, node, annotation->assign.value, item->args, targetMask
        );
    }
}

static bool isRepeatable(ZAnnotation *annotation) {
    for (ZAnnotationSpec *spec = Annotations; spec->spec; spec++) {
        if (!spec->name)                                        continue;
        if (strcmp(spec->name, stoken(annotation->tok)) != 0)   continue;
        return spec->repeatable;
    }
    return false;
}

void analyzeAnnotations(ZWorkspace *state, ZNode *node) {
    if (!node) return;

    ZAnnotation **annotations   = NULL;
    u16 targetMask              = 0;

    switch (node->type) {
    case NODE_ENUM:
        annotations = node->annotations;
        targetMask  = Z_TRG_ENUM;
        break;
    case NODE_FUNC:
        annotations = node->annotations;
        targetMask  = Z_TRG_FUNC;
        break;
    case NODE_STRUCT:
        annotations = node->annotations;
        targetMask  = Z_TRG_STRUCT;
        break;
    case NODE_FOREIGN:
        annotations = node->annotations;
        targetMask  = Z_TRG_FOREIGN;
        break;
    case NODE_IMPL:
        annotations = node->annotations;
        targetMask  = Z_TRG_IMPL;

        /* Methods carry their own annotations and are never visited by the
         * top-level walk in discoverGlobalScope. */
        for (usize i = 0; i < veclen(node->decl.implDef.funcs); i++) {
            analyzeAnnotations(state, node->decl.implDef.funcs[i]);
        }
        break;
    case NODE_FACET:
        annotations = node->annotations;
        targetMask  = Z_TRG_FACET;
        break;
    default:
        annotations = node->annotations;
        if (node->type & NODE_STMT_MASK)        targetMask = Z_TRG_STMT;
        else if (node->type & NODE_EXPR_MASK)   targetMask = Z_TRG_EXPR;
        else annotations = NULL;
        /* Not every declaration accepts annotations; that is not an error. */
        return;
    }

    hashset_t seen = NULL;

    for (usize i = 0; i < veclen(annotations); i++) {
        if (!hashset_insert(&seen, stoken(annotations[i]->tok))
            && !isRepeatable(annotations[i])) {
            zlog(state, annotations[i]->tok,
                Z5006,
                stoken(annotations[i]->tok)
            );
            continue;
        }
        analyzeAnnotation(state, node, annotations[i], Annotations, targetMask);
    }

    hashset_free(&seen);
}

usize annLen(ZAnnotation *a) {
    if (!a)             return 0;
    switch (a->kind) {
    case Z_ANN_ASSIGN:  return 1;
    case Z_ANN_NESTED:  return veclen(a->nested);
    default:            return 0;
    }
}

ZAnnotation *annArg(ZAnnotation *a, usize i) {
    if (!a) return NULL;
    switch (a->kind) {
    case Z_ANN_ASSIGN:
        if (i != 0) return NULL;
        return a->assign.value;
    case Z_ANN_NESTED:
        if (i >= veclen(a->nested)) return NULL;
        return a->nested[i];
    default: return NULL;
    }
}

ZAnnotation *queryArg(ZAnnotation *a, const char *name) {
    if (!a) return NULL;
    switch (a->kind) {
    case Z_ANN_ASSIGN:
        if (strcmp(stoken(a->assign.value->tok), name) != 0) return NULL;
        return a->assign.value;
    case Z_ANN_NESTED:
        return query(a->nested, name);
    default: return NULL;
    }
}

ZAnnotation *queryFrom(ZAnnotation **anns, const char *name, usize *cursor) {
    usize i = cursor ? *cursor : 0;
    for (; i < veclen(anns); i++) {
        if (strcmp(stoken(anns[i]->tok), name) == 0) {
            if (cursor) *cursor = i + 1;
            anns[i]->used = true;
            return anns[i];
        }
    }
    return NULL;
}

ZAnnotation *query(ZAnnotation **anns, const char *name) {
    return queryFrom(anns, name, NULL);
}

ZLangItemType getLangItemType(ZNode *node) {
    if (!node) return Z_LANG_NONE;
    ZAnnotation **anns = NULL;

    switch (node->type) {
    case NODE_FOREIGN:  anns = node->annotations;   break;
    case NODE_IMPL:     anns = node->annotations;   break;
    case NODE_FUNC:     anns = node->annotations;   break;
    case NODE_STRUCT:   anns = node->annotations;   break;
    case NODE_ENUM:     anns = node->annotations;   break;
    case NODE_FACET:    anns = node->annotations;   break;
    case NODE_IDENTIFIER: return node->identNode.li;
    default: break;
    }

    ZAnnotation *lang = query(anns, "lang");
    if (!lang) return Z_LANG_NONE;
    lang = annArg(lang, 0);
    return lang->ident.li;
}


