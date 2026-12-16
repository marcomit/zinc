#ifndef ZCOMPILE_H
#define ZCOMPILE_H

#include "zforward.h"
#include "ztype.h"
#include "znode.h"
#include "zstate.h"

void zcompile(ZWorkspace *, const char *);
usize typeSize(ZWorkspace *, ZType *);
void validate(ZWorkspace *, ZNode *);
bool initTargetMachine(ZWorkspace *);
void disposeTargetMachine(ZWorkspace *);

#endif // ZCOMPILE_H
