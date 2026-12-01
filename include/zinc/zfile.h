#ifndef ZFILE_H
#define ZFILE_H

#include "zmem.h"
#include "zstr.h"
#include "ztok.h"
#include <stdint.h>

#define ANON_FILE_ID    UINT32_MAX
#define INVALID_TOKEN_POSITION ((ZTokenPosition){ 0, 0 })

typedef struct ZFileTable ZFileTable;
typedef struct ZFile ZFile;

ZFile *zfile_create(Allocator *, const char *filename, zstr content);
zstr zfile_content(ZFile *);
u32 zfile_id(ZFile *);
const char *zfile_name(ZFile *);
ZNode *zfile_root(ZFile *);
void zfile_set_root(ZFile *, ZNode *);
vec(ZToken *) zfile_tokens(ZFile *);
void zfile_set_tokens(ZFile *, vec(ZToken *));
void zfile_set_line_starts(ZFile *, vec(u32));
Allocator *zfile_allocator(ZFile *);
void zfile_add_log(ZFile *, ZLog);
vec(ZLog) zfile_logs(ZFile *);
void zfile_truncate_logs(ZFile *, usize);
ZFile *set_current_file(ZFile *);

zstr zfile_str(ZFile *, u32 offset, u32 len);
zstr zfile_tok(ZFile *, ZToken *);

ZFile *zfile_get(ZFileTable *, u32 file_id);
ZFile *zfile_get_from_tok(ZFileTable *, ZToken *);
const char *zfilename_from_tok(ZFileTable *, ZToken *);
ZTokenPosition zfile_getpos(ZFile *f, u32 offset);

ZFileTable *ft_create();
ZFile *ft_insert(Allocator *, ZFileTable *, const char *, bool *);
ZFile *ft_insert_source(Allocator *, ZFileTable *, const char *, const char *, bool *);
ZFile *ft_get(ZFileTable *, const char *);
vec(ZFile *) ft_files(ZFileTable *);
void ft_destroy(ZFileTable *ft);

#endif // ZFILE_H
