"""Owned editor tools route through a receipt, independently of the default port."""

import importlib.util
import json
import os
from pathlib import Path
import socket
import subprocess
import shutil
import sys
import tempfile
import unittest
from unittest import mock

import mcp_request

SPEC = importlib.util.spec_from_file_location('agent_editor_mcp', Path(__file__).with_name('aethercore_mcp.py'))
mcp = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(mcp)


class AgentEditorTransportTests(unittest.TestCase):
    def test_owned_editor_helper_receives_the_recovered_toolchain_environment(self):
        environment = {'RUSTUP_HOME': 'Rust cache & \u4e16\u754c', 'CARGO_HOME': 'Cargo cache'}
        with mock.patch.object(mcp, 'child_environment', return_value=environment, create=True):
            _, call = self.call('agent_editor_launch', dict(project='p', name='agent', port=8891), {'receiptPath': 'launch.json'})
        self.assertEqual(call.kwargs.get('env'), environment)

    def call(self, name, arguments, stdout, code=0):
        def helper(argv, **kwargs):
            kwargs['stdout'].write(json.dumps(stdout).encode('utf-8'))
            return subprocess.CompletedProcess(argv, code)
        with mock.patch.object(mcp.subprocess, 'run', side_effect=helper) as run, \
                mock.patch.object(mcp, '_engine_tools', side_effect=AssertionError('default endpoint must not be queried')):
            result = mcp._handle(mcp_request.call(name, arguments))
        return result['result'], run.call_args

    def test_static_tools_are_available_without_an_editor(self):
        with mock.patch.object(mcp, '_engine_tools', return_value=[]):
            names = {tool['name'] for tool in mcp._list_tools()}
        self.assertTrue({'agent_editor_launch', 'agent_editor_call', 'agent_editor_close'}.issubset(names))

    def test_launch_defaults_to_background_and_preserves_unicode_identity(self):
        receipt = dict(receiptPath='logs/launch.json', pid=123, name='Editor café & 世界', port=8891)
        result, call = self.call('agent_editor_launch', dict(project='project & 世界', name=receipt['name'], port=8891), receipt)
        self.assertFalse(result['isError'])
        self.assertEqual(result['structuredContent']['receiptPath'], receipt['receiptPath'])
        self.assertIn('cleanupInstructions', result['structuredContent'])
        argv = call.args[0]
        self.assertEqual(argv[argv.index('-Name') + 1], receipt['name'])
        self.assertNotIn('-Visible', argv)
        self.assertEqual(call.kwargs['encoding'], 'utf-8')

    def test_visible_is_an_explicit_opt_in(self):
        _, call = self.call('agent_editor_launch', dict(project='p', name='agent', port=8891, background=False), {'receiptPath': 'launch.json'})
        self.assertIn('-Visible', call.args[0])


    def test_close_requires_explicit_discard_and_keeps_receipt_routing(self):
        for discard in (False, True):
            with self.subTest(discard=discard):
                result, call = self.call('agent_editor_close', dict(receipt='owned.json', discardChanges=discard), {'closed': True, 'cleanupRequired': False})
                self.assertFalse(result['isError'])
                argv = call.args[0]
                self.assertEqual(argv[argv.index('-Receipt') + 1], 'owned.json')
                self.assertEqual('-DiscardChanges' in argv, discard)

    def test_the_only_open_editor_needs_no_receipt_path(self):
        with mock.patch.dict(mcp._open_editors, clear=True):
            self.assertIn('agent_editor_launch', mcp._agent_editor('agent_editor_call', {'method': 'info'})['error'])
            for path in ('one.json', 'two.json'):
                self.call('agent_editor_launch', dict(project='p', name=path, port=8891), {'receiptPath': path})
            self.assertIn('two.json', mcp._agent_editor('agent_editor_call', {'method': 'info'})['error'])
            self.call('agent_editor_close', dict(receiptPath='one.json'), {'closed': True, 'cleanupRequired': False})
            _, call = self.call('agent_editor_close', {}, {'closed': False, 'cleanupRequired': True}, code=1)
            self.assertIn('two.json', call.args[0])
            self.assertEqual(list(mcp._open_editors), ['two.json'])


