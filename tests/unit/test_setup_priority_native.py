"""The build of a setup or an update runs below normal priority, down to the last compiler; the game does not."""
import os
from pathlib import Path
import shutil
import subprocess
import sys

import pytest

ROOT = Path(__file__).resolve().parents[2]
pytestmark = pytest.mark.skipif(os.name != 'nt', reason='Windows priority classes')
NORMAL, BELOW = 0x20, 0x4000

# The real bootstrap with its own entry point. Started as the payload's python.exe it writes its class to the file
# that FFNY_TEST_PRIORITY_OUT names.
DRIVER = r'''
#define PAYLOAD_SHA256 L""
#define wWinMain bootstrap_main
#include "main.cpp"
#undef wWinMain
#include <cstdio>
void extractZip(const uint8_t*, size_t, const fs::path&) {}
int wizardMain(HINSTANCE, const std::vector<std::wstring>&) { return 0; }
int wmain(int argc, wchar_t** argv) {
    std::wstring mode = argc > 1 ? argv[1] : L"";
    if (mode == L"engine") { payload = argv[2]; logPath = payload / L"log.txt"; return (int)wait(startEngine({})); }
    if (mode == L"game") return (int)wait(spawn(argv[2], {L"-B"}, {}));       // as launchInstalled does it
    FILE* f = _wfopen(_wgetenv(L"FFNY_TEST_PRIORITY_OUT"), L"w");
    if (!f) return 9;
    fprintf(f, "%lu", GetPriorityClass(GetCurrentProcess()));
    fclose(f);
    return 0;
}
'''


@pytest.fixture(scope='module')
def bootstrap(tmp_path_factory):
    if not shutil.which('cl'):
        pytest.skip('native C++ compiler required')
    folder = tmp_path_factory.mktemp('setup-priority')
    (folder / 'driver.cpp').write_text(DRIVER)
    (folder / 'payload/python').mkdir(parents=True)
    exe = folder / 'payload/python/python.exe'
    build = subprocess.run(['cl', '/nologo', '/std:c++17', '/EHsc', '/utf-8', '/DUNICODE', '/D_UNICODE', '/DNOMINMAX',
                            '/D_CRT_SECURE_NO_WARNINGS', '/I' + str(ROOT / 'setup'), 'driver.cpp', '/Fe:' + str(exe),
                            '/link', 'user32.lib', 'shell32.lib', 'ole32.lib', 'bcrypt.lib', 'advapi32.lib'],
                           cwd=folder, capture_output=True, text=True)
    assert build.returncode == 0, build.stdout + build.stderr
    return exe


def started_from(bootstrap, mode, argument, parent):
    out = bootstrap.parent / 'class.txt'
    out.unlink(missing_ok=True)
    subprocess.run([str(bootstrap), mode, str(argument)], check=True, creationflags=parent,
                   env=dict(os.environ, FFNY_TEST_PRIORITY_OUT=str(out)))
    return int(out.read_text())


def test_the_engine_starts_below_normal_and_the_game_does_not(bootstrap):
    payload = bootstrap.parents[1]
    assert started_from(bootstrap, 'engine', payload, NORMAL) == BELOW
    assert started_from(bootstrap, 'game', bootstrap, NORMAL) == NORMAL


def test_the_launcher_starts_an_updates_setup_below_normal():
    text = (ROOT / 'src/hooks/updater.c').read_text(encoding='utf-8')
    assert 'if (!CreateProcessW(NULL, cmd, NULL, NULL, FALSE, CREATE_NO_WINDOW | BELOW_NORMAL_PRIORITY_CLASS,' in text


ENGINE = r'''
import importlib.util, sys, types
from pathlib import Path
spec = importlib.util.spec_from_file_location('engine', sys.argv[1])
engine = importlib.util.module_from_spec(spec)
spec.loader.exec_module(engine)
e = object.__new__(engine.Engine)
e.python, e.env, e.log, e.args = Path(sys.executable), dict(__import__('os').environ), None, types.SimpleNamespace(status_file=None)
e.cancelled = lambda: None
e.run(sys.argv[2:])
'''
CLASS = ('import ctypes,sys; k=ctypes.windll.kernel32; k.GetCurrentProcess.restype=ctypes.c_void_p; '
         'k.GetPriorityClass.argtypes=[ctypes.c_void_p]; '
         "open(sys.argv[1],'w').write(str(k.GetPriorityClass(k.GetCurrentProcess())))")


@pytest.mark.parametrize('parent', [BELOW, NORMAL])
def test_cmake_ninja_and_the_compilers_inherit_it(tmp_path, parent):
    """The engine's own run() -> cmake --build -> ninja -> cmd -> a program in the compiler's place."""
    if not shutil.which('cmake') or not shutil.which('ninja'):
        pytest.skip('cmake and ninja required')
    (tmp_path / 'class.py').write_text(CLASS)
    (tmp_path / 'engine_run.py').write_text(ENGINE)
    (tmp_path / 'CMakeLists.txt').write_text(
        'cmake_minimum_required(VERSION 3.20)\nproject(p NONE)\nadd_custom_command(OUTPUT class.txt COMMAND "%s" "%s" class.txt)\n'
        'add_custom_target(all_of_it ALL DEPENDS class.txt)\n'
        % (Path(sys.executable).as_posix(), (tmp_path / 'class.py').as_posix()))
    build = tmp_path / 'build'
    subprocess.run(['cmake', '-S', str(tmp_path), '-B', str(build), '-G', 'Ninja'], check=True, capture_output=True)
    subprocess.run([sys.executable, str(tmp_path / 'engine_run.py'), str(ROOT / 'setup/engine.py'), 'cmake', '--build', str(build)],
                   check=True, creationflags=parent)
    assert int((build / 'class.txt').read_text()) == parent
