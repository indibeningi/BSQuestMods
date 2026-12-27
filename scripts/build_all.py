"""Build every supported mod/ABI and companion; outputs only in dist."""
import argparse,json,os,subprocess,sys,time
from pathlib import Path
sys.dont_write_bytecode=True
os.environ['PYTHONDONTWRITEBYTECODE']='1'
ROOT=Path(__file__).resolve().parents[1]
sys.path.insert(0,str(ROOT))
from common.android_build import cache_root
def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--only',nargs='*',help='Optional task names to retry')
    parser.add_argument('--clean',action='store_true',help='Recompile all targets, including existing object files')
    args=parser.parse_args()
    logs=cache_root()/'logs';logs.mkdir(parents=True,exist_ok=True)
    tasks=[('compressor-host',['quest-map-compressor/scripts/build.py']),
           ('sync-host',['quest-library-sync/scripts/build.py']),
           ('warp-host',['quest-warp/scripts/build.py'])]
    for project,short in [('songcore-fast','songcore'),('playlistcore-fast','playlistcore')]:
        for game in ['1.40.8','1.45.3']:
            tasks.append((short+'-'+game,[project+'/scripts/build_fast.py','--game-version',game]))
    for game in ['1.40.8','1.45.3']:
        tasks.extend([('compressor-'+game,['quest-map-compressor/scripts/build.py','--quest','--game-version',game]),
                      ('sync-'+game,['quest-library-sync/scripts/build.py','--quest',game]),
                      ('warp-'+game,['quest-warp/scripts/build.py','--quest',game])])
    tasks.extend([('compressor-helper',['quest-map-compressor/scripts/build_companion.py']),
                  ('sync-helper',['quest-library-sync/scripts/build_companion.py'])])
    if args.only:
        unknown=set(args.only)-{n for n,_ in tasks}
        if unknown:parser.error('Unknown tasks: '+', '.join(sorted(unknown)))
        tasks=[t for t in tasks if t[0] in args.only]
    if args.clean:
        for cache in (cache_root()/'build').glob('*/*/CMakeCache.txt'):
            subprocess.run([sys.executable,'-m','cmake','--build',str(cache.parent),'--config','Release','--target','clean'],cwd=ROOT,check=True)
    results=[]
    for name,command in tasks:
        print('START '+name,flush=True);started=time.monotonic()
        with (logs/(name+'.log')).open('w',encoding='utf-8') as stream:
            p=subprocess.run([sys.executable,*command],cwd=ROOT,stdout=stream,stderr=subprocess.STDOUT)
        results.append(dict(task=name,returncode=p.returncode,seconds=round(time.monotonic()-started,1)))
        (logs/(name+'.json')).write_text(json.dumps(results[-1],indent=2))
        (logs/'latest-run.json').write_text(json.dumps(results,indent=2))
        print(('PASS ' if p.returncode==0 else 'FAIL ')+name,flush=True)
    if any(r['returncode'] for r in results):raise SystemExit(1)
    if not args.only:
        for command in [['scripts/sync_common.py','--check'],['scripts/test_common.py'],['tests/test_install_plan.py'],['quest-map-compressor/tests/test_release.py'],['scripts/index_binaries.py'],['scripts/mod_inventory.py','--write']]:
            subprocess.run([sys.executable,*command],cwd=ROOT,check=True)
    print(f'Logs: {logs}')
    print('All selected builds passed. Install the matching device ABI using scripts/install_all.py.',flush=True)
if __name__=='__main__':main()
