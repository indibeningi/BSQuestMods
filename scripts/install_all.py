"""Install current workspace builds matching the connected Quest, with rollback.
Does not change Beat Saber, download dependencies, or alter mod settings/maps.
"""
import argparse,hashlib,json,os,re,subprocess,sys,time,zipfile
from pathlib import Path
sys.dont_write_bytecode=True
from mod_inventory import MODS,packages,source_version
ROOT=Path(__file__).resolve().parents[1]
sys.path.insert(0,str(ROOT))
from common.android_build import cache_root
BASE='/sdcard/ModData/com.beatgames.beatsaber'
APP='com.beatgames.beatsaber'
# Projects listed here are only installed when named with --project.
ON_REQUEST=set()
def digest(data):return hashlib.sha256(data).hexdigest()
def plan(game,selected=None):
    builds=[];payload={}
    for _,project in MODS:
        if project not in selected if selected else project in ON_REQUEST:continue
        version=source_version(project,game.split('_')[0])
        if version=='—':continue
        row=packages(project,game.split('_')[0])
        if not row or row[1]!=version:raise RuntimeError('Build missing or stale: '+project)
        path=row[2]
        with zipfile.ZipFile(path) as z:
            if z.testzip():raise RuntimeError('Corrupt package: '+str(path))
            m=json.loads(z.read('mod.json'))
            if m['packageVersion']!=game or m['packageId']!=APP:raise RuntimeError('Wrong game ABI')
            expected={'songcore-fast':'songcore','playlistcore-fast':'playlistcore'}.get(project,project)
            if m.get('id')!=expected or m.get('version')!=version:raise RuntimeError('Wrong mod identity/version')
            if m.get('modloader','').lower()!='scotland2':raise RuntimeError('Wrong mod loader')
            if m.get('fileCopies'):raise RuntimeError('Unexpected file copies require a QMod manager')
            for field,folder in [('modFiles','early_mods'),('lateModFiles','mods'),('libraryFiles','libs')]:
                for name in m.get(field,[]):
                    if Path(name).name!=name or '/' in name or '\\' in name:raise RuntimeError('Unsafe library path')
                    data=z.read(name)
                    if data[:4]!=b'\x7fELF' or len(data)<64 or data[4:6]!=b'\x02\x01' or int.from_bytes(data[18:20],'little')!=183:raise RuntimeError('Wrong library architecture')
                    target=f'{BASE}/Modloader/{folder}/{name}'
                    if target in payload and payload[target]!=data:raise RuntimeError('Conflicting library payloads')
                    payload[target]=data
            builds.append(dict(project=project,path=path,manifest=m,sha256=digest(path.read_bytes())))
    if not builds:raise RuntimeError('No builds support the installed game')
    return builds,payload

