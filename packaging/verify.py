import win32com.client,os,ctypes,msilib as m
from pathlib import Path
path=Path.cwd()/'LightRec-1.5.1-win64.msi'
ins=win32com.client.Dispatch('WindowsInstaller.Installer')
ins.UILevel=2
sess=ins.OpenPackage(str(path),1)
print('installer product state',ctypes.windll.msi.MsiQueryProductStateW(sess._oleobj_.Invoke(sess._oleobj_.GetIDsOfNames('Property'),0,2,True,'ProductCode')))
for action in ['FindRelatedProducts','LaunchConditions','AppSearch','CostInitialize','FileCost','CostFinalize']:
    assert sess.DoAction(action)==1,action
def prop(name):
    return sess._oleobj_.Invoke(sess._oleobj_.GetIDsOfNames('Property'),0,2,True,name)
print('install',prop('INSTALLDIR'))
for p in ('ProductName','ProductVersion','ProductLanguage','ALLUSERS','Installed','ProgramMenuFolder','DesktopFolder','LocalAppDataFolder'):
    print(p,prop(p))
assert not prop('ALLUSERS')
assert prop('ProductName')=='轻录 LightRec'
assert prop('ProductLanguage')=='2052'
assert prop('ProductVersion')=='1.5.1'
assert Path(prop('INSTALLDIR'))==Path(os.environ['LOCALAPPDATA'])/'Programs'/'LightRec'
# Simulate an upgrade using only in-memory MSI properties. Nothing is installed.
sess=None
sess=ins.OpenPackage(str(path),1)
saved=Path.cwd()/'轻录 测试'/'LightRec'
sess._oleobj_.Invoke(sess._oleobj_.GetIDsOfNames('Property'),0,4,False,'LR_LASTDIR',str(saved))
for action in ['RestorePath','CostInitialize','FileCost','CostFinalize','SetInstallLocation']:
    assert sess.DoAction(action)==1,action
assert Path(prop('INSTALLDIR'))==saved
assert Path(prop('ARPINSTALLLOCATION'))==saved
print('PASS remembered folder and installed apps location')
db=m.OpenDatabase(str(path),m.MSIDBOPEN_READONLY)
summary=db.GetSummaryInformation(0)
for f in (m.PID_CODEPAGE, m.PID_SUBJECT,m.PID_TEMPLATE, m.PID_REVNUMBER,m.PID_WORDCOUNT):print(f,summary.GetProperty(f))
for table in ('Shortcut','InstallExecuteSequence'):
    view=db.OpenView('SELECT * FROM '+table)
    view.Execute(None)
    while (r:=view.Fetch()):
        print([r.GetString(i) for i in range(1,r.GetFieldCount()+1)])
        if table=='Shortcut':
            assert r.GetString(5)=='[#LightRecExe]' and r.GetString(12)=='INSTALLDIR'
    view.Close()
data=path.read_bytes()
for key in ('Users\\','GITHUB_TOKEN','ghp_','github_pat_',str(Path.cwd())):
    for enc in ('gbk','utf-16le'):
        if (raw := key.encode(enc,errors='ignore')):
            assert raw not in data,key
print('PASS privacy and registration')
