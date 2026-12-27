"""Independent handles/processes must exclude each other, even after a crash."""
import argparse
from pathlib import Path
import subprocess
import tempfile

parser=argparse.ArgumentParser()
parser.add_argument('--worker',required=True)
args=parser.parse_args()

def probe(mode,path,expected=0):
    result=subprocess.run([args.worker,mode,str(path)],capture_output=True,text=True,timeout=10)
    assert result.returncode==expected,(mode,result.returncode,result.stdout,result.stderr)

with tempfile.TemporaryDirectory(prefix='qls-library-lock-') as directory:
    lock=Path(directory)/'shared'/'mutation.lock'
    probe('same-process',lock)
    for crash in (False,True):
        holder=subprocess.Popen([args.worker,'hold',str(lock)],stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=subprocess.PIPE,text=True)
        try:
            assert holder.stdout.readline().strip()=='HELD'
            for _ in range(3):probe('probe',lock,42)
            if crash:holder.kill()
            else:holder.stdin.write('\n');holder.stdin.flush()
            holder.wait(timeout=10)
            probe('probe',lock)
            assert lock.exists(),'A released lock file must remain at the same path'
        finally:
            if holder.poll() is None:holder.kill();holder.wait(timeout=10)
            for stream in (holder.stdin,holder.stdout,holder.stderr):stream.close()
    probe('probe',lock.parent,1)
    # An ordinary file occupying the parent path is an error, never permission to mutate.
    probe('probe',lock/'child.lock',1)
print('Library mutation lock: same-process exclusion, competing processes, normal release and process-death release passed')
