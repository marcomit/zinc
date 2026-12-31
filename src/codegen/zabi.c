#include "zabi.h"

ZABIFunc classifyAArch64(ZWorkspace *workspace, ZType *fnType) {

}

ZABIFunc classifyX86_64(ZWorkspace *workspace, ZType *fnType) {

}

ZABIFunc classifyWin64(ZWorkspace *workspace, ZType *fnType) {

}

ZABIFunc classifyRiscV(ZWorkspace *workspace, ZType *fnType) {

}

ZABIFunc classifyWASM32(ZWorkspace *workspace, ZType *fnType) {

}

ZABIFunc classifyAVR(ZWorkspace *workspace, ZType *fnType) {

}

ZABIFunc zabiClassify(ZCodegen *ctx, ZType *fnType) {
    switch (ctx->targetArch) {

    }
}
