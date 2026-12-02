import argparse
import datetime
import http.client
import importlib.util
import io
import gzip
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest
from unittest import mock
import urllib.error
import urllib.parse

SCRIPT = Path(__file__).resolve().parents[2] / 'scripts/tools/update-steam-graphics-index.py'
spec = importlib.util.spec_from_file_location('steam_graphics_index_gen', SCRIPT)
gen = importlib.util.module_from_spec(spec)
spec.loader.exec_module(gen)


def page(api, appid='123', date='2020-01-01', page_id=1):
    return gen.parse_page(page_id, 'Game', '{{Infobox game|steam appid=' + appid + '|release dates={{Infobox game/row/date|Windows|' + date + '}}}}\n{{API|' + api + '}}')


class ParserTests(unittest.TestCase):
    def test_graphics_tiers(self):
        for api, backend in [('12', 'neptune'), ('DX11', 'neptune'), ('10', 'mullion'), ('D3D10.1', 'mullion'), ('9.0c', 'venus'), ('true', 'venus'), ('unknown', 'venus')]:
            with self.subTest(api=api):
                self.assertEqual(page('direct3d versions=' + api)['backend'], backend)
        self.assertEqual(page('vulkan versions=1.3')['backend'], 'venus')
        self.assertTrue(page('vulkan versions=1.3')['hasVulkan'])
        self.assertTrue(page('opengl versions=4')['hasOpenGL'])

    def test_appid_exact_and_annotation_masking(self):
        text = '''{{Infobox game|steam appid side=55|steam appid=730, 001 0 4294967296 {{note|900}} 42}}
<!-- {{API|direct3d versions=12}} -->
<ref name="x">{{API|direct3d versions=12}}</ref><nowiki>{{API|direct3d versions=12}}</nowiki>
{{note|{{API|direct3d versions=12}}}}{{API|direct3d versions=9.0c}}'''
        candidate = gen.parse_page(1, 'x', text)
        self.assertEqual(candidate['appIDs'], [42, 730])
        self.assertEqual(candidate['backend'], 'venus')
        self.assertEqual(gen.parse_page(1, '', '{{Infobox game|steam appid side=55}}')['appIDs'], [])

    def test_dates_and_disambiguation(self):
        old = page('direct3d versions=9', '730', '2012-08-21', 1)
        new = page('direct3d versions=11', '730', '2023-09-27', 2)
        self.assertGreater(gen.candidate_key(new), gen.candidate_key(old))
        self.assertGreater(gen.candidate_key(old), gen.candidate_key(page('direct3d versions=12', '730', 'unknown', 3)))
        self.assertLess(gen.candidate_key(page('direct3d versions=10', '730', '2020', 1)), gen.candidate_key(page('direct3d versions=12', '730', '2020', 2)))
        self.assertGreater(gen.candidate_key(page('direct3d versions=12', '730', '2020', 1)), gen.candidate_key(page('direct3d versions=12', '730', '2020', 2)))
        text = '{{Infobox game|release dates={{Infobox game/row/date|Windows|2020-02-30}}{{Infobox game/row/date|Windows|January 1, 2018}}{{Infobox game/row/date|Windows|2019}}}}'
        self.assertEqual(gen.parse_page(1, '', text)['windowsReleaseDate'], (2018, 1, 1))

    def test_output_disjoint_sorted(self):
        candidates = {'5': page('direct3d versions=12', '5'), '2': page('direct3d versions=12', '2'), '3': page('direct3d versions=10', '3'), '1': page('vulkan versions=1', '1')}
        output = gen.make_output(candidates)
        self.assertEqual(output['schemaVersion'], 1)
        self.assertEqual(output['source'], 'PCGamingWiki')
        self.assertTrue(output['generatedAt'])
        self.assertEqual(output['neptune'], [2, 5])
        self.assertEqual(output['mullion'], [3])
        self.assertEqual(output['venus'], [1])
        all_ids = sum((output[k] for k in ('neptune', 'mullion', 'venus')), [])
        self.assertEqual(len(all_ids), len(set(all_ids)))


class IncrementalTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.base = self.root / 'base.json'
        self.output = self.root / 'output.json'
        self.initial = {'schemaVersion': 1, 'generatedAt': '2026-11-28T08:00:00Z', 'source': 'PCGamingWiki', 'neptune': [5], 'mullion': [], 'venus': [1]}
        self.base.write_text(json.dumps(self.initial))
        self.args = argparse.Namespace(base_index=str(self.base), output=str(self.output), checkpoint=str(self.root / 'checkpoint'), proxy=None, max_pages=None, dry_run=False, full=False)
        self.calls = []
        self.changes = []
        self.moves = []
        self.pages = []
        self.oldest = '2026-11-01T00:00:00Z'

    def query(self, params):
        self.calls.append(dict(params))
        if params.get('list') == 'recentchanges':
            assert params['rcnamespace'] == 0 and params['rctype'] == 'edit|new|log' and params['rcdir'] == 'newer'
            if params['rclimit'] == 1:
                return {'curtimestamp': '2026-11-28T09:00:00Z', 'query': {'recentchanges': [{'timestamp': self.oldest}]}}
            assert params['rcstart'] == '2026-11-28T07:59:00Z'
            return {'query': {'recentchanges': [value if isinstance(value, dict) else {'pageid': value, 'type': 'edit'} for value in self.changes]}}
        if params.get('list') == 'logevents':
            assert params['letype'] == 'move' and params['ledir'] == 'newer'
            assert params['lestart'] == '2026-11-28T07:59:00Z'
            return {'query': {'logevents': self.moves}}
        if params.get('list') == 'embeddedin':
            return {'query': {'embeddedin': [{'pageid': page['pageid']} for page in self.pages]}}
        if 'curtimestamp' in params:
            return {'curtimestamp': '2026-11-28T09:00:00Z'}
        if params['prop'] == 'revisions|templates':
            assert params['tltemplates'] == 'Template:API' and params['tllimit'] == 'max'
        return {'query': {'pages': self.pages}}

    def execute(self):
        with mock.patch.object(gen, 'Client') as client:
            client.return_value.query.side_effect = self.query
            gen.run(self.args)

    def revision(self, page_id, appid, api):
        text = '{{Infobox game|steam appid=' + str(appid) + '}}{{API|direct3d versions=' + str(api) + '}}'
        return {'pageid': page_id, 'ns': 0, 'title': 'Game', 'templates': [{'title': 'Template:API'}], 'revisions': [{'slots': {'main': {'content': text}}}]}

    def test_no_changes_preserves_bytes_and_skips_revisions(self):
        self.execute()
        self.assertEqual(self.output.read_bytes(), self.base.read_bytes())
        self.assertFalse(any('prop' in call for call in self.calls))

    def test_unchanged_tier_preserves_bytes(self):
        self.changes = [{'pageid': 11, 'type': 'new'}]
        self.pages = [self.revision(11, 1, 9)]
        self.execute()
        self.assertEqual(self.output.read_bytes(), self.base.read_bytes())

    def test_merge_updates_timestamp_and_tiers(self):
        self.changes = [{'pageid': 12, 'type': 'new'}, {'pageid': 13, 'type': 'new'}]
        self.pages = [self.revision(12, 2, 10), self.revision(13, 3, 9)]
        self.execute()
        result = json.loads(self.output.read_text())
        self.assertEqual(result['generatedAt'], '2026-11-28T09:00:00Z')
        self.assertEqual((result['neptune'], result['mullion'], result['venus']), ([5], [2], [1, 3]))

    def test_old_base_falls_back(self):
        self.oldest = '2026-11-28T08:30:00Z'
        self.execute()
        self.assertTrue(any(call.get('list') == 'embeddedin' for call in self.calls))
        self.assertEqual(json.loads(self.output.read_text())['generatedAt'], '2026-11-28T09:00:00Z')

    def test_full_bypasses_recentchanges(self):
        self.args.full = True
        self.execute()
        self.assertFalse(any(call.get('list') == 'recentchanges' for call in self.calls))
        self.assertTrue(any(call.get('list') == 'embeddedin' for call in self.calls))

    def set_state(self, pages):
        self.args.state_file = str(self.root / 'state.json.gz')
        raw = self.base.read_bytes()
        state = {'schemaVersion': 1, 'generatedAt': self.initial['generatedAt'],
                 'indexSha256': hashlib.sha256(raw).hexdigest(), 'pages': pages}
        with gzip.open(self.args.state_file, 'wt') as stream:
            json.dump(state, stream)

    def test_shared_losing_page_and_delete_demotes(self):
        self.initial.update(neptune=[730], venus=[])
        self.base.write_text(json.dumps(self.initial))
        self.set_state({'200': {'title': 'New', 'entries': [[730, '2023-09-27', 0]]},
                        '100': {'title': 'Game', 'entries': [[730, '2012-08-21', 2]]}})
        self.changes = [100]
        self.pages = [self.revision(100, 730, 9)]
        self.execute()
        self.assertEqual(self.output.read_bytes(), self.base.read_bytes())
        self.changes = [{'type': 'log', 'logtype': 'delete', 'pageid': 0, 'title': 'New'}]
        self.pages = []
        self.execute()
        self.assertEqual(json.loads(self.output.read_text())['venus'], [730])

    def test_no_cache_conflict_falls_back(self):
        self.initial.update(neptune=[730], venus=[])
        self.base.write_text(json.dumps(self.initial))
        self.changes = [100]
        self.pages = [self.revision(100, 730, 9)]
        self.execute()
        self.assertTrue(any(call.get('list') == 'embeddedin' for call in self.calls))

    def test_missing_membership_removes_contribution(self):
        self.set_state({'11': {'title': 'Game', 'entries': [[1, None, 2]]},
                        '12': {'title': 'Other', 'entries': [[5, None, 0]]}})
        self.changes = [11]
        self.pages = [self.revision(11, 99, 9)]
        self.pages[0].pop('templates')
        self.execute()
        result = json.loads(self.output.read_text())
        self.assertEqual(result['venus'], [])
        self.assertEqual(result['neptune'], [5])

    def test_invalid_retention_falls_back(self):
        original = self.query
        for probe in ({'query': {'recentchanges': []}, 'curtimestamp': '2026-11-28T09:00:00Z'},
                      {'query': {'recentchanges': [{}]}, 'curtimestamp': '2026-11-28T09:00:00Z'},
                      {'query': {'recentchanges': [{'timestamp': self.oldest}]}, 'curtimestamp': 'bad'},
                      {'query': {'recentchanges': [{'timestamp': self.oldest}]}, 'curtimestamp': '2026-11-28T06:00:00Z'}):
            with self.subTest(probe=probe):
                self.pages = [self.revision(11, 22, 12)]
                def query(params):
                    if params.get('rclimit') == 1:
                        return probe
                    return original(params)
                with mock.patch.object(gen, 'Client') as client:
                    client.return_value.query.side_effect = query
                    gen.run(self.args)
                self.assertEqual(json.loads(self.output.read_text())['neptune'], [22])

    def test_recentchanges_and_page_continuation(self):
        original = self.query
        self.pages = [self.revision(11, 22, 12), self.revision(12, 23, 10)]
        def query(params):
            if params.get('rclimit') == 500:
                self.calls.append(dict(params))
                self.assertEqual(params['rcstart'], '2026-11-28T07:59:00Z')
                if 'rccontinue' not in params:
                    return {'query': {'recentchanges': [{'type': 'new', 'pageid': 11}]}, 'continue': {'continue': '-||', 'rccontinue': 'next'}}
                self.assertEqual(params['rccontinue'], 'next')
                return {'query': {'recentchanges': [{'type': 'new', 'pageid': 12}]}}
            if params.get('prop') == 'revisions|templates':
                self.assertEqual(params['tltemplates'], 'Template:API')
                if 'tlcontinue' not in params:
                    return {'query': {'pages': [{k: v for k, v in page.items() if k != 'templates'} for page in self.pages]}, 'continue': {'tlcontinue': 'next', 'continue': '||'}}
                return {'query': {'pages': [{'pageid': page['pageid'], 'templates': page['templates']} for page in self.pages]}}
            return original(params)
        with mock.patch.object(gen, 'Client') as client:
            client.return_value.query.side_effect = query
            gen.run(self.args)
        result = json.loads(self.output.read_text())
        self.assertEqual(result['neptune'], [5, 22])
        self.assertEqual(result['mullion'], [23])

    def test_dry_run_does_not_touch_checkpoint_output_or_state(self):
        self.args.dry_run = True
        self.args.state_file = str(self.root / 'state.gz')
        checkpoint = Path(self.args.checkpoint)
        checkpoint.write_text('existing')
        self.changes = [{'pageid': 11, 'type': 'new'}]
        self.pages = [self.revision(11, 22, 12)]
        self.execute()
        self.assertEqual(checkpoint.read_text(), 'existing')
        self.assertFalse(self.output.exists())
        self.assertFalse(Path(self.args.state_file).exists())

    def test_same_path_noop_and_atomic_distinct_copy(self):
        before = self.base.stat()
        self.args.output = str(self.base)
        self.execute()
        self.assertEqual((self.base.stat().st_ino, self.base.stat().st_mtime_ns), (before.st_ino, before.st_mtime_ns))
        self.args.output = str(self.output)
        with mock.patch.object(gen.os, 'replace', wraps=os.replace) as replace:
            self.execute()
            self.assertTrue(any(str(call.args[1]) == str(self.output) for call in replace.call_args_list))
        self.assertEqual(self.output.read_bytes(), self.base.read_bytes())

    def test_full_interruption_resume_preserves_watermark_and_pages(self):
        self.args.full = True
        self.args.state_file = str(self.root / 'state.gz')
        watermark = datetime.datetime.now(datetime.timezone.utc).replace(microsecond=0).isoformat()
        revision = self.revision(11, 22, 12)
        def interrupted(params):
            if 'curtimestamp' in params:
                return {'curtimestamp': watermark}
            if params.get('list') == 'embeddedin':
                return {'query': {'embeddedin': [{'pageid': 11}]}}
            raise RuntimeError('interrupted')
        with mock.patch.object(gen, 'Client') as client:
            client.return_value.query.side_effect = interrupted
            with self.assertRaisesRegex(RuntimeError, 'interrupted'):
                gen.run(self.args)
        checkpoint = json.loads(Path(self.args.checkpoint).read_text())
        self.assertEqual(checkpoint['scanStartedAt'], watermark)
        self.pages = [revision]
        now = gen.parse_timestamp(watermark)
        with mock.patch.object(gen, 'probe_retention', return_value=(watermark, now, now - datetime.timedelta(days=1))):
            self.execute()
        self.assertEqual(json.loads(self.output.read_text())['generatedAt'], watermark)
        with gzip.open(self.args.state_file, 'rt') as stream:
            state = json.load(stream)
        self.assertEqual(state['generatedAt'], watermark)
        self.assertEqual(state['indexSha256'], hashlib.sha256(self.output.read_bytes()).hexdigest())
        self.assertIn('11', state['pages'])

    def test_legacy_checkpoint_restarts(self):
        self.args.full = True
        Path(self.args.checkpoint).write_text(json.dumps({'max_pages': None}))
        self.pages = [self.revision(11, 22, 12)]
        self.execute()
        self.assertEqual(json.loads(self.output.read_text())['neptune'], [22])
        self.assertTrue(any(call.get('curtimestamp') == 1 for call in self.calls))

    def test_direct_cli_rejects_partial_write(self):
        result = subprocess.run(['python3', str(SCRIPT), '--max-pages', '1'], capture_output=True, text=True)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn('--max-pages requires --dry-run', result.stderr)

    def test_edit_without_provenance_rebuilds_exact_index(self):
        for changed in ('missing-template', 'replaced-appid'):
            with self.subTest(changed=changed):
                winner = self.revision(20, 5, 12)
                changed_page = self.revision(11, 99, 9)
                if changed == 'missing-template':
                    changed_page['templates'] = []
                    self.pages = [winner]
                else:
                    self.pages = [winner, changed_page]
                self.changes = [{'type': 'edit', 'pageid': 11}]
                self.execute()
                result = json.loads(self.output.read_text())
                self.assertEqual((result['neptune'], result['venus']), ([5], [] if changed == 'missing-template' else [99]))
                self.assertTrue(any(c.get('list') == 'embeddedin' for c in self.calls))

    def test_live_log_events(self):
        for event in ('move', 'out', 'revision'):
            with self.subTest(event=event):
                self.set_state({'11': {'title': 'Old', 'entries': [[1, None, 2]]},
                                '12': {'title': 'Other', 'entries': [[5, None, 0]]}})
                live = self.revision(11, 1, 9)
                live['title'] = 'Destination' if event == 'move' else 'Old'
                if event == 'out':
                    live['ns'] = 2
                self.pages = [live]
                self.changes = [{'type': 'log', 'pageid': 0 if event == 'move' else 11,
                                 'title': 'Old', 'logtype': 'move' if event != 'revision' else 'delete',
                                 'logaction': 'revision' if event == 'revision' else 'move',
                                 'logparams': {'target_title': 'Destination'}}]
                self.execute()
                result = json.loads(self.output.read_text())
                self.assertEqual(result['venus'], [] if event == 'out' else [1])
                if event == 'move':
                    self.assertTrue(any('titles' in c and 'Destination' in c['titles'] for c in self.calls))

    def test_inbound_move_with_and_without_provenance(self):
        self.moves = [{'ns': 2, 'title': 'User:Draft', 'pageid': 11,
                       'params': {'target_ns': 0, 'target_title': 'Game'}}]
        self.pages = [self.revision(11, 22, 12)]
        self.set_state({'1': {'title': 'Other', 'entries': [[1, None, 2]]},
                        '5': {'title': 'Another', 'entries': [[5, None, 0]]}})
        self.execute()
        self.assertEqual(json.loads(self.output.read_text())['neptune'], [5, 22])
        self.assertTrue(any('Game' in c.get('titles', '') for c in self.calls))
        self.assertFalse(any(c.get('list') == 'embeddedin' for c in self.calls))
        self.calls.clear()
        self.args.state_file = None
        self.execute()
        self.assertTrue(any(c.get('list') == 'embeddedin' for c in self.calls))

    def test_move_continuation_and_ambiguous_target(self):
        self.set_state({'1': {'title': 'Other', 'entries': [[1, None, 2]]},
                        '5': {'title': 'Another', 'entries': [[5, None, 0]]}})
        original = self.query
        def query(params):
            if params.get('list') == 'logevents':
                self.calls.append(dict(params))
                if 'lecontinue' not in params:
                    return {'query': {'logevents': []}, 'continue': {'lecontinue': 'next', 'continue': '-||'}}
                return {'query': {'logevents': [{'ns': 2, 'title': 'User:Draft', 'params': {'target_ns': 0}}]}}
            return original(params)
        with mock.patch.object(gen, 'Client') as client:
            client.return_value.query.side_effect = query
            gen.run(self.args)
        self.assertTrue(any(c.get('lecontinue') == 'next' for c in self.calls))
        self.assertTrue(any(c.get('list') == 'embeddedin' for c in self.calls))

    def test_checkpoint_temporary_file_does_not_overwrite_base(self):
        self.args.full = True
        self.args.checkpoint = str(self.root / 'scan')
        self.args.base_index = str(self.root / 'scan.tmp')
        base = Path(self.args.base_index)
        base.write_bytes(b'important existing file')
        self.execute()
        self.assertEqual(base.read_bytes(), b'important existing file')
        self.assertTrue(self.output.exists())

    def test_hardlink_alias_rejected_before_writes(self):
        state = self.root / 'state'
        state.write_bytes(b'unchanged')
        os.link(state, self.output)
        result = subprocess.run(['python3', str(SCRIPT), '--output', str(self.output),
                                 '--state-file', str(state)], capture_output=True, text=True)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn('alias', result.stderr)
        self.assertEqual(state.read_bytes(), b'unchanged')
        self.assertEqual(self.output.read_bytes(), b'unchanged')

    def test_future_watermark_two_minutes_falls_back(self):
        self.initial['generatedAt'] = '2026-11-28T09:02:00Z'
        self.base.write_text(json.dumps(self.initial))
        self.pages = [self.revision(11, 22, 12)]
        self.execute()
        self.assertTrue(any(c.get('list') == 'embeddedin' for c in self.calls))

    def test_checkpoint_requires_provable_overlap(self):
        self.args.full = True
        for probe in (None, ('2026-11-28T09:00:00Z', gen.parse_timestamp('2026-11-28T09:00:00Z'),
                             gen.parse_timestamp('2026-11-28T07:59:30Z'))):
            with self.subTest(probe=probe):
                Path(self.args.checkpoint).write_text(json.dumps({'max_pages': None, 'scanStartedAt': '2026-11-28T08:00:00Z',
                    'pages': {}, 'enumerated': True, 'page_ids': [], 'batch': 0, 'scanned': 0}))
                self.pages = [self.revision(11, 22, 12)]
                with mock.patch.object(gen, 'probe_retention', return_value=probe):
                    self.execute()
                self.assertEqual(json.loads(self.output.read_text())['neptune'], [22])

    def test_bad_state_rejected_without_wiping_index(self):
        self.set_state({})
        self.execute()
        self.assertEqual(self.output.read_bytes(), self.base.read_bytes())
        Path(self.args.state_file).write_bytes(b'\x1f\x8b\x08\x00\x00\x00\x00\x00\x00\x03\xff\xff\xff\xff')
        self.execute()
        self.assertEqual(self.output.read_bytes(), self.base.read_bytes())

    def test_direct_cli_rejects_aliases(self):
        for options in (['--state-file', str(self.output)],
                        ['--state-file', str(self.root / 'checkpoint')],
                        ['--checkpoint', str(self.output)]):
            result = subprocess.run(['python3', str(SCRIPT), '--output', str(self.output),
                                     '--checkpoint', str(self.root / 'checkpoint'), *options], capture_output=True, text=True)
            self.assertNotEqual(result.returncode, 0)
            self.assertIn('alias', result.stderr)
            self.assertFalse(self.output.exists())

    def test_wrapper_help(self):
        wrapper = SCRIPT.parents[1] / 'refresh-graphics-index.sh'
        result = subprocess.run([str(wrapper), '--help'], text=True, capture_output=True, check=True)
        self.assertIn('--full', result.stdout)

    def test_wrapper_rejects_invalid_candidate(self):
        scripts = self.root / 'scripts'
        (scripts / 'tools').mkdir(parents=True)
        (self.root / 'Resources').mkdir()
        target = self.root / 'Resources/steam-graphics-index.json'
        target.write_bytes(self.base.read_bytes())
        wrapper = scripts / 'refresh-graphics-index.sh'
        shutil.copy2(SCRIPT.parents[1] / 'refresh-graphics-index.sh', wrapper)
        updater = scripts / 'tools/update-steam-graphics-index.py'
        updater.write_text("import sys\nfrom pathlib import Path\nPath(sys.argv[sys.argv.index('--output')+1]).write_text('{}')\n")
        before = target.read_bytes()
        result = subprocess.run([str(wrapper)], text=True, capture_output=True, env={**os.environ, 'HTTPS_PROXY': 'http://localhost:7897'})
        self.assertNotEqual(result.returncode, 0)
        self.assertIn('Invalid graphics index', result.stderr)
        self.assertEqual(target.read_bytes(), before)

    def test_wrapper_does_not_replace_identical_candidate(self):
        scripts = self.root / 'scripts'
        (scripts / 'tools').mkdir(parents=True)
        (self.root / 'Resources').mkdir()
        target = self.root / 'Resources/steam-graphics-index.json'
        target.write_bytes(self.base.read_bytes())
        wrapper = scripts / 'refresh-graphics-index.sh'
        shutil.copy2(SCRIPT.parents[1] / 'refresh-graphics-index.sh', wrapper)
        updater = scripts / 'tools/update-steam-graphics-index.py'
        updater.write_text("import argparse, shutil\np=argparse.ArgumentParser()\np.add_argument('--base-index')\np.add_argument('--output')\np.add_argument('--state-file')\na=p.parse_args()\nshutil.copyfile(a.base_index, a.output)\n")
        before = target.stat()
        result = subprocess.run([str(wrapper)], text=True, capture_output=True, check=True, env={**os.environ, 'HTTPS_PROXY': 'http://localhost:7897'})
        self.assertIn('Graphics index unchanged', result.stdout)
        self.assertEqual((target.stat().st_ino, target.stat().st_mtime_ns), (before.st_ino, before.st_mtime_ns))

    def test_client_uses_post_and_retries_transient_http_errors(self):
        client = gen.Client()
        seen = []
        responses = [
            http.client.RemoteDisconnected('Remote end closed connection without response'),
            http.client.IncompleteRead(b'partial'),
            io.BytesIO(b'{"curtimestamp":"2026-12-02T03:00:00Z"}'),
        ]

        def fake_open(request, timeout=None):
            seen.append((request.get_method(), request.full_url, request.data, request.get_header('Content-type')))
            item = responses.pop(0)
            if isinstance(item, Exception):
                raise item
            return item

        with mock.patch.object(client.opener, 'open', side_effect=fake_open), mock.patch.object(gen.time, 'sleep'):
            result = client.query({'curtimestamp': 1})
        self.assertEqual(result, {'curtimestamp': '2026-12-02T03:00:00Z'})
        self.assertEqual(len(seen), 3)
        method, url, body, content_type = seen[0]
        self.assertEqual(method, 'POST')
        self.assertEqual(url, gen.ENDPOINT)
        self.assertEqual(content_type, 'application/x-www-form-urlencoded')
        self.assertEqual(urllib.parse.parse_qs(body.decode('utf-8'))['curtimestamp'], ['1'])

        with mock.patch.object(client.opener, 'open', side_effect=urllib.error.HTTPError(gen.ENDPOINT, 404, 'Not Found', {}, None)) as opened, \
                mock.patch.object(gen.time, 'sleep'):
            with self.assertRaises(urllib.error.HTTPError):
                client.query({'curtimestamp': 1})
        self.assertEqual(opened.call_count, 1)


if __name__ == '__main__':
    unittest.main()
