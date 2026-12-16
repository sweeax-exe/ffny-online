"""Build 118, the offline library: community fighters and skins the signed catalogue stops listing stay on the PC as
offline-only packs, the signed offline list offers more of them, and a third composition without any offline-only pack
serves an online run (setup/mods.py; the game's side is pc_content.c)."""
import json
from pathlib import Path
import sys
from unittest.mock import patch
import urllib.error

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parent))
import test_content_sync as sync  # noqa: E402  (the signed catalogue fixtures)
import test_local_packs as local  # noqa: E402
sys.path.pop(0)
mods = sync.mods
setup = sync.setup      # the fixture

OP = {'op': 'new-fighter', 'template_fe_id': 55, 'template_model': 'V2IP_109A', 'model': 'V2IP_7AAA', 'name': 'Naruto'}


@pytest.fixture(autouse=True)
def composes(monkeypatch):
    """Every composition asked for: [(folder, [pack ids])]; nothing is built."""
    calls = []

    def compose(data, game, packs, root=None, log=print, reserved=(), portraits=True):
        calls.append((Path(root).name, [p['id'] for p in packs]))
        return {'applied': [], 'skipped': [], 'files': [], 'unchanged': True}
    monkeypatch.setattr(mods.content_compose, 'compose', compose)
    monkeypatch.delenv('RECOMP_SETTINGS', raising=False)
    return calls


def catalogue(key, tmp_path, revision=1, names=('studio-anna', 'studio-ben'), maps=('studio-map',), version='1.0.0', color='red'):
    """Signed fighters and other packs: (rows, raw, signature, archives)."""
    rows, archives = [], {}
    for order, name in enumerate(names + maps, 1):
        path, mod = sync.base.package(tmp_path, name=name, version=version, color=color)
        sync.ffny(key, path, mod, kind='content', order=order, type_='new-fighter' if name in names else 'venue')
        if name in names:
            mod['fighter_fe_id'] = 1000 + order
        rows.append(mod)
        archives[mod['versions'][0]['archive']['sha256']] = path
    raw, sig = sync.publish(key, rows, revision)
    return rows, raw, sig, archives


def files(folder):
    return {p.relative_to(folder).as_posix(): p.read_bytes() for p in folder.rglob('*') if p.is_file()}


def off(manager):
    return mods.content_compose.read_own_off(manager.data)


def unlist(manager, key, rows, revision=2, keep=('studio-map',)):
    raw, sig = sync.publish(key, [r for r in rows if r['id'] in keep], revision)
    sync.run_sync(manager, raw, sig, {})


# ---- kept community packs ----

def test_an_unlisted_fighter_stays_for_offline_play_and_a_map_goes(setup, tmp_path):
    manager, key = setup
    rows, raw, sig, archives = catalogue(key, tmp_path)
    sync.run_sync(manager, raw, sig, archives)
    before = files(manager.mods / 'studio-anna')
    unlist(manager, key, rows, keep=())
    assert not (manager.mods / 'studio-map').exists()
    after = files(manager.mods / 'studio-anna')
    info = json.loads(after.pop('local.json'))
    assert after == before
    assert info['origin'] == 'community' and info['version'] == '1.0.0' and info['name'] and info['author']
    assert manager.state()['installed'] == {}
    ini = sync.content_ini(manager)
    part = ini.split('[pack.studio-anna]')[1].split('[pack.')[0]
    assert 'local=1' in part and 'origin=community' in part and 'online_ok=0' in part
    assert off(manager) == {'studio-anna', 'studio-ben'}        # they start switched off (KEPT_START_ON)
    # and nothing more happens at the next syncs, without any download
    unlist(manager, key, rows, 3, keep=())
    assert files(manager.mods / 'studio-anna') == dict(after, **{'local.json': json.dumps(info).encode()}) or \
        json.loads(files(manager.mods / 'studio-anna')['local.json']) == info


