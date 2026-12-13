# After build.ps1 -Target VideoTest, use the same -Build path here.
param([string]$Build = (Join-Path $env:TEMP 'LightRecBuild'))
$ErrorActionPreference = 'Stop'
$src = (Resolve-Path -LiteralPath "$PSScriptRoot/../..").Path
$headers = (Resolve-Path -LiteralPath "$Build/amf/include").Path
$vswhere = Join-Path ([Environment]::GetFolderPath('ProgramFilesX86')) 'Microsoft Visual Studio\Installer\vswhere.exe'
$vs = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
& "$vs\Common7\Tools\Launch-VsDevShell.ps1" -Arch amd64 -HostArch amd64 -SkipAutomaticLocation | Out-Null
$out = Join-Path $Build 'amf-binding-test'
New-Item -ItemType Directory -Path $out -Force | Out-Null
Push-Location -LiteralPath $out
try {
    $flags=@('/nologo','/MT','/utf-8','/O2','/W3','/DUNICODE','/D_UNICODE','/DNOMINMAX','/DWIN32_LEAN_AND_MEAN','/D_WIN32_WINNT=0x0A00',"/I$headers","/I$src")
    cl.exe @flags /std:c17 /c "$PSScriptRoot/fake.c"
    if ($LASTEXITCODE) {throw 'AMF test bindings failed to build'}
    cl.exe @flags /EHsc /std:c++20 /permissive- "$PSScriptRoot/run.cpp" fake.obj /Fe:offline.exe /link d3d11.lib user32.lib ole32.lib
    if ($LASTEXITCODE) {throw 'AMF tests failed to build'}
    .\offline.exe | Tee-Object -FilePath 'report.txt'
    if ($LASTEXITCODE) {throw 'AMF offline test failed'}
} finally {
    Pop-Location
}
