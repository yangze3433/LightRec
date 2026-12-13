#requires -Version 5.1
[CmdletBinding()]
param(
    [ValidateSet('App','UiTest','AudioTest','CursorTest','VideoTest','EngineTest','HotkeysTest','All','Vpl')]
    [string]$Target = 'App',
    [string]$Build = (Join-Path $env:TEMP 'LightRecBuild')
)
$ErrorActionPreference = 'Stop'
$src = $PSScriptRoot
$vswhere = Join-Path ([Environment]::GetFolderPath('ProgramFilesX86')) 'Microsoft Visual Studio\Installer\vswhere.exe'
$vs = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (!$vs) { throw 'Install the Visual Studio C++ desktop workload with Windows SDK.' }
& "$vs\Common7\Tools\Launch-VsDevShell.ps1" -Arch amd64 -HostArch amd64 -SkipAutomaticLocation | Out-Null

function Invoke-BuildStep([string]$Program, [string[]]$Arguments) {
    & $Program @Arguments
    if ($LASTEXITCODE -ne 0) { throw "$Program failed ($LASTEXITCODE)" }
}

$null = New-Item -ItemType Directory -Path $Build -Force
$Build = (Resolve-Path -LiteralPath $Build).Path
Push-Location -LiteralPath $Build
try {
    # The dispatcher is statically linked. No DLL installation is needed.
    $vpl = "$Build\libvpl-2.15.0"
    $lib = "$Build\vpl-2.15.0.lib"
    if (!(Test-Path -LiteralPath "$vpl\api\vpl\mfxvideo.h")) {
        $tgz = "$Build\libvpl.tgz"
        Invoke-BuildStep curl.exe @('-fLsS','--max-time','90','https://codeload.github.com/intel/libvpl/tar.gz/refs/tags/v2.15.0','-o',$tgz)
        if ((Get-FileHash -LiteralPath $tgz -Algorithm SHA256).Hash -ne '7218C3B8206B123204C3827CE0CF7C008D5C693C1F58AB461958D05FE6F847B3') {
            throw 'Unexpected libvpl source archive checksum.'
        }
        Invoke-BuildStep tar.exe @('-xf',$tgz,'-C',$Build)
    }
    $common = @('/nologo','/utf-8','/std:c++20','/MT','/EHsc','/O2','/Gy','/Gw','/MP','/DNDEBUG',"/I$vpl\api")
    if (!(Test-Path -LiteralPath $lib) -or $Target -eq 'Vpl') {
        $null = New-Item -ItemType Directory -Path "$Build\dispatcher" -Force
        $files = Get-ChildItem -LiteralPath "$vpl\libvpl\src","$vpl\libvpl\src\windows","$vpl\libvpl\src\mfx_config_interface" -File -Filter '*.cpp'
        Invoke-BuildStep cl.exe ($common + @('/c','/W1','/DMFX_DEPRECATED_OFF',"/I$vpl\libvpl","/Fo$Build\dispatcher\\") + $files.FullName)
        $objects = $files | ForEach-Object { "$Build\dispatcher\$($_.BaseName).obj" }
        Invoke-BuildStep lib.exe (@('/nologo',"/out:$lib") + $objects)
    }
    $flags = $common + @('/W4','/WX','/permissive-','/Zc:__cplusplus','/DUNICODE','/D_UNICODE','/DNOMINMAX','/DWIN32_LEAN_AND_MEAN','/D_WIN32_WINNT=0x0A00',"/I$src")
    $link = @('/link','/OPT:REF','/OPT:ICF','/INCREMENTAL:NO','/DYNAMICBASE','/NXCOMPAT',$lib,'d3d11.lib','dxgi.lib','dxcore.lib','dxguid.lib','ole32.lib','user32.lib','advapi32.lib','gdi32.lib','cfgmgr32.lib','windowsapp.lib')
    $media = @('mfplat.lib','mfuuid.lib','wmcodecdspuuid.lib','shell32.lib','uuid.lib','oleaut32.lib','avrt.lib','mmdevapi.lib','gdiplus.lib','dwmapi.lib','gdi32.lib','user32.lib','comctl32.lib')
    if ($Target -notin @('AudioTest','HotkeysTest','Vpl')) {
        foreach ($entry in 'VS','ColorPS','MaskPS') {
            $profile = if ($entry -eq 'VS') { 'vs_5_0' } else { 'ps_5_0' }
            Invoke-BuildStep fxc.exe @('/nologo','/O3','/D','LR_CURSOR_SHADER=1','/T',$profile,'/E',$entry,'/Vn',"kCursor$entry",'/Fh',"cursor_$entry.h","$src\cursor.cpp")
        }
        $flags += "/I$Build"
    }
    if ($Target -in @('App','UiTest','EngineTest','VideoTest','All')) {
        # Only API headers are needed. Runtime DLLs come from the display driver.
        $nv = "$Build\nv\nvEncodeAPI.h"
        $amf = "$Build\amf.tgz"
        $null = New-Item -ItemType Directory -Path "$Build\nv","$Build\amf\include" -Force
        if (!(Test-Path -LiteralPath $nv)) {
            Invoke-BuildStep curl.exe @('-fLsS','--max-time','90','https://raw.githubusercontent.com/FFmpeg/nv-codec-headers/n12.1.14.0/include/ffnvcodec/nvEncodeAPI.h','-o',"$nv.download")
            Move-Item -LiteralPath "$nv.download" -Destination $nv
        }
        if ((Get-FileHash -LiteralPath $nv -Algorithm SHA256).Hash -ne 'DBDAA8BCBC2B9325BD24BC68B36170A8432411518040E8D4C8421608CF217425') {
            throw 'Unexpected NVENC API 12.1 header checksum.'
        }
        if (!(Test-Path -LiteralPath $amf)) {
            Invoke-BuildStep curl.exe @('-fLsS','--max-time','90','https://github.com/GPUOpen-LibrariesAndSDKs/AMF/releases/download/v1.4.35/AMF-headers-v1.4.35.tar.gz','-o',"$amf.download")
            Move-Item -LiteralPath "$amf.download" -Destination $amf
        }
        if ((Get-FileHash -LiteralPath $amf -Algorithm SHA256).Hash -ne '2F24A97B08A7825168C75F852F4DA9AD7065545D5707D240623D367D38184985') {
            throw 'Unexpected AMF 1.4.35 header archive checksum.'
        }
        Invoke-BuildStep tar.exe @('-xf',$amf,'-C',"$Build\amf\include",'--strip-components=2')
        $flags += @("/I$Build\nv","/I$Build\amf\include")
    }
    $video = @("$src\window_capture.cpp","$src\video.cpp","$src\cursor.cpp","$src\qsv.cpp","$src\nvenc.cpp","$src\amf.cpp")
    $engine = $video + @("$src\audio.cpp","$src\mp4.cpp","$src\engine.cpp","$src\sound_picker.cpp")
    if ($Target -in @('AudioTest','All')) {
        Invoke-BuildStep cl.exe ($flags + @("$src\tests\sound_settings_test.cpp",'/Fe:sound_settings_test.exe','/link','ole32.lib') + $media)
        Invoke-BuildStep cl.exe ($flags + @("$src\audio.cpp","$src\tests\audio_test.cpp",'/Fe:audio_test.exe','/link','ole32.lib') + $media)
    }
    if ($Target -in @('CursorTest','All')) {
        Invoke-BuildStep cl.exe ($flags + @("$src\cursor.cpp","$src\tests\cursor_test.cpp",'/Fe:cursor_test.exe') + $link)
    }
    if ($Target -in @('VideoTest','All')) {
        Invoke-BuildStep cl.exe ($flags + $video + @("$src\tests\video_test.cpp",'/Fe:video_test.exe') + $link)
        $videoObjects = $video | ForEach-Object { [IO.Path]::GetFileNameWithoutExtension($_)+'.obj' }
        Invoke-BuildStep cl.exe ($flags + $videoObjects + @("$src\tests\gpu_check.cpp",'/Fe:LightRec-GPU-Check.exe') + $link + @('shell32.lib','uuid.lib'))
    }
    if ($Target -in @('EngineTest','All')) {
        Invoke-BuildStep cl.exe ($flags + @("$src\tests\motion.cpp",'/Fe:motion.exe','/link','user32.lib','gdi32.lib','dwmapi.lib'))
        Invoke-BuildStep cl.exe ($flags + $engine + @("$src\tests\engine_test.cpp",'/Fe:engine_test.exe') + $link + $media)
    }
    $windowLibs = @('comctl32.lib','dwmapi.lib','gdiplus.lib')
    if ($Target -in @('HotkeysTest','All')) {
        Invoke-BuildStep rc.exe @('/nologo','/c65001',"/i$src",'/fo','hotkeys.res',"$src\hotkeys.rc")
        Invoke-BuildStep cl.exe ($flags + @('/DLR_TEST_LOG',"$src\tests\error_log_test.cpp",'/Fe:error_log_test.exe'))
        Invoke-BuildStep cl.exe ($flags + @('/DLR_TEST_LOG',"$src\hotkeys.cpp","$src\tests\hotkeys_test.cpp",'hotkeys.res','/Fe:hotkeys_test.exe','/link','user32.lib','gdi32.lib') + $windowLibs)
    }
    if ($Target -in @('App','UiTest','All')) {
        . "$src\icons.ps1"
        Invoke-BuildStep rc.exe @('/nologo','/c65001',"/i$src","/i$Build",'/fo','lightrec.res',"$src\lightrec.rc")
        $app = 'LightRec.exe'
        if ($Target -eq 'UiTest') { $flags += '/DLR_UI_TEST'; $app = 'LightRec-Test.exe' }
        Invoke-BuildStep cl.exe ($flags + $engine + @("$src\main.cpp","$src\hotkeys.cpp",'lightrec.res',"/Fe:$app") + $link + $media + $windowLibs + @('shlwapi.lib','/SUBSYSTEM:WINDOWS','/MANIFEST:NO'))
        Get-Item -LiteralPath "$Build\$app" | Select-Object FullName,Length,LastWriteTime
    }
} finally {
    Pop-Location
}