def test_the_update_to_build_119_keeps_what_an_older_launcher_still_had(setup, tmp_path):
    """index-v7.json goes on listing the offline characters, so the launcher before had them installed; build 119 reads
    index-v8.json of the same revision, without them: they are kept, nothing is downloaded or deleted."""
    manager, key = setup
    rows, raw, sig, archives = catalogue(key, tmp_path, revision=5)
    served = {mods.CATALOGUE_URL_V7: raw, mods.CATALOGUE_URL_V7 + '.sig': sig}
    online, online_sig = sync.publish(key, [r for r in rows if r['id'] == 'studio-map'], 5)
    served.update({mods.CATALOGUE_URL: online, mods.CATALOGUE_URL + '.sig': online_sig})

    def fetch(url, limit):
        if url not in served:
            raise urllib.error.HTTPError(url, 404, 'Not Found', None, None)
        return served[url]
    with patch.object(mods, 'fetch_small', fetch), patch.object(mods.Manager, 'download', lambda self, a: archives[a['sha256']]):
        manager.sync(mods.CATALOGUE_URL_V7)
    before = files(manager.mods / 'studio-anna')
    assert set(manager.state()['installed']) == {'studio-anna', 'studio-ben', 'studio-map'}

    def download(self, archive):
        raise AssertionError('nothing to download')
    with patch.object(mods, 'fetch_small', fetch), patch.object(mods.Manager, 'download', download):
        manager.sync()
    after = files(manager.mods / 'studio-anna')
    assert json.loads(after.pop('local.json'))['origin'] == 'community' and after == before
    assert set(manager.state()['installed']) == {'studio-map'} and off(manager) == {'studio-anna', 'studio-ben'}


def test_a_revoked_fighter_is_removed_not_kept(setup, tmp_path):
    manager, key = setup
    rows, raw, sig, archives = catalogue(key, tmp_path)
    sync.run_sync(manager, raw, sig, archives)
    rows[0]['revoked_versions'] = ['1.0.0']
    unlist(manager, key, rows, keep=('studio-anna', 'studio-ben', 'studio-map'))
    assert not (manager.mods / 'studio-anna').exists() and (manager.mods / 'studio-ben').is_dir()
    # revoked after it was kept: gone too
    rows[0]['revoked_versions'] = []
    unlist(manager, key, rows, 3, keep=('studio-map',))
    assert (manager.mods / 'studio-ben' / 'local.json').is_file()
    rows[1]['revoked_versions'] = ['1.0.0']
    unlist(manager, key, rows, 4, keep=('studio-ben', 'studio-map'))
    assert not (manager.mods / 'studio-ben').exists() and off(manager) == set()


def test_a_kept_fighter_that_comes_back_is_the_synced_one_again_without_a_download(setup, tmp_path):
    manager, key = setup
    rows, raw, sig, archives = catalogue(key, tmp_path)
    sync.run_sync(manager, raw, sig, archives)
    before = manager.state()['installed']['studio-anna']
    unlist(manager, key, rows)
    raw, sig = sync.publish(key, rows, 3)
    sync.run_sync(manager, raw, sig, {})                        # no archive offered: it must not be needed
    assert manager.state()['installed']['studio-anna'] == before
    assert not (manager.mods / 'studio-anna' / 'local.json').exists() and off(manager) == set()
    part = sync.content_ini(manager).split('[pack.studio-anna]')[1].split('[pack.')[0]
    assert 'local=1' not in part and 'origin=' not in part


