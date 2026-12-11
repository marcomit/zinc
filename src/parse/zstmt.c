#include "zinc/znode.h"
#include "zinc/zstate.h"
#include "zinc/ztok.h"
#include "zparse.h"

static ZNode *parseVarFrom(ZParser *parser, ZVarDestructPattern *p) {
    ZType *type = NULL;
    ZNode *expr = NULL;
    bool constant = false, uninit = false;
    if (check(parser, TOK_ASSIGN) || check(parser, TOK_DOUBLE_COLON)) {
        if (check(parser, TOK_DOUBLE_COLON)) constant = true;
        consume(parser);

        if (check(parser, TOK_OPT)) {
            uninit = true;
            if (!constant) zlog(parser->state, peek(parser), Z202B);
            consume(parser);
        } else {
            expr = parseExpr(parser);
            if (!expr && !constant) zlog(parser->state, peek(parser), Z202B);
        }


    } else if (match(parser, TOK_COLON)) {
        type = parseType(parser);
        guard(type);
        if (match(parser, TOK_EQ)) expr = parseMultiExpr(parser);
    } else {
        return NULL;
    }
    ZNode *v = makenodevar(parser->allocator, p, type, expr);
    v->varDecl.constant = constant;
    v->varDecl.uninit   = uninit;
    return setspan(parser, v, p->tok);
}


static ZNode *parseCapabilityHeader(ZParser *parser) {
    ZParserSnapshot snapshot = store(parser);

    ZVarDestructPattern *p = tryParse(parser, parseMultiDestructVar(parser, false));
    if (p && (check(parser, TOK_COLON)      ||
            check(parser, TOK_ASSIGN)       ||
            check(parser, TOK_DOUBLE_COLON))) {
        return parseVarFrom(parser, p);
    } else {
        undo(parser, snapshot);
        return parseExpr(parser);
    }
}

ZNode *parseCapabilityBlock(ZParser *parser) {
    ZToken *start = peek(parser);
    expect(parser, TOK_WITH);

    ZNode **capabilities    = NULL;
    ZNode *capability       = NULL;
    do {
        capability = parseCapabilityHeader(parser);
        if (!capability) {
            zlog(parser->state, peek(parser), Z2013);
            return NULL;
        }
        vecpush(capabilities, capability);
    } while (!check(parser, TOK_LBRACKET)   &&
             !check(parser, TOK_DO)         &&
              match(parser, TOK_SEMICOLON)  );

    ZToken *cur = peek(parser);
    ZNode *block = NULL;
    if (!cur->newlineBefore) {
        block = parseBlockOrInline(parser, false);
    }

    ZNode *capabilityBlock                      = makenode(parser->allocator, NODE_CAPABILITY);
    capabilityBlock->capability.capabilities    = capabilities;
    capabilityBlock->capability.block           = block;
    capabilityBlock->capability.isInline        = block == NULL ? true : false;
    return setspan(parser, capabilityBlock, start);
}

ZNode *parseCompoundOperator(ZParser *parser, ZNode *left) {
    if (!left) return NULL;

    if (!checkMask(parser, TOK_SELF_OPERATOR)) return left;
    ZToken *op = consume(parser);

    ZNode *right = parseExpr(parser);

    if (!right) return NULL;

    ZNode *node         = makenode(parser->allocator, NODE_BINARY);
    node->binary.left   = left;
    node->binary.right  = right;
    node->binary.op     = op;
    node->tok           = op;
    return setspanfrom(parser, node, left);
}

static ZNode *parseExprStmt(ZParser *parser) {
    ZNode *expr = parseExpr(parser);
    guard(expr);
    if (check(parser, TOK_LARROW))
        return parseUpdateFrom(parser, expr);
    else if (checkMask(parser, TOK_SELF_OPERATOR))
        return parseCompoundOperator(parser, expr);
    else
        return expr;
}

