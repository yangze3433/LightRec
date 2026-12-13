// Only this test translation unit includes the implementation. No test hooks
// are added to the application or installed on the system.
#include "amf.cpp"
#include "h264.hpp"
#include "cases.h"
#include <iostream>

static void require(bool ok, const char* what) {
    if (!ok) throw std::runtime_error(what);
}
struct Run {
    TestState mock{};
    lr::AmfEncoder encoder;
    explicit Run(int fps):encoder(fps) {
        bindTest(&mock);
        encoder.context.Attach(static_cast<amf::AMFContext*>(mock.ctx));
        encoder.encoder.Attach(static_cast<amf::AMFComponent*>(mock.component));
    }
    void frame(int n, bool key) {
        encoder.submit(key,n,true);
        auto bytes=encoder.receive();
        require(mock.flags==(key?7:0),"IDR/SPS/PPS flags");
        require(lr::checkAccessUnit(bytes,key)==key,"H.264 header mismatch");
        require(mock.refs==0,"buffer ref count");
    }
};
int main() {
    SetConsoleOutputCP(CP_UTF8);
    try {
        for (int fps : {24,30,50,60}) {
            Run r(fps);
            long long end=0;
            for (int n=0;n<3*fps;n++) {
                r.frame(n,n%fps==0 || n==17);
                require(r.mock.pts==end && r.mock.duration>0,"timestamp gap");
                end=r.mock.pts+r.mock.duration;
            }
            require(end==3*AMF_SECOND,"duration drift");
            std::cout<<"PASS "<<fps<<"fps "<<3*fps<<" simulated frames, timestamps and keyframe flags\n";
        }
        for(bool blocking : {true,false}) {
            Run r(60);r.encoder.blocking=blocking;r.mock.mode=DELAY;
            r.frame(1,true);
            require(r.mock.queries==3,"repeat and AMF_OK without data");
        }
        std::cout<<"PASS delayed response in both wait modes\n";
        auto reject=[](TestMode mode,const char* expected) {
            Run r(60);r.mock.mode=mode;
            try { r.frame(7,true); }
            catch (const std::runtime_error& e) {
                require(std::string_view(e.what()).find(expected)!=std::string_view::npos,e.what());
                require(r.mock.refs==0,"failed buffer not freed");
                std::cout<<"PASS "<<e.what()<<"\n";return;
            }
            throw std::runtime_error("Unexpected success");
        };
        reject(NO_SURFACE,"无法使用 NV12");
        reject(REJECT_INPUT,"提交 AMD");
        reject(REJECT_QUERY,"读取 AMD");
        reject(WRONG_PTS,"顺序异常");
        reject(ZERO_SIZE,"有效数据");
        reject(NO_POINTER,"有效数据");
        reject(WAIT_OUTPUT,"编码超时");
        reject(NO_RELEASE,"归还输入纹理");
        std::cout<<"PASS AMF host-side tests only. No AMD device or driver used.\n";
    } catch (const std::exception& e) { std::cerr<<"FAIL "<<e.what()<<"\n";return 1; }
}
