import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import time
import unittest
import uuid
import zipfile

from test_review_tools import PS, ROOT


def one_page_pdf():
    document = bytearray(b'%PDF-1.4\n')
    offsets = []
    for number, obj in enumerate([
        b'<< /Type /Catalog /Pages 2 0 R >>',
        b'<< /Type /Pages /Count 1 /Kids [3 0 R] >>',
        b'<< /Type /Page /Parent 2 0 R /MediaBox [0 0 200 200] /Resources << >> >>',
    ], 1):
        offsets.append(len(document))
        document.extend(f'{number} 0 obj\n'.encode()+obj+b'\nendobj\n')
    xref = len(document)
    document.extend(b'xref\n0 4\n0000000000 65535 f \n')
    for offset in offsets:
        document.extend(f'{offset:010d} 00000 n \n'.encode())
    document.extend(f'trailer\n<< /Size 4 /Root 1 0 R >>\nstartxref\n{xref}\n%%EOF\n'.encode())
    return document


class InstallerTest(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix='voice-install-')
        self.addCleanup(self.temp.cleanup)
        self.base = Path(self.temp.name)
        self.destination = self.base / 'Programs' / '语音批注'
        self.menu = self.base / '开始菜单'
        self.reg = 'VoiceReview-Test-' + uuid.uuid4().hex

    def version(self, number, executable=None):
        folder = self.base / number
        scripts = folder / 'scripts'
        scripts.mkdir(parents=True)
        script = ROOT / 'scripts/install-app.ps1'
        self.assertTrue(script.exists(), 'Missing per-user installer entry')
        shutil.copyfile(script, scripts / script.name)
        if executable:
            shutil.copyfile(executable, folder / 'VoiceReview.exe')
        else:
            (folder / 'VoiceReview.exe').write_bytes(('fixture:' + number).encode())
        entries = []
        for path in sorted(folder.rglob('*')):
            if path.is_file():
                entries.append(dict(path=path.relative_to(folder).as_posix(), size=path.stat().st_size,
                                    sha256=hashlib.sha256(path.read_bytes()).hexdigest()))
        (folder / 'package-manifest.json').write_text(json.dumps(dict(product='VoiceReview',version=number,
                                                         files=entries)),encoding='utf-8')
        return scripts / script.name

    def action(self, script, action, success=True):
        result = subprocess.run(PS+[str(script),'-Action',action,'-InstallDirectory',str(self.destination),
                                '-StartMenuDirectory',str(self.menu),'-RegistrationName',self.reg],
                                capture_output=True,timeout=60)
        self.assertEqual(result.returncode == 0, success, result.stderr.decode(errors='replace'))

    def test_install_upgrade_and_uninstall_keep_user_files(self):
        first, second = self.version('0.1.0'), self.version('0.2.0')
        self.action(first, 'Install')
        self.addCleanup(subprocess.run, ['reg.exe','delete',r'HKCU\Software\Microsoft\Windows\CurrentVersion\Uninstall'+'\\'+self.reg,'/f'], capture_output=True)
        self.assertEqual(len(list(self.menu.glob('*.lnk'))), 1)
        data=self.destination / 'my-review.sqlite3'
        data.write_bytes(b'preserve')
        self.action(first, 'Install')
        self.assertEqual(len(list((self.destination/'versions').iterdir())),1)
        self.action(second, 'Install')
        state=json.loads((self.destination/'install-state.json').read_text(encoding='utf-8-sig'))
        newest=self.destination/'versions'/state['active']
        self.assertEqual((newest/'VoiceReview.exe').read_bytes(),b'fixture:0.2.0')
        self.assertEqual(len(list((self.destination/'versions').iterdir())),2)
        query=['reg.exe','query',r'HKCU\Software\Microsoft\Windows\CurrentVersion\Uninstall'+'\\'+self.reg]
        self.assertEqual(subprocess.run(query,capture_output=True).returncode,0)
        self.action(newest / 'scripts/install-app.ps1','Uninstall')
        self.assertFalse(list(self.menu.glob('*.lnk')))
        self.assertNotEqual(subprocess.run(query,capture_output=True).returncode,0)
        self.assertEqual(data.read_bytes(),b'preserve')
        self.assertFalse(list(self.destination.rglob('VoiceReview.exe')))
        self.action(second,'Install')
        self.assertEqual(data.read_bytes(),b'preserve')
        self.action(second,'Uninstall')

    def test_corrupt_source_does_not_switch_existing_version(self):
        first, second=self.version('0.1.0'),self.version('0.2.0')
        self.action(first,'Install')
        self.addCleanup(self.action, first,'Uninstall')
        state=(self.destination/'install-state.json').read_bytes()
        (second.parents[1]/'VoiceReview.exe').write_bytes(b'corrupt')
        self.action(second,'Install',False)
        self.assertEqual((self.destination/'install-state.json').read_bytes(),state)

    def test_uninstall_waits_for_a_short_shared_read(self):
        script=self.version('0.3.0')
        self.action(script,'Install')
        self.addCleanup(self.action,script,'Uninstall')
        state=json.loads((self.destination/'install-state.json').read_text(encoding='utf-8-sig'))
        app=self.destination/'versions'/state['active']/'VoiceReview.exe'
        # Signal from the ready PowerShell host so startup time does not shorten the simulated read.
        env=dict(os.environ, VR_SCRIPT=str(script), VR_HOME=str(self.destination),
                 VR_MENU=str(self.menu), VR_REG=self.reg)
        command="[Console]::WriteLine('ready'); [Console]::Out.Flush(); " \
                "& $env:VR_SCRIPT -Action Uninstall -InstallDirectory $env:VR_HOME " \
                "-StartMenuDirectory $env:VR_MENU -RegistrationName $env:VR_REG"
        with app.open('rb'):
            proc=subprocess.Popen(PS[:-1]+['-Command',command],stdout=subprocess.PIPE,
                                  stderr=subprocess.PIPE,env=env)
            self.assertEqual(proc.stdout.readline().strip(),b'ready')
            time.sleep(0.8)
        _,error=proc.communicate(timeout=30)
        self.assertEqual(proc.returncode,0,error.decode(errors='replace'))
        self.assertFalse(app.exists())

    def test_running_program_leaves_the_entire_installation_registered(self):
        script=self.version('0.3.0', Path(os.environ['SystemRoot'])/'System32'/'cmd.exe')
        self.action(script,'Install')
        self.addCleanup(self.action,script,'Uninstall')
        stateFile=self.destination/'install-state.json'
        before=stateFile.read_bytes()
        state=json.loads(before.decode('utf-8-sig'))
        version=self.destination/'versions'/state['active']
        files={p.relative_to(version) for p in version.rglob('*') if p.is_file()}
        with subprocess.Popen([str(version/'VoiceReview.exe'),'/D','/Q'],stdin=subprocess.PIPE,
                              stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL,
                              creationflags=subprocess.CREATE_NO_WINDOW) as running:
            try:
                self.action(script,'Uninstall',False)
                self.assertIsNone(running.poll())
                self.assertEqual(stateFile.read_bytes(),before)
                self.assertEqual({p.relative_to(version) for p in version.rglob('*') if p.is_file()},files)
                self.assertTrue(list(self.menu.glob('*.lnk')))
                query=['reg.exe','query',r'HKCU\Software\Microsoft\Windows\CurrentVersion\Uninstall'+'\\'+self.reg]
                self.assertEqual(subprocess.run(query,capture_output=True).returncode,0)
            finally:
                running.communicate(input=b'exit\r\n',timeout=10)
        self.action(script,'Uninstall')
        self.assertFalse(stateFile.exists())

    @unittest.skipUnless(os.environ.get('VOICE_REVIEW_TEST_PORTABLE') or os.environ.get('VOICE_REVIEW_TEST_ZIP'),
                         'Requires a complete packaged release')
    def test_real_installed_application_runs_without_sdk_and_retains_database(self):
        if os.environ.get('VOICE_REVIEW_TEST_ZIP'):
            archive=Path(os.environ['VOICE_REVIEW_TEST_ZIP'])
            expected=Path(str(archive)+'.sha256').read_text(encoding='utf-8').split()[0]
            self.assertEqual(hashlib.sha256(archive.read_bytes()).hexdigest(),expected)
            with zipfile.ZipFile(archive) as bundle:
                self.assertIsNone(bundle.testzip())
                for entry in bundle.infolist():
                    self.assertTrue(entry.orig_filename.startswith(archive.stem+'/'))
                    self.assertNotIn('\\',entry.orig_filename)
                    self.assertNotIn('..',Path(entry.filename).parts)
                bundle.extractall(self.base/'解压')
            pkg=self.base/'解压'/archive.stem
            for document in ['README.md','docs/user/快速上手.md','docs/user/使用教程.md','docs/acceptance.md',
                             'docs/images/sidebar.png','docs/images/reading-toolbar.png',
                             'docs/images/guide.png','docs/images/settings.png']:
                self.assertEqual((pkg/document).read_bytes(),(ROOT/document).read_bytes())
        else:
            pkg=Path(os.environ['VOICE_REVIEW_TEST_PORTABLE'])
        self.action(pkg/'scripts/install-app.ps1','Install')
        self.addCleanup(self.action,pkg/'scripts/install-app.ps1','Uninstall')
        state=json.loads((self.destination/'install-state.json').read_text(encoding='utf-8-sig'))
        version=self.destination/'versions'/state['active']
        data=self.base/'批注库'
        env=dict(os.environ)
        env['PATH']=str(Path(env['SYSTEMROOT'])/'System32')+';'+env['SYSTEMROOT']
        env.pop('QT_PLUGIN_PATH',None)
        env.pop('QT_QPA_PLATFORM_PLUGIN_PATH',None)
        env['QT_QPA_PLATFORM']='windows'
        startup=subprocess.STARTUPINFO()
        startup.dwFlags|=subprocess.STARTF_USESHOWWINDOW
        startup.wShowWindow=0
        pdf=self.base/'带空格的 PDF 样本.pdf'
        pdf.write_bytes(one_page_pdf())
        for executable_dir, database in [(pkg,self.base/'便携库'),(version,data)]:
            result=subprocess.run([str(executable_dir/'VoiceReview.exe'),'--smoke','--project',str(database),str(pdf)],
                                  cwd=executable_dir,env=env,startupinfo=startup,timeout=30)
            self.assertEqual(result.returncode,0)
            self.assertTrue((database/'review.sqlite3').is_file())
        self.action(version/'scripts/install-app.ps1','Uninstall')
        self.assertTrue((data/'review.sqlite3').read_bytes().startswith(b'SQLite format 3'))
        self.assertFalse((version/'VoiceReview.exe').exists())
