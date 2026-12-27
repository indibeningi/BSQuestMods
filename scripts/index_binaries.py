"""Verify the eleven current QMODs and index the unified binary directory."""
import hashlib,json,shutil,sys,zipfile
from pathlib import Path
sys.dont_write_bytecode=True
from mod_inventory import ROOT,MODS,packages,source_version
sys.path.insert(0,str(ROOT))
from common.android_build import build_directory
def main():
    rows=[]
    for _,project in MODS:
        for game in ('1.40.8','1.45.3'):
            version=source_version(project,game)
            if version=='—':continue
            found=packages(project,game)
            if not found or found[1]!=version:raise RuntimeError('Missing current build: '+project+' '+game)
            path=found[2]
            with zipfile.ZipFile(path) as z:
                if z.testzip():raise RuntimeError('Corrupt ZIP')
                manifest=json.loads(z.read('mod.json'));libraries={}
                for field in ('modFiles','lateModFiles','libraryFiles'):
                    for name in manifest.get(field,[]):
                        if Path(name).name!=name:raise RuntimeError('Unsafe binary name')
                        data=z.read(name)
                        if data[:6]!=b'\x7fELF\x02\x01' or int.from_bytes(data[18:20],'little')!=183:raise RuntimeError('Wrong ELF ABI')
                        exported=path.parent/name
                        if not exported.is_file() or exported.read_bytes()!=data:raise RuntimeError('Loose library differs from QMOD: '+str(exported))
                        libraries[name]=hashlib.sha256(data).hexdigest()
            sha=hashlib.sha256(path.read_bytes()).hexdigest()
            path.with_suffix('.qmod.sha256').write_text(sha+'  '+path.name+'\n')
            rows.append(dict(project=project,game=manifest['packageVersion'],version=version,qmod=path.relative_to(ROOT).as_posix(),sha256=sha,libraries=libraries))
    pc=build_directory(ROOT/'quest-map-compressor','host')/'Release/map-compressor.exe'
    if pc.exists():
        output=ROOT/'dist/pc/quest-map-compressor'/source_version('quest-map-compressor','1.40.8')
        output.mkdir(parents=True,exist_ok=True);shutil.copy2(pc,output/pc.name)
    helpers=[]
    for apk in sorted((ROOT/'dist/android').glob('*/*/*.apk')):
        sha=hashlib.sha256(apk.read_bytes()).hexdigest();apk.with_suffix('.apk.sha256').write_text(sha+'  '+apk.name+'\n')
        helpers.append(dict(apk=apk.relative_to(ROOT).as_posix(),sha256=sha))
    if len(rows)!=11 or len(helpers)!=2:raise RuntimeError('Incomplete build set')
    (ROOT/'dist/manifest.json').write_text(json.dumps(dict(mods=rows,helpers=helpers),indent=2),encoding='utf-8')
    print('Verified eleven QMODs and matching ARM64 libraries, two APKs and the PC compressor.')
if __name__=='__main__':main()
