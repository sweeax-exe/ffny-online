"""scripts/publish-update.ps1 and the systems beside Windows (docs/updates.md): a plain release is the Windows one, the Linux
setup is asked for, and a system without a new setup keeps the build its players have."""
import json
import shutil
import subprocess

import pytest

from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SCRIPT = (ROOT / 'scripts/publish-update.ps1').read_text(encoding='utf-8').replace('\r\n', '\n')
WIN = {'build': 131, 'version': '0.13.0-remaster.131', 'notes': 'Say "hi"', 'setup': 'w.exe', 'sha256': 'a' * 64, 'size': 7}


def system(name, build=130, **change):
    return {f'{name}_build': build, f'{name}_version': f'v{build}', f'{name}_setup': f'{name}-{build}', f'{name}_sha256': 'b' * 64,
            f'{name}_size': 9, **change}


def kept(tmp_path, live, new_linux=False):
    shell = shutil.which('powershell') or shutil.which('pwsh')
    if not shell:
        pytest.skip('needs PowerShell')
    start = SCRIPT.index('function Get-OtherSystems(')
    function = SCRIPT[start:SCRIPT.index('\n}\n', start) + 3]
    (tmp_path / 'live.json').write_text(json.dumps(live), encoding='utf-8')
    run = tmp_path / 'run.ps1'
    run.write_text(function + f"$k = Get-OtherSystems (Get-Content '{tmp_path / 'live.json'}' -Raw) ${str(new_linux).lower()}\n"
                   "$m = [ordered]@{ build = 132 }\nforeach ($x in $k.Keys) { $m[$x] = $k[$x] }\n$m | ConvertTo-Json -Compress\n", encoding='utf-8')
    out = subprocess.run([shell, '-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', str(run)], capture_output=True, text=True, check=True)
    return json.loads(out.stdout)


def test_a_plain_release_is_the_windows_one(tmp_path):
    assert kept(tmp_path, WIN) == {'build': 132}            # today's live manifest: nothing is added
    assert '[switch]$Linux,' in SCRIPT and '$withLinux = [bool]$Linux\n' in SCRIPT and 'NoLinux' not in SCRIPT
    assert '$manifest = [ordered]@{ build = $build; version = $version; notes = $Notes; setup = $setupName; sha256 = $hash; size = $size }' in SCRIPT


def test_other_systems_keep_their_build(tmp_path):
    linux, mac = system('linux'), system('mac', 128)
    assert kept(tmp_path, {**WIN, **linux, **mac}) == {'build': 132, **linux, **mac}
    assert kept(tmp_path, {**WIN, **linux, **mac}, new_linux=True) == {'build': 132, **mac}
    # a build without all of its keys is not carried on
    assert kept(tmp_path, {**WIN, **system('linux', linux_sha256='')}) == {'build': 132}


def test_the_new_linux_setup_has_its_own_number():
    keys = SCRIPT[SCRIPT.index('if ($withLinux) {\n    # Not signed itself'):]
    keys = keys[:keys.index('\n}\n')]
    for key in ('linux_build = $build', 'linux_version = $version', 'linux_setup = ', 'linux_sha256 = ', 'linux_size = '):
        assert '$manifest.' + key in keys
