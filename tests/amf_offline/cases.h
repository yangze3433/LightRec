#pragma once
enum TestMode { VALID, DELAY, WRONG_PTS, ZERO_SIZE, NO_POINTER, NO_SURFACE, REJECT_INPUT, REJECT_QUERY, WAIT_OUTPUT, NO_RELEASE };
struct TestState {
    void *ctx,*component;
    long long pts,duration;
    enum TestMode mode;
    int flags,queries,refs;
};
#ifdef __cplusplus
extern "C"
#endif
void bindTest(struct TestState *params);
