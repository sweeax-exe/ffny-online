"""Online with a controller only, as on a Steam Deck: the talk button (online.voice_pad), its hint in the rooms, Steam's
keyboard at the launcher's text fields (docs/netplay.md)."""
import re

from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SRC = ROOT / 'src'


def text(path):
    return (SRC / path).read_text(encoding='utf-8')


def test_voice_pad_values_are_the_same_everywhere():
    names = re.findall(r'"(\w+)"', re.search(r'k_voice_pad\[\] = \{([^}]*)\}', text('hooks/pc_settings.c')).group(1))
    enum = re.findall(r'VOICE_PAD_(\w+)', re.search(r'enum \{ (VOICE_PAD_OFF.*?)\};', text('hooks/voice.h'), re.S).group(1))
    assert names == ['off', 'back', 'left_stick', 'right_stick', 'dpad_up', 'dpad_down', 'auto'] == [e.lower() for e in enum]
    screen = text('hooks/online_screen.cpp')
    page = re.search(r'static const char \*const pads\[\] = \{([^}]*)\}', screen).group(1)
    assert len(re.findall(r'"[^"]+"', page)) == len(names) and f'+ {len(names)}) % {len(names)}' in screen
    # the raw button of each value, in the same order
    sources = re.search(r'sources\[\] = \{([^}]*)\}', text('hooks/voice.c'))
    assert [s.strip() for s in sources.group(1).split(',')] == [
        'INPUT_SRC_NONE', 'INPUT_SRC_BACK', 'INPUT_SRC_LEFT_STICK_CLICK', 'INPUT_SRC_RIGHT_STICK_CLICK',
        'INPUT_SRC_DPAD_UP', 'INPUT_SRC_DPAD_DOWN']


def test_auto_is_the_default_and_off_on_windows():
    assert 'RECOMP_SETTING_ENUM, VOICE_PAD_AUTO, 0, 0, k_voice_pad' in text('hooks/pc_settings.c')
    body = text('hooks/voice.c')
    body = body[body.index('int voice_no_keyboard(void)'):]
    assert 'return 0;' in body[body.index('#if defined(_WIN32)'):body.index('#else')]
    assert 'return voice_no_keyboard() ? VOICE_PAD_RIGHT_STICK : VOICE_PAD_OFF;' in body
    # push-to-talk asks for the resolved button, never the setting's number
    assert 'which = voice_pad_button()' in text('hooks/voice.c')


def test_the_rooms_say_how_to_talk():
    screen = text('hooks/online_screen.cpp')
    assert screen.count('talk_hint(dl, f, ') == 2        # the room page and the King of the Hill's


def test_the_chat_names_the_button_that_opens_it():
    chip = text('hooks/social_ui.inc')
    chip = chip[chip.index('void chat_chip('):]
    assert 'voice_no_keyboard() && !back_is_ptt() ? back_button_name() : "ENTER"' in chip[:900]


def test_steams_keyboard_only_at_a_text_field():
    launcher = text('hooks/pc_launcher_sdl.cpp')
    assert launcher.index('SDL_HINT_ENABLE_SCREEN_KEYBOARD, "0"') < launcher.index('SDL_StartTextInput(window)')
    assert 'steam_keyboard(ImGui::GetIO().WantTextInput);' in launcher
    assert 'SDL_HINT_ENABLE_SCREEN_KEYBOARD, "0"' in text('host_posix.c')
