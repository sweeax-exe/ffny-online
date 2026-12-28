"""What the Mac setup decides in Python: Apple's build tools, the folder rules, the old names. No Mac needed."""
import importlib.util
import json
import subprocess
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[2]
spec = importlib.util.spec_from_file_location('mac_setup_engine', ROOT / 'setup/engine.py')
engine = importlib.util.module_from_spec(spec)
spec.loader.exec_module(engine)


def answers(tmp_path, path_code=0, compiler='usr/bin/clang', build=(0, '')):
    """A Mac with (or without) tools: xcode-select -p names tmp_path, xcrun clang answers `build`."""
    calls = []
    if compiler:
        (tmp_path / compiler).parent.mkdir(parents=True, exist_ok=True)
        (tmp_path / compiler).write_bytes(b'')

    def run(argv, **_):
        calls.append(argv)
        if argv[0].endswith('xcode-select'):
            return subprocess.CompletedProcess(argv, path_code, str(tmp_path) + '\n' if not path_code else '', '')
        return subprocess.CompletedProcess(argv, build[0], '', build[1])
    return run, calls


def test_apple_tools_are_ready_only_when_a_program_builds(tmp_path):
    run, calls = answers(tmp_path)
    assert engine.mac_tools_state(run)[0] == 'ready'
    assert calls[1][:4] == ['/usr/bin/xcrun', '--sdk', 'macosx', 'clang'] and calls[1][-1].endswith('check.c')
    run, _ = answers(tmp_path, build=(1, "fatal error: 'stdio.h' file not found"))
    state, detail = engine.mac_tools_state(run)
    assert state == 'broken' and 'stdio.h' in detail
    run, _ = answers(tmp_path, build=(69, 'You have not agreed to the Xcode license agreements.'))
    assert engine.mac_tools_state(run)[0] == 'license'


def test_apple_tools_from_xcode_count_too(tmp_path):
    run, _ = answers(tmp_path, compiler='Toolchains/XcodeDefault.xctoolchain/usr/bin/clang')
    assert engine.mac_tools_state(run)[0] == 'ready'


@pytest.mark.parametrize('kwargs', [dict(path_code=2), dict(compiler=None)])
def test_without_a_compiler_nothing_is_started_that_opens_apples_window(tmp_path, kwargs):
    """xcode-select may name a folder whose compiler is gone or not there yet; clang and xcrun would then open a window."""
    run, calls = answers(tmp_path, **kwargs)
    assert engine.mac_tools_state(run)[0] == 'missing'
    assert [c[0] for c in calls] == ['/usr/bin/xcode-select']


@pytest.mark.parametrize('code,words,expected', [
    (0, 'xcode-select: note: install requested for command line developer tools', 'opened'),
    (1, 'xcode-select: error: command line tools are already installed, use "Software Update" to install updates', 'already'),
    (0, 'xcode-select: note: Command line tools are already installed.', 'already'),
    (1, 'xcode-select: error: something else', 'failed')])
def test_apples_answer_to_the_button(code, words, expected):
    assert engine.mac_tools_install(lambda argv, **k: subprocess.CompletedProcess(argv, code, '', words))[0] == expected


def test_the_button_survives_a_tool_that_does_not_start():
    def run(argv, **_):
        raise OSError('no such file')
    assert engine.mac_tools_install(run) == ('failed', 'no such file')
    assert engine.mac_tools_state(run)[0] == 'missing'


@pytest.mark.parametrize('state,asked,window,step', [
    ('ready', 'none', 'none', 'ready'), ('ready', 'already', 'none', 'ready'), ('ready', 'opened', 'open', 'ready'),
    ('missing', 'none', 'none', 'missing'),
    ('missing', 'opened', 'none', 'waiting'),           # Apple's window is not up yet, or not seen
    ('missing', 'opened', 'open', 'waiting'),
    ('missing', 'opened', 'closed', 'closed'),          # the player cancelled it, or it failed without internet
    ('broken', 'opened', 'open', 'waiting'),            # half there while Apple installs
    ('missing', 'already', 'none', 'broken'),           # Apple says they are there, and they are not
    ('broken', 'already', 'none', 'broken'), ('broken', 'none', 'none', 'broken'),
    ('license', 'none', 'none', 'license'), ('license', 'already', 'closed', 'license'),
    ('missing', 'failed', 'none', 'failed')])
def test_the_step_the_wizard_shows(state, asked, window, step):
    assert engine.mac_tools_step(state, asked, window) == step


def test_the_wizard_asks_through_the_engine(tmp_path, monkeypatch):
    out = tmp_path / 'answer.json'
    monkeypatch.setattr(engine, 'mac_tools_state', lambda: ('missing', ''))
    monkeypatch.setattr(engine, 'mac_tools_install', lambda: ('opened', 'install requested'))
    base = ['--payload', str(tmp_path), '--out', str(out)]
    assert engine.main([*base, '--tools', 'check']) == 0
    assert json.loads(out.read_text())['step'] == 'missing'
    assert engine.main([*base, '--tools', 'install']) == 0
    answer = json.loads(out.read_text())
    assert (answer['asked'], answer['step']) == ('opened', 'waiting')
    assert engine.main([*base, '--tools', 'check', '--tools-asked', 'opened', '--tools-window', 'closed']) == 0
    assert json.loads(out.read_text())['step'] == 'closed'


