// Test-only AMF C bindings for the production submit/receive code. No driver or DLL.
#include <windows.h>
#include <core/Factory.h>
#include <components/VideoEncoderVCE.h>
#include <wchar.h>
#include "cases.h"

static AMFSurfaceObserver *observer;
static AMFSurface surface;
static AMFBuffer buffer;
static struct TestState *state;
static unsigned char intra[] = {0,0,1,0x67,1,0,0,1,0x68,1,0,0,1,0x65,1};
static unsigned char delta[] = {0,0,1,0x41,1};
static amf_long AMF_STD_CALL releaseSurface(AMFSurface *s) { return 0; }
static AMF_RESULT AMF_STD_CALL setProperty(AMFSurface *s,const wchar_t *name,AMFVariantStruct val) {
    if (!wcscmp(name,AMF_VIDEO_ENCODER_FORCE_PICTURE_TYPE) && val.int64Value==AMF_VIDEO_ENCODER_PICTURE_TYPE_IDR)
        state->flags |= 1;
    if (!wcscmp(name,AMF_VIDEO_ENCODER_INSERT_SPS) && val.boolValue) state->flags |= 2;
    if (!wcscmp(name,AMF_VIDEO_ENCODER_INSERT_PPS) && val.boolValue) state->flags |= 4;
    return AMF_OK;
}
static void AMF_STD_CALL setPts(AMFSurface *s, amf_pts pts) { state->pts=pts; }
static void AMF_STD_CALL setDuration(AMFSurface *s, amf_pts duration) { state->duration=duration; }
static const AMFSurfaceVtbl surfaceOps={.Release=releaseSurface,.SetProperty=setProperty,.SetPts=setPts,.SetDuration=setDuration};
static amf_long AMF_STD_CALL releaseBuffer(AMFBuffer *b) { return --state->refs; }
static AMF_RESULT AMF_STD_CALL getBuffer(AMFBuffer *b,const struct AMFGuid *id,void **p) {
    ++state->refs; *p=b; return AMF_OK;
}
static amf_pts AMF_STD_CALL getPts(AMFBuffer *b) {return state->pts+(state->mode==WRONG_PTS);}
static amf_size AMF_STD_CALL size(AMFBuffer *b) {
    if(state->mode==ZERO_SIZE) return 0;
    return state->flags==7?sizeof(intra):sizeof(delta);
}
static void* AMF_STD_CALL data(AMFBuffer *b) {
    if(state->mode==NO_POINTER) return NULL;
    return state->flags==7?intra:delta;
}
static const AMFBufferVtbl bufferOps={.Release=releaseBuffer,.QueryInterface=getBuffer,.GetPts=getPts,.GetSize=size,.GetNative=data};
static AMF_RESULT AMF_STD_CALL createSurface(AMFContext *c,void *unused,AMFSurface **out,AMFSurfaceObserver *o) {
    observer=o; state->flags=state->queries=0; *out=&surface;
    return state->mode==NO_SURFACE?AMF_FAIL:AMF_OK;
}
static amf_long AMF_STD_CALL releaseContext(AMFContext *c) {return 0;}
static AMF_RESULT AMF_STD_CALL endContext(AMFContext *c) {return AMF_OK;}
static const AMFContextVtbl contextOps={.Release=releaseContext,.Terminate=endContext,.CreateSurfaceFromDX11Native=createSurface};
static AMFContext context={&contextOps};
static AMF_RESULT AMF_STD_CALL submit(AMFComponent *c,AMFData *input) {
    return state->mode==REJECT_INPUT?AMF_INPUT_FULL:AMF_OK;
}
static AMF_RESULT AMF_STD_CALL query(AMFComponent *c,AMFData **out) {
    ++state->queries;
    *out=NULL;
    if(state->mode==WAIT_OUTPUT) { Sleep(10); return AMF_REPEAT; }
    if(state->mode==REJECT_QUERY) return AMF_FAIL;
    if(state->mode==DELAY && state->queries==1) return AMF_REPEAT;
    if(state->mode==DELAY && state->queries==2) return AMF_OK;
    if(state->mode!=NO_RELEASE) observer->pVtbl->OnSurfaceDataRelease(observer,&surface);
    ++state->refs;
    *out=(AMFData*)&buffer;
    return AMF_OK;
}
static amf_long AMF_STD_CALL releaseComponent(AMFComponent *c) {return 0;}
static AMF_RESULT AMF_STD_CALL endComponent(AMFComponent *c) {return AMF_OK;}
static const AMFComponentVtbl componentOps={.Release=releaseComponent,.Terminate=endComponent,.SubmitInput=submit,.QueryOutput=query};
static AMFComponent component={&componentOps};
void bindTest(struct TestState *params) {
    state=params; surface.pVtbl=&surfaceOps; buffer.pVtbl=&bufferOps;
    state->ctx=&context; state->component=&component;
}
