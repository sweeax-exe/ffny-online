"""The rank emblems are the port's own SVG art, rendered to PNG on the player's computer (scripts/rank-emblems.py).

No image is committed: the source is scripts/rank_emblem_art.py. These checks need no browser: the sheet page
holds all sixteen emblems, refers to nothing outside itself, and the textures' names are the ones the game
loads (src/hooks/rank_art.inc)."""
import importlib.util
from pathlib import Path
import re

ROOT = Path(__file__).resolve().parents[2]


def load():
    spec = importlib.util.spec_from_file_location('rank_emblems', ROOT / 'scripts/rank-emblems.py')
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def test_sheet_holds_every_emblem_and_nothing_remote():
    mod = load()
    page = mod.sheet_html()
    for i in range(1, 9):
        assert 'href="#em-%d"' % i in page
        assert 'href="#sm-%d"' % i in page
        assert 'id="em-%d"' % i in page and 'id="sm-%d"' % i in page
    # offline: no fetch from the network (the SVG namespace is not a fetch)
    remote = [u for u in re.findall(r'(?:src|href)=["\'](https?:[^"\']+)', page)]
    assert remote == []
    assert 'url(http' not in page


def test_sheet_size_matches_the_crop():
    mod = load()
    w, h = mod.sheet_size()
    assert w == 8 * (mod.BIG + 2 * mod.PAD)
    assert h == mod.BIG + 2 * mod.PAD + mod.SMALL + 2 * mod.PAD


def test_game_loads_the_names_the_script_writes():
    inc = (ROOT / 'src/hooks/rank_art.inc').read_text(encoding='utf-8')
    assert 'ranks/em%d-%d.png' in inc
    mod = load()
    assert (mod.BIG, mod.SMALL) == (256, 64)


def test_a_computer_without_a_browser_draws_them_itself(tmp_path, monkeypatch, capsys):
    """A Steam Deck has no Edge or Chrome: scripts/svg_draw.py knows everything the art uses, or raises here."""
    import numpy as np
    from PIL import Image
    mod = load()
    monkeypatch.setattr(mod, 'find_browser', lambda: None)
    assert mod.render(tmp_path / 'ranks') == 'svg_draw'
    assert mod.current(tmp_path / 'ranks')
    seen = set()
    for i in range(1, 9):
        for size in (256, 64):
            a = np.asarray(Image.open(tmp_path / 'ranks' / ('em%d-%d.png' % (i, size))))
            assert a.shape == (size, size, 4)
            assert (a[..., 3] == 255).mean() > 0.2 and a[size - 1, 0, 3] == 0, (i, size)     # art in the middle, a clear corner
            assert len(np.unique(a[..., :3].reshape(-1, 3), axis=0)) > 200, (i, size)
            seen.add(a.tobytes())
    assert len(seen) == 16


def test_a_browser_that_fails_is_no_reason_to_go_without(tmp_path, monkeypatch):
    mod = load()
    drawn = []
    monkeypatch.setattr(mod, 'render_own', lambda out, font=None: drawn.append(font))
    assert mod.render(tmp_path, 'f.ttf', browser=str(tmp_path / 'no-browser')) == 'svg_draw'
    assert drawn == ['f.ttf']


def test_only_windows_looks_for_a_browser(monkeypatch):
    mod = load()
    monkeypatch.delenv('RECOMP_EMBLEM_BROWSER', raising=False)
    monkeypatch.setattr(mod, 'os', type('os', (), {'name': 'posix', 'environ': {}}))
    assert mod.find_browser() is None


def test_unknown_svg_is_an_error_not_a_hole():
    import pytest
    load()
    import svg_draw
    for bad in ('<image/>', '<rect width="9" height="9" fill="red"/>', '<path d="M0 0T5 5"/>'):
        with pytest.raises(svg_draw.SvgError):
            svg_draw.Drawing('<symbol id="x">%s</symbol>' % bad).draw(['x'], (0, 0, 16, 16))


def test_no_emblem_image_is_tracked():
    assert not list((ROOT / 'scripts').glob('*.png'))
