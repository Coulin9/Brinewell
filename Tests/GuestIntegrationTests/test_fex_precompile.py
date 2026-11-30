import importlib.util
import json
import os
from pathlib import Path
import socket
import signal
import threading
import tempfile
import unittest
from unittest import mock

LIB = Path(__file__).resolve().parents[2] / 'runtime/guest/rootfs/usr/lib/brinewell'
import sys
sys.path.insert(0, str(LIB))
import brinewell_fex_precompile as precompile

spec = importlib.util.spec_from_loader('fex_wrap_test', loader=None)
wrap = importlib.util.module_from_spec(spec)
wrap.__file__ = str(LIB / 'brinewell-graphics-wrap')
exec(compile(Path(wrap.__file__).read_text(), wrap.__file__, 'exec'), wrap.__dict__)


class PrecompileTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.tool = self.root / 'fex/usr/bin/FEXCompatTool'
        self.tool.parent.mkdir(parents=True)
        self.tool.touch()
        compiler = self.tool.parent / 'FEXOfflineCompiler'
        compiler.write_text('''#!/usr/bin/env python3
import json, os, pathlib, sys, time
if os.environ.get('NOISY'): print('[WARN] Unimplemented hint')
if sys.argv[1] == 'print-fingerprint':
 print(json.dumps({'fex_git_hash':'abc123', 'fingerprint':'123abc'})); sys.exit(0)
name = pathlib.Path(sys.argv[-1]).name
with open(os.environ['CALLS'], 'a') as f: f.write(name + '\\n')
if os.environ.get('SLOW'): time.sleep(10)
if name == os.environ.get('FAIL'): sys.exit(1)
if name == os.environ.get('NA'): sys.exit(2)
root = pathlib.Path(sys.argv[3]); (root / 'cache').mkdir(exist_ok=True)
cache = 'cache/' + name
kind = 'pe' if pathlib.Path(sys.argv[-1]).read_bytes().startswith(b'MZ') else 'elf'
(root / (kind + '-manifest')).mkdir(exist_ok=True)
manifest = kind + '-manifest/' + name + '.manifest'
(root / cache).write_bytes(b'FXCC' + b'x'*124); (root / manifest).write_text('manifest contents')
print(json.dumps({'status':'compiled','cache_relpath':cache,'manifest_relpath':manifest}))
''')
        compiler.chmod(0o755)
        self.proton = self.root / 'proton'
        self.neptune = self.root / 'neptune'
        self.game = self.root / 'game'
        for path, magic in [(self.proton / 'files/bin/wine', b'MZ'), (self.proton / 'files/lib/a.so', b'\x7fELF'), (self.neptune / 'bridge/x86_64/npt.so', b'\x7fELF'), (self.game / 'game.dll', b'MZ')]:
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(magic + b'x' * 64)
        self.calls = self.root / 'calls'
        self.sockpath = str(self.root / 'sock')
        self.sock = socket.socket(socket.AF_UNIX, socket.SOCK_DGRAM)
        self.sock.bind(self.sockpath)
        self.sock.setblocking(False)
        self.addCleanup(self.sock.close)
        self.env = dict(os.environ, BRINEWELL_FEX_PRECOMPILE_DIR=str(self.root / 'store'), STEAM_COMPAT_INSTALL_PATH=str(self.game), STEAM_COMPAT_APP_ID='123', CALLS=str(self.calls))
        self.patch = mock.patch.dict(os.environ, {'BRINEWELL_PROGRESS_SOCKET': self.sockpath})
        self.patch.start()
        self.addCleanup(self.patch.stop)

    def run_prepare(self):
        return precompile.prepare_launch(self.tool, self.proton, self.neptune, self.env)

    def events(self):
        events = []
        while True:
            try:
                data = self.sock.recv(65535).decode()
                self.assertTrue(data.startswith('fex-precompile '))
                events.append(json.loads(data.split(' ', 1)[1]))
            except BlockingIOError:
                return events

    def calls_list(self):
        return self.calls.read_text().splitlines() if self.calls.exists() else []

    def test_module_is_world_readable_and_executable(self):
        mode = os.stat(LIB / 'brinewell_fex_precompile.py').st_mode
        self.assertEqual(mode & 0o444, 0o444)
        self.assertEqual(mode & 0o111, 0o111)

    def test_terminal_frame_closes_sender(self):
        for phase in ('done', 'cancelled', 'failed'):
            progress = precompile._Progress('123')
            progress.send(force=True, phase=phase)
            # Simulate a heartbeat that woke before close completed.
            thread = threading.Thread(target=lambda: progress.send(force=True))
            thread.start()
            thread.join()
            progress.send(force=True, phase='failed')
            self.assertEqual([event['phase'] for event in self.events()], [phase])

    def test_packaged_compiler_fallback(self):
        packaged = Path('/usr/lib/brinewell/fex-eac/usr/bin/FEXOfflineCompiler')
        original_is_file = Path.is_file
        with mock.patch.object(Path, 'is_file', lambda path: path == packaged or original_is_file(path)), \
             mock.patch.object(precompile.subprocess, 'run', return_value=mock.Mock(returncode=1)) as run:
            precompile.prepare_launch(self.root / 'missing/FEXCompatTool', self.proton, None, self.env)
        self.assertEqual(run.call_args.args[0][0], str(packaged))

    def test_cold_warm_and_incremental(self):
        tiers = self.run_prepare()
        self.assertEqual(len(tiers), 3)
        self.assertCountEqual(self.calls_list(), ['wine', 'a.so', 'npt.so', 'game.dll'])
        events = self.events()
        self.assertEqual(events[0]['phase'], 'scanning')
        self.assertEqual(events[-1]['phase'], 'done')
        self.assertEqual([e['phase'] for e in events if e['phase'] in ('done', 'failed', 'cancelled')], ['done'])
        progress = [e for e in events if e['phase'] != 'scanning']
        self.assertTrue(all(e['total'] == 4 for e in progress))
        self.assertEqual([e['completed'] for e in progress], sorted(e['completed'] for e in progress))
        self.assertEqual(progress[-1]['completed'], 4)
        self.assertTrue(all((tier / 'completeness.json').is_file() for tier in tiers))
        before = self.calls_list()
        self.assertEqual(self.run_prepare(), tiers)
        self.assertEqual(self.calls_list(), before)
        self.assertEqual(self.events(), [])
        (self.game / 'game.dll').write_bytes(b'MZ' + b'y' * 70)
        self.run_prepare()
        self.assertEqual(self.calls_list()[len(before):], ['game.dll'])
        before = self.calls_list()
        (tiers[-1] / 'cache/game.dll').unlink()
        self.run_prepare()
        self.assertEqual(self.calls_list()[len(before):], ['game.dll'])

    def test_compiler_stdout_with_diagnostics(self):
        self.env['NOISY'] = '1'
        tiers = self.run_prepare()
        self.assertEqual(len(tiers), 3)
        for tier in tiers:
            manifest = json.loads((tier / 'completeness.json').read_text())
            self.assertTrue(manifest['complete'])
            self.assertTrue(all(record['status'] == 'compiled' for record in manifest['files'].values()))
        self.assertEqual(self.events()[-1]['phase'], 'done')

    def test_corrupted_cache_and_manifest_recompile(self):
        tiers = self.run_prepare()
        self.events()
        game = tiers[-1]
        for relative, replacement in [('cache/game.dll', b'BAD!' + b'x' * 124),
                                      ('cache/game.dll', b'FXCC' + b'x' * 125),
                                      ('pe-manifest/game.dll.manifest', b'bad')]:
            before = len(self.calls_list())
            (game / relative).write_bytes(replacement)
            self.run_prepare()
            self.assertEqual(self.calls_list()[before:], ['game.dll'])
            self.events()

    def test_partial_failure_resumes_only_failed_file(self):
        self.env['FAIL'] = 'a.so'
        self.run_prepare()
        events = self.events()
        self.assertEqual([e['phase'] for e in events if e['phase'] in ('done', 'failed', 'cancelled')], ['failed'])
        proton = next((self.root / 'store/proton').iterdir())
        manifest = json.loads((proton / 'completeness.json').read_text())
        self.assertFalse(manifest['complete'])
        self.assertIn('files/bin/wine', manifest['files'])
        before = len(self.calls_list())
        del self.env['FAIL']
        self.run_prepare()
        self.assertEqual(self.calls_list()[before:], ['a.so'])

    def test_cancel_emits_one_terminal_and_resumes(self):
        self.env['SLOW'] = '1'
        timer = threading.Timer(0.5, lambda: os.kill(os.getpid(), signal.SIGTERM))
        timer.start()
        try:
            self.run_prepare()
        finally:
            timer.cancel()
        events = self.events()
        self.assertEqual([e['phase'] for e in events if e['phase'] in ('done', 'failed', 'cancelled')], ['cancelled'])
        proton = next((self.root / 'store/proton').iterdir())
        self.assertFalse(json.loads((proton / 'completeness.json').read_text())['complete'])
        del self.env['SLOW']
        self.run_prepare()
        self.assertEqual(self.events()[-1]['phase'], 'done')

    def test_empty_app_id_has_fallback(self):
        self.env.update(STEAM_COMPAT_APP_ID='', SteamGameId='  ', SteamAppId='')
        self.run_prepare()
        events = self.events()
        self.assertTrue(events)
        self.assertTrue(all(event['app_id'] == 'unknown' for event in events))
        self.run_prepare()  # warm cache emits no events
        self.assertEqual(self.events(), [])

    def test_not_applicable_and_failure(self):
        self.env['NA'] = 'game.dll'
        self.run_prepare()
        game_tier = next((self.root / 'store/games').iterdir())
        record = json.loads((game_tier / 'completeness.json').read_text())['files']['game.dll']
        self.assertEqual(record['status'], 'not_applicable')
        before = self.calls_list()
        self.events()
        self.run_prepare()
        self.assertEqual(self.calls_list(), before)
        self.assertEqual(self.events(), [])
        (self.game / 'other.dll').write_bytes(b'MZ' + b'z' * 64)
        self.env['FAIL'] = 'other.dll'
        self.run_prepare()
        self.assertNotIn('other.dll', json.loads((game_tier / 'completeness.json').read_text())['files'])
        self.assertEqual(self.events()[-1]['phase'], 'failed')

    def test_wrapper_injection_and_skip(self):
        cmd = [str(self.tool), str(self.proton / 'proton'), 'run', str(self.game / 'game.dll')]
        info = (self.proton, 2)
        with mock.patch.object(wrap.graphics, 'select_arch', return_value='x86_64'), mock.patch.object(wrap, '_payload', return_value=(self.neptune, '', [])):
            options = wrap._precompile_injection('neptune', cmd, self.env, info, [])
            self.assertEqual(options.count('--ro-bind'), 3)
            self.assertIn('FEX_STATIC_CODECACHE_DIRS', options)
            before = self.calls_list()
            self.events()
            self.assertEqual(wrap._precompile_injection('neptune', cmd, self.env, info, []), options)
            self.assertEqual(self.calls_list(), before)
            self.assertEqual(self.events(), [])
            self.assertEqual(wrap._precompile_injection('neptune', cmd[1:], self.env, (self.proton, 1), []), [])
        with mock.patch.object(wrap.graphics, 'select_arch', return_value='aarch64'):
            self.assertEqual(wrap._precompile_injection('neptune', cmd, self.env, info, []), [])
