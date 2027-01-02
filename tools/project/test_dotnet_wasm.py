import tempfile
from pathlib import Path
import unittest
import json
import os
import shutil
import subprocess
from types import SimpleNamespace
from unittest import mock
from xml.sax.saxutils import escape

from dotnet_wasm import engine_arguments, installed_environment, resolve_aot_toolchain, aot_enabled, managed_report, aot_arguments, validate_aot_tools, validate_aot_receipt


class DotnetWasmTests(unittest.TestCase):
    def test_browser_startup_matches_js_exception_handling_before_runtime_creation(self):
        node = shutil.which('node')
        if not node:
            self.skipTest('Node required to execute browser startup contract')
        source = (Path(__file__).resolve().parents[2] / 'managed/AetherCore.Interop.Browser/browser-main.mjs').read_text(encoding='utf-8')
        script = r'''
import assert from 'node:assert/strict';
const source = SOURCE;
const options = ['--existing-runtime-option'];
const events = [], writes = [], canvas = {};
const builder = {
    withRuntimeOptions(values) { events.push('options'); options.push(...values); return this; },
    withModuleConfig(config) { events.push('module'); this.config = config; return this; },
    async create() {
        events.push('create');
        assert.deepEqual(options, ['--existing-runtime-option', '--no-jiterpreter-wasm-eh-enabled']);
        assert.equal(this.config.canvas, canvas);
        const module = { FS: {
            mkdirTree(path) { assert.equal(path, '/assets'); },
            writeFile(path, bytes) { assert.ok(bytes instanceof Uint8Array); writes.push(path); }
        }};
        for (const run of this.config.preRun) run(module);
        assert.equal(writes.length, 19);
        assert.ok(writes.includes('/assets/mesh.wgsl'));
        assert.ok(writes.includes('/assets/post-tonemap.wgsl'));
        return { async runMain() { events.push('main'); } };
    }
};
const runtime = { diagnostics: [] };
const fetch = async url => ({ ok: true, arrayBuffer: async () => new ArrayBuffer(4) });
const document = { getElementById(id) { assert.equal(id, 'canvas'); return canvas; } };
const body = source.replace(/^import\s+\{dotnet\}\s+from\s+['"][^'"]+['"];\s*/, '')
    .replaceAll('import.meta.url', JSON.stringify('https://example.test/browser-main.mjs'));
await new (Object.getPrototypeOf(async function(){}).constructor)('dotnet', 'fetch', 'document', 'aetherRuntime', body)(builder, fetch, document, runtime);
assert.deepEqual(runtime.diagnostics, []);
assert.ok(events.indexOf('options') < events.indexOf('create'));
assert.deepEqual(events, ['options', 'module', 'create', 'main']);
'''.replace('SOURCE', json.dumps(source))
        result = subprocess.run([node, '--input-type=module'], input=script, capture_output=True, text=True, timeout=20)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def make_aot_install(self, directory, host):
        root = Path(directory)
        packs = {}
        for kind in ('Sdk', 'Cache', 'Node'):
            key = 'Microsoft.NET.Runtime.Emscripten.' + kind + '.net10'
            alias = 'Microsoft.NET.Runtime.Emscripten.3.1.56.' + kind + '.' + host
            packs[key] = dict(version='10.0.9', **{'alias-to': {host: alias}})
            (root / 'packs' / alias / '10.0.9/tools').mkdir(parents=True)
        mono_key = 'Microsoft.NETCore.App.Runtime.AOT.Cross.net10.browser-wasm'
        mono_alias = 'Microsoft.NETCore.App.Runtime.AOT.' + host + '.Cross.browser-wasm'
        mono = {mono_key: dict(version='10.0.9', **{'alias-to': {host: mono_alias}})}
        for name, content in [('emscripten', packs), ('mono.toolchain', mono)]:
            target = root / ('sdk-manifests/10.0.100/microsoft.net.workload.' + name + '.current/10.0.109/WorkloadManifest.json')
            target.parent.mkdir(parents=True)
            target.write_text(json.dumps(dict(version='10.0.109', packs=content)))
        tools = root / 'packs' / packs['Microsoft.NET.Runtime.Emscripten.Sdk.net10']['alias-to'][host] / '10.0.9/tools'
        cache = root / 'packs' / packs['Microsoft.NET.Runtime.Emscripten.Cache.net10']['alias-to'][host] / '10.0.9/tools/emscripten/cache/sysroot'
        cache.mkdir(parents=True)
        suffix = '.exe' if host.startswith('win-') else ''
        for path in [tools / ('bin/clang' + suffix), tools / ('bin/opt' + suffix), tools / 'emscripten/.emscripten',
                     tools / ('emscripten/emcc.bat' if suffix else 'emscripten/emcc'),
                     root / 'packs' / mono_alias / ('10.0.9/tools/mono-aot-cross' + suffix),
                     root / 'packs' / packs['Microsoft.NET.Runtime.Emscripten.Node.net10']['alias-to'][host] / ('10.0.9/tools/bin/node' + suffix)]:
            path.parent.mkdir(parents=True, exist_ok=True)
            path.touch()
        (tools / 'emscripten/emscripten-version.txt').write_text('"3.1.56"')
        for manifest, packs in {
            'emscripten': {f'Microsoft.NET.Runtime.Emscripten.{kind}.net10': {'version': '10.0.9', 'alias-to': {host: f'Microsoft.NET.Runtime.Emscripten.3.1.56.{kind}.{host}'}} for kind in ('Sdk', 'Cache', 'Node')},
            'mono.toolchain': {'Microsoft.NETCore.App.Runtime.AOT.Cross.net10.browser-wasm': {'version': '10.0.9', 'alias-to': {host: mono_alias}}}
        }.items():
            path = root / f'sdk-manifests/10.0.100/microsoft.net.workload.{manifest}.current/10.0.109/WorkloadManifest.json'
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(json.dumps({'version': '10.0.109', 'packs': packs}))
        return root

    def test_aot_is_explicit_and_reports_the_actual_mode(self):
        self.assertFalse(aot_enabled({}))
        self.assertTrue(aot_enabled({'AETHER_WEB_MANAGED_AOT': '1'}))
        with self.assertRaisesRegex(RuntimeError, 'AETHER_WEB_MANAGED_AOT'):
            aot_enabled({'AETHER_WEB_MANAGED_AOT': 'true'})
        self.assertEqual(managed_report('a.wasm', [], None)['mode'], 'trimmed-interpreter')
        selected = dict(host='linux-arm64', emscripten='3.1.56')
        with self.assertRaisesRegex(RuntimeError, 'stage receipt'):
            managed_report('a.wasm', [], selected)
        report = managed_report('a.wasm', [], selected, {'objectCount': 1})
        self.assertEqual(report['mode'], 'split-aot-candidate')
        self.assertEqual(report['aotToolchain'], selected)

    def test_aot_tools_follow_the_pinned_manifest_host_alias(self):
        for host in ('win-x64', 'linux-x64', 'linux-arm64', 'linux-musl-x64'):
            with self.subTest(host=host), tempfile.TemporaryDirectory(prefix='Aot tool packs ') as directory:
                root = self.make_aot_install(directory, host)
                selected = resolve_aot_toolchain(root, host)
                self.assertEqual(selected['host'], host)
                self.assertEqual(selected['emscripten'], '3.1.56')
                self.assertIn(host, selected['tools'])
                self.assertTrue(Path(selected['node']).is_file())
                self.assertTrue(Path(selected['monoAot']).is_file())
                self.assertTrue((Path(selected['cache']) / 'sysroot').is_dir())

    def test_aot_fails_before_build_when_actual_host_tool_is_missing(self):
        with tempfile.TemporaryDirectory() as directory:
            root = self.make_aot_install(directory, 'linux-x64')
            selected = resolve_aot_toolchain(root, 'linux-x64')
            Path(selected['node']).unlink()
            with self.assertRaisesRegex(RuntimeError, 'WEB_MANAGED_TOOLCHAIN.*node'):
                resolve_aot_toolchain(root, 'linux-x64')
            with self.assertRaisesRegex(RuntimeError, 'WEB_MANAGED_TOOLCHAIN.*host'):
                resolve_aot_toolchain(root, 'linux-riscv64')

    def test_aot_uses_the_installed_pack_without_requiring_an_unused_opt_tool(self):
        with tempfile.TemporaryDirectory() as directory:
            root = self.make_aot_install(directory, 'linux-x64')
            selected = resolve_aot_toolchain(root, 'linux-x64')
            (Path(selected['tools']) / 'bin/opt').unlink()
            self.assertEqual(resolve_aot_toolchain(root, 'linux-x64')['tools'], selected['tools'])

    def test_aot_rejects_ambiguous_or_incompatible_installed_manifests(self):
        with tempfile.TemporaryDirectory() as directory:
            root = self.make_aot_install(directory, 'win-x64')
            source = root / 'sdk-manifests/10.0.100/microsoft.net.workload.emscripten.current/10.0.109/WorkloadManifest.json'
            alternate = root / 'sdk-manifests/10.0.300/microsoft.net.workload.emscripten.current/10.0.109/WorkloadManifest.json'
            alternate.parent.mkdir(parents=True)
            data = json.loads(source.read_text())
            data['packs']['Microsoft.NET.Runtime.Emscripten.Sdk.net10']['version'] = '10.0.10'
            alternate.write_text(json.dumps(data))
            with self.assertRaisesRegex(RuntimeError, 'ambiguous'):
                resolve_aot_toolchain(root, 'win-x64')

    def test_shared_aot_target_restores_exact_engine_compiler_environment(self):
        dotnet = shutil.which('dotnet')
        if not dotnet:
            self.skipTest('Installed dotnet MSBuild required')
        shared = Path(__file__).resolve().parents[2] / 'managed/AetherCore.Interop.Browser/AetherCore.SplitAot.targets'
        with tempfile.TemporaryDirectory(prefix='Aot phases ') as directory:
            selected = resolve_aot_toolchain(self.make_aot_install(directory, 'win-x64'), 'win-x64')
            fixture = Path(directory) / 'Phases.proj'
            receipt = Path(directory) / 'aot-stage.txt'
            obj = Path(directory) / 'Game.dll.o'
            obj.write_bytes(b'\0asm\x01\0\0\0')
            def xml(value): return escape(str(value))
            fixture.write_text(f'''<Project><PropertyGroup><RunAOTCompilation>true</RunAOTCompilation><AetherWebAot>true</AetherWebAot>
              <AetherAotToolsPath>{xml(selected['tools'])}/</AetherAotToolsPath><AetherAotCachePath>{xml(selected['cache'])}</AetherAotCachePath><AetherAotNodePath>{xml(selected['node'])}</AetherAotNodePath>
              <AetherAotReceipt>{xml(receipt)}</AetherAotReceipt>
              <AetherAotReceipt>{xml(receipt)}</AetherAotReceipt><WasmClang>engine/compiler</WasmClang></PropertyGroup><ItemGroup><WasmToolchainEnvVars Include="EM_CONFIG=engine/config"/><WasmToolchainEnvVars Include="PATH=engine%3Boriginal"/><_BitcodeFile Include="Game.dll.bc"><ObjectFile>{xml(obj)}</ObjectFile></_BitcodeFile></ItemGroup>
              <Import Project="{xml(shared)}"/>
              <Target Name="_WasmAotCompileApp"><Error Condition="'$(_WasmLLVMPathForAOT)' != '$(AetherAotToolsPath)bin/'" Text="Wrong AOT producer"/></Target>
              <Target Name="_WasmCompileAssemblyBitCodeFilesForAOT"><Error Condition="'$(WasmClang)' != '$(AetherAotToolsPath)emscripten/emcc'" Text="Wrong bitcode compiler"/>
                <Error Condition="!@(WasmToolchainEnvVars->AnyHaveMetadataValue('Identity', 'EM_CONFIG=$(AetherAotToolsPath)emscripten/.emscripten'))" Text="Wrong bitcode config"/></Target>
              <Target Name="_BrowserWasmLinkDotNet"/><ItemGroup><_WasmNativeFileForLinking Include="{xml(obj)}"/></ItemGroup>
              <Target Name="Exercise" DependsOnTargets="_WasmAotCompileApp;_WasmCompileAssemblyBitCodeFilesForAOT;_BrowserWasmLinkDotNet"><Error Condition="'$(WasmClang)' != 'engine/compiler'" Text="Engine compiler leaked"/>
                <WriteLinesToFile File="{xml(Path(directory)/'restored.txt')}" Lines="@(WasmToolchainEnvVars)" Overwrite="true"/></Target></Project>''')
            result = subprocess.run([dotnet, 'msbuild', str(fixture), '-t:Exercise', '-nologo', '-v:q'], capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertEqual((Path(directory)/'restored.txt').read_text().splitlines(), ['EM_CONFIG=engine/config', 'PATH=engine;original'])
            self.assertEqual(validate_aot_receipt(receipt)['objectCount'], 1)

    def test_aot_reporting_requires_actual_stage_receipt_and_wasm_objects(self):
        with tempfile.TemporaryDirectory() as directory:
            receipt = Path(directory) / 'receipt.txt'
            obj = Path(directory) / 'Game.dll.o'
            obj.write_bytes(b'\0asm\x01\0\0\0')
            with self.assertRaisesRegex(RuntimeError, 'stage receipt'):
                validate_aot_receipt(receipt)
            receipt.write_text('producer\nbitcode\n')
            with self.assertRaisesRegex(RuntimeError, 'stage receipt'):
                validate_aot_receipt(receipt)
            receipt.write_text('producer\nbitcode\nrestored\nlink\n')
            Path(str(receipt)+'.objects').write_text(str(obj)+'\n')
            Path(str(receipt)+'.link').write_text(str(obj)+'\n')
            self.assertEqual(validate_aot_receipt(receipt)['objectCount'], 1)
            obj.write_bytes(b'interpreter assembly')
            with self.assertRaisesRegex(RuntimeError, 'Wasm object'):
                validate_aot_receipt(receipt)

    def test_aot_invokes_and_reports_real_host_tool_versions(self):
        with tempfile.TemporaryDirectory() as directory:
            selected = resolve_aot_toolchain(self.make_aot_install(directory, 'linux-x64'), 'linux-x64')
            outputs = ['clang version 19.1.0\n', 'Mono JIT compiler version 10.0.9.0\n', 'v18.20.0\n']
            with mock.patch('dotnet_wasm.subprocess.run', side_effect=[SimpleNamespace(returncode=0, stdout=value) for value in outputs]) as run:
                versions = validate_aot_tools(selected)
            self.assertEqual(run.call_count, 3)
            self.assertEqual(Path(run.call_args_list[0].args[0][0]), Path(selected['tools']) / 'bin/clang')
            self.assertEqual(run.call_args_list[0].args[0][1], '--version')
            self.assertEqual(versions['node'], 'v18.20.0')
            with mock.patch('dotnet_wasm.subprocess.run', side_effect=OSError('wrong executable format')):
                with self.assertRaisesRegex(RuntimeError, 'cannot run on host linux-x64'):
                    validate_aot_tools(selected)
            with mock.patch('dotnet_wasm.subprocess.run', side_effect=[SimpleNamespace(returncode=0, stdout=value.replace('19.1', '24.1')) for value in outputs]):
                with self.assertRaisesRegex(RuntimeError, 'Clang 19'):
                    validate_aot_tools(selected)

    def test_candidate_arguments_do_not_replace_engine_native_linker_paths(self):
        selected = dict(tools='/stock tools', cache='/stock cache', node='/stock node')
        arguments = aot_arguments(selected)
        self.assertIn('-p:AetherAotToolsPath=/stock tools/', arguments)
        self.assertIn('-p:RunAOTCompilation=true', arguments)
        self.assertFalse(any('EmscriptenSdkToolsPath=' in value or 'WasmClang=' in value for value in arguments))

    def test_browser_host_links_shared_mesh_renderer_exports(self):
        root = Path(__file__).resolve().parents[2]
        source = (root / 'src/app/CMakeLists.txt').read_text(encoding='utf-8')
        target = source.split('add_library(WebManagedRuntime STATIC', 1)[1].split('${_managed_sources})', 1)[0]
        self.assertIn('scripting/interop/MeshRendererExports.cpp', target)
        # EntityScript itself reads components, so without these no C# game links.
        self.assertIn('scripting/interop/ComponentExports.cpp', target)

    def test_browser_host_exposes_tested_hierarchy_exports(self):
        root = Path(__file__).resolve().parents[2]
        source = (root / 'src/app/web/BrowserManaged.cpp').read_text(encoding='utf-8')
        self.assertIn('#include "BrowserEntityExports.inc"', source.split('extern "C"', 1)[1])

    def test_missing_pinned_sdk_is_actionable_and_does_not_install(self):
        with tempfile.TemporaryDirectory() as directory:
            with self.assertRaisesRegex(RuntimeError, '10.0.303'):
                installed_environment(Path(directory), Path(directory) / 'scratch')

    def test_engine_link_uses_measured_runtime_contract(self):
        arguments = engine_arguments(Path('/sdk'), Path('/engine/mono-compat.js'))
        text = ' '.join(arguments)
        self.assertIn('ASSERTIONS=2', text)
        self.assertIn('DEFAULT_TO_CXX=1', text)
        self.assertIn('WasmEnableExceptionHandling=false', text)
        self.assertIn('WasmCachePath=', text)


if __name__ == '__main__':
    unittest.main()
