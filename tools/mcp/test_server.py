"""What a client sees of the server itself: finding builds, routing, reports and staying responsive."""

import base64
import importlib.util
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

import mcp_request

SERVER = Path(__file__).with_name('aethercore_mcp.py')
SPEC = importlib.util.spec_from_file_location('server_mcp', SERVER)
mcp = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(mcp)
EXE = '.exe' if os.name == 'nt' else ''


class ServerTests(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.repo = Path(temporary.name)
        environment = {key: value for key, value in os.environ.items() if key not in ('AETHER_BUILD_DIR', 'AETHER_CTL')}
        for patch in (mock.patch.object(mcp, 'REPO', self.repo), mock.patch.dict(os.environ, environment, clear=True)):
            patch.start()
            self.addCleanup(patch.stop)

    def build(self, path, age):
        target = self.repo / 'build' / (path + EXE)
        target.parent.mkdir(parents=True, exist_ok=True)
        target.touch()
        os.utime(target, (1_000_000 - age, 1_000_000 - age))
        return target

    def test_the_most_recent_build_of_any_preset_is_used(self):
        self.build('vs2022-msvc/tools/control-client/RelWithDebInfo/aether-ctl', age=50)
        fresh = self.build('vs2026-msvc/tools/control-client/RelWithDebInfo/aether-ctl', age=5)
        self.build('vs2026-msvc/src/app/RelWithDebInfo/Editor', age=5)
        self.build('ninja-clang/src/app/Editor', age=50)
        self.assertEqual(mcp._ctl_path(), str(fresh))
        self.assertEqual(mcp._build_dir(), self.repo / 'build/vs2026-msvc')

    def test_a_chosen_build_dir_is_the_only_one_searched(self):
        self.build('vs2026-msvc/tools/AssetPacker', age=5)
        with mock.patch.dict(os.environ, {'AETHER_BUILD_DIR': str(self.repo / 'custom')}):
            self.assertIn('AssetPacker is not built', mcp._kenney(['list-packs'])['error'])
            self.assertEqual(mcp._build_dir(), self.repo / 'custom')

    def test_a_gauntlet_that_dies_early_does_not_return_the_last_report(self):
        report = self.repo / 'build/default/gauntlet-report.json'
        report.parent.mkdir(parents=True)
        report.write_text('{"overall": "PASS"}', encoding='utf-8')
        with mock.patch.object(mcp, 'GAUNTLET', SERVER), mock.patch.object(mcp, '_run_tree', return_value=(1, 'cmake: no such preset')):
            result = mcp._run_gauntlet('ci', 'Debug')
        self.assertNotIn('result', result)
        self.assertIn('no such preset', result['error'])

    def test_a_live_call_is_routed_without_asking_for_the_manifest(self):
        with mock.patch.object(mcp, '_ctl', return_value={'result': {}}) as ctl:
            mcp._call_tool('list_entities', {'component': 'Camera'})
            mcp._call_tool('a_tool_newer_than_the_cache', {})
        self.assertEqual([call.args[0] for call in ctl.call_args_list], ['scene.entities', 'a_tool_newer_than_the_cache'])

    def test_a_screenshot_comes_back_as_a_picture(self):
        preview = self.repo / 'shot.png.jpg'
        preview.write_bytes(b'jpeg bytes')
        shot = {'path': str(self.repo / 'shot.png'), 'preview': str(preview)}
        picture = {'type': 'image', 'data': base64.b64encode(b'jpeg bytes').decode(), 'mimeType': 'image/jpeg'}
        for answer, expected in ((shot, [picture]), ({'ok': True, 'result': shot}, [picture]),
                                 ({'path': shot['path']}, []), ({'preview': str(self.repo / 'gone.jpg')}, [])):
            with self.subTest(answer=answer), mock.patch.object(mcp, '_call_tool', return_value={'result': answer}):
                content = mcp._handle(mcp_request.call('screenshot'))['result']['content']
                self.assertEqual(content[0]['type'], 'text')
                self.assertEqual(content[1:], expected)

    def test_tools_say_whether_they_only_read(self):
        with mock.patch.object(mcp, '_ctl', return_value={'error': 'no editor'}):
            tools = mcp._handle(mcp_request.request('tools/list'))['result']['tools']
        hints = {tool['name']: tool['annotations'] for tool in tools}
        reads = {name for name, hint in hints.items() if hint['readOnlyHint']}
        self.assertLessEqual({'list_entities', 'gameplay_job_status', 'engine_describe'}, reads)
        self.assertFalse({'delete_entities', 'run_gauntlet', 'engine_call'} & reads)
        self.assertTrue(hints['delete_entities']['destructiveHint'] and hints['engine_call']['destructiveHint'])
        self.assertFalse(hints['create_entities']['destructiveHint'])

    def test_the_tool_list_is_short_and_the_rest_is_found_and_called(self):
        with mock.patch.object(mcp, '_ctl', return_value={'error': 'no editor'}) as ctl:
            names = [tool['name'] for tool in mcp._list_tools()]
            self.assertLess(len(names), 50)
            self.assertLessEqual(set(mcp._LISTED_ENGINE_TOOLS), set(names))
            self.assertNotIn('save_prefab', names)

            everything = mcp._engine_describe('')['result']['methods']
            self.assertGreater(len(everything), 100)
            found = mcp._engine_describe('Prefab')['result']['methods']
            self.assertIn('save_prefab', [method['tool'] for method in found])
            self.assertTrue(all('paramsSchema' in method for method in found))
            self.assertIn('no method mentions', mcp._engine_describe('zzz')['error'])

            ctl.reset_mock()
            mcp._call_tool('engine_call', {'method': 'render_stats'})
            mcp._call_tool('engine_call', {'method': 'render.stats', 'arguments': {}})
            mcp._call_tool('render_stats', {})
        self.assertEqual({call.args[0] for call in ctl.call_args_list}, {'render.stats'})

    def serve(self, gauntlet_seconds, requests):
        """The ids answered, in order, by a real server whose gauntlet only sleeps."""
        slow = ("import importlib.util, sys\n"
                f"spec = importlib.util.spec_from_file_location('m', {str(SERVER)!r})\n"
                "m = importlib.util.module_from_spec(spec); spec.loader.exec_module(m)\n"
                f"nap = [sys.executable, '-c', 'import time; time.sleep({gauntlet_seconds})']\n"
                "m._run_gauntlet = lambda *a: {'result': m._run_tree(nap, 60)[0]}\n"
                "m.main()\n")
        process = subprocess.run([sys.executable, '-c', slow], input=''.join(json.dumps(r) + '\n' for r in requests),
                                 capture_output=True, text=True, timeout=30)
        return [json.loads(line)['id'] for line in process.stdout.splitlines()]

    def test_a_missing_editor_is_looked_for_once(self):
        with mock.patch.object(mcp, '_no_endpoint_until', 0.0), mock.patch.object(mcp, '_ctl', return_value={'error': 'no answer'}) as ctl:
            self.assertEqual(mcp._fetch_manifest(live=True), mcp._fetch_manifest(live=True))
        self.assertEqual(ctl.call_count, 1)

    def test_the_server_answers_while_a_gauntlet_runs(self):
        self.assertEqual(self.serve(1, [mcp_request.call('run_gauntlet'), mcp_request.request('server/discover', 2)]), [2, 1])

    def test_cancelling_a_gauntlet_ends_its_processes_and_sends_no_answer(self):
        # serve() fails on its time limit if the sleep is left running.
        cancel = {'jsonrpc': '2.0', 'method': 'notifications/cancelled', 'params': {'requestId': 1}}
        unknown = cancel | {'params': {'requestId': 'finished long ago'}}
        self.assertEqual(self.serve(50, [mcp_request.call('run_gauntlet'), unknown, cancel, mcp_request.request('server/discover', 2)]), [2])

    def test_only_the_newest_protocol_is_spoken(self):
        found = mcp._handle(mcp_request.request('server/discover'))['result']
        self.assertEqual((found['resultType'], found['supportedVersions']), ('complete', ['2026-07-28']))
        self.assertEqual(found['_meta']['io.modelcontextprotocol/serverInfo']['name'], 'aethercore')
        # What Claude Code shows the model is cut at this length in older releases.
        self.assertLess(len(found['instructions']), 2048)

        old = mcp._handle({'id': 1, 'method': 'initialize', 'params': {'protocolVersion': '2025-11-25'}})['error']
        self.assertEqual((old['code'], old['data']), (-32022, {'supported': ['2026-07-28'], 'requested': '2025-11-25'}))
        other = mcp_request.request('tools/list')
        other['params']['_meta'] = mcp_request.META | {'io.modelcontextprotocol/protocolVersion': '1900-01-01'}
        self.assertEqual(mcp._handle(other)['error']['code'], -32022)
        self.assertEqual(mcp._handle({'id': 1, 'method': 'tools/list'})['error']['code'], -32602)
        self.assertEqual(mcp._handle(mcp_request.request('ping'))['error']['code'], -32601)
        self.assertIsNone(mcp._handle({'method': 'notifications/anything'}))


if __name__ == '__main__':
    unittest.main()