ZNode *parseStmt(ZParser *parser) {
    guard(canPeek(parser));

    ZAnnotation **annotations   = NULL;
    ZNode *res                  = NULL;

    if (check(parser, TOK_HASHTAG)) {
        annotations = parseAnnotations(parser);
        guard(canPeek(parser));
    }

    /* Read after the annotations, so '#comp for ...' dispatches on 'for'. */
    ZTokenType t                = peek(parser)->type;

    if (check(parser, TOK_IDENT) &&
        checkAhead(parser, TOK_DOUBLE_COLON, 1)) {
        ZToken *next = peekAhead(parser, 2);
        if (!next) return NULL;
        switch (next->type) {
        case TOK_STRUCT:    res = parseStructDecl  (parser, NULL, false);   break;
        case TOK_ENUM:      res = parseEnumDecl    (parser, NULL, false);   break;
        case TOK_TYPEDEF:   res = parseTypedef     (parser, NULL, false);   break;
        case TOK_FOREIGN:   res = parseForeign     (parser, NULL, false);   break;
        default: break;
        }
    } else {
        switch (t) {
        case TOK_IF:        res = parseIf              (parser);        break;
        case TOK_FOR:       res = parseLoops           (parser);        break;
        case TOK_MATCH:     res = parseMatch           (parser, false); break;
        case TOK_DEFER:     res = parseDefer           (parser);        break;
        case TOK_BREAK:     res = parseBreak           (parser);        break;
        case TOK_CONTINUE:  res = parseContinue        (parser);        break;
        case TOK_WITH:      res = parseCapabilityBlock (parser);        break;
        case TOK_RETURN:
            if (parser->noReturnStmt) {
                zlog(parser->state, peek(parser), Z2014);
                return NULL;
            }
            return parseReturn          (parser);
        default: {
            ZParserSnapshot s = store(parser);
            ZVarDestructPattern *p = tryParse(parser, parseMultiDestructVar(parser, false));
            if (p && (check(parser, TOK_ASSIGN) ||
                check(parser, TOK_DOUBLE_COLON) ||
                check(parser, TOK_COLON))) {
                res = parseVarFrom(parser, p);
            } else {
                undo(parser, s);
                res = parseExprStmt(parser);
            }
            break;
        }
        }
    }

    if (res) res->annotations = annotations;
    return res;
}

ZNode *parseVar(ZParser *parser) {
    ZVarDestructPattern *p = parseMultiDestructVar(parser, false);
    return parseVarFrom(parser, p);
}


ZNode *parseDefer(ZParser *parser) {
    ZToken *start = peek(parser);
    expect(parser, TOK_DEFER);
    parser->noReturnStmt = true;
    ZNode *expr = parseStmt(parser);
    parser->noReturnStmt = false;

    ensure(expr, "Expected an expression after 'defer' keyword");

    ZNode *node = makenode(parser->allocator, NODE_DEFER);
    node->deferStmt.expr = expr;
    return setspan(parser, node, start);
}


static ZNode *parseMatchArm(ZParser *parser, bool asExpr) {
    ZToken *start = peek(parser);
    ZVarDestructPattern *pattern = parseDestructVar(parser, true);
    guard(pattern);

    ZNode *arm              = makenode(parser->allocator, NODE_MATCH_ARM);

    if (asExpr && !check(parser, TOK_ARROW)) {
        zlog(parser->state, peek(parser), Z2010);
        while ( canPeek(parser)                 &&
                (!check(parser, TOK_LBRACKET)   ||
                !check(parser, TOK_COMMA)       )) {
            consume(parser);
        }
        return NULL;
    }
    if (match(parser, TOK_ARROW)) {
        arm->matchArm.expr  = parseExpr(parser);
    } else if (check(parser, TOK_LBRACKET)) {
        arm->matchArm.expr  = parseBlock(parser);
    }
    arm->matchArm.pattern   = pattern;
    return setspan(parser, arm, start);
}


