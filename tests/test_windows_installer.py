"""scripts/release/build_windows_installer.py with a stand-in ISCC (no Windows, no Inno Setup)."""
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
SCRIPT = ROOT / 'scripts/release/build_windows_installer.py'

# Checks the filled-in script, then writes the .exe where ISCC would.
FAKE_ISCC = '''#!/usr/bin/env python3
import re, sys
from pathlib import Path
out = next(a[2:] for a in sys.argv if a.startswith('/O'))
text = Path(sys.argv[-1]).read_text(encoding='utf-8-sig')
assert '@' not in re.sub(r'@\\w+\\.\\w+', '', text.split('[Code]')[0]), 'placeholder left'
name = re.search(r'^OutputBaseFilename=(.+)$', text, re.M).group(1)
Path(out, name + '.exe').write_bytes(b'MZ installer')
Path(out, 'seen.iss').write_text(text)
'''


class InstallerTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.dir = Path(self.tmp.name)
        self.stage = self.dir / 'stage'
        for name in ('BattrideWarRecomp.cmd', 'app/package.json', 'app/launcher.py',
                     'usr/share/licenses/port/LICENSE', 'usr/toolchain/ucrt64/bin/gcc.exe'):
            (self.stage / name).parent.mkdir(parents=True, exist_ok=True)
            (self.stage / name).write_text('x')
        self.iscc = self.dir / 'iscc'
        self.iscc.write_text(FAKE_ISCC)
        self.iscc.chmod(0o755)
        if sys.platform == 'win32':     # no shebangs there: a .cmd that runs it with this Python
            self.iscc = self.dir / 'iscc.cmd'
            self.iscc.write_text('@"%s" "%s" %%*\n' % (sys.executable, self.dir / 'iscc'))

    def tearDown(self):
        self.tmp.cleanup()

    def run_script(self, *extra):
        return subprocess.run([sys.executable, str(SCRIPT), '--stage', str(self.stage), '--version', '0.6.1',
                               '--out', str(self.dir / 'out'), '--iscc', str(self.iscc), *extra],
                              capture_output=True, text=True)

    def test_fills_in_the_template_and_hashes_the_exe(self):
        r = self.run_script()
        self.assertEqual(r.returncode, 0, r.stderr)
        exe = self.dir / 'out/BattrideWarRecomp-v0.6.1-windows-setup.exe'
        self.assertTrue(exe.is_file())
        self.assertIn(exe.name, (self.dir / 'out' / (exe.name + '.sha256')).read_text())
        text = (self.dir / 'out/seen.iss').read_text()
        self.assertIn('AppVersion=0.6.1', text)
        self.assertIn('Source: "%s\\*"' % self.stage, text)
        self.assertRegex(text, r'MaxPath = 130;')
        self.assertIn('PrivilegesRequired=lowest', text)
        # The icon: the setup program, the shortcuts and "Installed apps".
        icon = ROOT / 'packaging/windows/battride-recomp.ico'
        self.assertIn('SetupIconFile=%s' % icon, text)
        self.assertIn('Source: "%s"; DestDir: "{app}"; DestName: "BattrideWarRecomp.ico"' % icon, text)
        self.assertEqual(text.count('IconFilename: "{app}\\BattrideWarRecomp.ico"'), 2)
        # The launcher sets the same AppUserModelID, so its window groups under these shortcuts.
        launcher = (ROOT / 'packaging/launcher.py').read_text(encoding='utf-8')
        app_id = re.search(r"^APP_ID = '([^']+)'", launcher, re.M).group(1)
        self.assertEqual(text.count('AppUserModelID: "%s"' % app_id), 2)
        # Updates do not delete the data folder, only the package's own folders.
        deletes = [l for l in text.split('[InstallDelete]')[1].split('[Files]')[0].splitlines() if l.startswith('Type:')]
        self.assertTrue(deletes and all('{app}\\' in l for l in deletes), deletes)

    def test_refuses_a_stage_too_deep_for_the_folder_limit(self):
        deep = self.stage / ('usr/' + 'd' * 60 + '/' + 'e' * 70 + '.txt')
        deep.parent.mkdir(parents=True)
        deep.write_text('x')
        r = self.run_script()
        self.assertNotEqual(r.returncode, 0)
        self.assertIn('long_paths.py', r.stderr + r.stdout)

    @unittest.skipUnless(sys.platform == 'win32', 'file attributes are a Windows matter')
    def test_hidden_files_are_unhidden_so_iscc_packs_them(self):
        import ctypes
        dot = self.stage / 'usr/share/battride/port/.gitignore'
        dot.parent.mkdir(parents=True)
        dot.write_text('x')
        ctypes.windll.kernel32.SetFileAttributesW(str(dot), 0x2)
        r = self.run_script()
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertFalse(dot.stat().st_file_attributes & 0x2)
        self.assertIn('port/.gitignore', r.stdout)

    def test_refuses_what_is_not_a_stage(self):
        (self.stage / 'app/launcher.py').unlink()
        r = self.run_script()
        self.assertNotEqual(r.returncode, 0)
        self.assertIn('launcher.py', r.stderr + r.stdout)


if __name__ == '__main__':
    unittest.main()
