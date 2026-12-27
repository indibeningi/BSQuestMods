"""Kill actual task workers: at each durable point, at random moments, and always at the same map."""
from pathlib import Path
from collections import Counter
import random,subprocess,sys,tempfile
points=['task-created','task-inventory','staged','task-pass','journal','moving','installed','playlist','queued','done','task-item-applied','task-cancelled']
# From here on the map is on disk; before, its download only existed in memory.
durable=['task-pass','journal','moving','installed','playlist','queued','done','task-item-applied']
def run(*args,expected=(0,),timeout=30):
    result=subprocess.run([sys.argv[1],*map(str,args)],capture_output=True,text=True,timeout=timeout)
    assert result.returncode in expected,(args,result.returncode,result.stdout,result.stderr)
    return result.returncode
def zips(root):return Counter(x for x in (root/'network.log').read_text().splitlines() if x.endswith('.zip'))
with tempfile.TemporaryDirectory(prefix='qls-task-crash-') as directory:
    for point in points:
        root=Path(directory)/point
        run('crash',root,point,expected=(73,))
        run('check-cancel' if point=='task-cancelled' else 'resume',root)
        if (root/'network.log').exists():
            assert max(zips(root).values(),default=0)<=(1 if point in durable else 2),(point,zips(root))
        print(point+': recovered, installed maps not downloaded again, cancellation preserved')
    chance=random.Random(6);root=Path(directory)/'random';run('library-create',root)
    kills=0
    while True:
        process=subprocess.Popen([sys.argv[1],'library',str(root)],stdout=subprocess.PIPE,stderr=subprocess.PIPE,text=True)
        try:
            # Always a little longer, so that it ends.
            output=process.communicate(timeout=chance.uniform(.05,.35)+kills*.01)
            assert process.returncode==0,(kills,process.returncode,output);break
        except subprocess.TimeoutExpired:process.kill();process.communicate();kills+=1
        assert kills<150,'no progress between kills'
    assert kills>=5,kills
    counts=zips(root);assert len(counts)==24 and sum(counts.values())<=24+4*(kills+1),(kills,counts)
    print(f'killed {kills} times at random moments: 24 maps complete, {sum(counts.values())} downloads')
    root=Path(directory)/'poison';run('library-create',root)
    for _ in range(3):run('library-poison',root,expected=(73,))
    run('library-poison',root)
    print('a map that always closes the game is left out after three times; the rest is installed')
