"""CMake-owned C# browser build using the qualified, existing .NET/engine toolchains."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import time
import uuid

ROOT = Path(__file__).resolve().parents[2]


def aot_enabled(environment):
    value = environment.get('AETHER_WEB_MANAGED_AOT', '0')
    if value not in ('0', '1'):
        raise RuntimeError('WEB_MANAGED_TOOLCHAIN: AETHER_WEB_MANAGED_AOT must be 0 or 1')
    return value == '1'


def _installed_manifest(dotnet_root, name):
    paths = sorted((dotnet_root / 'sdk-manifests').glob('*/microsoft.net.workload.' + name + '.current/10.0.109/WorkloadManifest.json'))
    if not paths:
        raise RuntimeError('WEB_MANAGED_TOOLCHAIN: installed manifest 10.0.109 is missing: ' + name)
    documents = [json.loads(path.read_text(encoding='utf-8-sig')) for path in paths]
    if any(document != documents[0] for document in documents[1:]):
        raise RuntimeError('WEB_MANAGED_TOOLCHAIN: ambiguous installed manifest 10.0.109: ' + name)
    return documents[0]


def resolve_aot_toolchain(dotnet_root, host=None):
    if host is None:
        executable = dotnet_root / ('dotnet.exe' if os.name == 'nt' else 'dotnet')
        result = subprocess.run([str(executable), '--info'], capture_output=True, text=True, timeout=10)
        matches = re.findall(r'^\s*RID:\s*(\S+)\s*$', result.stdout, re.MULTILINE)
        if result.returncode or len(set(matches)) != 1:
            raise RuntimeError('WEB_MANAGED_TOOLCHAIN: cannot resolve actual dotnet host RID')
        host = matches[0]
    emscripten = _installed_manifest(dotnet_root, 'emscripten')
    mono = _installed_manifest(dotnet_root, 'mono.toolchain')

    def pack(manifest, name):
        item = manifest.get('packs', {}).get(name, {})
        alias = item.get('alias-to', {}).get(host)
        if not alias or item.get('version') != '10.0.9' or '/' in alias or '\\' in alias or '..' in alias:
            raise RuntimeError('WEB_MANAGED_TOOLCHAIN: no pinned 10.0.9 pack for host ' + host + ': ' + name)
        return dotnet_root / 'packs' / alias / '10.0.9'

    tools = pack(emscripten, 'Microsoft.NET.Runtime.Emscripten.Sdk.net10') / 'tools'
    cache = pack(emscripten, 'Microsoft.NET.Runtime.Emscripten.Cache.net10') / 'tools/emscripten/cache'
    suffix = '.exe' if host.startswith('win-') else ''
    node = pack(emscripten, 'Microsoft.NET.Runtime.Emscripten.Node.net10') / ('tools/bin/node' + suffix)
    mono_aot = pack(mono, 'Microsoft.NETCore.App.Runtime.AOT.Cross.net10.browser-wasm') / ('tools/mono-aot-cross' + suffix)
    required = [tools / ('bin/clang' + suffix), node, mono_aot,
                tools / 'emscripten/.emscripten', tools / ('emscripten/emcc.bat' if suffix else 'emscripten/emcc')]
    for path in required:
        if not path.is_file():
            raise RuntimeError('WEB_MANAGED_TOOLCHAIN: install the pinned matching host tool explicitly: ' + str(path))
    version_file = tools / 'emscripten/emscripten-version.txt'
    if not version_file.is_file() or version_file.read_text().strip().strip('"') != '3.1.56':
        raise RuntimeError('WEB_MANAGED_TOOLCHAIN: split AOT requires installed Emscripten 3.1.56')
    if not (cache / 'sysroot').is_dir():
        raise RuntimeError('WEB_MANAGED_TOOLCHAIN: install the matching frozen Emscripten 3.1.56 cache pack explicitly')
    return dict(host=host, emscripten='3.1.56', tools=tools.as_posix(), cache=cache.as_posix(),
                node=node.as_posix(), monoAot=mono_aot.as_posix())


def validate_aot_receipt(receipt, required_assemblies=()):
    if not receipt.is_file() or receipt.read_text(encoding='utf-8-sig').splitlines() != ['producer', 'bitcode', 'restored', 'link']:
        raise RuntimeError('WEB_MANAGED_BUILD: missing or incomplete split AOT stage receipt')
    object_list = Path(str(receipt) + '.objects')
    link_list = Path(str(receipt) + '.link')
    if not object_list.is_file() or not link_list.is_file():
        raise RuntimeError('WEB_MANAGED_BUILD: missing split AOT object/link inventory')
    objects = [Path(line).resolve() for line in object_list.read_text(encoding='utf-8-sig').splitlines() if line.strip()]
    linked = {Path(line).resolve() for line in link_list.read_text(encoding='utf-8-sig').splitlines() if line.strip()}
    if not objects or len(objects) != len(set(objects)) or not set(objects).issubset(linked):
        raise RuntimeError('WEB_MANAGED_BUILD: split AOT objects are empty, duplicated or absent from engine link')
    evidence = {}
    for path in objects:
        if not path.is_file() or path.read_bytes()[:4] != b'\0asm':
            raise RuntimeError('WEB_MANAGED_BUILD: split AOT output is not a Wasm object: ' + str(path))
        evidence[path.name] = hashlib.sha256(path.read_bytes()).hexdigest()
    if any(name not in evidence for name in required_assemblies):
        raise RuntimeError('WEB_MANAGED_BUILD: host, SDK or gameplay assembly was not AOT compiled')
    return dict(objectCount=len(objects), objects=evidence, receiptSha256=hashlib.sha256(receipt.read_bytes()).hexdigest())


def managed_report(native_module, imports, aot_toolchain, aot_evidence=None):
    if aot_toolchain and not aot_evidence:
        raise RuntimeError('WEB_MANAGED_BUILD: AOT reporting requires a validated stage receipt')
    report = dict(schemaVersion=1, status='passed', language='csharp', mode='split-aot-candidate' if aot_toolchain else 'trimmed-interpreter',
                  sdk='10.0.303', runtime='10.0.9', manifest='10.0.109', emscripten='6.0.12',
                  nativeModule=native_module, imports=imports, sharedMemory=False)
    if aot_toolchain:
        report['aotToolchain'] = aot_toolchain
        report['aotEvidence'] = aot_evidence
    return report


def aot_arguments(toolchain, receipt=None):
    return ['-p:AetherWebAot=true', '-p:RunAOTCompilation=true',
            '-p:AetherAotToolsPath=' + toolchain['tools'] + '/',
            '-p:AetherAotCachePath=' + toolchain['cache'], '-p:AetherAotNodePath=' + toolchain['node']] + (['-p:AetherAotReceipt=' + str(receipt)] if receipt else [])


def validate_aot_tools(toolchain):
    suffix = '.exe' if toolchain['host'].startswith('win-') else ''
    commands = {'clang': Path(toolchain['tools']) / ('bin/clang' + suffix),
                'mono': Path(toolchain['monoAot']), 'node': Path(toolchain['node'])}
    versions = {}
    for name, path in commands.items():
        try:
            result = subprocess.run([str(path), '--version'], capture_output=True, text=True, timeout=10)
        except (OSError, subprocess.TimeoutExpired) as error:
            raise RuntimeError('WEB_MANAGED_TOOLCHAIN: installed tool cannot run on host ' + toolchain['host'] + ': ' + str(path)) from error
        if result.returncode != 0 or not result.stdout.strip():
            raise RuntimeError('WEB_MANAGED_TOOLCHAIN: installed tool version check failed: ' + str(path))
        versions[name] = result.stdout.splitlines()[0]
    if not re.search(r'clang version 19\.', versions['clang']) or '10.0.9' not in versions['mono']:
        raise RuntimeError('WEB_MANAGED_TOOLCHAIN: split AOT requires matching Mono 10.0.9 and workload Clang 19')
    return versions


def installed_environment(dotnet_root, scratch):
    if not (dotnet_root / 'sdk/10.0.303').is_dir():
        raise RuntimeError('WEB_MANAGED_TOOLCHAIN: install .NET SDK 10.0.303 explicitly')
    for pack in ('Microsoft.NETCore.App.Runtime.Mono.browser-wasm', 'Microsoft.NET.Runtime.WebAssembly.Sdk'):
        if not (dotnet_root / 'packs' / pack / '10.0.9').is_dir():
            raise RuntimeError('WEB_MANAGED_TOOLCHAIN: install the matching Wasm workload/10.0.9 packs explicitly')
    overlay = scratch / 'manifests'
    for name in ('microsoft.net.workload.mono.toolchain.current', 'microsoft.net.workload.emscripten.current'):
        candidates = sorted((dotnet_root / 'sdk-manifests').glob('*/' + name + '/10.0.109'))
        if not candidates:
            raise RuntimeError('WEB_MANAGED_TOOLCHAIN: installed manifest 10.0.109 is missing: ' + name)
        shutil.copytree(candidates[-1], overlay / '10.0.300' / name / '10.0.109', dirs_exist_ok=True)
    return dict(DOTNETSDK_WORKLOAD_MANIFEST_ROOTS=str(overlay))


def engine_arguments(sdk, compat):
    stamp = hashlib.sha256(compat.read_bytes()).hexdigest()[:16] if compat.is_file() else 'missing'
    return [
        '-p:EmscriptenSdkToolsPath=' + (sdk / 'upstream').as_posix() + '/',
        '-p:EmscriptenUpstreamEmscriptenPath=' + (sdk / 'upstream/emscripten').as_posix() + '/',
        '-p:EmscriptenUpstreamBinPath=' + (sdk / 'upstream/bin').as_posix() + '/',
        '-p:WasmCachePath=' + (sdk / 'upstream/emscripten/cache').as_posix(),
        '-p:EmccExtraLDFlags=-sDEFAULT_TO_CXX=1 -fexceptions -g0 --use-port=emdawnwebgpu -sFETCH=1 -sASSERTIONS=2 -sSTACK_SIZE=1048576 -lwebsocket.js --pre-js "' + compat.as_posix() + '" -DAETHER_COMPAT_' + stamp,
        '-p:WasmEnableExceptionHandling=false', '-p:WasmNativeStrip=false']


def publish(project, build):
    from gameplay_jobs import _OwnedProcess
    dotnet = shutil.which('dotnet')
    if not dotnet:
        raise RuntimeError('WEB_MANAGED_TOOLCHAIN: dotnet is missing')
    sdk = Path(os.environ.get('EMSDK', ROOT / '.temp/toolchains/emsdk-main')).resolve()
    use_aot = aot_enabled(os.environ)
    scratch = build / 'managed'
    if use_aot:
        scratch = scratch / 'split-aot-candidate'
    scratch.mkdir(parents=True, exist_ok=True)
    dotnet_root = Path(dotnet).resolve().parent
    aot_toolchain = resolve_aot_toolchain(dotnet_root) if use_aot else None
    if aot_toolchain:
        aot_toolchain['versions'] = validate_aot_tools(aot_toolchain)
    os.environ.update(installed_environment(dotnet_root, scratch))
    os.environ.update(EMSDK=str(sdk), EM_CONFIG=str(sdk / '.emscripten'))
    output = scratch / ('publish-' + uuid.uuid4().hex)
    compat = ROOT / 'tools/experiments/csharp-webgpu/emscripten6-compat.js'
    command = [dotnet, 'publish', ROOT / 'managed/AetherCore.Interop.Browser/AetherCore.Interop.Browser.csproj',
               '-c', 'Release', '-o', output, '-p:ArtifactsPath=' + str(scratch / 'artifacts'),
               '-p:AetherBrowser=true', '-p:AetherGameProject=' + str(project),
               '-p:AetherManagedLibraries=' + str(build / 'web-managed-libraries.txt')] + engine_arguments(sdk, compat)
    if aot_toolchain:
        receipt = scratch / ('aot-stages-' + uuid.uuid4().hex + '.txt')
        command += aot_arguments(aot_toolchain, receipt)
    log = build / 'managed-publish.log'
    with log.open('wb') as stream:
        worker = _OwnedProcess([str(value) for value in command], ROOT / 'managed/AetherCore.Interop.Browser', stream)
        try:
            deadline = time.monotonic() + 300
            while worker.poll() is None:
                if time.monotonic() >= deadline:
                    raise TimeoutError('C# browser build exceeded 300 seconds')
                time.sleep(.03)
            if worker.poll() != 0:
                raise RuntimeError('WEB_MANAGED_BUILD: inspect ' + str(log))
        finally:
            worker.close()
    aot_evidence = validate_aot_receipt(receipt, ('AetherCore.Interop.dll.o', 'AetherCore.dll.o', 'AetherGame.dll.o')) if aot_toolchain else None
    web = build / 'web'
    framework = web / '_framework'
    if framework.exists():
        if framework.is_symlink() or framework.resolve().parent != web.resolve():
            raise RuntimeError('Managed output directory escapes the build tree')
        shutil.rmtree(framework)
    for source in (output / 'wwwroot').rglob('*'):
        if source.is_file() and source.suffix not in ('.br', '.gz'):
            target = web / source.relative_to(output / 'wwwroot')
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(source, target)
    post = tuple('post-'+name for name in ('bloom', 'fxaa', 'tonemap', 'gtao_main', 'gtao_denoise', 'ssr', 'ssr_composite', 'dof', 'volumetric_fog', 'volumetric_composite'))
    for shader in ('sprite', 'mesh', 'tiled_light_cull', 'hdr', 'light2d', 'occluder2d', 'billboard', 'ui_shapes_web', 'exposure')+post:
        shutil.copy2(build / ('web-assets/' + shader + '.wgsl'), web / (shader + '.wgsl'))
    sys.path.insert(0, str(ROOT / 'tools/web-runtime'))
    import audit
    native = list(framework.glob('dotnet.native.*.wasm'))
    if len(native) != 1:
        raise RuntimeError('Expected exactly one managed native Wasm module')
    imports = audit.wasm_imports(native[0].read_bytes())
    audit.audit_imports(imports)
    report = managed_report(native[0].relative_to(web).as_posix(), imports, aot_toolchain, aot_evidence)
    (build / 'web-managed-build.json').write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8', newline='\r\n')
    print('Managed Wasm build and native-import/shared-memory audit passed')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--project', type=Path, required=True)
    parser.add_argument('--build', type=Path, required=True)
    args = parser.parse_args()
    publish(args.project.resolve(), args.build.resolve())
