# Build with 64-bit Python 3.10/3.11 + pywin32, Windows Installer and makecab.exe
from pathlib import Path
from uuid import UUID,uuid5
import os,shutil,subprocess,sys
import msilib as m
from msilib import schema,sequence
import win32com.client

work=Path(__file__).resolve().parent
src=Path(sys.argv[1]).resolve()
os.chdir(work)
root=work.parent
ver='1.5.1'
name='轻录 LightRec'
dest=work/f'LightRec-{ver}-win64.msi'
upgrade='{BD0FE28B-BC82-46F2-8B29-A625184938FD}'
def guid(key):
    return '{'+str(uuid5(UUID(upgrade),key)).upper()+'}'
product=guid('x64-release-'+ver)
files=[
  ('LightRecExe', root/'LightRec.exe', 'LightRec.exe'),
  ('License', src/'LICENSE', 'LICENSE'),
  ('VplLicense', src/'Intel-VPL-LICENSE.txt', 'VPLLIC.TXT|Intel-VPL-LICENSE.txt'),
  ('Notices', src/'THIRD_PARTY_NOTICES.md', 'NOTICES.MD|THIRD_PARTY_NOTICES.md'),
  ('Guide', src/'使用说明.md','GUIDE.MD|使用说明.md')
]
installer=win32com.client.Dispatch('WindowsInstaller.Installer')
binaryversion=installer.FileVersion(str(files[0][1]),False)
assert binaryversion==ver+'.0',binaryversion
ddf=[
  '.OPTION EXPLICIT',
  '.Set CabinetNameTemplate=payload.cab',
  '.Set DiskDirectoryTemplate=.',
  '.Set CompressionType=MSZIP',
  '.Set Cabinet=on',
  '.Set Compress=on',
  '.Set MaxDiskSize=0',
  '.Set MaxCabinetSize=0',
  '.Set CabinetName1=payload.cab'
]
for key,path,_ in files:
    shutil.copyfile(path,key+'.bin')
    ddf.append(key+'.bin '+key)
Path('payload.ddf').write_text('\n'.join(ddf),encoding='ascii')
subprocess.run(['makecab.exe','/F','payload.ddf'],check=True)
Path('encoding.idt').write_bytes(b'\r\n\r\n936\t_ForceCodepage\r\n')
handle=installer.OpenDatabase(str(dest),3)
handle.Import(str(work),'encoding.idt')
handle.Commit()
handle=None
db=m.OpenDatabase(str(dest),m.MSIDBOPEN_TRANSACT)
for table in schema.tables:
    table.create(db)
def add(table,rows):
    m.add_data(db,table,list(rows))
add('_Validation',schema._Validation_records)
summary=db.GetSummaryInformation(20)
for pid,value in (
    (m.PID_CODEPAGE,936), (m.PID_TITLE,'Installation Database'),
    (m.PID_SUBJECT,'LightRec '+ver+' Windows x64'),
    (m.PID_AUTHOR,'yangze3433'), (m.PID_TEMPLATE,'x64;2052'),
    (m.PID_REVNUMBER,m.gen_uuid()), (m.PID_WORDCOUNT,10),
    (m.PID_PAGECOUNT,500), (m.PID_APPNAME,'LightRec Installer'),
    (m.PID_SECURITY,2)
):
    summary.SetProperty(pid,value)
