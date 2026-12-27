"""Publishes H.264, HEVC and AV1 to an ffmpeg RTMP server and compares every received frame with the original."""
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import socket
import subprocess
import sys
import tempfile

ENCODERS = {
    'h264': (['-c:v', 'libx264', '-preset', 'veryfast', '-bf', '0', '-g', '60', '-bsf:v', 'h264_metadata=aud=insert'], 'h264'),
    'hevc': (['-c:v', 'libx265', '-preset', 'veryfast', '-x265-params', 'bframes=0:keyint=60:log-level=error', '-bsf:v', 'hevc_metadata=aud=insert'], 'hevc'),
    'av1': (['-c:v', 'libaom-av1', '-cpu-used', '8', '-usage', 'realtime', '-lag-in-frames', '0', '-g', '60'], 'obu'),
}

def ffmpeg(*args):
    return subprocess.run(['ffmpeg', '-hide_banner', '-v', 'error', '-y', *map(str, args)], capture_output=True, text=True, timeout=50, check=True).stdout

def hashes(path, *options):
    """Fingerprint of every decoded frame, without timestamps."""
    lines = ffmpeg(*options, '-i', path, '-fps_mode', 'passthrough', '-f', 'framemd5', '-').splitlines()
    return [line.split(',')[-1].strip() for line in lines if not line.startswith('#')]

def check(tool, folder, codec):
    options, container = ENCODERS[codec]
    source, stored, received = (folder / f'{codec}{suffix}' for suffix in ('.bin', '.flv', '-rtmp.mkv'))
    ffmpeg('-f', 'lavfi', '-i', 'testsrc2=size=1280x720:rate=30:duration=3', '-pix_fmt', 'yuv420p', *options, '-f', container, source)
    with socket.socket() as probe:
        probe.bind(('127.0.0.1', 0))
        port = probe.getsockname()[1]
    server = subprocess.Popen(['ffmpeg', '-hide_banner', '-v', 'error', '-y', '-listen', '1', '-i', f'rtmp://127.0.0.1:{port}/live/streamkey',
        '-c', 'copy', str(received)], stdin=subprocess.DEVNULL, stderr=subprocess.PIPE, text=True)
    try:
        client = subprocess.run([str(tool), codec, str(source), str(stored), str(port)], capture_output=True, text=True, timeout=40)
        errors = server.communicate(timeout=20)[1]
    finally:
        server.kill()
    if client.returncode:
        raise RuntimeError(f'{codec}: {client.stdout.strip()} {errors}')
    expected = hashes(source, '-f', container)
    for path in (stored, received):
        found = hashes(path)
        if len(expected) != 90 or found != expected:
            raise RuntimeError(f'{codec}: {path.name} has {len(found)} frames and {len(expected)} identical ones were expected. {errors}')
    return f'{codec}: {len(expected)} identical frames in FLV and over RTMP'

if __name__ == '__main__':
    with tempfile.TemporaryDirectory() as folder, ThreadPoolExecutor() as pool:
        for line in pool.map(lambda codec: check(Path(sys.argv[1]), Path(folder), codec), ENCODERS):
            print(line)