ZNode *parseMatch(ZParser *parser, bool asExpr) {
    ZToken *start = peek(parser);
    expect(parser, TOK_MATCH);


    parser->noStructLit = true;
    ZNode *expr = parseExpr(parser);
    parser->noStructLit = false;

    ensure(expr, "Expected an expression");

    expect(parser, TOK_LBRACKET);
    ZNode **arms        = NULL;
    ZNode *arm          = NULL;
    do {
        arm = tryParse(parser, parseMatchArm(parser, asExpr));
        if (!arm) break;
        vecpush(arms, arm);
    } while (!check(parser, TOK_RBRACKET) && match(parser, TOK_COMMA));
    if (!match(parser, TOK_RBRACKET)) {
        zlog(parser->state, peek(parser), Z2011);
        sinchronize(parser, TOK_LBRACKET, TOK_RBRACKET);
    }

    ZNode *match        = makenode(parser->allocator, NODE_MATCH);
    match->tok          = start;
    match->match.cond   = expr;
    match->match.arms   = arms;
    return setspan(parser, match, start);
}


ZNode *parseBlockOrInline(ZParser *parser, bool wrap) {
    ZToken *start = peek(parser);
    if (match(parser, TOK_DO)) {
        ZNode *expr = parseExpr(parser);
        if (!expr) {
            zlog(parser->state, peek(parser), Z2013);
            return NULL;
        }
        if (!wrap) return expr;
        ZNode *body = makenode(parser->allocator, NODE_BLOCK);
        body->tok = start;
        vecpush(body->block.children, expr);
        return setspan(parser, body, start);
    } else if (check(parser, TOK_LBRACKET) || check(parser, TOK_HASHTAG)) {
        return parseBlock(parser);
    } else {
        zlog(parser->state, peek(parser), Z2015);
        return NULL;
    }
}


ZNode *parseBlock(ZParser *parser) {
    ZToken *start   = peek(parser);

    ZAnnotation **annotations = NULL;
    if (check(parser, TOK_HASHTAG)) {
        annotations = parseAnnotations(parser);
    }
    expect(parser, TOK_LBRACKET);
    ZNode *block        = makenode(parser->allocator, NODE_BLOCK);
    block->tok          = start;
    block->annotations  = annotations;
    ZNode *stmt         = NULL;
    do {
        stmt = parseStmt(parser);
        if (stmt) vecpush(block->block.children, stmt);
        if (check(parser, TOK_RBRACKET)) break;
    } while (stmt);

    if (!check(parser, TOK_RBRACKET)) {
        ZToken *cur = peek(parser);
        zlog(parser->state, cur, Z2016, stoken(cur));
        sinchronize(parser, TOK_LBRACKET, TOK_RBRACKET);
    }

    expect(parser, TOK_RBRACKET);

    return setspan(parser, block, start);
}


ZNode *parseReturn(ZParser *parser) {
    ZToken *start           = peek(parser);
    expect(parser, TOK_RETURN);

    ZNode *ret              = makenode(parser->allocator, NODE_RETURN);
    ZNode *expr             = NULL;
    ZNode **list            = NULL;
    ret->returnStmt.expr    = NULL;
    ret->tok                = start;

    if (!canPeek(parser) || peek(parser)->newlineBefore) return setspan(parser, ret, start);

    do {
        expr = tryParse(parser, parseExpr(parser));
        if (!expr) break;
        vecpush(list, expr);

    } while (match(parser, TOK_COMMA));

    if (veclen(list) > 1) {
        expr                    = makenode(parser->allocator, NODE_TUPLE_LIT);
        expr->tuplelit          = list;
        expr->tok               = start;
        ret->returnStmt.expr    = setspanfrom(parser, expr, list[0]);
    } else {
        ret->returnStmt.expr    = expr;
    }
    return setspan(parser, ret, start);
}


