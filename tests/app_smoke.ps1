# Measure standby and RAM-only replay on the real screen. Never record or save a clip.
param([string]$Exe = (Join-Path $env:TEMP 'LightRecBuild\LightRec.exe'),
      [int]$Seconds = 36)
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Drawing
Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
public static class AppProbe {
    [StructLayout(LayoutKind.Sequential)]
    public struct Stats { public ulong reads, writes, other, readBytes, writeBytes, otherBytes; }
    [DllImport("kernel32.dll")] public static extern bool GetProcessIoCounters(IntPtr process, out Stats result);
    [DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern IntPtr FindWindow(string cls, IntPtr title);
    [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr h, out uint id);
    [DllImport("user32.dll")] public static extern IntPtr GetDlgItem(IntPtr h, int control);
    [DllImport("user32.dll")] public static extern bool IsWindowEnabled(IntPtr h);
    [DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr h);
    [DllImport("user32.dll")] public static extern bool GetClientRect(IntPtr h, int[] rect);
    [DllImport("user32.dll")] public static extern bool PrintWindow(IntPtr h, IntPtr dc, int flags);
    [DllImport("user32.dll")] public static extern bool SetWindowPos(IntPtr h,IntPtr z,int x,int y,int w,int hgt,uint flags);
    [DllImport("user32.dll")] public static extern IntPtr SetThreadDpiAwarenessContext(IntPtr c);
    [DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern IntPtr SendMessage(IntPtr h, int msg, IntPtr w, IntPtr l);
    [DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern bool PostMessage(IntPtr h, int msg, IntPtr w, IntPtr l);
}
'@

function Get-ProcessWriteCount {
    $stats = New-Object AppProbe+Stats
    if (![AppProbe]::GetProcessIoCounters($app.Handle,[ref]$stats)) {throw 'Cannot read I/O counters'}
    $stats.writeBytes
}
function Measure-Recorder([string]$Mode,[int]$Secs) {
    $app.Refresh()
    $start = $app.TotalProcessorTime.TotalSeconds
    $write = Get-ProcessWriteCount
    $clock = [Diagnostics.Stopwatch]::StartNew()
    Start-Sleep -Seconds $Secs
    $clock.Stop()
    $app.Refresh()
    $cpu = 100.0 * ($app.TotalProcessorTime.TotalSeconds-$start) / $clock.Elapsed.TotalSeconds / [Environment]::ProcessorCount
    $changes = (Get-ProcessWriteCount) - $write
    "$Mode duration=$([Math]::Round($clock.Elapsed.TotalSeconds,3)) CPU=$([Math]::Round($cpu,3))% working=$([Math]::Round($app.WorkingSet64/1MB,2))MiB private=$([Math]::Round($app.PrivateMemorySize64/1MB,2))MiB written=$($changes)B threads=$($app.Threads.Count) handles=$($app.HandleCount)"
}

if ([AppProbe]::FindWindow('LightRec.Desktop',0) -ne [IntPtr]::Zero) {throw 'A user instance is already open.'}
$previous = [AppProbe]::SetThreadDpiAwarenessContext(-4)
$app = Start-Process -FilePath $Exe -WindowStyle Hidden -PassThru
$handle = [IntPtr]::Zero
try {
    for ($i=0;$i -lt 50;$i++) {
        Start-Sleep -Milliseconds 100
        $candidate = [AppProbe]::FindWindow('LightRec.Desktop',0)
        $procId = [uint32]0
        $null = [AppProbe]::GetWindowThreadProcessId($candidate,[ref]$procId)
        if ($candidate -ne [IntPtr]::Zero -and $procId -eq $app.Id) { $handle=$candidate;break }
    }
    if ($handle -eq [IntPtr]::Zero) {throw 'App window not found'}
    if (![AppProbe]::SetWindowPos($handle,0,-16000,-16000,0,0,0x55)) {throw 'Cannot place test panel'}
    Start-Sleep -Milliseconds 600
    $save = [AppProbe]::GetDlgItem($handle,202)
    if ($save -eq [IntPtr]::Zero -or [AppProbe]::IsWindowEnabled($save)) {throw 'Bad startup state'}
    # Print only the recorder's own controls, before capture starts.
    $size = [int[]]::new(4)
    if (![AppProbe]::GetClientRect($handle,$size)) {throw 'No client area'}
    $bmp = [Drawing.Bitmap]::new($size[2],$size[3],[Drawing.Imaging.PixelFormat]::Format24bppRgb)
    $g = [Drawing.Graphics]::FromImage($bmp)
    $dc = $g.GetHdc()
    $ok = [AppProbe]::PrintWindow($handle,$dc,1)
    $g.ReleaseHdc($dc)
    if (!$ok) {throw 'Cannot inspect the recorder panel'}
    $bmp.Save((Join-Path $env:TEMP 'LightRecBuild\release-panel.png'),[Drawing.Imaging.ImageFormat]::Png)
    $g.Dispose()
    $bmp.Dispose()
    $null = [AppProbe]::SendMessage($handle,0x0112,0xF020,0)
    if ([AppProbe]::IsWindowVisible($handle)) {throw 'Minimize to tray failed'}
    Measure-Recorder 'tray-idle' 6
    $null = [AppProbe]::SendMessage($handle,0x0312,201,0)
    Start-Sleep -Milliseconds 1700
    if (![AppProbe]::IsWindowEnabled($save)) {throw 'Replay did not start'}
    Measure-Recorder 'replay' $Seconds
    if (![AppProbe]::IsWindowEnabled($save)) {throw 'Replay unexpectedly stopped'}
    $null = [AppProbe]::SendMessage($handle,0x0312,201,0)
    Start-Sleep -Milliseconds 1200
    if ([AppProbe]::IsWindowEnabled($save)) {throw 'Replay did not stop'}
    Measure-Recorder 'tray-stopped' 5
} finally {
    if ($handle -ne [IntPtr]::Zero) { $null=[AppProbe]::PostMessage($handle,0x0010,0,0) }
    $null=[AppProbe]::SetThreadDpiAwarenessContext($previous)
    if (!$app.WaitForExit(6000)) {throw "App did not exit PID $($app.Id)"}
}
if ($app.ExitCode -ne 0) {throw "Unexpected app exit $($app.ExitCode)"}
Write-Output 'PASS real executable, no recording or save command sent'