summary.Persist()
add('Property',[
  ('ProductName',name),('ProductCode',product),('ProductVersion',ver),
  ('ProductLanguage','2052'),('Manufacturer','yangze3433'),
  ('UpgradeCode',upgrade),('SecureCustomProperties','LR_OLDER;LR_NEWER;INSTALLDIR'),
  ('ARPPRODUCTICON','LightRec.ico'),('ARPNOMODIFY','1'),
  ('ARPURLINFOABOUT','https://github.com/yangze3433/LightRec'),
  ('ARPHELPLINK','https://github.com/yangze3433/LightRec/issues'),
  ('DefaultUIFont','Normal')
])
add('Upgrade',[
 # Replace earlier builds with the same version, including the 1.5.1 test package.
 (upgrade,None,ver,None,1|0x200,None,'LR_OLDER'),
 (upgrade,ver,None,None,2,None,'LR_NEWER')
])
add('LaunchCondition',[
 ('Installed OR (VersionNT64 AND NOT ALLUSERS)','请使用 64 位 Windows，并仅为当前用户安装。'),
 ('Installed OR NOT LR_NEWER','已有更新版本的轻录。请先在系统设置中卸载新版本。')
])
add('Directory',[
 ('TARGETDIR',None,'SourceDir'),
 ('LocalAppDataFolder','TARGETDIR','.'),
 ('Programs','LocalAppDataFolder','Programs'),
 ('INSTALLDIR','Programs','LightRec'),
 ('ProgramMenuFolder','TARGETDIR','.'),
 ('DesktopFolder','TARGETDIR','.')
])
add('Feature',[('Main',None,'LightRec','录屏与即时回放',1,1,'INSTALLDIR',8)])
# Remember the last install directory for upgrades. An explicit INSTALLDIR
# from the command line, or from the full UI, takes precedence.
keypath=r'Software\LightRec\Installer'
add('Registry',[('InstallPath',1,keypath,'InstallPath','[INSTALLDIR]','LightRecExe')])
add('RegLocator',[('LastPath',1,keypath,'InstallPath',0x12)])
add('AppSearch',[('LR_LASTDIR','LastPath')])
add('CustomAction',[
 ('RestorePath',51,'INSTALLDIR','[LR_LASTDIR]'),
 ('SetInstallLocation',51,'ARPINSTALLLOCATION','[INSTALLDIR]')
])
path_search=[('AppSearch',None,400),('RestorePath','LR_LASTDIR AND NOT INSTALLDIR',450)]
for idx,(key,source,target) in enumerate(files,1):
    add('Component',[(key,guid('user-'+key),'INSTALLDIR',260,None,'Reg'+key)])
    add('Registry',[('Reg'+key,1,keypath,key,'[ProductVersion]',key)])
    add('FeatureComponents',[('Main',key)])
    add('File',[(key,key,target,source.stat().st_size,binaryversion if idx==1 else None,
                  '2052' if idx==1 else None,512,idx)])
add('Media',[(1,len(files),None,'#payload.cab',None,None)])
m.add_stream(db,'payload.cab',str(work/'payload.cab'))
add('Icon',[('LightRec.ico',m.Binary(str(root/'normal.ico')))])
add('Shortcut',[
 (key,folder,'LIGHTREC|'+name,'LightRecExe','[#LightRecExe]',None,'录屏与即时回放',
  None,None,None,1,'INSTALLDIR')
 for key,folder in [('DesktopLink','DesktopFolder'),('MenuLink','ProgramMenuFolder')]
])
add('RemoveFile',[('RemoveAppDir','LightRecExe',None,'INSTALLDIR',2)])
add('AdminExecuteSequence',sequence.AdminExecuteSequence)
add('AdminUISequence',[row for row in sequence.AdminUISequence if row[2]>0])
add('AdvtExecuteSequence',sequence.AdvtExecuteSequence)
actions='''FindRelatedProducts LaunchConditions CostInitialize FileCost CostFinalize
InstallValidate InstallInitialize RemoveExistingProducts ProcessComponents
UnpublishFeatures RemoveRegistryValues RemoveShortcuts RemoveFiles RemoveFolders
InstallFiles CreateShortcuts WriteRegistryValues RegisterUser RegisterProduct
PublishFeatures PublishProduct InstallFinalize'''.split()
numbers={'LaunchConditions':300,'RemoveExistingProducts':1510}
add('InstallExecuteSequence',[(action,None,numbers.get(action,num)) for action,cond,num
    in sequence.InstallExecuteSequence if action in actions]+path_search+[
    ('SetInstallLocation','NOT REMOVE',1100)])
add('InstallUISequence',[
 ('FindRelatedProducts',None,200), ('LaunchConditions',None,300),
 ('CostInitialize',None,800),('FileCost',None,900),('CostFinalize',None,1000),
 ('Welcome','NOT Installed',1100),
 ('Maintenance','Installed AND NOT REMOVE AND NOT REINSTALL',1120),
 ('ExecuteAction',None,1300),
 ('Finished','NOT REMOVE',-1), ('Failure',None,-3)
]+path_search)
add('TextStyle',[('Normal','Microsoft YaHei UI',9,None,None),
                  ('Heading','Microsoft YaHei UI',14,0x595318,1)])