static ZNode *parseIfBlock(ZParser *parser) {
    ZToken *start = peek(parser);
    if (check(parser, TOK_DO)       ||
        check(parser, TOK_LBRACKET) ||
        check(parser, TOK_HASHTAG)  ) {
        return parseBlockOrInline(parser, false);
    }

    ZNode *node = NULL;
    if (check(parser, TOK_BREAK)) {
        node = parseBreak(parser);
    } else if (check(parser, TOK_CONTINUE)) {
        node = parseContinue(parser);
    } else if (check(parser, TOK_RETURN)) {
        node = parseReturn(parser);
    } else if (check(parser, TOK_MATCH)) {
        node = parseMatch(parser, false);
    } else {
        zlog(parser->state, peek(parser), Z201E, stoken(peek(parser)));
    }

    if (!node) return NULL;

    ZNode *block = makenode(parser->allocator, NODE_BLOCK);
    block->block.children = NULL;

    vecpush(block->block.children, node);

    return setspan(parser, block, start);
}


ZNode *parseIf(ZParser *parser) {
    ZToken *start = peek(parser);
    expect(parser, TOK_IF);
    ZParserSnapshot snapshot = store(parser);

    ZVarDestructPattern *p = tryParse(parser, parseMultiDestructVar(parser, true));

    ZNode *cond = NULL;
    if (p && (check(parser, TOK_COLON) ||
            check(parser, TOK_ASSIGN))) {
        cond = parseVarFrom(parser, p);
        if (!cond || !cond->varDecl.rvalue) {
            zlog(parser->state, peek(parser), Z2010);
        }
    } else {
        undo(parser, snapshot);
        parser->noStructLit = true;
        cond = parseExpr(parser);
        parser->noStructLit = false;
    }
    if (!cond) return NULL;

    ZNode *body = parseIfBlock(parser);

    ZNode *elseBranch = NULL;
    if (match(parser, TOK_ELSE)) {
        elseBranch = check(parser, TOK_IF) ?
            parseIf(parser) :
            parseExpr(parser);
    }

    ZNode *node = makenode(parser->allocator, NODE_IF);

    node->ifStmt.cond       = cond;
    node->ifStmt.body       = body;
    node->ifStmt.elseBranch = elseBranch;

    return setspan(parser, node, start);
}


static ZNode *parseForInFrom(ZParser *parser, ZVarDestructPattern *binding) {
    expect(parser, TOK_IN);
    parser->noStructLit = true;
    ZNode *iter = parseExpr(parser);
    parser->noStructLit = false;
    ZNode *block = parseBlockOrInline(parser, true);

    guard(binding && iter && block);

    ZNode *node = makenode(parser->allocator, NODE_FORIN);
    node->forin.binding = binding;
    node->forin.iter    = iter;
    node->forin.body    = block;
    node->tok = binding->tok;

    return setspan(parser, node, binding->tok);
}


static ZNode *makeWhileNode(ZParser *parser, ZToken *start, ZNode *cond, ZNode *body) {
    ZNode *w            = makenode(parser->allocator, NODE_WHILE);
    w->whileStmt.cond   = cond;
    w->whileStmt.branch = body;
    w->tok              = start;
    return w;
}


ZNode *parseLoops(ZParser *parser) {
    ZToken *start = peek(parser);
    ensure(match(parser, TOK_FOR), "Expected 'for' keyword");

    // Infinite loop without condition
    if (check(parser, TOK_LBRACKET) || check(parser, TOK_DO)) {
        ZNode *body = parseBlockOrInline(parser, true);
        return setspan(parser, makeWhileNode(parser, start, NULL, body), start);
    }

    ZParserSnapshot s       = store(parser);
    ZVarDestructPattern *p  = tryParse(parser, parseMultiDestructVar(parser, true));

    if (p && (check(parser, TOK_ASSIGN) || check(parser, TOK_COLON))) {
        ZNode *var      = parseVarFrom(parser, p);
        ZNode *body     = parseBlockOrInline(parser, true);
        return makeWhileNode(parser, start, var, body);
    } else if (p && check(parser, TOK_IN)) {
        return parseForInFrom(parser, p);
    } else {
        undo(parser, s);
        ZNode *cond = parseExpr(parser);
        ZNode *body = parseBlockOrInline(parser, true);
        return makeWhileNode(parser, start, cond, body);
    }
}
