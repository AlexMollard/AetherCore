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
        died = subprocess.CompletedProcess([], 1, 'cmake: no such preset', '')
        with mock.patch.object(mcp, 'GAUNTLET', SERVER), mock.patch.object(mcp.subprocess, 'run', return_value=died):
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
                content = mcp._handle({'id': 1, 'method': 'tools/call', 'params': {'name': 'screenshot'}})['result']['content']
                self.assertEqual(content[0]['type'], 'text')
                self.assertEqual(content[1:], expected)

    def test_tools_say_whether_they_only_read(self):
        with mock.patch.object(mcp, '_ctl', return_value={'error': 'no editor'}):
            tools = mcp._handle({'id': 1, 'method': 'tools/list'})['result']['tools']
        hints = {tool['name']: tool['annotations']['readOnlyHint'] for tool in tools}
        self.assertTrue(hints['list_entities'] and hints['gameplay_job_status'])
        self.assertFalse(hints['delete_entity'] or hints['run_gauntlet'])

    def test_the_server_answers_while_a_gauntlet_runs(self):
        slow = ("import importlib.util, sys, time\n"
                f"spec = importlib.util.spec_from_file_location('m', {str(SERVER)!r})\n"
                "m = importlib.util.module_from_spec(spec); spec.loader.exec_module(m)\n"
                "m._run_gauntlet = lambda *a: time.sleep(1) or {'result': {}}\n"
                "m.main()\n")
        requests = [{'id': 1, 'method': 'tools/call', 'params': {'name': 'run_gauntlet'}}, {'id': 2, 'method': 'ping'}]
        process = subprocess.run([sys.executable, '-c', slow], input=''.join(json.dumps(r) + '\n' for r in requests),
                                 capture_output=True, text=True, timeout=30)
        self.assertEqual([json.loads(line)['id'] for line in process.stdout.splitlines()], [2, 1])


if __name__ == '__main__':
    unittest.main()