add('Binary',[('Brand',m.Binary(str(root/'normal.ico')))])
def dialog(key,title,body,primary,cancel):
    d=m.Dialog(db,key,50,50,340,156,3,'轻录 LightRec  [ProductVersion]','Confirm','Confirm','Cancel' if cancel else 'Confirm')
    d.control('Logo','Icon',14,12,24,24,0x200001,None,'Brand',None,None)
    d.text('Title',47,14,282,24,3,'{\\Heading}'+title)
    d.line('Line1',0,44,340,1)
    for i,line in enumerate(body):
        d.text('Info'+str(i),16,54+18*i,310,17,3,line)
    d.line('Line2',0,116,340,1)
    btn=d.pushbutton('Confirm',188 if cancel else 260,126,64,19,3,primary,'Cancel' if cancel else 'Confirm')
    if cancel:
        d.pushbutton('Cancel',260,126,64,19,3,'取消','Confirm').event('EndDialog','Exit')
    return btn
title='轻录 LightRec  [ProductVersion]'
welcome=m.Dialog(db,'Welcome',50,50,400,197,3,title,'Confirm','Confirm','Cancel')
welcome.control('Logo','Icon',14,12,24,24,0x200001,None,'Brand',None,None)
welcome.text('Title',47,14,330,24,3,'{\\Heading}安装轻录 LightRec')
welcome.line('Line1',0,44,400,1)
welcome.text('Info',16,54,368,16,3,'Windows 11 x64 · Intel QSV / NVIDIA NVENC / AMD AMF（实验性支持）')
welcome.text('Account',16,73,368,16,3,'仅为当前用户安装并创建快捷方式。不会自动录屏，麦克风默认关闭。')
welcome.text('Label',16,100,368,16,3,'安装位置（建议使用独立文件夹）')
welcome.control('Path','PathEdit',16,120,297,19,3,'INSTALLDIR',None,'Browse',None)
browse=welcome.pushbutton('Browse',320,120,64,19,3,'浏览…','Confirm')
browse.event('[BrowsePath]','[INSTALLDIR]','1',1)
browse.event('SpawnDialog','ChooseFolder','1',2)
welcome.line('Line2',0,156,400,1)
install=welcome.pushbutton('Confirm',248,166,64,19,3,'安装','Cancel')
install.event('SetTargetPath','INSTALLDIR','1',1)
install.event('EndDialog','Return','1',2)
welcome.pushbutton('Cancel',320,166,64,19,3,'取消','Path').event('EndDialog','Exit')

picker=m.Dialog(db,'ChooseFolder',50,50,400,276,3,'选择安装文件夹','Folders','Confirm','Cancel')
picker.control('Drive','DirectoryCombo',16,14,225,90,0x70003,'BrowsePath',None,'Up',None)
picker.pushbutton('Up',248,14,64,19,3,'上一级','New').event('DirectoryListUp','0')
picker.pushbutton('New',320,14,64,19,3,'新建文件夹','Folders').event('DirectoryListNew','0')
picker.control('Folders','DirectoryList',16,40,368,144,3,'BrowsePath',None,'Path',None)
picker.control('Path','PathEdit',16,195,368,19,3,'BrowsePath',None,'Confirm',None)
picker.line('Line',0,231,400,1)
ok=picker.pushbutton('Confirm',248,242,64,19,3,'确定','Cancel')
ok.event('[INSTALLDIR]','[BrowsePath]','1',1)
ok.event('EndDialog','Return','1',2)
picker.pushbutton('Cancel',320,242,64,19,3,'取消','Drive').event('EndDialog','Return')
remove=dialog('Maintenance','卸载轻录 LightRec',[
 '如有尚未保存的即时回放，请先保存并退出轻录。',
 '卸载后将保留个人设置和已保存的视频。'
],'卸载',True)
remove.event('Remove','ALL','1',1)
remove.event('EndDialog','Return','1',2)
dialog('Finished','轻录已安装',[
 '双击桌面上的“轻录 LightRec”即可启动。',
 '默认按 Ctrl + Alt + F9 开始或结束录屏。',
 '按 Ctrl + Alt + F8 开启回放，Ctrl + Alt + F10 保存。'
],'完成',False).event('EndDialog','Return')
dialog('Failure','安装未完成',[
 '请确认轻录已退出，并检查目标文件夹的写入权限。',
 '如需帮助，请访问 github.com/yangze3433/LightRec。'
],'关闭',False).event('EndDialog','Return')
db.Commit()
print(dest,product)