def test_a_kept_fighter_that_comes_back_newer_or_was_edited(setup, tmp_path):
    manager, key = setup
    rows, raw, sig, archives = catalogue(key, tmp_path)
    sync.run_sync(manager, raw, sig, archives)
    unlist(manager, key, rows)
    (manager.mods / 'studio-ben' / 'note.txt').write_text('mine', encoding='utf-8')     # edited by hand
    rows2, raw, sig, archives = catalogue(key, tmp_path, 3, version='1.1.0', color='blue')
    sync.run_sync(manager, raw, sig, archives)
    state = manager.state()['installed']
    assert state['studio-anna']['version'] == state['studio-ben']['version'] == '1.1.0'
    assert not (manager.mods / 'studio-anna' / 'local.json').exists()
    aside = [p.name for p in (manager.root / 'replaced').iterdir()]
    assert len(aside) == 1 and aside[0].startswith('studio-ben-')       # moved aside, never deleted
    assert off(manager) == set()


def test_the_players_own_studio_pack_still_blocks_the_synced_one(setup, tmp_path):
    manager, key = setup
    local.own_pack(manager.data, 'studio-anna')
    rows, raw, sig, archives = catalogue(key, tmp_path)
    sync.run_sync(manager, raw, sig, archives)
    assert 'studio-anna' not in manager.state()['installed'] and (manager.mods / 'studio-anna' / 'local.json').is_file()


@pytest.mark.parametrize('cut', ['local.json', 'state.json'])
def test_a_stop_while_keeping_is_gone_on_with(setup, tmp_path, monkeypatch, cut):
    manager, key = setup
    rows, raw, sig, archives = catalogue(key, tmp_path)
    sync.run_sync(manager, raw, sig, archives)
    real = mods.atomic_json

    def stop(path, value):
        if Path(path).name == cut and (cut != 'state.json' or 'studio-anna' not in value['installed']):
            raise KeyboardInterrupt
        real(path, value)
    monkeypatch.setattr(mods, 'atomic_json', stop)
    with pytest.raises(KeyboardInterrupt):
        unlist(manager, key, rows)
    monkeypatch.setattr(mods, 'atomic_json', real)
    assert (manager.root / 'journal.json').exists()
    again = mods.Manager(manager.data, '0.13.0', ['textures-v1'], keys=manager.keys)
    again.recover()
    assert not (manager.root / 'journal.json').exists()
    for name in ('studio-anna', 'studio-ben'):
        assert json.loads((manager.mods / name / 'local.json').read_text(encoding='utf-8'))['origin'] == 'community'
        assert name not in again.state()['installed']
    assert 'studio-map' in again.state()['installed']


def test_a_kept_fighter_can_be_removed_a_studio_pack_not(setup, tmp_path):
    manager, key = setup
    local.own_pack(manager.data, 'my-own')
    rows, raw, sig, archives = catalogue(key, tmp_path)
    sync.run_sync(manager, raw, sig, archives)
    unlist(manager, key, rows)
    manager.remove('studio-anna')
    assert not (manager.mods / 'studio-anna').exists() and 'studio-anna' not in sync.content_ini(manager)
    assert off(manager) == {'studio-ben'}
    with pytest.raises(ValueError, match='Studio'):
        manager.remove('my-own')
    assert (manager.mods / 'my-own').is_dir()


# ---- the online composition ----

def test_the_online_set_is_composed_only_while_an_offline_only_pack_is_on(tmp_path, composes, monkeypatch):
    data = tmp_path / 'data'
    local.own_pack(data, 'my-fighter', kind='content', type_='new-fighter', install=local.install_json('new-fighter', ops=[OP]))
    manager = mods.Manager(data)
    synced = dict(id='community-fighter', version='1', content_sha256='x', kind='content', order=1, folder=data)
    monkeypatch.setattr(manager, 'composed_packs', lambda: [synced])
    manager.compose()
    assert composes == [('mod-manager', ['community-fighter', 'my-fighter']), ('online-packs', ['community-fighter'])]
    composes.clear()
    (data / 'mod-manager' / 'online-packs').mkdir(exist_ok=True)
    manager.switch_own(['my-fighter'], off=True)
    manager.compose()
    assert composes == [('mod-manager', ['community-fighter'])]
    assert not (data / 'mod-manager' / 'online-packs').exists()         # no stale set is ever served


