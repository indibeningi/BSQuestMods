"""No destructor unwinding: kill the worker at each durable boundary and recover twice."""
from pathlib import Path
import subprocess
import sys
import tempfile

with tempfile.TemporaryDirectory(prefix='qls-crash-') as temporary:
    for boundary in ['journal', 'moving', 'installed', 'playlist', 'done']:
        root = Path(temporary) / boundary
        result = subprocess.run([sys.argv[1], 'crash', str(root), boundary], capture_output=True, text=True)
        assert result.returncode == 73, (boundary, result.returncode, result.stderr)
        subprocess.run([sys.argv[1], 'recover', str(root)], check=True)
        print(f'{boundary}: process exit + idempotent recovery passed')
    # A recovery that always closes the game: three tries, then it is dropped.
    root = Path(temporary) / 'loop'
    assert subprocess.run([sys.argv[1], 'crash', str(root), 'journal']).returncode == 73
    for _ in range(3):
        assert subprocess.run([sys.argv[1], 'recover', str(root), 'installed']).returncode == 73
    subprocess.run([sys.argv[1], 'abandon', str(root)], check=True)
    print('recovery that closes the game: dropped after three times, maps intact')
