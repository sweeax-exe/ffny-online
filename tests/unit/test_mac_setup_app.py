"""The Mac setup's Swift sources against the engine they talk to, and their words. The app itself is compiled and drawn by
CI only (.github/workflows/ci.yml, "Game-free macOS setup"): these checks run everywhere."""
import importlib.util
import json
import plistlib
import re
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[2]
APP = ROOT / 'setup/macos/Setup'
SOURCES = {p.name: p.read_text(encoding='utf-8') for p in sorted(APP.glob('*.swift'))}
LAUNCHER = (ROOT / 'setup/macos/Launcher/main.swift').read_text(encoding='utf-8')
README = (ROOT / 'setup/macos/README-FIRST.txt').read_text(encoding='utf-8')
WIZARD, PAGES, CANVAS = SOURCES['Wizard.swift'], SOURCES['Pages.swift'], SOURCES['Canvas.swift']
ENGINE = (ROOT / 'setup/engine.py').read_text(encoding='utf-8')
spec = importlib.util.spec_from_file_location('mac_app_engine', ROOT / 'setup/engine.py')
engine = importlib.util.module_from_spec(spec)
spec.loader.exec_module(engine)


def split_swift(text):
    """(code without strings and comments, [string literals]); an interpolation's code stays code."""
    code, strings, i = [], [], 0

    def string(i):
        literal = []
        while text[i] != '"':
            if text.startswith('\\(', i):
                depth, i = 1, i + 2
                code.append('(')
                while depth:
                    if text[i] == '"':
                        i = string(i + 1)
                        continue
                    depth += {'(': 1, ')': -1}.get(text[i], 0)
                    code.append(text[i])
                    i += 1
                literal.append('#')
                continue
            if text[i] == '\\':
                escaped = re.match(r'\\u\{([0-9A-Fa-f]+)\}', text[i:])
                literal.append(chr(int(escaped[1], 16)) if escaped else {'n': '\n'}.get(text[i + 1], text[i + 1]))
                i += len(escaped[0]) if escaped else 2
                continue
            assert text[i] != '\n', 'unterminated string: ' + ''.join(literal)
            literal.append(text[i])
            i += 1
        strings.append(''.join(literal))
        code.append('""')
        return i + 1

    while i < len(text):
        if text.startswith('//', i):
            i = text.find('\n', i) if '\n' in text[i:] else len(text)
        elif text[i] == '"':
            i = string(i + 1)
        else:
            code.append(text[i])
            i += 1
    return ''.join(code), strings


CODE = {name: split_swift(text)[0] for name, text in {**SOURCES, 'Launcher': LAUNCHER}.items()}
WORDS = [s for name in ('Wizard.swift', 'Pages.swift', 'Session.swift') for s in split_swift(SOURCES[name])[1]]


@pytest.mark.parametrize('name', sorted(CODE))
def test_brackets_match(name):
    stack = []
    for line, text in enumerate(CODE[name].split('\n'), 1):
        for c in text:
            if c in '([{':
                stack.append((c, line))
            elif c in ')]}':
                assert stack and '([{'.index(stack[-1][0]) == ')]}'.index(c), (name, line, stack[-1:])
                stack.pop()
    assert not stack


def test_only_what_macos_11_has():
    """The deployment target is macOS 11; CI's compiler checks it for real, this catches the usual ones earlier."""
    newer = r'\bawait\b|import SwiftUI|NSApp\.activate\(\)|(?<!NS)AttributedString\(|#Preview|@Observable'
    for name, code in CODE.items():
        assert not re.search(newer, code), name
    for plist in ('Setup', 'Launcher'):
        info = plistlib.loads((ROOT / f'setup/macos/{plist}/Info.plist').read_bytes())
        assert info['LSMinimumSystemVersion'] == '11.0'
        assert 'vyanhursky' not in info['CFBundleIdentifier'] and info['CFBundleIconFile'] == 'ffny'
        assert info['CFBundleName'].startswith('FFNY Online')
    build = (ROOT / 'scripts/build-setup.sh').read_text(encoding='utf-8')
    assert build.count('-target arm64-apple-macos11.0') == 2