@unittest.skipUnless(os.name == 'nt', 'Owned editors are Windows only')
class AgentEditorCallTests(unittest.TestCase):
    """This test process stands in for the editor, holding a real port; only aether-ctl is faked."""

    def setUp(self):
        temporary = tempfile.TemporaryDirectory(prefix='owned editor café & ')
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)
        self.socket = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.addCleanup(self.socket.close)
        self.socket.bind(('127.0.0.1', 0))
        kernel = mcp.owned_editor._kernel
        handle = kernel.OpenProcess(0x1000, False, os.getpid())
        self.addCleanup(kernel.CloseHandle, handle)
        self.receipt = dict(pid=os.getpid(), startTime=mcp.owned_editor._start_time(handle), executable=mcp.owned_editor._executable(handle),
                            controlClient=str(Path(__file__)), project=str(self.root), name='世界', port=self.socket.getsockname()[1], background=True)
        self.info = dict(pid=os.getpid(), projectRoot=str(self.root).upper() + '\\', agentName='世界', agentSession=True,
                         autosaveEnabled=False, background=True, windowVisible=False)

    def call(self, method='scene_create', arguments=None, answer=None, code=0):
        path = self.root / 'receipt.json'
        path.write_text(json.dumps(self.receipt), encoding='utf-8')
        self.sent = []
        def run(argv, input=None, **kwargs):
            self.assertEqual(argv[:3], [self.receipt['controlClient'], '--port', str(self.receipt['port'])])
            self.sent.append((argv[3], json.loads(input) if input else None))
            first = argv[3] == 'info' and len(self.sent) == 1
            return subprocess.CompletedProcess(argv, 0 if first else code, json.dumps(self.info if first else answer), '')
        with mock.patch.object(mcp.subprocess, 'run', side_effect=run):
            return mcp._call_tool('agent_editor_call', dict(receiptPath=str(path), method=method, arguments=arguments or {}))

    def test_a_call_checks_identity_then_sends_to_the_owned_port(self):
        parameters = dict(name='世界\u0000 café', nested={'symbols': '& | $(literal)'})
        result = self.call(arguments=parameters, answer={'id': 77})
        self.assertNotIn('error', result)
        self.assertEqual(result['result']['result'], {'id': 77})
        self.assertEqual(self.sent, [('info', None), ('scene_create', parameters)])

    def test_a_structured_endpoint_failure_is_retained(self):
        payload = dict(ok=False, message='prerequisite failed', report=dict(schemaVersion=1, status='failed', exitCode=1))
        result = self.call(answer=payload, code=1)
        self.assertEqual(result['error'], 'prerequisite failed')
        self.assertEqual(result['result']['result'], payload)

    def test_a_process_or_port_that_is_not_the_receipts_is_never_called(self):
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as unused:
            unused.bind(('127.0.0.1', 0))
            free = unused.getsockname()[1]
        gone = subprocess.Popen([sys.executable, '-c', ''])
        gone.wait()
        for change, reason in ((dict(startTime='2027-01-01T00:00:00.0000000Z'), 'reused'), (dict(executable='C:/other.exe'), 'executable'),
                               (dict(port=free), 'control port'), (dict(pid=gone.pid), 'exited')):
            with self.subTest(change=change), mock.patch.dict(self.receipt, change):
                self.assertIn(reason, self.call()['error'])
                self.assertEqual(self.sent, [])

    def test_an_endpoint_that_says_it_is_another_editor_gets_no_further_call(self):
        for change in (dict(pid=1), dict(projectRoot='C:/elsewhere'), dict(agentName='other'), dict(agentSession=False),
                       dict(autosaveEnabled=True), dict(background=False), dict(windowVisible=True)):
            with self.subTest(change=change), mock.patch.dict(self.info, change):
                self.assertIn('owned launch', self.call()['error'])
                self.assertEqual([method for method, _ in self.sent], ['info'])


@unittest.skipUnless(shutil.which('pwsh'), 'PowerShell is required for the helper boundary test')
class AgentEditorInvokeScriptTests(unittest.TestCase):
    def invoke(self, *, reject=False, failure=False):
        with tempfile.TemporaryDirectory(prefix='owned editor café & ') as temporary:
            root = Path(temporary)
            shutil.copyfile(mcp.REPO / 'scripts/Invoke-AgentEditor.ps1', root / 'Invoke-AgentEditor.ps1')
            (root / 'AgentEditor.Common.ps1').write_text(r'''
[Console]::OutputEncoding = [Text.UTF8Encoding]::new($false)
function Get-AgentEditorProcess($Receipt) { return @{ Id = 123 } }
function Assert-AgentEditorIdentity($Receipt, $Info) {
    if ($Receipt.rejectIdentity) { throw 'Ownership mismatch.' }
}
function Invoke-AgentEditorControl($Receipt, [string]$Method, $Parameters = @{}, [int]$TimeoutMs = 5000, [switch]$AllowStructuredFailure) {
    Add-Content -LiteralPath $Receipt.tracePath -Value $Method
    if ($Method -eq 'info') { return @{ pid = 123 } }
    if ($Receipt.failCall) { return [pscustomobject]@{ ok = $false; report = @{ schemaVersion = 1; status = 'failed'; exitCode = 1 } } }
    return @{ receivedMethod = $Method; received = $Parameters; port = $Receipt.port }
}
''', encoding='utf-8')
            receipt = dict(port=8891, rejectIdentity=reject, failCall=failure,
                           tracePath=str(root / 'calls.txt'), cleanupInstructions='Close this owned editor.')
            (root / 'receipt.json').write_text(json.dumps(receipt), encoding='utf-8')
            parameters = dict(name='世界\u0000 café', literal='& | $(hello)')
            (root / 'params.json').write_text(json.dumps(parameters, ensure_ascii=False), encoding='utf-8')
            process = subprocess.run(['pwsh', '-NoProfile', '-File', str(root / 'Invoke-AgentEditor.ps1'),
                                      '-Receipt', str(root / 'receipt.json'), '-Method', 'scene_create',
                                      '-ParamsPath', str(root / 'params.json')], capture_output=True, text=True, encoding='utf-8')
            return process.returncode, json.loads(process.stdout), (root / 'calls.txt').read_text(encoding='utf-8'), parameters

    def test_real_powershell_script_checks_identity_first_and_preserves_arguments(self):
        code, payload, calls, parameters = self.invoke()
        self.assertEqual(code, 0)
        self.assertEqual(calls.splitlines(), ['info', 'scene_create'])
        self.assertEqual(payload['result']['received'], parameters)
        self.assertEqual(payload['result']['port'], 8891)

    def test_identity_failure_prevents_the_requested_method(self):
        code, payload, calls, _ = self.invoke(reject=True)
        self.assertEqual(code, 1)
        self.assertEqual(calls.splitlines(), ['info'])
        self.assertFalse(payload['ok'])
        self.assertTrue(payload['cleanupRequired'])

    def test_real_powershell_script_retains_endpoint_failure_report(self):
        code, payload, _, _ = self.invoke(failure=True)
        self.assertEqual(code, 1)
        self.assertFalse(payload['ok'])
        self.assertEqual(payload['result']['report']['status'], 'failed')


if __name__ == '__main__':
    unittest.main()
