# 轻录 LightRec

Windows 11 x64 录屏与即时回放工具，按录制目标自动选择 Intel Quick Sync、NVIDIA NVENC 或 AMD AMF（实验性支持）硬件编码。可录整个显示器或单个游戏、程序窗口，支持按应用多选声音并混入麦克风。回放保存在内存，按下保存键才写出 MP4。

**[下载 1.5.1 安装包](https://github.com/yangze3433/LightRec/releases/download/v1.5.1/LightRec-1.5.1-win64.msi)** · [便携版与显卡自检](https://github.com/yangze3433/LightRec/releases/download/v1.5.1/LightRec-1.5.1-win64.zip) · [校验文件与更新说明](https://github.com/yangze3433/LightRec/releases/tag/v1.5.1) · [旧版 1.4.1](https://github.com/yangze3433/LightRec/releases/tag/v1.4.1)

需要显卡支持 D3D11 NV12 视频处理和 H.264 硬件编码，并安装相应驱动。窗口采集建议使用无边框模式。安装包未签名。

| 硬件编码器 | 已验证范围 |
| --- | --- |
| Intel Quick Sync | Arc A380 已实测录屏、回放和文件解码 |
| NVIDIA NVENC | RTX 4060 Laptop GPU 通过 1080p60 自检，用户反馈录制恢复正常 |
| **AMD AMF（实验性支持）** | 通过离线模拟测试，尚未用 AMD 显卡实测。重要录制前请先试录并检查回放 |

| 操作 | 默认快捷键 |
| --- | --- |
| 开关即时回放 | Ctrl + Alt + F8 |
| 开始或停止录屏 | Ctrl + Alt + F9 |
| 保存最近一段 | Ctrl + Alt + F10 |

启动后默认待机。默认 1080p60、12 Mbps、30 秒回放，录制系统声音，麦克风默认关闭。分辨率和帧率可独立选择，想降低占用可先试 720p30。采集单个窗口时请另行选择声源，否则会录入其他系统声音。按应用录音会包含同名程序及其子进程。

[使用说明](使用说明.md) · [MIT 许可证](LICENSE) · [第三方声明](THIRD_PARTY_NOTICES.md)

## 轻录占用多少资源

Windows 11，Core i3-12100F、Intel Arc A380。托盘待机测试使用正式版主程序。回放测试使用同一版录制引擎生成动态纹理和测试音，开启 1080p60、12 Mbps、30 秒内存回放，两轮各测 60 秒，期间没有保存文件。

| 测试项 | 本机结果 |
| --- | --- |
| 主程序文件大小 | 1.09 MiB |
| 托盘待机 | 6 秒后工作集 14.76 MiB |
| 即时回放 | 测试进程占整机 CPU 平均约 1.43%，两轮分别为 1.51% 和 1.34% |
| 缓存填满后 | 进程工作集约 164 MiB，两轮进程写入均为 0 字节 |
| 输出帧数 | 每轮 3600 帧，分别补帧 0 次、4 次 |

这里测的是合成画面回放引擎，未采集实际游戏窗口。工作集是进程驻留的物理内存，包含程序、驱动映射和回放缓存。实际占用随硬件、画面变化、声音来源和回放时长而变。点击保存或开始连续录制时会写入硬盘。

构建后可在输出目录运行 `.\engine_test.exe stress-memory 60 30 1920 1080 60 12` 复测。每 30 秒打印一次结果。CPU 按进程消耗的处理器时间占所有逻辑处理器总时间的比例计算，写入量来自进程 I/O 计数器。

## 安装与排错

MSI 为当前用户安装。默认目录为 `%LOCALAPPDATA%\Programs\LightRec`，安装页可直接输入路径或点击「浏览」选择专用文件夹。需要免安装时，可解压 ZIP 运行。两种方式共用当前用户的配置。安装目录和视频保存目录互相独立。

在主面板右下角或托盘菜单点「报错日志」查看 `%LOCALAPPDATA%\LightRec\logs\error.log`。日志仅保存在本机，记录报错时间、模块、错误说明和当时可用的视频参数。NVENC 采用同步锁定，逐项检查时间戳、帧类型及缓冲区。有效输出携带非零硬件状态时每次采集仅记一次警告。出错时按适配器 LUID 查询 Windows 驱动版本，随报错传递实际编码器。每份约 512 KiB，保留当前和上一份。反馈问题时请先检查内容，仅附上相关几行。

## 从源码构建

需要带 C++ 桌面工作负载的 Visual Studio 2022、Windows SDK（含 fxc、rc）、PowerShell、curl.exe 和 tar.exe。本机用 MSVC 14.43、Windows SDK 10.0.22621.0 和 PowerShell 7 验证。程序自身使用静态 C++ 运行库，不需要 Python、FFmpeg 或安装服务。

在本目录运行以下命令。构建产物默认进入 `%TEMP%\LightRecBuild`，可以用 `-Build` 指定空目录。

```powershell
.\build.ps1 -Target App
.\build.ps1 -Target All
.\build.ps1 -Target UiTest
```

首次构建从 [Intel libvpl v2.15.0](https://github.com/intel/libvpl/tree/v2.15.0) 获取源码，按脚本里的 SHA-256 核验后静态编译调度库。Intel 路径只选驱动提供的 mfx-gen 硬件运行库。MIT 许可全文在 [Intel-VPL-LICENSE.txt](Intel-VPL-LICENSE.txt)，也嵌入了 EXE 资源 104。正式文件名为 LightRec.exe。带 Test 后缀的是仅使用生成画面和测试音的界面测试程序。

### 构建 Windows 安装包

在仓库根目录完成 App 构建后，使用 64 位 Python 3.11、pywin32、Pillow 和 Windows 自带的 makecab。下面的命令在构建目录生成 MSI，核对属性并在隔离桌面测试安装界面。测试不会安装软件。

```powershell
$project = (Get-Location).Path
$installer = Join-Path $env:TEMP 'LightRecBuild\installer'
New-Item -ItemType Directory -Path $installer -Force | Out-Null
Copy-Item -Path '.\packaging\*.py' -Destination $installer
Push-Location -LiteralPath $installer
try {
    python -X utf8 build_msi.py "$project"
    python -X utf8 verify.py
    python -X utf8 dialogs.py Welcome
} finally {
    Pop-Location
}
```

## 1.5.1 自检

`VideoTest` 构建目标会同时生成 `LightRec-GPU-Check.exe`。运行时测试每台显示器对应显卡的合成纹理编码，报告写到 `%LOCALAPPDATA%\LightRec\logs\gpu-check.txt` 并自动打开。测试命令 `.\LightRec-GPU-Check.exe --test` 改为只在当前工作目录生成报告。测试不读取桌面像素或音频，不检查实际游戏采集和解码质量。

构建 VideoTest 后可运行 `.\tests\amf_offline\run.ps1` 检查 AMD 接口处理。测试使用模拟响应，覆盖时间戳、关键帧请求和错误处理，不能验证 AMD 硬件的实际编码结果。

## 1.5 自动硬件编码

| 录制屏幕所在显卡 | 编码器 | 配置 |
| --- | --- | --- |
| Intel | QSV | VPL、低功耗 TU7、支持时跳过未更新的宏块 |
| NVIDIA | NVENC | API 12.1、P1、超低延迟、单遍 VBR |
| AMD | AMF（实验性支持） | AMF 1.4.35、Speed、超低延迟 CBR |

构建视频模块时，脚本下载并校验 [NVENC 头文件](https://github.com/FFmpeg/nv-codec-headers/tree/n12.1.14.0) 和 [AMD AMF 头文件](https://github.com/GPUOpen-LibrariesAndSDKs/AMF/releases/tag/v1.4.35)。编译不要求安装这些显卡。运行时只打开当前屏幕对应的编码器，NVIDIA 和 AMD 的驱动库从系统目录按需加载。

用 DXGI 输出定位显卡。窗口取采集开始时所在的显示器，跨屏后需要重新开始才会重新选卡。三条路径均使用同一 D3D11 设备上的 NV12 纹理，关闭 B 帧，一次只提交一个待完成帧。NVENC 循环使用四个压缩输出缓冲区，AMF 等待输入纹理释放。帧间时钟与硬件编码重叠，CPU 只读取压缩码流。每个 IDR 必须带 SPS/PPS，以便回放独立解码。不尝试跨显卡搬运画面或转为 CPU 视频编码。

构建 VideoTest 后从构建目录运行 `.\video_test.exe adapters`，按每个已连接显示器测试实际编码器及强制 IDR。测试使用合成纹理，不采集屏幕和声音，不写视频。再运行下文的 `verify.py` 在主屏对应显卡上检查 MP4 录制与回放。

## 1.4 分辨率和帧率

`format_picker.hpp`、`format_picker.rc` 使用 `settings.hpp` 的四组尺寸和四档帧率。配置版本 LightRec-3 在目录行后保存宽、高、帧率。旧版文件沿用 1080p60。所有档位都能整除 48 kHz 音频和 90 kHz 视频时钟。24 和 30 FPS 时一帧最多关联两个 AAC 包。

在构建目录执行 `./engine_test.exe pattern 2 2 960 540 24` 可测试合成录屏和即时回放。长度与缓存秒数之后依次为宽、高、帧率，可再加码率（Mbps）。使用 `stress-memory` 模式可只在内存中运行动态纹理测试。

## 1.3 多应用声音和麦克风

sound_picker.cpp 枚举各播放设备上的音频会话，按进程文件名聚合。sound_options.hpp 保存系统模式、应用名及麦克风开关和设备 ID。settings.hpp 兼容前两版设置文件。读入失败时显示错误并关闭声音，避免错误扩大录音范围。main.cpp 和 panel.hpp 提供声源选择和电平，engine.cpp 在采集开始时重新匹配进程，录制和回放共享 AAC 编码。测试声源切换、混音与设置时使用隔离目录或内存。

应用模式通过 Windows [进程回环](https://learn.microsoft.com/en-us/samples/microsoft/windows-classic-samples/applicationloopbackaudio-sample/) 采集所选进程树，去除已覆盖的子进程。等待 [异步激活](https://learn.microsoft.com/en-us/windows/win32/api/mmdeviceapi/nf-mmdeviceapi-activateaudiointerfaceasync) 最多 5 秒，错误直接报告。选项缺失、麦克风不可用、权限拒绝均不扩大采集范围。每路用独立时钟按视频时间线取样，空白段补零，32 位累加后限制到 16 位，统一编码。麦克风仅在主动开启后随录制或回放启动。选择按进程树生效，不分浏览器标签页。应用进程重启后需重新开始采集。

## 1.2 录制源与按键

主界面枚举可见窗口和显示器。显示器继续使用 DXGI，单独窗口通过 [CreateForWindow](https://learn.microsoft.com/windows/win32/api/windows.graphics.capture.interop/nf-windows-graphics-capture-interop-igraphicscaptureiteminterop-createforwindow) 获取 GPU 纹理。window_capture.cpp 只在采集窗口时初始化。窗口句柄和进程号在使用时核对，目标失效时停止采集。动态尺寸变化后重新配置纹理池和视频处理器。关闭源时复现过系统采集线程在模块卸载后仍返回 GraphicsCapture.dll 的问题，因此在首次窗口采集时用 [GetModuleHandleExW](https://learn.microsoft.com/windows/win32/api/libloaderapi/nf-libloaderapi-getmodulehandleexw) 保持该模块映射到程序退出。停止时仍释放采集会话、纹理和帧池。

切换回放来源会结束旧会话再开启新会话，避免混入上一来源。源只保留在内存中。hotkeys.cpp 放开普通键无修饰符注册，保持原有文件格式和冲突处理。测试可在构建目录执行 video_test.exe window 65，使用自建色块窗口验证遮挡、缩放及关闭行为。

## 编码和回放

- `video.cpp / video.hpp` 找到录制目标所在的 DXGI 适配器，获取 BGRA 桌面纹理。D3D11 视频处理器一次完成目标矩形、BT.709 转换和 NV12 写入，直接将显存纹理送进对应的编码器。输入画面不回读到 CPU。可对照微软的 [Desktop Duplication API](https://learn.microsoft.com/windows/win32/direct3ddxgi/desktop-dup-api) 与 Intel 的 [表面分配接口](https://intel.github.io/libvpl/latest/API_ref/VPL_func_mem.html)。
- Intel 在 A380 上的编码器输入池纹理没有渲染目标标志。改用 VPP 输出池后移除了一次全帧显存复制。VPL 只分配纹理，实际缩放由 D3D11 完成。设备使用同一上下文和多线程保护，编码深度 1，关闭 B 帧。每秒强制一个独立关键帧，任一功能从关闭切到开启时也会请求关键帧。
- 75 Hz 真机复现过每两次采集就有一次 DXGI 超时的问题。缩放提交后立刻归还桌面帧，允许系统在编码期间更新桌面。下次读取允许等待 3 ms。实际连续刷新测试从 12 秒 360 次更新提高到 60 秒 3,600 次更新。静止和鼠标单独变化且未启用鼠标合成时复用显卡上的图像。驱动支持时以 SkipFrame 编码跳过宏块，保留固定输出时基。
- `cursor.cpp / cursor.hpp` 只在用户开启录制鼠标后初始化。DXGI 单独提供指针时使用预编译着色器合成。只移动指针时恢复旧矩形，桌面更新时才复制整帧。原画面自带的光标保持不变。
- `audio.cpp / audio.hpp` 复用采集线程，使用 WASAPI 采集所选声源和 Windows AAC-LC 编码器。音频以 48 kHz 样本计数，与 QPC 对齐。每视频帧的立体声样本数为 48,000 除以帧率，每 AAC 包 1,024 个样本。对齐最近的包边界时起点最多错开半包，约 10.67 ms。无声设备短暂不发包时允许 30 ms 到达延迟，之后只补缺失的静音。接口参考 [WASAPI GetBuffer](https://learn.microsoft.com/windows/win32/api/audioclient/nf-audioclient-iaudiocaptureclient-getbuffer) 与 [AAC Encoder](https://learn.microsoft.com/windows/win32/medfound/aac-encoder)。
- `engine.cpp / engine.hpp` 按 QPC 绝对时刻设置高精度可等待计时器。空闲线程等待命令。开始、停止和保存都记录在帧边界上，等音频包到达再交给封装器。回放和录制共享压缩包。回放按整组关键帧淘汰，数据上限 256 MiB，保存时仅复制引用。单个存盘线程负责批量录制写入和回放快照。前一次保存完成前拒绝重复快照。
- `mp4.cpp / mp4.hpp` 将 Annex B 视频包和原始 AAC 封入标准 MP4，无二次转码。128 KiB 聚合写，支持 64 位数据位置和长时长表。视频索引在结束时完成。断电或强制退出可能留下不完整文件。
- `main.cpp / panel.hpp / settings.hpp / common.hpp` 管理原生界面、托盘、热键、路径、时钟和错误。静态资源在 `lightrec.rc`、`lightrec.manifest` 和 `icons.ps1`。没有实时预览。播放最近文件只在点击时交给系统。

## 出错时的行为

| 边界 | 处理和依据 |
|---|---|
| 窗口和设备句柄 | 仅在 API 返回空句柄、失败状态或设备类型不匹配时中止相应操作。窗口尚未挂接对象时交还系统消息处理。COM、Surface、句柄及已初始化组件按实际持有情况释放 |
| 采集与硬编码 | 首帧最长等待 1.5 秒。后续 DXGI 超时表示没有下一张图，使用已有图像。驱动报告参数修正时重新读取并核对输出规格、显存和低功耗编码。Intel QSV 在设备繁忙时最多重试一帧周期。QSV 和 AMF 各自设有约 2 秒的输出等待上限。NVENC 按同步模式等待驱动返回码流。显卡、显示模式或音频设备失效时停止并提示，不切换到 CPU 视频编码 |
| 时间线 | 采集短暂迟到会用上一图像补齐时基并计数。落后 2 秒以上停止。AAC 包必须连续且收尾齐全，待配对视频超过 1 秒时报告错误。音频包丢失时间戳时延续时间线，收到新时钟后重新对齐 |
| 文件和内存 | 回放必须从独立关键帧开始，MP4 校验参数集、有效视频片和所要求的音轨。录制待写积压超过 32 MiB 时停止采集以控制内存。文件独占新建，写入、刷新、关闭、重命名全部成功后才报告已保存。磁盘异常在写入线程报告，已有回放可继续缓存。采集异常时先尝试完成已配对的录屏再报告故障 |
| 设置与交互 | 初次使用采用 12 Mbps、30 秒、完整画面、系统声音开、额外鼠标合成关。设置损坏会提示，当前会话使用初始画面设置并关闭声音。用户取消选择路径时保持原值。热键冲突显示提示，面板仍可用。托盘不可用时保留任务栏入口。窗口消息和入口处捕获异常供用户查看 |

`audio_clock.hpp` 处理部分耳机在没有报告时间戳错误时仍使用另一时钟起点的情况。旧版把第一包排到数年后，导致后续一直补静音。新版将超出缓冲区和单帧提前量的时间戳对齐到已写入样本位置，保留相邻包的相对时间。卡顿后校正时钟落到已写入样本之前时重新对齐。有效时间戳恢复后使用原时钟。电平显示复用每半秒的 UI 通知，取送入 AAC 的立体声 PCM 峰值，无额外采集线程。

`hotkeys.cpp` 配合 `hotkeys.rc` 编辑三个动作，使用 [RegisterHotKey](https://learn.microsoft.com/windows/win32/api/winuser/nf-winuser-registerhotkey) 和 MOD_NOREPEAT，不装键盘钩子。编辑期间暂停旧键，保存时先检查重复并注册新键，写入失败或冲突时撤销部分注册，取消时恢复原键。录制选项沿用 `settings.txt`，按键单独写入 `hotkeys.txt`。未改系统电源策略或登录启动项，没有联网推送、后台服务或自动删除录像的逻辑。

## 可复验测试

先运行上方 All 和 UiTest 构建。下列命令应从本工程目录运行。逐帧工具 `verify.py` 额外需要 Python 3.10+、PyAV 和 NumPy。测试文件保存在构建目录的 test-output 和 ui-test 下。

```powershell
$bin = Join-Path $env:TEMP 'LightRecBuild'
& "$bin\sound_settings_test.exe"
& "$bin\audio_test.exe"
& "$bin\cursor_test.exe"
Push-Location -LiteralPath $bin
try {
    .\hotkeys_test.exe
    .\error_log_test.exe
    .\video_test.exe adapters
    .\video_test.exe isolation 30
    .\video_test.exe pattern 360
} finally {
    Pop-Location
}
Push-Location -LiteralPath $bin
try {
    .\engine_test.exe edge
    .\engine_test.exe stress-memory 180 30
} finally {
    Pop-Location
}
python -X utf8 .\tests\verify.py --mode stress --seconds 33 --ring 30
.\tests\ui_test.ps1
```

合成文件验证还支持 pattern、crop、still、mute。它检查解码帧数、PTS、回放首帧、画面留边、AAC 频率、拖动和两种输出重叠区间的压缩包是否相同。界面测试仅操作测试专用进程。键位测试使用独立桌面和测试配置。`--loopback` 采集三秒真实系统声音，只输出峰值和包计数，不保存音频。播放设备有声音时应同时确认 peak 和 active 非零。

以下是可选的真实设备测试。回环测试读取设备声音。其余两项会短时采集主屏和音频，不保存录像。正式程序测试沿用当前声源配置，可能包括麦克风，并会在构建目录保存待机面板截图，可能包含个人目录，请勿公开截图。单独运行 motion.exe 可在屏幕边缘显示一条不抢焦点的 48×3 像素测试条，用于验证桌面刷新频率。

```powershell
& "$bin\audio_test.exe" --loopback
& "$bin\engine_test.exe" memory 60 30
.\tests\app_smoke.ps1 -Seconds 36
```
