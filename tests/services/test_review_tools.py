import hashlib
import json
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import os
from pathlib import Path
import shutil
import struct
import subprocess
import tempfile
import threading
import unittest
import wave
import xml.etree.ElementTree as ET
import zipfile

ROOT = Path(__file__).resolve().parents[2]
ENTRY = ROOT / 'scripts/review-tools.ps1'
PS = ['powershell.exe', '-NoProfile', '-NonInteractive', '-ExecutionPolicy', 'Bypass', '-File']


class ReviewServicesTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(prefix='语音 services ')
        self.addCleanup(self.tmp.cleanup)
        self.directory = Path(self.tmp.name)
        self.wave = self.directory / '中文 [来源].wav'
        self.make_wave(19)
        self.item = dict(id='../危险/?', kind='clip', document='实验 [A] & B',
                         location='第 2 段', quote='a < b & c\n第二行 🚀',
                         start_sample=100, end_sample=119, raw='原始文本',
                         correction=None, wave=str(self.wave), state='unverified')

    def make_wave(self, samples):
        with wave.open(str(self.wave), 'wb') as stream:
            stream.setparams((1, 2, 16000, 0, 'NONE', 'not compressed'))
            pattern = b''.join(struct.pack('<h', (i * 1001) % 32768 - 16384) for i in range(257))
            cycles, tail = divmod(samples, 257)
            stream.writeframes(pattern * cycles + pattern[:tail * 2])

    def run_tool(self, action, *, timeout=120, stdin=None, **payload):
        request = self.directory / '请求.json'
        result = self.directory / '结果.json'
        result.unlink(missing_ok=True)
        request.write_text(json.dumps(payload, ensure_ascii=False), encoding='utf-8')
        proc = subprocess.run(PS + [str(ENTRY), '-Action', action, '-Request', str(request),
                              '-Result', str(result)], input=stdin, capture_output=True, timeout=timeout,
                              env={**os.environ, 'LOCALAPPDATA': str(self.directory / '数据')})
        self.assertTrue(result.is_file(), proc.stderr.decode(errors='replace'))
        response = json.loads(result.read_text(encoding='utf-8-sig'))
        self.assertEqual(response['ok'], proc.returncode == 0, response)
        return response

    def test_both_reports_reference_exact_audio_after_move(self):
        target = self.directory / '报告'
        full = dict(self.item, kind='full', id='full', correction='人工版', start_sample=0, end_sample=19)
        response = self.run_tool('Export', directory=str(target), format='both', items=[self.item, full])
        self.assertTrue(response['ok'], response)
        moved = self.directory / '移动后'
        shutil.move(target, moved)
        md = (moved / 'review.md').read_text(encoding='utf-8-sig')
        self.assertLess(md.index('全局意见'), md.index('局部意见'))
        for phrase in ['尚未修订', '人工版', '原始文本', '第二行']:
            self.assertIn(phrase, md)
        with zipfile.ZipFile(moved / 'review.docx') as doc:
            self.assertIsNone(doc.testzip())
            self.assertIn('word/settings.xml',doc.namelist())
            document = ET.fromstring(doc.read('word/document.xml'))
            text = ''.join(document.itertext())
            self.assertIn(self.item['quote'].splitlines()[0], text)
            self.assertIn('第二行 🚀', text)
            rels = ET.fromstring(doc.read('word/_rels/document.xml.rels'))
            links = {rel.attrib['Id']: rel.attrib['Target'] for rel in rels
                     if rel.attrib.get('TargetMode') == 'External'}
            self.assertEqual(len(links), 2)
            for rel in document.findall('.//{*}hyperlink'):
                link = links[next(v for k,v in rel.attrib.items() if k.endswith('}id'))]
                self.assertIn('(' + link + ')', md)
                audio = moved / link
                self.assertEqual(audio.parent, moved / 'audio')
                self.assertEqual(audio.read_bytes(), self.wave.read_bytes())

    def test_mismatched_audio_is_not_published(self):
        target = self.directory / 'broken'
        response = self.run_tool('Export', directory=str(target), format='both',
                                 items=[dict(self.item, end_sample=120)])
        self.assertFalse(response['ok'])
        self.assertFalse(target.exists())
        self.assertFalse(list(self.directory.glob('*.partial-*')))

    def test_existing_directory_is_untouched(self):
        target = self.directory / 'existing'
        target.mkdir()
        (target / 'review.md').write_text('keep')
        self.assertFalse(self.run_tool('Export', directory=str(target), format='md', items=[self.item])['ok'])
        self.assertEqual((target / 'review.md').read_text(), 'keep')

    def test_single_format_exports_keep_empty_revision(self):
        for fmt in ['md', 'docx']:
            with self.subTest(fmt=fmt):
                target = self.directory / fmt
                response = self.run_tool('Export', directory=str(target), format=fmt,
                                         items=[dict(self.item, raw='', correction='')])
                self.assertTrue(response['ok'], response)
                self.assertEqual(sorted(p.name for p in target.iterdir()), ['audio', 'review.' + fmt])
                if fmt == 'md':
                    content = (target / 'review.md').read_text(encoding='utf-8')
                else:
                    with zipfile.ZipFile(target / 'review.docx') as document:
                        content = ''.join(ET.fromstring(document.read('word/document.xml')).itertext())
                self.assertIn('暂无转写', content)
                self.assertIn('修订稿为空', content)
                self.assertNotIn('尚未修订', content)

    def test_truncated_wave_is_rejected_before_publish(self):
        self.wave.write_bytes(self.wave.read_bytes()[:-1])
        target = self.directory / 'short'
        result = self.run_tool('Export', format='md', directory=str(target), items=[self.item])
        self.assertFalse(result['ok'])
        self.assertFalse(target.exists())

    def test_cross_volume_clip_reuses_full_audio_and_lists_exact_offsets_in_both_reports(self):
        self.make_wave(12)
        a = self.directory / '卷一.wav'
        shutil.copyfile(self.wave, a)
        self.make_wave(8)
        b = self.directory / '卷二.wav'
        shutil.copyfile(self.wave, b)
        full = dict(self.item, id='f', kind='full', recording_id='r', start_sample=0, end_sample=20,
                    volumes=[dict(wave=str(a), first_sample=0, end_sample=12),
                             dict(wave=str(b), first_sample=12, end_sample=20)])
        full.pop('wave')
        clip = dict(self.item, recording_id='r', keep_clip_file=False, start_sample=10, end_sample=17)
        clip.pop('wave')
        target = self.directory / 'volumes'
        response = self.run_tool('Export', directory=str(target), format='both', items=[clip, full])
        self.assertTrue(response['ok'], response)
        md = (target / 'review.md').read_text(encoding='utf-8')
        with zipfile.ZipFile(target / 'review.docx') as document:
            xml = ET.fromstring(document.read('word/document.xml'))
            doc_text = ''.join(xml.itertext())
            links = ET.fromstring(document.read('word/_rels/document.xml.rels'))
            targets = [x.attrib['Target'] for x in links if x.attrib.get('TargetMode') == 'External']
        self.assertEqual(len(targets), 4)
        self.assertEqual(targets[0:2], targets[2:])
        self.assertEqual(len(list((target / 'audio').iterdir())), 2)
        for t, src in zip(targets[:2], [a, b]):
            self.assertEqual(md.count('(' + t + ')'), 2)
            self.assertEqual((target / t).read_bytes(), src.read_bytes())
        for value in ['卷内', '[10, 12)', '[0, 5)']:
            self.assertIn(value, md.replace('\\', ''))
            self.assertIn(value, doc_text)

    def test_keep_clip_adds_cropped_file_and_independent_clip_always_includes_audio(self):
        self.make_wave(5)
        full = dict(self.item, id='f', kind='full', recording_id='r', start_sample=0, end_sample=5)
        cut = self.directory / 'cut.wav'
        with wave.open(str(cut), 'wb') as f:
            f.setparams((1, 2, 16000, 0, 'NONE', 'not compressed'))
            f.writeframes(b'abcd')
        clip = dict(self.item, id='c', recording_id='r', keep_clip_file=True, wave=str(cut), start_sample=2, end_sample=4)
        independent = dict(clip, id='other', recording_id='independent', keep_clip_file=False)
        target = self.directory / 'also-cropped'
        result = self.run_tool('Export', directory=str(target), format='md', items=[full, clip, independent])
        self.assertTrue(result['ok'], result)
        copies = sorted(p.stat().st_size for p in (target / 'audio').iterdir())
        self.assertEqual(copies, [48, 48, 54])
        self.assertEqual((target / 'review.md').read_text(encoding='utf-8').count('](audio/'), 4)

    def test_gap_in_supplied_volumes_is_not_published(self):
        self.make_wave(5)
        full = dict(self.item, kind='full', start_sample=0, end_sample=11,
                    volumes=[dict(wave=str(self.wave),first_sample=0,end_sample=5),
                             dict(wave=str(self.wave),first_sample=6,end_sample=11)])
        target = self.directory / 'gap'
        self.assertFalse(self.run_tool('Export',directory=str(target),format='md',items=[full])['ok'])
        self.assertFalse(target.exists())

    def test_local_requires_explicit_installation(self):
        for model in ['base', 'small', 'large-v3-turbo-q5_0']:
            with self.subTest(model=model):
                response = self.run_tool('Transcribe', provider='local', model=model, wave=str(self.wave), language='auto')
                self.assertFalse(response['ok'])
                self.assertIn('安装', response['error'])

    def test_offline_import_rejects_bad_model_without_network(self):
        response = self.run_tool('InstallLocal', model='base', modelPath=str(self.wave), archivePath=str(self.wave))
        self.assertFalse(response['ok'])
        self.assertRegex(response['error'], '大小|校验')

    def test_large_model_transfer_reassembles_requested_byte_ranges(self):
        content = b'whisper-model-fixture'
        requests = []

        class Handler(BaseHTTPRequestHandler):
            def do_GET(self):
                header = self.headers['Range']
                requests.append(header)
                first, last = map(int, header.removeprefix('bytes=').split('-'))
                if self.path == '/whole' or (self.path == '/wrong' and first):
                    self.send_response(200)
                    self.send_header('Content-Length', str(len(content)))
                    self.end_headers()
                    self.wfile.write(content)
                    return
                self.send_response(206)
                self.send_header('Content-Range', f'bytes {first}-{last}/{len(content)}')
                self.send_header('Content-Length', str(last-first+1))
                self.end_headers()
                self.wfile.write(content[first:last+1])

            def log_message(self, *args):
                pass

        with ThreadingHTTPServer(('127.0.0.1', 0), Handler) as server:
            thread = threading.Thread(target=server.serve_forever)
            thread.start()
            try:
                data = self.directory / '数据'
                models = data / 'VoiceReview/whisper'
                (models / 'engine-1.8.2').mkdir(parents=True)
                (models / 'engine-1.8.2/whisper-cli.exe').touch()
                dest = models / 'ggml-fixture.bin'
                install = """
                    $ErrorActionPreference='Stop'
                    . $env:VR_SOURCE
                    $whisperModels.fixture=@{Size=21; Sha=$env:VR_SHA; Ranged=$true}
                    $transfer=${function:Receive-WhisperRanges}
                    function Receive-WhisperRanges($Url,$Destination,$Size) {
                        & $transfer $env:VR_URL $Destination $Size 8
                    }
                    Install-Whisper @{model='fixture'}
                """
                for endpoint, success, ranges in [
                    ('wrong', False, ['bytes=0-7', 'bytes=8-15']),
                    ('model', True, ['bytes=0-7', 'bytes=8-15', 'bytes=16-20']),
                    ('whole', True, ['bytes=0-7']),
                ]:
                    with self.subTest(endpoint=endpoint):
                        requests.clear()
                        env = dict(os.environ, LOCALAPPDATA=str(data),
                                   VR_SOURCE=str(ROOT / 'src/services/Whisper.ps1'),
                                   VR_URL=f'http://127.0.0.1:{server.server_port}/{endpoint}',
                                   VR_SHA=hashlib.sha256(content).hexdigest())
                        proc = subprocess.run(PS[:-1] + ['-Command', install], env=env,
                                              capture_output=True, timeout=25)
                        self.assertEqual(proc.returncode == 0, success, proc.stderr.decode(errors='replace'))
                        self.assertEqual(requests, ranges)
                        self.assertFalse(list(models.glob('install-*')))
                        self.assertEqual(dest.exists(), success)
                        if success:
                            self.assertEqual(dest.read_bytes(), content)
                            dest.unlink()
            finally:
                server.shutdown()
                thread.join()

    def test_unknown_provider_cannot_send_audio(self):
        response = self.run_tool('Transcribe', provider='local-misspelled', model='base', wave=str(self.wave))
        self.assertFalse(response['ok'])

    def test_empty_key_input_is_rejected_without_leaving_a_secret_in_files(self):
        response = self.run_tool('SetKey', input='stdin', stdin=b'\n')
        self.assertFalse(response['ok'])
        self.assertIn('Invalid API key', response['error'])

    def test_reject_ambiguous_asr_volume_inputs(self):
        response = self.run_tool('Transcribe',provider='local',wave=str(self.wave),waves=[str(self.wave)])
        self.assertFalse(response['ok'])
        self.assertIn('wave',response['error'])

    def cloud(self, samples, statuses, checkpoint='', second=''):
        self.make_wave(samples)
        proc = subprocess.run(PS + [str(ROOT / 'tests/services/deepseek-fixture.ps1'),
                              str(self.wave), statuses, str(self.directory), str(checkpoint), str(second)], capture_output=True, timeout=40)
        self.assertEqual(proc.returncode, 0, proc.stderr.decode(errors='replace'))
        return json.loads(proc.stdout)

    def test_cloud_110s_boundary(self):
        response = self.cloud(1760000, '200')
        self.assertEqual(response, {'ok': True, 'text': 'part1', 'calls': 1})
        self.assertEqual((self.directory / '0.wav').stat().st_size, 3520044)

    def test_cloud_one_extra_sample_and_bounded_retry(self):
        response = self.cloud(1760001, '429,200,200')
        self.assertEqual(response, {'ok': True, 'text': 'part2\npart3', 'calls': 3})
        chunks = [(self.directory / f'{i}.wav').read_bytes() for i in range(3)]
        self.assertEqual(chunks[0], chunks[1])
        self.assertEqual(len(chunks[2]), 46)
        self.assertEqual(chunks[1][44:] + chunks[2][44:], self.wave.read_bytes()[44:])

    def test_cloud_never_retries_unauthorized_or_uncertain_timeout(self):
        for status in ['401', '413', '504']:
            with self.subTest(status=status):
                response = self.cloud(11, status)
                self.assertFalse(response['ok'])
                self.assertEqual(response['calls'], 1)
                self.assertIn(status, response['error'])

    def test_cloud_busy_exhausts_three_attempts(self):
        response = self.cloud(33, '503,503,503')
        self.assertFalse(response['ok'])
        self.assertEqual(response['calls'], 3)

    def test_cloud_empty_text_is_a_successful_result(self):
        self.assertEqual(self.cloud(11, '201'), {'ok': True, 'text': '', 'calls': 1})

    def test_cloud_checkpoint_reuses_confirmed_chunks_only_for_matching_input(self):
        checkpoint = self.directory / 'jobs/短录-deepseek.json'
        first = self.cloud(1760001, '200,504', checkpoint)
        self.assertFalse(first['ok'])
        self.assertTrue(checkpoint.is_file())
        second = self.cloud(1760001, '201', checkpoint)
        self.assertEqual(second, {'ok': True, 'text': 'part1', 'calls': 1})
        replay = self.cloud(1760001, '401', checkpoint)
        self.assertEqual(replay, {'ok': True, 'text': 'part1', 'calls': 0})
        changed = self.cloud(11, '401', checkpoint)
        self.assertFalse(changed['ok'])
        self.assertEqual(changed['calls'], 1)

    def test_cloud_checkpoint_is_per_volume_and_second_volume_can_resume(self):
        second=self.directory/'second.wav'
        shutil.copyfile(self.wave,second)
        checkpoint=self.directory/'jobs/split.json'
        self.assertFalse(self.cloud(5,'200,504',checkpoint,second)['ok'])
        self.assertTrue(Path(str(checkpoint)+'.part-0').exists())
        self.assertFalse(checkpoint.exists())
        success=self.cloud(5,'200',checkpoint,second)
        self.assertEqual(success,dict(ok=True,text='part1\npart1',calls=1))
        self.assertTrue(Path(str(checkpoint)+'.part-1').exists())

    def test_official_offline_jfk_when_fixtures_present(self):
        fixtures = Path(os.environ.get('VOICE_REVIEW_FIXTURES', Path(tempfile.gettempdir()) / 'VoiceReview-OfficialFixtures-v182'))
        if not (fixtures / 'ggml-base.bin').is_file():
            self.skipTest('Requires official whisper.cpp base, Windows x64 v1.8.2 ZIP and samples/jfk.wav')
        response = self.run_tool('InstallLocal', model='base', modelPath=str(fixtures / 'ggml-base.bin'),
                                 archivePath=str(fixtures / 'whisper-bin-x64.zip'))
        self.assertTrue(response['ok'], response)
        shutil.copyfile(fixtures / 'jfk.wav', self.wave)
        result = self.run_tool('Transcribe', provider='local', model='base', language='en', wave=str(self.wave))
        self.assertTrue(result['ok'], result)
        self.assertIn('country', result['text'].lower())
        self.assertIn('you', result['text'].lower())
        ordered = self.run_tool('Transcribe', provider='local', model='base', language='en',
                                waves=[str(self.wave),str(self.wave)])
        self.assertTrue(ordered['ok'], ordered)
        self.assertEqual(ordered['text'], result['text'] + '\n' + result['text'])
        # Matching size alone must not allow corrupt weights to execute.
        installed = Path(response['directory']) / 'ggml-base.bin'
        with installed.open('r+b') as model:
            model.write(b'\\x00' * 4)
        corrupt = self.run_tool('Transcribe', provider='local', model='base', language='en', wave=str(self.wave))
        self.assertFalse(corrupt['ok'])
        self.assertIn('SHA-256', corrupt['error'])

    @unittest.skipUnless(os.environ.get('VOICE_REVIEW_TEST_DOWNLOAD') == '1', 'Explicit network smoke test')
    def test_one_click_official_download(self):
        result = self.run_tool('InstallLocal', model='base', timeout=600)
        self.assertTrue(result['ok'], result)
        installed = Path(result['directory'])
        self.assertTrue(any(installed.rglob('whisper-cli.exe')))
        self.assertEqual((installed / 'ggml-base.bin').stat().st_size, 147951465)

    def test_offline_chinese_voice_auto_detection_when_fixtures_present(self):
        fixtures = Path(os.environ.get('VOICE_REVIEW_FIXTURES', Path(tempfile.gettempdir()) / 'VoiceReview-OfficialFixtures-v182'))
        if not (fixtures / 'ggml-base.bin').is_file():
            self.skipTest('Requires the official whisper.cpp fixture cache')
        proc = subprocess.run(PS + [str(ROOT / 'tests/services/synthesize-zh.ps1'), str(self.wave)],
                              capture_output=True, timeout=30)
        if proc.returncode == 3:
            self.skipTest('Requires a local Simplified Chinese speech synthesis voice')
        self.assertEqual(proc.returncode, 0, proc.stderr.decode(errors='replace'))
        models = {'base': fixtures / 'ggml-base.bin'}
        if os.environ.get('VOICE_REVIEW_TEST_TURBO_MODEL'):
            models['large-v3-turbo-q5_0'] = Path(os.environ['VOICE_REVIEW_TEST_TURBO_MODEL'])
        for model, weights in models.items():
            with self.subTest(model=model):
                installed = self.run_tool('InstallLocal', model=model, modelPath=str(weights),
                                          archivePath=str(fixtures / 'whisper-bin-x64.zip'))
                self.assertTrue(installed['ok'], installed)
                result = self.run_tool('Transcribe', provider='local', model=model,
                                       language='auto', wave=str(self.wave))
                self.assertTrue(result['ok'], result)
                self.assertRegex(result['text'], '温度|溫度')
                self.assertRegex(result['text'], '时间|時間|实验|實驗')

    @unittest.skipUnless(os.environ.get('VOICE_REVIEW_TEST_WORD') == '1', 'Requires installed Microsoft Word')
    def test_moved_report_opens_in_microsoft_word(self):
        source, moved = self.directory / '来源', self.directory / '报告已搬移'
        result = self.run_tool('Export', directory=str(source), format='docx', items=[self.item])
        self.assertTrue(result['ok'], result)
        shutil.move(source, moved)
        pdf = Path(os.environ.get('VOICE_REVIEW_QA_PDF', self.directory / 'render.pdf'))
        proc = subprocess.run(PS + [str(ROOT / 'tests/services/read-report-in-word.ps1'),
                              str(moved / 'review.docx'), str(pdf)], timeout=90, capture_output=True)
        self.assertEqual(proc.returncode, 0, proc.stderr.decode(errors='replace'))
        report = json.loads(proc.stdout)
        self.assertEqual(report['links'], ['clip-0001.wav'])
        self.assertEqual(report['pages'], 1)
        self.assertEqual(report['compatibility'], 15)
        self.assertTrue(pdf.is_file())


if __name__ == '__main__':
    unittest.main()