def test_every_engine_option_exists():
    known = set(re.findall(r"add_argument\('(--[a-z-]+)'", ENGINE))
    used = set(re.findall(r'"(--[a-z-]+)"', WIZARD + SOURCES['Session.swift']))
    assert {'--identify', '--find-games', '--plan-folder', '--tools', '--install-dir', '--hd-textures', '--out'} <= used
    assert used - {'--silent', '--noqtn'} <= known         # --noqtn is ditto's
    for value in re.findall(r'askTools\("(\w+)"\)', WIZARD):
        assert f"'{value}'" in re.search(r"'--tools', choices=\[([^\]]+)\]", ENGINE)[1]
    assert '"--operation", "update"' in WIZARD


def test_the_tools_step_has_words_for_every_answer():
    shown = set(re.findall(r'"(\w+)": ToolsText\(', PAGES))
    answers = {engine.mac_tools_step(state, asked, window)
               for state in ('ready', 'missing', 'license', 'broken')
               for asked in ('none', 'opened', 'already', 'failed') for window in ('none', 'open', 'closed')}
    assert shown == answers | {'checking'}
    assert 'let toolsCommand = "xcode-select --install"' in PAGES and 'press Install and then Agree' in PAGES.replace('Press', 'press')


def test_the_app_reads_what_the_engine_writes(tmp_path):
    stages = re.findall(r'Stage\(key: "(\w+)"', WIZARD)
    assert stages == list(engine.PROGRESS_STAGES)
    engine.write_stage(tmp_path / 'status', 4, 7, 'analysis', engine.STAGE_NAMES['analysis'])
    words = (tmp_path / 'status.stage').read_text(encoding='utf-8').split(' ')
    assert words[2] == 'analysis' and 'stage[2]' in WIZARD
    verdict = engine.game_verdict('ok', 'x.iso', size=1)
    for key in set(re.findall(r'answer\["(\w+)"\]', WIZARD.split('struct Pace')[0])) - {'name'}:
        assert key in verdict, key
    plan_source = ENGINE.split('def plan_folder', 1)[1].split('\ndef ', 1)[0]
    body = WIZARD.split('private func plan(', 1)[1].split('// MARK:', 1)[0]
    for key in set(re.findall(r'(?:answer|check)\["(\w+)"\]', body)) - {'error'}:
        assert f"'{key}'" in plan_source, key


def test_every_button_does_something():
    # NSPoint's several initialisers make the compiler give up on long lists of points.
    assert (PAGES + CANVAS).count('NSPoint(x:') == 1
    actions = re.search(r'enum Action: Equatable \{(.*?)\n\}', CANVAS, re.S)[1]
    names = {n for row in re.findall(r'case ([^\n]+)', actions) for n in re.split(r',\s*', row)}
    act = WIZARD.split('func act(', 1)[1].split('\n    }\n', 1)[0]
    handled = {n for row in re.findall(r'case ((?:\.\w+(?:, )?)+):', act) for n in re.findall(r'\.(\w+)', row)}
    assert handled == names
    for name in names:
        assert re.search(r'[( ]\.' + name + r'\b', PAGES), name
    samples = set(re.findall(r'"([\w-]+)"', re.search(r'static let samples = \[(.*?)\]', WIZARD, re.S)[1]))
    needed = set(re.findall(r'"([\w-]+)": \.', WIZARD.split('func uiSmoke', 1)[1]))
    assert needed <= samples


