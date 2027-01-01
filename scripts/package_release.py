"""Turn a finished ci-windows-release build into the installer, portable zip and update packages.

Writes dist/. Uploads nothing: .github/workflows/release.yml does that, or vpk by hand.
"""
import hashlib
import json
from pathlib import Path
import re
import shutil
import subprocess

REPO = Path(__file__).resolve().parent.parent
BUILD = REPO / 'build/ci-windows-release'
STAGING = REPO / 'staging'
SYMBOLS = BUILD / 'symbols'
DIST = REPO / 'dist'
GITHUB = 'https://github.com/AlexMollard/AetherCore'
# Not "AetherCore": Velopack installs to %LocalAppData%/<id> and empties that folder on
# install and uninstall, and %LocalAppData%/AetherCore is where user settings live.
PACK_ID = 'AetherCoreEngine'


def run(*command):
    subprocess.run([str(part) for part in command], cwd=REPO, check=True)


def powershell(script, *args):
    run('pwsh', '-NoProfile', '-File', REPO / 'scripts' / script, *args)


def cache_value(text, name):
    match = re.search(rf'^{name}:\w+=(.*)$', text, re.M)
    if not match:
        raise SystemExit(f'{name} is missing from {BUILD / "CMakeCache.txt"}; configure the ci-windows-release preset first')
    return match.group(1).strip()


def bundled_runtime():
    """The newest installed .NET runtime of the major version the SDK pin asks for."""
    dotnet = shutil.which('dotnet')
    if not dotnet:
        raise SystemExit('dotnet is not on PATH')
    root = Path(dotnet).resolve().parent
    major = json.loads((REPO / 'global.json').read_text(encoding='utf-8'))['sdk']['version'].split('.')[0]
    versions = [path.name for path in (root / 'shared/Microsoft.NETCore.App').glob(f'{major}.*')
                if re.fullmatch(r'\d+\.\d+\.\d+', path.name)]
    if not versions:
        raise SystemExit(f'No .NET {major} runtime under {root}')
    return root, max(versions, key=lambda version: [int(part) for part in version.split('.')])


def main():
    cache = (BUILD / 'CMakeCache.txt').read_text(encoding='utf-8', errors='replace') if (BUILD / 'CMakeCache.txt').is_file() else ''
    version = cache_value(cache, 'CMAKE_PROJECT_VERSION')
    feed = cache_value(cache, 'AETHERCORE_UPDATE_URL')
    if feed != f'{GITHUB}/releases/latest/download':
        raise SystemExit(f'This build reads updates from {feed}; refusing to package it')

    for directory in (STAGING, SYMBOLS, DIST):
        shutil.rmtree(directory, ignore_errors=True)
        directory.mkdir(parents=True)

    run('cmake', '--install', BUILD, '--component', 'Runtime', '--prefix', STAGING)
    dotnet_root, runtime = bundled_runtime()
    powershell('Stage-DotnetRuntime.ps1', '-SourceRoot', dotnet_root, '-Version', runtime, '-PayloadDir', STAGING)
    powershell('Add-ManagedPackageNotices.ps1', '-PayloadDir', STAGING)

    # Never flatten managed AetherGame.pdb over the native runtime PDB.
    for name in ('Editor', 'Launcher', 'AetherGame'):
        shutil.copy2(BUILD / f'src/app/{name}.pdb', SYMBOLS)
    identity = ('python', 'scripts/Write-ReleaseIdentity.py', '--payload', STAGING, '--symbols', SYMBOLS, '--build-dir', BUILD)
    run(*identity, '--stage-only', '--report', STAGING / 'BUILD_PROVENANCE.json')
    powershell('Verify-Package.ps1', '-PayloadDir', STAGING, '-RequireBundledRuntime', '-RequireBuildProvenance')

    run('dotnet', 'tool', 'restore')
    # The previous release, when there is one, is what the delta update is made from.
    run('dotnet', 'vpk', 'download', 'github', '--repoUrl', GITHUB, '--outputDir', DIST)
    # Nothing may be excluded: the payload was verified and hashed as a whole above.
    run('dotnet', 'vpk', 'pack', '--packId', PACK_ID, '--packVersion', version, '--packDir', STAGING,
        '--mainExe', 'Launcher.exe', '--packTitle', 'AetherCore', '--packAuthors', 'AetherCore',
        '--icon', REPO / 'resources/branding/aethercore-app-icon.ico', '--shortcuts', 'StartMenuRoot',
        '--noDefaultExclude', '--exclude', '^$', '--outputDir', DIST)

    shutil.make_archive(str(DIST / 'AetherCore-symbols'), 'zip', SYMBOLS)
    run(*identity, '--artifacts', DIST, '--report', DIST / 'release-identity.json')
    sums = []
    for path in sorted(DIST.iterdir()):
        if path.suffix == '.nupkg' and f'-{version}-' not in path.name:
            continue  # the previous release, downloaded above
        with path.open('rb') as file:
            sums.append(f'{hashlib.file_digest(file, "sha256").hexdigest()}  {path.name}\n')
    (DIST / 'SHA256SUMS.txt').write_text(''.join(sums), encoding='utf-8')
    print(f'AetherCore {version} packaged in {DIST}')


if __name__ == '__main__':
    main()