# ---- the offline list ----

def offline_list(key, tmp_path, revision=1, names=('studio-carl',), version='1.0.0', color='green', mark='offline', revoked=()):
    """The signed offline list: (rows, raw, signature, archives)."""
    rows, _, _, archives = catalogue(key, tmp_path, revision, names, (), version, color)
    for row in rows:
        row['revoked_versions'] = list(revoked)
    raw, _ = sync.publish(key, rows, revision)
    index = json.loads(raw)
    if mark:
        index['list'] = mark
    raw = json.dumps(index).encode()
    return rows, raw, key.sign(raw), archives


def server(monkeypatch, online, offline=None, archives=()):
    """What the service answers: the online index, the offline list (None: 404) and the archives."""
    asked, packs = [], {}
    for a in archives:
        packs.update(a)

    def fetch(url, limit):
        raw, sig = online
        if url.split('/')[-1].startswith(mods.OFFLINE_LIST):
            if offline is None:
                raise mods.urllib.error.HTTPError(url, 404, 'not found', {}, None)
            raw, sig = offline
        return sig if url.endswith('.sig') else raw

    def download(self, archive):
        asked.append(archive['sha256'])
        return packs[archive['sha256']]
    monkeypatch.setattr(mods, 'fetch_small', fetch)
    monkeypatch.setattr(mods.Manager, 'download', download)
    monkeypatch.setattr(mods.content_compose, 'new_fighter_op', lambda folder: {})
    return asked


URL = 'https://play.defjam.online/updates/content/index.json'


def listed(manager):
    return (manager.root / 'offline-list.ini').read_text(encoding='utf-8')


def test_no_offline_list_yet_is_quiet(setup, tmp_path, monkeypatch):
    manager, key = setup
    _, raw, sig, archives = catalogue(key, tmp_path)
    server(monkeypatch, (raw, sig), None, [archives])
    manager.sync(URL)
    assert 'Not synced' not in manager.message and listed(manager) == '[offline]\nproblem=\n'
    assert 'result=ok' in (manager.root / 'sync-result.ini').read_text(encoding='utf-8')


def test_an_offline_character_comes_only_when_picked_and_never_online(setup, tmp_path, monkeypatch):
    manager, key = setup
    _, raw, sig, archives = catalogue(key, tmp_path)
    _, oraw, osig, oarchives = offline_list(key, tmp_path)
    asked = server(monkeypatch, (raw, sig), (oraw, osig), [archives, oarchives])
    manager.sync(URL)
    assert len(asked) == 3 and not (manager.mods / 'studio-carl').exists()      # listed, not downloaded
    assert '[pack.studio-carl]' in listed(manager) and 'studio-anna' not in listed(manager)
    manager.install_offline('studio-carl')
    manager.write_content(1)
    assert 'studio-carl' not in manager.state()['installed']
    pack = [p for p in manager.local_packs() if p['id'] == 'studio-carl'][0]
    assert pack['origin'] == 'community' and not pack['online_ok'] and off(manager) == set()
    part = sync.content_ini(manager).split('[pack.studio-carl]')[1].split('[pack.')[0]
    assert 'local=1' in part and 'online_ok=0' in part
    with pytest.raises(ValueError, match='online game already'):
        manager.offline_mods = lambda: {'studio-anna': manager.choose('studio-anna')}
        manager.install_offline('studio-anna')


def test_neither_index_passes_for_the_other(setup, tmp_path, monkeypatch):
    manager, key = setup
    _, raw, sig, archives = catalogue(key, tmp_path)
    _, oraw, osig, oarchives = offline_list(key, tmp_path)
    server(monkeypatch, (raw, sig), (raw, sig), [archives])             # the online index served as the offline list
    manager.sync(URL)
    assert not (manager.root / 'offline-catalogue.json').exists() and 'not the offline list' in listed(manager)
    server(monkeypatch, (oraw, osig), None, [oarchives])                # and the other way round
    manager.sync(URL)
    assert 'not the online catalogue' in manager.message
    assert not (manager.mods / 'studio-carl').exists() and 'studio-carl' not in manager.state()['installed']
    for mark in ('online', True):
        _, oraw, osig, _ = offline_list(key, tmp_path, mark=mark)
        with pytest.raises(ValueError):
            mods.verify_index(oraw, osig, manager.keys, offline=True)


