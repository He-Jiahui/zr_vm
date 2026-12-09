import json
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

TOOL = Path(__file__).resolve().parents[2] / 'scripts/packages/zr_package.py'


class PackageWorkflow(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(); self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name); self.app = self.root/'app'; self.app.mkdir()
        (self.app/'app.zrp').write_text('{"name":"app","entry":"main","source":"src","binary":"bin"}')

    def library(self, name, deps=None):
        lib=self.root/name; (lib/'src').mkdir(parents=True)
        (lib/'src/index.zr').write_text('pub fn answer(): int { return 42; }\n')
        (lib/(name+'.zrp')).write_text(json.dumps(dict(name='@'+name,kind='library',manifestVersion=2,version='1.1.0',source='src',binary='bin',entry='index',exports={'.':'index'},dependencies=deps or {})))
        return lib

    def command(self, *args, fail=False):
        result=subprocess.run([sys.executable,'-I',str(TOOL),*args],cwd=self.app,capture_output=True,text=True,timeout=30)
        if fail: self.assertNotEqual(result.returncode,0,result.stdout)
        else: self.assertEqual(result.returncode,0,result.stderr)
        return result

    def test_transitive_restore_and_drift(self):
        leaf=self.library('leaf'); top=self.library('top',{'@leaf':{'version':'^1.0.0','path':'../leaf/leaf.zrp'}})
        self.command('add',str(top)); lock=json.loads((self.app/'zr.lock').read_text())
        pin=lock['dependencies']['@top']; self.assertEqual(pin['provider'],'path'); self.assertEqual(len(pin['contentHash']),50)
        shutil.rmtree(self.app/'.zr'); self.command('install')
        cached=self.app/'.zr/deps'/pin['transitiveIdentity'][7:]; proj=json.loads((cached/'package.zrp').read_text())
        self.assertTrue((cached/proj['dependencies']['$leaf']['path']).is_file())
        (leaf/'src/index.zr').write_text('return 1;');self.assertIn('mismatch',self.command('install',fail=True).stderr)

    def test_git_rev_is_frozen_and_reinstalls_after_head_moves(self):
        lib=self.library('gitmath');git=lambda *args:subprocess.run(['git',*args],cwd=lib,check=True,stdout=subprocess.PIPE,stderr=subprocess.PIPE,text=True).stdout.strip()
        git('init','-q');git('add','.');git('-c','user.name=fixture','-c','user.email=fixture@invalid','commit','-qm','first')
        head=git('rev-parse','HEAD');self.command('add',lib.as_uri()+'@HEAD');m=json.loads((self.app/'app.zrp').read_text())
        self.assertEqual(m['dependencies']['@gitmath']['git'],lib.as_uri()+'#'+head)
        (lib/'src/index.zr').write_text('return 0;');git('add','.');git('-c','user.name=fixture','-c','user.email=fixture@invalid','commit','-qm','second')
        shutil.rmtree(self.app/'.zr');self.command('install')

    def test_modified_installed_copy_is_rejected(self):
        lib=self.library('changed');self.command('add',str(lib));file=next((self.app/'.zr/deps').glob('*/contents/src/index.zr'))
        file.write_text('return 0;');self.assertIn('differ',self.command('install',fail=True).stderr)

    def test_add_checks_conflicts_across_direct_dependencies(self):
        leaf = self.library('leaf')
        fork = self.root/'fork'
        shutil.copytree(leaf, fork)
        (fork/'src/index.zr').write_text('return 99;')
        first = self.library('first', {'@leaf': {'path': '../leaf'}})
        second = self.library('second', {'@leaf': {'path': '../fork'}})
        self.command('add', str(first))
        files = [self.app/'app.zrp', self.app/'zr.lock']
        before = [f.read_bytes() for f in files]
        self.assertIn('conflicting content', self.command('add', str(second), fail=True).stderr)
        self.assertEqual([f.read_bytes() for f in files], before)
        shutil.rmtree(self.app/'.zr'); self.command('install')
        shutil.copyfile(leaf/'src/index.zr', fork/'src/index.zr')
        self.command('add', str(second)); self.command('install')

    def test_rejects_build_dependencies_in_fetched_packages(self):
        dep = self.library('dep')
        manifest = dep/'dep.zrp'
        cfg = json.loads(manifest.read_text()); cfg['buildDependencies'] = {'@tool': {'path': '../tool'}}
        manifest.write_text(json.dumps(cfg))
        self.assertIn('buildDependencies', self.command('add', str(dep), fail=True).stderr)
        self.assertFalse((self.app/'zr.lock').exists())

if __name__=='__main__':unittest.main()
