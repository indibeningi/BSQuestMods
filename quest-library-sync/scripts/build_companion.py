"""Build the small Android wake service with the installed Android SDK and JDK."""
import os
from pathlib import Path
import shutil
import subprocess
import zipfile

ROOT = Path(__file__).resolve().parents[1]
SDK = Path(os.environ['LOCALAPPDATA']) / 'Android/Sdk'
TOOLS = SDK / 'build-tools/36.0.0'
ANDROID = SDK / 'platforms/android-36/android.jar'
BUILD = ROOT.parent / '.build' / ROOT.name / 'companion'
BUILD.mkdir(parents=True, exist_ok=True)
(BUILD / 'classes').mkdir(parents=True, exist_ok=True)
(BUILD / 'dex').mkdir(parents=True, exist_ok=True)

def run(*args):
    subprocess.run([str(x) for x in args], check=True)

run('javac', '-source', '8', '-target', '8', '-bootclasspath', ANDROID, '-d', BUILD / 'classes', *sorted((ROOT / 'companion/src').rglob('*.java')))
# Run the tool's Java entry points directly: no batch/shell quoting.
run('java', '-cp', TOOLS / 'lib/d8.jar', 'com.android.tools.r8.D8', '--min-api', '26', '--lib', ANDROID, '--output', BUILD / 'dex', *sorted((BUILD / 'classes').rglob('*.class')))
unsigned = BUILD / 'unsigned.apk'
run(TOOLS / 'aapt2.exe', 'link', '-I', ANDROID, '--manifest', ROOT / 'companion/AndroidManifest.xml', '-o', unsigned)
with zipfile.ZipFile(unsigned, 'a', zipfile.ZIP_DEFLATED) as package:
    package.write(BUILD / 'dex/classes.dex', 'classes.dex')
run(TOOLS / 'zipalign.exe', '-f', '4', unsigned, BUILD / 'aligned.apk')
# Stable local development key, outside distributable sources. Standard Android debug credentials.
key = Path.home() / '.android/quest-library-sync-debug.keystore'
key.parent.mkdir(parents=True, exist_ok=True)
if not key.exists():
    run('keytool', '-genkeypair', '-keystore', key, '-storepass', 'android', '-keypass', 'android', '-alias', 'qls', '-keyalg', 'RSA', '-keysize', '2048', '-validity', '10000', '-dname', 'CN=Quest Library Sync Development')
output = ROOT.parent / 'dist/android/quest-library-sync-helper/0.1.1/LibrarySyncHelper-0.1.1.apk'
output.parent.mkdir(parents=True, exist_ok=True)
run('java', '-jar', TOOLS / 'lib/apksigner.jar', 'sign', '--ks', key, '--ks-key-alias', 'qls', '--ks-pass', 'pass:android', '--key-pass', 'pass:android', '--out', output, BUILD / 'aligned.apk')
run('java', '-jar', TOOLS / 'lib/apksigner.jar', 'verify', output)
print(output)