def test_the_offline_list_is_verified_like_the_online_one(setup, tmp_path, monkeypatch):
    manager, key = setup
    _, raw, sig, archives = catalogue(key, tmp_path)
    _, five, fivesig, oarchives = offline_list(key, tmp_path, 5)
    server(monkeypatch, (raw, sig), (five, fivesig), [archives, oarchives])
    manager.sync(URL)
    have = (manager.root / 'offline-catalogue.json').read_bytes()
    _, four, foursig, _ = offline_list(key, tmp_path, 4)
    for bad, why in (((four, foursig), 'rollback'), ((five, bytes(64)), 'signature')):
        server(monkeypatch, (raw, sig), bad, [archives, oarchives])
        manager.sync(URL)
        assert (manager.root / 'offline-catalogue.json').read_bytes() == have and why in listed(manager)
        assert 'Not synced' not in manager.message          # no failure of the online sync


def test_a_wrong_offline_pack_is_refused(setup, tmp_path, monkeypatch):
    manager, key = setup
    _, raw, sig, archives = catalogue(key, tmp_path)
    rows, _, _, oarchives = offline_list(key, tmp_path)
    rows[0]['versions'][0]['pack_signature'] = '00' * 64
    index = json.loads(sync.publish(key, rows, 1)[0])
    index['list'] = 'offline'
    oraw = json.dumps(index).encode()
    server(monkeypatch, (raw, sig), (oraw, key.sign(oraw)), [archives, oarchives])
    manager.sync(URL)
    with pytest.raises(ValueError, match='signature'):
        manager.install_offline('studio-carl')
    assert not (manager.mods / 'studio-carl').exists() and list(manager.staging.iterdir()) == []
    assert not (manager.root / 'journal.json').exists()


def test_a_kept_fighter_follows_the_offline_list(setup, tmp_path, monkeypatch):
    """It moves to the offline list: no download for the same version, then a newer one, then revoked."""
    manager, key = setup
    rows, raw, sig, archives = catalogue(key, tmp_path)
    server(monkeypatch, (raw, sig), None, [archives])
    manager.sync(URL)
    online = sync.publish(key, rows[2:], 2)
    _, oraw, osig, _ = offline_list(key, tmp_path, 1, ('studio-anna',), color='red')
    asked = server(monkeypatch, online, (oraw, osig), [])
    manager.sync(URL)
    assert asked == [] and (manager.mods / 'studio-anna' / 'local.json').is_file()
    _, oraw, osig, oarchives = offline_list(key, tmp_path, 2, ('studio-anna',), '1.1.0', 'blue')
    path = manager.mods / 'studio-anna' / 'local.json'
    mods.atomic_json(path, dict(json.loads(path.read_text(encoding='utf-8')), fighter_fe_id=61234))
    asked = server(monkeypatch, online, (oraw, osig), [oarchives])
    manager.sync(URL)
    info = json.loads(path.read_text(encoding='utf-8'))
    assert len(asked) == 1 and info['version'] == '1.1.0' and info['fighter_fe_id'] == 61234
    assert off(manager) == {'studio-anna', 'studio-ben'}            # an update switches nothing on
    _, oraw, osig, _ = offline_list(key, tmp_path, 3, ('studio-anna',), '1.1.0', 'blue', revoked=['1.1.0'])
    server(monkeypatch, online, (oraw, osig), [])
    manager.sync(URL)
    assert not (manager.mods / 'studio-anna').exists()
    assert (manager.mods / 'studio-ben' / 'local.json').is_file()       # in neither list: it stays


