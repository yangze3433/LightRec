# Test only the synthetic executable. Never send recording commands to the desktop executable.
param([string]$Build = (Join-Path $env:TEMP 'LightRecBuild'))
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Drawing
Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
public static class UiProbe {
    [DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern IntPtr FindWindow(string cls, IntPtr title);
    [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr h, out uint id);
    [DllImport("user32.dll")] public static extern IntPtr GetDlgItem(IntPtr h, int control);
    [DllImport("user32.dll")] public static extern bool IsWindowEnabled(IntPtr h);
    [DllImport("user32.dll")] public static extern bool GetClientRect(IntPtr h, int[] rect);
    [DllImport("user32.dll")] public static extern bool PrintWindow(IntPtr h, IntPtr dc, int flags);
    [DllImport("user32.dll")] public static extern bool RedrawWindow(IntPtr h,IntPtr update,IntPtr region,uint flags);
    [DllImport("user32.dll")] public static extern bool SetWindowPos(IntPtr h,IntPtr z,int x,int y,int w,int hgt,uint flags);
    [DllImport("user32.dll")] public static extern IntPtr SetThreadDpiAwarenessContext(IntPtr c);
    [DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern IntPtr SendMessage(IntPtr h, int msg, IntPtr w, IntPtr l);
    [DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern bool PostMessage(IntPtr h, int msg, IntPtr w, IntPtr l);
}
'@
function Save-Panel([string]$Name) {
    $size = [int[]]::new(4)
    if (![UiProbe]::GetClientRect($handle,$size)) { throw 'Cannot query window size' }
    $bmp = [Drawing.Bitmap]::new($size[2],$size[3],[Drawing.Imaging.PixelFormat]::Format24bppRgb)
    $g = [Drawing.Graphics]::FromImage($bmp)
    $dc = $g.GetHdc()
    $null = [UiProbe]::RedrawWindow($handle,0,0,0x181)
    $ok = [UiProbe]::PrintWindow($handle,$dc,1)
    $g.ReleaseHdc($dc)
    if (!$ok -or !$bmp.GetPixel(12,12).B) { throw 'Window capture returned no pixels' }
    if ($bmp.GetPixel([int]($size[2]*0.80),[int]($size[3]*0.84)).R -gt 200) { throw 'Folder button missing' }
    $meter = $bmp.GetPixel([int]($size[2]*149/552),[int]($size[3]*112/460))
    if (($Name -ne 'ui-idle') -ne ($meter.G -gt 160 -and $meter.G -gt $meter.R)) {
        throw "Unexpected system audio meter for $Name"
    }
    $bmp.Save((Join-Path $Build "$Name.png"),[Drawing.Imaging.ImageFormat]::Png)
    $g.Dispose()
    $bmp.Dispose()
}
function Test-ControlState([int]$Id,[bool]$Expected) {
    $control = [UiProbe]::GetDlgItem($handle,$Id)
    if ($control -eq [IntPtr]::Zero -or [UiProbe]::IsWindowEnabled($control) -ne $Expected) {
        throw "Control $Id not in expected state $Expected"
    }
}
function Send-SyntheticControl([int]$Id, [int]$Msg = 0x0111) {
    $null = [UiProbe]::SendMessage($handle,$Msg,$Id,0)
}
$previous = [UiProbe]::SetThreadDpiAwarenessContext(-4)
if ([UiProbe]::FindWindow('LightRec.Synthetic',0) -ne [IntPtr]::Zero) { throw 'A UI test is already open' }
$path = Join-Path $Build 'LightRec-Test.exe'
$start = Get-Date
$app = Start-Process -FilePath $path -WorkingDirectory $Build -WindowStyle Hidden -PassThru
$handle = [IntPtr]::Zero
try {
    for($i=0;$i -lt 50;$i++){
        Start-Sleep -Milliseconds 100
        $candidate = [UiProbe]::FindWindow('LightRec.Synthetic',0)
        $procId = [uint32]0
        $null = [UiProbe]::GetWindowThreadProcessId($candidate,[ref]$procId)
        if($candidate -ne [IntPtr]::Zero -and $procId -eq $app.Id) { $handle=$candidate; break }
    }
    if ($handle -eq [IntPtr]::Zero) { throw 'No test window' }
    # An off-screen, non-activated window exercises the regular rendering code.
    if (![UiProbe]::SetWindowPos($handle,0,-16000,-16000,0,0,0x55)) { throw 'Test window position failed' }
    Start-Sleep -Milliseconds 300
    Test-ControlState 202 $false
    Test-ControlState 203 $true
    Test-ControlState 210 $false
    Test-ControlState 213 $true
    Save-Panel 'ui-idle'
    Test-ControlState 216 $true
    $log = Join-Path $Build 'ui-test/logs/error.log'
    # Save before replay starts is rejected by the UI and exercises the local log.
    Send-SyntheticControl 202
    $entry = Get-Content -LiteralPath $log -Encoding utf8 -Tail 1
    if ($entry -notmatch 'LightRec .*display .*fps .*Mbps .*请先开启即时回放') { throw 'Missing replay error' }
    $logTime = (Get-Item -LiteralPath $log).LastWriteTimeUtc
    Test-ControlState 215 $true
    Test-ControlState 214 $true
    Test-ControlState 206 $true
    Send-SyntheticControl 207
    Send-SyntheticControl 207
    Send-SyntheticControl 201 0x0312
    Start-Sleep -Milliseconds 1800
    Save-Panel 'ui-replay'
    Test-ControlState 215 $true
    Test-ControlState 214 $true
    Test-ControlState 206 $true
    Test-ControlState 202 $true
    Test-ControlState 203 $false
    Test-ControlState 209 $true
    Test-ControlState 213 $true
    Send-SyntheticControl 200
    Start-Sleep -Milliseconds 2200
    Save-Panel 'ui-record'
    Test-ControlState 216 $true
    Test-ControlState 215 $false
    Test-ControlState 214 $false
    Test-ControlState 206 $false
    Test-ControlState 213 $true
    Send-SyntheticControl 202 0x0312
    Start-Sleep -Milliseconds 700
    Save-Panel 'ui-saved'
    Test-ControlState 210 $true
    Send-SyntheticControl 200 0x0312
    Start-Sleep -Milliseconds 500
    Test-ControlState 202 $true
    Send-SyntheticControl 201
    Start-Sleep -Milliseconds 600
    Test-ControlState 203 $true
    Test-ControlState 202 $false
} finally {
    if ($handle -ne [IntPtr]::Zero) { $null=[UiProbe]::PostMessage($handle,0x0010,0,0) }
    $null=[UiProbe]::SetThreadDpiAwarenessContext($previous)
    if(!$app.WaitForExit(8000)){throw "Test window did not exit PID $($app.Id)"}
}
if ($app.ExitCode -ne 0) {throw "Test exit code $($app.ExitCode)"}
$files = @(Get-ChildItem -LiteralPath "$Build\ui-test\clips" -File | Where-Object {$_.LastWriteTime -ge $start})
if ($files.Count -ne 2 -or ($files | Where-Object {$_.Extension -ne '.mp4'})) { throw 'Expected two finished clips' }
if ((Get-Item -LiteralPath $log).LastWriteTimeUtc -ne $logTime) { throw 'Unexpected log writes during normal use' }
$files | Select-Object Name,Length
