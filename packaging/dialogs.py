from pathlib import Path
import ctypes as c, ctypes.wintypes as w, threading, os,sys,time
import win32gui as g, win32process as p,win32ui as ui
from PIL import Image
u=c.WinDLL('user32',use_last_error=True)
u.CreateDesktopW.restype=w.HANDLE;u.CreateDesktopW.argtypes=[w.LPCWSTR,w.LPCWSTR,w.LPVOID,w.DWORD,w.DWORD,w.LPVOID]
u.SetThreadDesktop.argtypes=[w.HANDLE]
u.GetThreadDesktop.restype=w.HANDLE
u.GetThreadDesktop.argtypes=[w.DWORD]
u.CloseDesktop.argtypes=[w.HANDLE]
msi=c.WinDLL('msi')
path=str(Path.cwd()/'LightRec-1.5.1-win64.msi')
dialog=sys.argv[1]
if dialog not in ['Welcome','Maintenance','Failure','Finished']:
    raise ValueError('Only UI dialogs are allowed')
import subprocess
if len(sys.argv)<3:
    desktop='LightRec-MSI-'+str(os.getpid())
    hd=u.CreateDesktopW(desktop,None,None,0,0x10000000,None)
    assert hd
    si=subprocess.STARTUPINFO()
    si.lpDesktop=desktop
    si.dwFlags=subprocess.STARTF_USESHOWWINDOW
    si.wShowWindow=0
    run=subprocess.run([sys.executable,'-X','utf8','dialogs.py',dialog,'worker'], startupinfo=si,timeout=20)
    u.CloseDesktop(hd)
    sys.exit(run.returncode)
hd=u.GetThreadDesktop(c.windll.kernel32.GetCurrentThreadId())
results=[]
custom=Path.cwd()/'轻录 测试'/'LightRec'
def thread():
    assert u.SetThreadDesktop(hd)
    msi.MsiSetInternalUI(5,None)
    handle=w.DWORD()
    assert msi.MsiOpenPackageExW(path,1,c.byref(handle))==0
    # Only cost the package and display a single dialog. No ExecuteAction.
    for action in ('CostInitialize','FileCost','CostFinalize'):
        assert msi.MsiDoActionW(handle,action)==0,action
    result=msi.MsiDoActionW(handle,dialog)
    buf=c.create_unicode_buffer(1024)
    assert msi.MsiGetTargetPathW(handle,'INSTALLDIR',buf,c.byref(w.DWORD(len(buf))))==0
    results.append((result,Path(buf.value)))
    msi.MsiCloseHandle(handle)
t=threading.Thread(target=thread,daemon=True)
t.start()
def children(h):
    out=[]
    g.EnumChildWindows(h,lambda child,_:out.append(child),None)
    return out
def find_dialog():
    for _ in range(35):
        found=[]
        def visit(h,_):
            if p.GetWindowThreadProcessId(h)[1]==os.getpid() and g.IsWindowVisible(h) and g.IsWindowEnabled(h):
                found.append(h)
        g.EnumWindows(visit,None)
        for h in found:
            if g.GetClassName(h)=='MsiDialogCloseClass':
                time.sleep(.12)
                return h
            if g.GetClassName(h)=='#32770' and any(g.GetWindowText(ctrl)=='确定' for ctrl in children(h)):
                raise RuntimeError([g.GetWindowText(c) for c in children(h)])
        time.sleep(.06)
    raise RuntimeError('MSI dialog missing')
def click(h,label):
    btn=next(child for child in children(h) if g.GetWindowText(child)==label)
    g.PostMessage(btn,0xf5,0,0)
    time.sleep(.2)
def edit(h):
    return next(child for child in children(h) if g.GetClassName(child)=='RichEdit20W')
def set_path(h,value):
    field=edit(h)
    # The private desktop is inactive. Deliver focus events to PathEdit
    # explicitly so that MSI commits and validates the typed text.
    g.SendMessage(field,7,0,0)      # WM_SETFOCUS
    g.SendMessage(field,0xb1,0,-1)  # EM_SETSEL
    g.SendMessage(field,0xc2,1,str(value))  # EM_REPLACESEL
    g.SendMessage(field,8,0,0)      # WM_KILLFOCUS
def capture(h,filename):
    a,b,W,H=g.GetClientRect(h)
    d=g.GetDC(h);dc=ui.CreateDCFromHandle(d);mem=dc.CreateCompatibleDC();bmp=ui.CreateBitmap()
    bmp.CreateCompatibleBitmap(dc,W,H);mem.SelectObject(bmp)
    assert u.PrintWindow(h,mem.GetSafeHdc(),1)
    Image.frombuffer('RGB',(W,H),bmp.GetBitmapBits(True),'raw','BGRX',0,1).save(filename+'.png')
    mem.DeleteDC()
    dc.DeleteDC()
    g.ReleaseDC(h,d)
    g.DeleteObject(bmp.GetHandle())
h=find_dialog()
capture(h,dialog)
if dialog=='Welcome':
    default=Path(os.environ['LOCALAPPDATA'])/'Programs'/'LightRec'
    assert Path(g.GetWindowText(edit(h)))==default
    click(h,'浏览…')
    picker=find_dialog()
    capture(picker,'ChooseFolder')
    click(picker,'上一级')
    assert Path(g.GetWindowText(edit(picker)))==default.parent
    click(picker,'取消')
    assert find_dialog()==h and Path(g.GetWindowText(edit(h)))==default
    set_path(h,Path.cwd())
    click(h,'浏览…')
    picker=find_dialog()
    assert Path(g.GetWindowText(edit(picker)))==Path.cwd()
    set_path(picker,custom)
    click(picker,'确定')
    assert find_dialog()==h
    assert Path(g.GetWindowText(edit(h)))==custom,g.GetWindowText(edit(h))
    capture(h,'CustomPath')
    click(h,'安装')
else:
    click(h,{'Maintenance':'取消','Failure':'关闭','Finished':'完成'}[dialog])
t.join(2)
assert results, 'Dialog failed to close'
if dialog=='Welcome':
    assert results==[(0,custom)],results
print('PASS',dialog)