def test_a_downloaded_character_that_goes_online_is_taken_over(setup, tmp_path, monkeypatch):
    manager, key = setup
    rows, raw, sig, archives = catalogue(key, tmp_path)
    _, oraw, osig, _ = offline_list(key, tmp_path, 1, ('studio-anna',), color='red')
    server(monkeypatch, sync.publish(key, rows[2:], 1), (oraw, osig), [archives])
    manager.sync(URL)
    manager.install_offline('studio-anna')
    asked = server(monkeypatch, sync.publish(key, rows, 2), None, [archives])
    manager.sync(URL)
    assert manager.state()['installed']['studio-anna']['synced'] and not (manager.mods / 'studio-anna' / 'local.json').exists()
    assert rows[0]['versions'][0]['archive']['sha256'] not in asked     # what is here is the signed version: no download
    assert 'studio-anna' not in listed(manager)


@pytest.mark.parametrize('cut', ['before', 'between'])
def test_a_stop_while_a_character_is_put_in_place_is_gone_on_with(setup, tmp_path, monkeypatch, cut):
    manager, key = setup
    rows, raw, sig, archives = catalogue(key, tmp_path)
    server(monkeypatch, (raw, sig), None, [archives])
    manager.sync(URL)
    online = sync.publish(key, rows[2:], 2)
    _, oraw, osig, oarchives = offline_list(key, tmp_path, 2, ('studio-anna',), '1.1.0', 'blue')
    server(monkeypatch, online, (oraw, osig), [oarchives])
    real = mods.durable_rename

    def stop(source, target):
        if Path(source).name == 'studio-anna' and cut == 'before' or Path(target).name == 'studio-anna' and cut == 'between':
            raise KeyboardInterrupt
        real(source, target)
    monkeypatch.setattr(mods, 'durable_rename', stop)
    with pytest.raises(KeyboardInterrupt):
        manager.sync(URL)
    monkeypatch.setattr(mods, 'durable_rename', real)
    again = mods.Manager(manager.data, '0.13.0', ['textures-v1'], keys=manager.keys)
    again.recover()
    info = json.loads((manager.mods / 'studio-anna' / 'local.json').read_text(encoding='utf-8'))
    assert info['version'] == '1.1.0' and not (manager.root / 'journal.json').exists()


def test_an_offline_download_never_replaces_a_studio_pack(setup, tmp_path, monkeypatch):
    manager, key = setup
    local.own_pack(manager.data, 'studio-carl')
    before = files(manager.mods / 'studio-carl')
    _, raw, sig, archives = catalogue(key, tmp_path)
    _, oraw, osig, oarchives = offline_list(key, tmp_path)
    server(monkeypatch, (raw, sig), (oraw, osig), [archives, oarchives])
    manager.sync(URL)
    with pytest.raises(ValueError, match='your own pack'):
        manager.install_offline('studio-carl')
    assert files(manager.mods / 'studio-carl') == before


# ---- the game's side ----

def test_the_game_leaves_offline_only_packs_out_of_an_online_run():
    hooks = Path(__file__).resolve().parents[2] / 'src' / 'hooks'
    content = (hooks / 'pc_content.c').read_text(encoding='utf-8')
    body = content.split('static const char *composed_dir(void)')[1].split('\n}\n')[0]
    assert 'g_online_out ? COMPOSED_ONLINE_DIR : COMPOSED_DIR' in body
    listed = content.split('\nint pc_content_list(')[1].split('\n}\n')[0]
    assert 'if (g_online_out)' in listed and '!out[i].local || out[i].online_ok' in listed
    ui = (hooks / 'online_screen.cpp').read_text(encoding='utf-8')
    entry = ui.split('bool take_open_request()\n{')[1].split('\n}\n')[0]
    assert 'pc_content_local_offline' in entry and 'g_content_prompt_req = 1' in entry
