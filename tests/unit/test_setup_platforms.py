"""The choice of platform in the setup and the launcher's platform label (option FFNY_PLATFORMS): off by default, and
nothing of it in a build without it, until the Xbox and Linux versions work. The keyboard, the mouse and the window
fit are checked by the setup itself: DefJamSetup.exe --ui-smoke in a build with -DFFNY_PLATFORMS=ON."""
import re
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]


def read(path):
    return (ROOT / path).read_text(encoding='utf-8')


def without_switch(text):
    """The lines a build with FFNY_PLATFORMS=0 keeps (the switch's own #if blocks only)."""
    out, stack = [], []
    for line in text.splitlines():
        word = line.strip()
        if re.match(r'#\s*if', word):
            stack.append(['on' if word == '#if FFNY_PLATFORMS' else None, True])
            if stack[-1][0]:
                stack[-1][1] = False
                continue
        elif re.match(r'#\s*else', word) and stack and stack[-1][0]:
            stack[-1][1] = True
            continue
        elif re.match(r'#\s*endif', word) and stack:
            if stack.pop()[0]:
                continue
        if all(keep for _, keep in stack):
            out.append(line)
    return '\n'.join(out)


def test_the_switch_is_off_by_default():
    for path in ('CMakeLists.txt', 'setup/CMakeLists.txt'):
        assert re.search(r'option\(FFNY_PLATFORMS "[^"]*" OFF\)', read(path)), path


def test_without_the_switch_nothing_of_it_is_compiled():
    wizard, ui = without_switch(read('setup/wizard.cpp')), without_switch(read('src/hooks/pc_ui.cpp'))
    for word in ('#include "wizard_platforms.inc"', 'S_PLATFORM', 'P_XBOX', 'fitDpi', 'A_NEXT_PLATFORM'):
        assert word not in wizard, word
        assert word in read('setup/wizard.cpp'), word
    for word in ('platform_label', 'platform_icon', 'platform_badge'):
        assert word not in ui, word
        assert word in read('src/hooks/pc_ui.cpp'), word
    assert 'FFNY Online  \\xC2\\xB7  build %d' in ui
    assert 'play_h = 64, row_y = 578, legal_y = 648;' in ui        # the left column as it was


def test_a_platform_that_does_not_run_yet_is_not_ready():
    assert 'PLATFORM_READY[P_COUNT] = {true, false, false}' in read('setup/wizard_platforms.inc')


def test_the_texts_are_plain():
    for path in ('setup/wizard_platforms.inc', 'src/hooks/platform_label.h'):
        text = read(path)
        assert '\u2014' not in text and '\\u2014' not in text, path
        assert not re.search(r'playstation|\bps ?[345]\b|jailbreak|homebrew', text, re.I), path
