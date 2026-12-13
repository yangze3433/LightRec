#include "video.hpp"
#include "h264.hpp"
#include <array>
#include "common.hpp"
#include "nvenc_result.hpp"
#include <fstream>
#include <cstdio>
#include <string>

static_assert(lr::encoderFor(0x8086) == lr::Encoder::Qsv);
static_assert(lr::encoderFor(0x10de) == lr::Encoder::Nvenc);
static_assert(lr::encoderFor(0x1002) == lr::Encoder::Amf);
static_assert(lr::encoderFor(0x1414) == lr::Encoder::None);

void checkNvencMetadata() {
    lr::NvencOutput checker;
    std::string warning;
    uint8_t data[] = {0,0,1,0x41,0x88};
    NV_ENC_LOCK_BITSTREAM good{};
    good.bitstreamBufferPtr = data;
    good.bitstreamSizeInBytes = sizeof(data);
    good.pictureType = NV_ENC_PIC_TYPE_P;
    good.frameIdx = 41;
    good.outputTimeStamp = 41;
    checker.validate(good,41,false,warning);
    if (!warning.empty()) throw std::runtime_error("Unexpected NVENC warning");
    auto unusual = good;
    unusual.hwEncodeStatus = 0x1234;
    checker.validate(unusual,41,false,warning);
    if (warning.find("0x00001234")==warning.npos || warning.find("bufferPresent=true")==warning.npos)
        throw std::runtime_error("NVENC status missing");
    warning.clear();
    checker.validate(unusual,41,false,warning);
    if (!warning.empty()) throw std::runtime_error("NVENC repeated warning");
    auto reject = [&](const NV_ENC_LOCK_BITSTREAM& b, std::string_view reason) {
        try { checker.validate(b,41,false,warning); }
        catch (const std::runtime_error& error) {
            std::string_view text(error.what());
            if (text.find(reason)==text.npos || text.find("inputPTS=41")==text.npos ||
                text.find("hwEncodeStatus=")==text.npos || text.find("frameIdx=41")==text.npos)
                throw;
            return;
        }
        throw std::runtime_error("Invalid NVENC frame accepted");
    };
    auto b = unusual;
    b.outputTimeStamp = 40;
    reject(b,"outputPTS=40");
    b = good; b.pictureType = NV_ENC_PIC_TYPE_B; reject(b,"pictureType=B(1)");
    b = good; b.bitstreamBufferPtr = nullptr; reject(b,"bufferPresent=false");
    b = good; b.bitstreamSizeInBytes = 0; reject(b,"bytes=0");
    if (std::string_view(lr::nvStatusName(NV_ENC_ERR_INVALID_PARAM)) != "NV_ENC_ERR_INVALID_PARAM")
        throw std::runtime_error("Wrong NVIDIA API status name");
    puts("PASS NVENC simulated metadata, one warning and four rejection cases");
}

void checkPackets() {
    constexpr uint8_t idr[] = {0,0,0,1,9,16,0,0,1,0x67,100,0,0,1,0x68,1,0,0,1,6,9,0,0,0,1,0x65,7};
    constexpr uint8_t delta[] = {0,0,0,1,0x41,0x88};
    if (!lr::checkAccessUnit(idr, true) || lr::checkAccessUnit(delta, false))
        throw std::runtime_error("Incorrect Annex B frame classification");
    auto reject = [](std::span<const uint8_t> bytes) {
        try { lr::checkAccessUnit(bytes,true); }
        catch (const std::runtime_error&) { return; }
        throw std::runtime_error("Invalid keyframe accepted");
    };
    reject({});
    reject(delta);
    reject(std::span(idr).subspan(11)); // missing SPS
    reject(std::span(idr).first(11));   // no slice
    reject(std::span(idr).last(6));     // missing both parameter sets
}

