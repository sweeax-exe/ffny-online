"""scripts/compile-game-sources.py: which objects it compiles (no compiler needed)."""
import importlib.util
import subprocess
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
spec = importlib.util.spec_from_file_location('compile_game_sources', ROOT / 'scripts/compile-game-sources.py')
cgs = importlib.util.module_from_spec(spec)
spec.loader.exec_module(cgs)

TARGETS = '''CMakeFiles/defjam_recomp.dir/src/main.c.obj: C_COMPILER__defjam_recomp_unscanned_Release
CMakeFiles/defjam_recomp.dir/src/hooks/dev_module.c.obj: C_COMPILER__defjam_recomp_unscanned_Release
CMakeFiles/defjam_recomp.dir/src/hooks/pc_ui.cpp.o: CXX_COMPILER__defjam_recomp_unscanned_Release
CMakeFiles/defjam_recomp.dir/src/recomp/gen/recomp_dispatch.c.obj: C_COMPILER__defjam_recomp_unscanned_Release
xboxrecomp/src/kernel/CMakeFiles/xbox_kernel.dir/kernel.c.obj: C_COMPILER__xbox_kernel_unscanned_Release
defjam_recomp.exe: CXX_EXECUTABLE_LINKER__defjam_recomp_Release
'''


def test_game_objects_are_the_game_sources_but_not_lifted_code(monkeypatch):
    monkeypatch.setattr(cgs.subprocess, 'run',
                        lambda *a, **k: subprocess.CompletedProcess(a, 0, stdout=TARGETS, stderr=''))
    assert cgs.game_objects('build') == ['CMakeFiles/defjam_recomp.dir/src/main.c.obj',
                                         'CMakeFiles/defjam_recomp.dir/src/hooks/dev_module.c.obj',
                                         'CMakeFiles/defjam_recomp.dir/src/hooks/pc_ui.cpp.o']


def test_refuses_where_lifted_code_is_present(tmp_path, monkeypatch):
    (tmp_path / 'recomp_0000.c').write_text('')
    monkeypatch.setattr(cgs, 'GEN', tmp_path)
    try:
        cgs.main([])
    except SystemExit as e:
        assert 'lifted code is present' in str(e)
    else:
        raise AssertionError('should refuse')


def test_link_standins_are_empty_weak_functions(tmp_path):
    (tmp_path / 'recomp/gen').mkdir(parents=True)
    (tmp_path / 'recomp/gen/recomp_0000.c').write_text('void sub_00099999(void) {}')
    (tmp_path / 'a.c').write_text('extern void sub_0011FCC0(void); void f(void) { sub_0011FCC0(); sub_0003E170_8w(); sub_12(); }\n#define LIST(X) X(00034A60) X(12)')
    text = cgs.link_standins(tmp_path)
    assert '__attribute__((weak)) void sub_0011FCC0(void) {}' in text and 'void sub_0003E170_8w(void) {}' in text
    assert 'void sub_00034A60(void) {}' in text     # a list for a sub_##a macro
    assert 'void recomp_lookup(void) {}' in text and 'sub_00099999' not in text and 'sub_12(' not in text