def test_mac_folder_rules():
    tmp_path = Path('/Users/tester')         # pytest's own folder is in /tmp on Linux, which the rules refuse
    problem = lambda folder: engine.mac_folder_problem(folder, tmp_path)
    assert problem(tmp_path / 'Games/FFNY Online') is None
    assert problem(Path('/Users/Shared/FFNY Online')) is None and problem(Path('/Volumes/Stick/FFNY Online')) is None
    assert problem(tmp_path / engine.OLD_MAC_FOLDER) is None
    for cloud in ('Library/Mobile Documents/com~apple~CloudDocs/Games', 'Library/CloudStorage/Dropbox', 'Documents/FFNY', 'Desktop'):
        assert 'cloud' in problem(tmp_path / cloud).casefold(), cloud
    for system in (Path('/Applications/FFNY Online'), Path('/Library/x'), Path('/Volumes'), tmp_path, tmp_path / 'Library/Games'):
        assert problem(system) == 'This is a macOS or system folder', system


def test_mac_plan_says_mac_things(tmp_path, monkeypatch):
    monkeypatch.setattr(engine, 'IS_MACOS', True)
    monkeypatch.setattr(engine, 'IS_LINUX', False)
    monkeypatch.setattr(engine, 'IS_WINDOWS', False)
    monkeypatch.setattr(engine, 'drive_free', lambda path: 500 * 1024**3)
    monkeypatch.setattr(engine, 'suggest_folder', lambda needed: tmp_path / 'Suggested')
    monkeypatch.setattr(engine, 'path_problem', lambda folder: None)
    monkeypatch.setattr(engine, 'mac_folder_problem', lambda folder: None)
    monkeypatch.setattr(engine, 'mac_filesystem', lambda path: 'apfs')
    plan = engine.plan_folder(tmp_path / 'Games/FFNY Online')
    assert plan['ok'] and 'iCloud' in next(c['text'] for c in plan['checks'] if c['id'] == 'place')
    monkeypatch.setattr(engine, 'mac_filesystem', lambda path: 'exfat')
    monkeypatch.setattr(engine, 'drive_free', lambda path: 1024**3)
    plan = engine.plan_folder(tmp_path / 'Games/FFNY Online')
    texts = {c['id']: c['text'] for c in plan['checks'] if not c['ok']}
    assert 'not formatted for the Mac' in texts['drive'] and 'your Mac' in texts['space']
    assert 'OneDrive' not in json.dumps(plan) and 'NTFS' not in json.dumps(plan)


def test_mac_filesystem_reads_mount(tmp_path, monkeypatch):
    lists = {'/bin/df': 'Filesystem 512-blocks Used Available Capacity Mounted on\n/dev/disk4s1 1 1 1 1% /Volumes/My Stick\n',
             '/sbin/mount': '/dev/disk3s1 on / (apfs, sealed, local)\n/dev/disk4s1 on /Volumes/My Stick (exfat, local, nodev)\n'}
    monkeypatch.setattr(engine.subprocess, 'run', lambda argv, **k: subprocess.CompletedProcess(argv, 0, lists[argv[0]], ''))
    assert engine.mac_filesystem(tmp_path) == 'exfat'


def test_the_old_names_go_with_the_update(tmp_path):
    root = tmp_path / 'app'
    old_app, foreign = tmp_path / 'Applications/Def Jam Recompiled.app', tmp_path / 'other/Def Jam Recompiled.app'
    for bundle, owner in ((old_app, root), (foreign, tmp_path / 'elsewhere')):
        (bundle / 'Contents/Resources').mkdir(parents=True)
        (bundle / 'Contents/Resources/install-root.txt').write_text(str(owner), encoding='utf-8')
    (root / engine.OLD_LAUNCHER_BUNDLE).mkdir(parents=True)
    alias = tmp_path / 'Def Jam Recompiled'
    alias.write_bytes(b'alias')
    keep = tmp_path / 'notes.txt'
    keep.write_bytes(b'mine')
    setup = engine.Engine.__new__(engine.Engine)
    setup.install = root
    setup.remove_old_launcher(json.dumps({'shortcuts': [str(old_app), str(foreign), str(alias), str(keep)]}).encode())
    assert not old_app.exists() and not alias.exists() and not (root / engine.OLD_LAUNCHER_BUNDLE).exists()
    assert foreign.exists() and keep.exists()
    setup.remove_old_launcher(None)


def test_the_mac_gets_the_online_menu_and_the_online_build(monkeypatch):
    setup = engine.Engine.__new__(engine.Engine)
    setup.data, setup.source, setup.python = Path('/data'), Path('/source'), 'python3'
    ran = []
    monkeypatch.setattr(engine, 'IS_MACOS', True)
    monkeypatch.setattr(engine, 'IS_WINDOWS', False)
    monkeypatch.setattr(engine, 'IS_LINUX', False)
    setup.run = lambda argv, **k: ran.append(Path(argv[1]).name)
    setup.prepare_online()
    assert ran == ['apt-patch.py', 'online-art.py']
    text = Path(engine.__file__).read_text(encoding='utf-8')
    assert "'-DDEFJAM_ONLINE_POSIX=ON'" in text and 'DEFJAM_ONLINE_POSIX=OFF' not in text
