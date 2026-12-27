"""Offline package preflight; never invokes ADB."""
import importlib.util,json,sys,tempfile,unittest,zipfile
from pathlib import Path
from unittest.mock import patch
sys.dont_write_bytecode=True
ROOT=Path(__file__).resolve().parents[1]
sys.path.insert(0,str(ROOT/'scripts'))
import install_all
class PlanTests(unittest.TestCase):
    def test_current_package_and_rejections(self):
        with tempfile.TemporaryDirectory() as directory:
            qmod=Path(directory)/'test.qmod'
            elf=bytearray(64);elf[:7]=b'\x7fELF\x02\x01\x01';elf[18:20]=(183).to_bytes(2,'little')
            baseline=dict(id='example-mod',version='1.0.0',packageId=install_all.APP,packageVersion='1.40.8_7379',modloader='Scotland2',lateModFiles=['libexample-mod.so'])
            def write(manifest,data=elf):
                with zipfile.ZipFile(qmod,'w') as z:
                    z.writestr('mod.json',json.dumps(manifest));z.writestr('libexample-mod.so',data)
            with patch.object(install_all,'MODS',[('Example','example-mod')]),patch.object(install_all,'source_version',return_value='1.0.0'),patch.object(install_all,'packages',return_value=((), '1.0.0',qmod)):
                write(baseline);builds,payload=install_all.plan('1.40.8_7379',['example-mod'])
                self.assertEqual(len(builds),1);self.assertEqual(list(payload.values()),[bytes(elf)])
                for field,value in [('packageVersion','1.45.3_30054'),('id','wrong'),('version','0.9.0'),('modloader','QuestLoader'),('fileCopies',[{}]),('lateModFiles',['../escape.so'])]:
                    with self.subTest(field=field):
                        write({**baseline,field:value})
                        with self.assertRaises(RuntimeError):install_all.plan('1.40.8_7379',['example-mod'])
                write(baseline,b'not an ELF')
                with self.assertRaises(RuntimeError):install_all.plan('1.40.8_7379',['example-mod'])
    def test_missing_or_stale_build(self):
        with patch.object(install_all,'MODS',[('Example','example-mod')]),patch.object(install_all,'source_version',return_value='1.0.0'),patch.object(install_all,'packages',return_value=None):
            with self.assertRaises(RuntimeError):install_all.plan('1.40.8_7379',['example-mod'])
if __name__=='__main__':unittest.main(verbosity=2)