def main():
    p=argparse.ArgumentParser(description=__doc__);p.add_argument('--serial');p.add_argument('--skip-helpers',action='store_true')
    p.add_argument('--project',action='append',choices=[project for _,project in MODS],help='Install only the named project; default is all compatible projects')
    args=p.parse_args();adb=Path(os.environ['LOCALAPPDATA'])/'Android/Sdk/platform-tools/adb.exe'
    def call(*command,check=True,device=True):
        cmd=[str(adb),*(['-s',args.serial] if device else []),*map(str,command)]
        result=subprocess.run(cmd,capture_output=True,text=True,encoding='utf-8',errors='replace',timeout=45)
        if check and result.returncode:raise RuntimeError(result.stderr or result.stdout)
        return result.stdout.strip()
    devices=[line.split()[0] for line in call('devices',device=False).splitlines() if line.endswith('\tdevice')]
    if not args.serial:
        if len(devices)!=1:raise RuntimeError('Connect one authorized Quest or provide --serial')
        args.serial=devices[0]
    if args.serial not in devices:raise RuntimeError('Selected Quest is unavailable')
    actual=re.search(r'\bversionName=(\S+)',call('shell','dumpsys','package',APP)).group(1)
    builds,payload=plan(actual,args.project)
    helper_paths=[]
    if not args.skip_helpers:
        for project,version,name in [('quest-library-sync','0.1.1','LibrarySyncHelper'),('quest-map-compressor','0.5.4','MapCompressorHelper')]:
            if args.project and project not in args.project:continue
            apk=ROOT/'dist/android'/(project+'-helper')/version/f'{name}-{version}.apk'
            if not apk.is_file():raise RuntimeError('Missing helper APK: '+str(apk))
            helper_paths.append(apk)
    installed=call('shell','find',BASE+'/Modloader','-maxdepth','2','-type','f').splitlines()
    available={Path(x).name for x in installed}|{Path(x).name for x in payload}
    for b in builds:
        for dependency in b['manifest'].get('dependencies',[]):
            name='lib'+dependency['id']+'.so'
            if name not in available:raise RuntimeError('Missing dependency: '+name)
    # Refuse ambiguous duplicate native loaders rather than silently leave two.
    for target in payload:
        same=[x for x in installed if Path(x).name==Path(target).name]
        if any(x!=target for x in same):raise RuntimeError('Duplicate/alternate mod path: '+str(same))
    stamp=time.strftime('%Y%m%d-%H%M%S',time.gmtime())
    backup=cache_root()/'backups'/stamp;backup.mkdir(parents=True)
    report=cache_root()/'evidence/install'/stamp;report.mkdir(parents=True)
    record=dict(game=actual,serial=args.serial,installed=False,backup=str(backup),mods=[dict(project=b['project'],version=b['manifest']['version'],qmod_sha256=b['sha256']) for b in builds])
    def save():(report/'result.json').write_text(json.dumps(record,indent=2),encoding='utf-8')
    save();previous={};staged=[];replaced=[]
    for target,data in payload.items():
        name=Path(target).name;(report/name).write_bytes(data)
        if target in installed:
            call('pull',target,backup/name);previous[target]=backup/name
        call('push',report/name,target+'.pending')
        if call('shell','sha256sum',target+'.pending').split()[0]!=digest(data):raise RuntimeError('Staged hash mismatch')
        staged.append(target)
    # Keep all config bytes in the app's existing locations; backup before stop.
    call('pull',BASE+'/Configs',backup/'Configs',check=False)
    for name in ('QuestMapCompressor','QuestLibrarySync'):
        call('pull',BASE+'/Mods/'+name+'/config.json',backup/(name+'-config.json'),check=False)
    call('shell','am','force-stop',APP)
    try:
        for target in staged:
            call('shell','mv',target+'.pending',target);replaced.append(target)
            if call('shell','sha256sum',target).split()[0]!=digest(payload[target]):raise RuntimeError('Installed hash mismatch')
        record['installed']=True;record['library_sha256']={Path(k).name:digest(v) for k,v in payload.items()};save()
    except Exception:
        for target in reversed(replaced):
            if target in previous:call('push',previous[target],target)
            else:call('shell','rm',target)
        record['installed']=False;record['rolled_back']=True;save();raise
    # QMod metadata and packages for device-side import/recovery. This does not
    # claim to rewrite the database of any third-party mod manager.
    for b in builds:
        remote=f"{BASE}/Packages/{actual}/{b['manifest']['id']}_v{b['manifest']['version']}"
        call('shell','mkdir','-p',remote)
        meta=report/(b['manifest']['id']+'-mod.json');meta.write_text(json.dumps(b['manifest'],indent=2))
        call('push',meta,remote+'/mod.json');call('push',b['path'],'/sdcard/Download/'+b['path'].name)
    if not args.skip_helpers:
        record['helpers']=[]
        for apk in helper_paths:
            call('install','-r',apk);record['helpers'].append(dict(apk=apk.name,sha256=digest(apk.read_bytes())));save()
    call('shell','monkey','-p',APP,'-c','android.intent.category.LAUNCHER','1')
    record['launch_requested']=True;record['runtime_validated']=False;save()
    print(json.dumps(record,indent=2))
if __name__=='__main__':main()