int main(int argc, char** argv) {
    try {
        SetConsoleOutputCP(CP_UTF8);
        checkPackets();
        checkNvencMetadata();
        lr::VideoOptions opts;
        std::string mode = argc > 1 ? argv[1] : "pattern";
        opts.source = mode == "memory" ? lr::Source::Desktop :
                      mode == "still" ? lr::Source::Still : lr::Source::Pattern;
        opts.crop = mode == "crop";
        HWND target{};
        // A stale selection must never turn a synthetic run into a real capture.
        if (mode == "isolation") opts.window = 1;
        if (mode == "window") {
            WNDCLASSW wc{};
            wc.hInstance = GetModuleHandleW(nullptr);
            wc.lpfnWndProc = DefWindowProcW;
            wc.lpszClassName = L"LightRec.TestSource";
            wc.hbrBackground = CreateSolidBrush(RGB(0,190,45));
            if (!RegisterClassW(&wc)) lr::winError("Register test window");
            target = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, wc.lpszClassName,
                L"LightRec test",WS_POPUP,10,10,320,180,nullptr,nullptr,wc.hInstance,nullptr);
            if (!target) lr::winError("Create test window");
            ShowWindow(target,SW_SHOWNOACTIVATE);
            UpdateWindow(target);
            opts.source = lr::Source::Desktop;
            opts.window = uintptr_t(target);
            opts.process = GetCurrentProcessId();
        }
        if (mode=="adapters") {
            // Exercise each attached display's actual encoder without capturing
            // desktop pixels, audio, or writing clips.
            std::vector<std::wstring> displays;
            EnumDisplayMonitors(nullptr,nullptr,[](HMONITOR mon,HDC,LPRECT,LPARAM data)->BOOL {
                MONITORINFOEXW m{};
                m.cbSize=sizeof(m);
                if (GetMonitorInfoW(mon,&m))
                    reinterpret_cast<std::vector<std::wstring>*>(data)->emplace_back(m.szDevice);
                return TRUE;
            },LPARAM(&displays));
            int passed=0;
            for (const auto& display:displays) {
                opts.monitor=display;
                try {
                    lr::Video video(opts);
                    for (int i=0;i<122;i++) {
                        auto frame=video.next(i==33);
                        if ((i==0 || i==33) && !frame.idr)
                            throw std::runtime_error("Requested keyframe missing");
                    }
                    printf("PASS %s %s\n",lr::utf8(display).c_str(),video.description().c_str());
                    ++passed;
                } catch(const std::exception& e) {
                    fprintf(stderr,"FAIL %s %s\n",lr::utf8(display).c_str(),e.what());
                }
            }
            return passed && size_t(passed)==displays.size() ? 0 : 1;
        }
        int frames = argc > 2 ? std::stoi(argv[2]) : 181;
        auto t0 = lr::qpc();
        lr::Video video(opts);
        auto start = lr::qpc();
        printf("%s | init %.2fms\n", video.description().c_str(), (start-t0)*1000.0/lr::freq());
        std::ofstream file;
        if (opts.source != lr::Source::Desktop || target) {
            file.exceptions(std::ios::badbit | std::ios::failbit);
            file.open(mode + ".h264", std::ios::binary);
        }
        int fresh = 0, idr = 0;
        size_t n = 0;
        for (int i=0; i<frames; ++i) {
            if (opts.source == lr::Source::Desktop) {
                auto ms = (start + i * lr::freq() / lr::FPS - lr::qpc()) * 1000 / lr::freq();
                if (ms > 0) Sleep(DWORD(ms));
            }
            if (target) {
                if (i == 12) {
                    auto cover = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW,L"STATIC",L"",
                        WS_POPUP | SS_BLACKRECT,0,0,360,300,nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);
                    ShowWindow(cover,SW_SHOWNOACTIVATE);
                    UpdateWindow(cover);
                }
                if (i == 30) SetWindowPos(target,nullptr,0,0,240,240,SWP_NOMOVE|SWP_NOZORDER|SWP_NOACTIVATE);
                auto dc = GetDC(target);
                RECT rect{};
                GetClientRect(target,&rect);
                SetDCBrushColor(dc,RGB(0,150+i,45));
                FillRect(dc,&rect,HBRUSH(GetStockObject(DC_BRUSH)));
                ReleaseDC(target,dc);
                GdiFlush();
                MSG msg;
                while (PeekMessageW(&msg,nullptr,0,0,PM_REMOVE)) DispatchMessageW(&msg);
            }
            auto f = video.next(i == 75);
            if (f.idr) {
                ++idr;
                printf("IDR %d %zu bytes\n", i, f.bytes.size());
            }
            fresh += f.fresh;
            if (file.is_open()) file.write(reinterpret_cast<const char*>(f.bytes.data()), f.bytes.size());
            n += f.bytes.size();
        }
        if (target) {
            DestroyWindow(target);
            try { video.next(false); return 2; }
            catch (const lr::VideoError& e) {
                std::string_view detail(e.what());
                if (e.encoder != video.encoder() || detail.find("stage=capture")==detail.npos ||
                    detail.find("gpu=")==detail.npos || detail.find("driver=")==detail.npos ||
                    detail.find("framesCompleted=")==detail.npos) throw;
                printf("Closed source: %s\n",e.what());
            }
        }
        auto end = lr::qpc();
        printf("frames=%d fresh=%d idr=%d bytes=%zu elapsed=%.3fs rate=%.2f fps\n",
               frames, fresh, idr, n, double(end-start)/lr::freq(), double(frames)*lr::freq()/(end-start));
        return 0;
    } catch (const std::exception& e) {
        fprintf(stderr, "ERROR: %s\n", e.what());
        return 1;
    }
}
