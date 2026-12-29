"""Online play on the Mac, as far as its sources say it (the parts that need a Mac run in CI's macOS job)."""
import plistlib
import re
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]


def read(path):
    return (ROOT / path).read_text(encoding='utf-8')


def test_the_microphone_has_its_sentence_in_the_program_and_in_the_app():
    game = plistlib.loads(read('cmake/macos-game-Info.plist.in').replace('@PROJECT_VERSION@', '1.0').encode())
    app = plistlib.loads(re.sub(r'__\w+__|@\w+@', '1', read('setup/macos/Launcher/Info.plist')).encode())
    for keys in (game, app):
        assert 'voice chat' in keys['NSMicrophoneUsageDescription']
    cmake = read('CMakeLists.txt')
    assert '__info_plist' in cmake and game['CFBundleIdentifier'] in cmake


def test_macos_is_asked_only_when_voice_opens_the_microphone():
    calls = [p.name for p in (ROOT / 'src').rglob('*') if p.suffix in ('.c', '.cpp', '.m', '.inc') and 'gen' not in p.parts
             and 'host_macos_microphone()' in p.read_text(encoding='utf-8', errors='replace')]
    assert calls == ['voice.c']
    body = read('src/hooks/voice.c').split('static int open_mic(', 1)[1].split('\n}', 1)[0]
    assert 'host_macos_microphone()' in body


def test_a_build_without_rollback_says_so_and_never_asks_for_a_restart():
    netplay, screen = read('src/hooks/netplay.c'), read('src/hooks/online_screen.cpp')
    assert '#define NETPLAY_RB_NOT_BUILT 4' in read('src/hooks/netplay.h')
    flags = netplay.split('static int room_rollback_flags(void)\n{', 1)[1].split('\n}', 1)[0]
    assert 'rollback_in_build()' in flags and 'NETPLAY_RB_NOT_BUILT' in flags
    assert 'NO ROLLBACK ON A MAC YET: THIS MATCH PLAYS IN LOCKSTEP' in screen


def test_only_the_mac_keeps_rollback_behind_a_switch_of_its_own():
    source = read('src/hooks/rollback.c')
    body = source.split('static int system_rolls_back(void)\n{', 1)[1].split('\n}', 1)[0]
    mac, others = body.split('#else')
    assert '#if defined(__APPLE__)' in mac and '"online", "rollback_mac", 0' in mac and 'static int on' in mac
    assert others.split('#endif')[0].strip() == 'return 1;'
    for name in ('static int server_mandates(void)', 'int rollback_enabled(void)', 'int rollback_in_build(void)\n{\n    const',
                 'int rollback_setting_idle(void)'):
        assert 'system_rolls_back()' in source.split(name, 1)[1].split('\n}', 1)[0], name
    setting = read('src/hooks/pc_settings.c').split('{ "online", "rollback_mac",', 1)[1].split('}', 1)[0]
    assert setting.startswith(' RECOMP_SETTING_BOOL, 0,') and 'RECOMP_SETTING_RESTART' in setting