def test_the_names_agree():
    assert f'static let launcher = "{engine.LAUNCHER_BUNDLE}"' in WIZARD
    build = (ROOT / 'scripts/build-setup.sh').read_text(encoding='utf-8')
    checker = (ROOT / 'scripts/check-setup-assets.py').read_text(encoding='utf-8')
    releases = (ROOT / 'setup/releases.py').read_text(encoding='utf-8')
    workflow = (ROOT / '.github/workflows/ci.yml').read_text(encoding='utf-8')
    assert engine.LAUNCHER_BUNDLE in build and f'launcher/{engine.LAUNCHER_BUNDLE}/' in checker
    for text in (build, checker, releases, workflow):
        assert 'FFNY Online Setup.app' in text and 'Def Jam Setup.app' not in text
    assert "REPO = 'sweeax-exe/ffny-online'" in releases
    assert 'Setup/*.swift' in build and 'Anton-Regular.ttf' in build and 'OFL.txt' in build


def test_the_words_are_plain_and_true():
    for text in [*WORDS, *split_swift(LAUNCHER)[1], README]:
        assert '\u2014' not in text and 'Def Jam Recompiled' not in text and 'Def Jam Setup' not in text, text
        assert not re.search(r'\bWindows\b|\bPC\b|OneDrive|\bdump\b', re.sub(r'--dump|https://\S+', '', text)), text
    assert any('Online play on Mac is coming later' in w for w in WORDS) and 'Online play on Mac is coming later' in README
    for step in ('Open Anyway', 'Privacy & Security'):
        assert any(step in w for w in WORDS) and step in README
    # Apple's tools are explained in the app and in the note; the Terminal is only the last resort in the app.
    assert 'INSTALL APPLE TOOLS' in README and 'press Install, then Agree' in README and 'xcode-select' not in README
    platforms = json.loads((ROOT / 'setup/platforms.json').read_text(encoding='utf-8'))
    assert platforms['macos-arm64']['artifact'] == '.dmg'


def test_the_first_public_linux_version_is_offline_and_says_so():
    linux = ENGINE.split("overrides = [self.imgui_override(build_dir), *self.bundled_overrides()]", 1)[1].split('elif IS_WINDOWS:', 1)[0]
    assert "overrides.append('-DDEFJAM_ONLINE_POSIX=OFF')" in linux
    assert 'Online play on Linux is coming later.' in (ROOT / 'src/hooks/pc_ui.cpp').read_text(encoding='utf-8')
    window = (ROOT / 'src/app_linux/main.cpp').read_text(encoding='utf-8')
    assert 'Online play on Linux is coming later.' in window and 'Sign in with Discord' not in window


def test_the_launcher_shows_nothing_online_without_online_play():
    ui = (ROOT / 'src/hooks/pc_ui.cpp').read_text(encoding='utf-8')
    saves = (ROOT / 'src/hooks/pc_launcher_saves.inc').read_text(encoding='utf-8')
    assert 'static constexpr bool k_online_built = FFNY_ONLINE_BUILT;' in ui
    assert 'Online play on Mac is coming later.' in ui and "'-DDEFJAM_ONLINE_POSIX=OFF'" in ENGINE
    launcher = ui.split('static UiResult draw_launcher(', 1)[1].split('\nUiResult ui_draw(', 1)[0]
    # Each of these is on a line, or in a block, that asks first.
    guarded, inside, depth = [], False, 0
    for line in launcher.split('\n'):
        if inside:
            depth += line.count('{') - line.count('}')
        if 'k_online_built' in line and line.rstrip().endswith('{') and not inside:
            inside, depth = True, 1
        guarded.append((inside or 'k_online_built' in line, line))
        if inside and depth <= 0:
            inside = False
    for call in ('account_card(', 'studio_card(', 'content_sync_tick(', 'content_play_gate(', 'content_play_note(', 'name_dialog(',
                 'password_dialog(', 'content_dialog(', 'update_popup(', 'crash_popup(', 'run_end_question(', 'account_init(',
                 'pccloud::check(', 'cloud_start_prompt(', 'beta_files_check(', '"Content"'):
        lines = [(ok, line) for ok, line in guarded if call in line]
        assert lines and (all(ok for ok, _ in lines) or call == '"Content"' and lines[0][0]), call
    assert 'if (i == PAGE_ONLINE && !k_online_built) continue;' in ui
    assert 'i < (k_online_built ? 2 : 1)' in saves
