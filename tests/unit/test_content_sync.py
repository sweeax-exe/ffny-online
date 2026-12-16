"""FFNY Online's content sync (setup/mods.py sync): the signed catalogue installs for everyone, in its order."""
import datetime as dt
import importlib.util
import json
from pathlib import Path
import sys
from unittest.mock import patch

import pytest
from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PrivateKey

ROOT = Path(__file__).resolve().parents[1].parent
sys.path.insert(0, str(Path(__file__).resolve().parent))
import test_mod_manager as base  # noqa: E402  (the synthetic packs and the loaded mods module)
sys.path.pop(0)
mods = base.mods


def ffny(key, path, mod, kind='replacement', order=1, type_='fighter-texture', sign_ok=True):
    """The FFNY fields the account service adds: kind, type, order, content hash and pack signature."""
    files = {}
    import zipfile, hashlib
    with zipfile.ZipFile(path) as z:
        for info in z.infolist():
            files[info.filename.split('/', 1)[1]] = hashlib.sha256(z.read(info)).hexdigest()
    version = mod['versions'][0]
    version['content_sha256'] = mods.content_hash(files)
    signed = json.dumps(dict(content_sha256=version['content_sha256'], id=mod['id'], kind=kind,
                             version=version['version']), sort_keys=True, separators=(',', ':')).encode()
    signature = key.sign(signed)
    if not sign_ok:
        signature = bytes(64)
    version['pack_signature'] = signature.hex()
    mod.update(kind=kind, type=type_, order=order)
    return mod


def publish(key, rows, revision):
    now = dt.datetime.now(dt.timezone.utc)
    raw = mods.contract.build(rows, revision, (now - dt.timedelta(minutes=1)).strftime('%Y-%m-%dT%H:%M:%SZ'),
                              (now + dt.timedelta(days=30)).strftime('%Y-%m-%dT%H:%M:%SZ'))
    return raw, key.sign(raw)


@pytest.fixture
def setup(tmp_path):
    key = Ed25519PrivateKey.generate()
    manager = mods.Manager(tmp_path / 'data', '0.13.0', ['textures-v1', 'language-v1'],
                           keys=[key.public_key().public_bytes_raw().hex()])
    return manager, key


def run_sync(manager, raw, sig, archives):
    def fetch(url, limit):
        return sig if url.endswith('.sig') else raw

    def download(self, archive):
        return archives[archive['sha256']]
    with patch.object(mods, 'fetch_small', fetch), patch.object(mods.Manager, 'download', download):
        manager.sync('https://play.defjam.online/updates/content/index.json')


def content_ini(manager):
    return (manager.root / 'content.ini').read_text(encoding='utf-8')


def test_contract_accepts_ffny_fields_and_refuses_bad_ones(setup, tmp_path):
    manager, key = setup
    path, mod = base.package(tmp_path)
    ffny(key, path, mod)
    mods.contract.validate_mod(mod)
    bad = json.loads(json.dumps(mod))
    bad['kind'] = 'other'
    with pytest.raises(ValueError):
        mods.contract.validate_mod(bad)
    bad = json.loads(json.dumps(mod))
    bad['surprise'] = 1
    with pytest.raises(ValueError):
        mods.contract.validate_mod(bad)


def test_sync_installs_in_order_writes_content_ini_and_skips_unchanged(setup, tmp_path):
    manager, key = setup
    a_path, a = base.package(tmp_path, name='zeta-skin')
    b_path, b = base.package(tmp_path, name='alpha-hat', color='blue')
    ffny(key, a_path, a, order=1)
    ffny(key, b_path, b, kind='content', order=2, type_='clothing')
    raw, sig = publish(key, [a, b], 1)
    archives = {a['versions'][0]['archive']['sha256']: a_path, b['versions'][0]['archive']['sha256']: b_path}
    run_sync(manager, raw, sig, archives)
    text = content_ini(manager)
    assert text.index('[pack.zeta-skin]') < text.index('[pack.alpha-hat]')    # catalogue order, not ids
    assert 'kind=content' in text and 'type=clothing' in text
    assert (manager.mods / 'zeta-skin' / 'manifest.ini').is_file()
    assert 'synced: 2 change(s)' in manager.message
    run_sync(manager, raw, sig, {})                 # nothing changed: no download at all
    assert 'up to date: 2 pack(s)' in manager.message


def test_sync_removes_dropped_and_revoked_packs(setup, tmp_path):
    manager, key = setup
    a_path, a = base.package(tmp_path, name='one')
    b_path, b = base.package(tmp_path, name='two', color='blue')
    ffny(key, a_path, a, order=1)
    ffny(key, b_path, b, order=2)
    raw, sig = publish(key, [a, b], 1)
    run_sync(manager, raw, sig, {a['versions'][0]['archive']['sha256']: a_path,
                                 b['versions'][0]['archive']['sha256']: b_path})
    b['revoked_versions'] = ['1.0.0']
    raw, sig = publish(key, [b], 2)                # one dropped, two revoked
    run_sync(manager, raw, sig, {})
    assert not (manager.mods / 'one').exists() and not (manager.mods / 'two').exists()
    assert '[pack.' not in content_ini(manager)


def test_sync_removes_a_withdrawn_pack_when_the_catalogue_is_empty(setup, tmp_path):
    # the account service's withdraw (2026-11-12) publishes a revision without the pack; here the only one
    manager, key = setup
    a_path, a = base.package(tmp_path, name='only')
    ffny(key, a_path, a, order=1)
    raw, sig = publish(key, [a], 1)
    run_sync(manager, raw, sig, {a['versions'][0]['archive']['sha256']: a_path})
    assert (manager.mods / 'only').is_dir()
    raw, sig = publish(key, [], 2)
    run_sync(manager, raw, sig, {})
    assert not (manager.mods / 'only').exists() and 'only' not in manager.state()['installed']
    assert '[pack.' not in content_ini(manager) and 'up to date: 0 pack(s)' not in manager.message


def test_sync_refuses_a_bad_pack_signature_and_keeps_going(setup, tmp_path):
    manager, key = setup
    a_path, a = base.package(tmp_path, name='good')
    b_path, b = base.package(tmp_path, name='forged', color='blue')
    ffny(key, a_path, a, order=1)
    ffny(key, b_path, b, order=2, sign_ok=False)
    raw, sig = publish(key, [a, b], 1)
    run_sync(manager, raw, sig, {a['versions'][0]['archive']['sha256']: a_path,
                                 b['versions'][0]['archive']['sha256']: b_path})
    assert (manager.mods / 'good').is_dir() and not (manager.mods / 'forged').exists()
    assert 'forged: Pack signature is invalid' in manager.message


def test_sync_moves_an_unowned_folder_aside(setup, tmp_path):
    """Build 84: a folder without local.json that the manager does not own no longer blocks the catalogue pack:
    it is moved to mod-manager/replaced/ (test_content_unowned_folder.py has the other cases)."""
    manager, key = setup
    a_path, a = base.package(tmp_path, name='mine')
    ffny(key, a_path, a)
    (manager.mods / 'mine').mkdir()
    raw, sig = publish(key, [a], 1)
    run_sync(manager, raw, sig, {a['versions'][0]['archive']['sha256']: a_path})
    assert (manager.mods / 'mine' / 'manifest.ini').exists()
    assert [p.name.split('-')[0] for p in (manager.root / 'replaced').iterdir()] == ['mine']


def test_catalogue_url_is_ours_and_local_http_only_for_tests():
    assert mods.CATALOGUE_URL == 'https://play.defjam.online/updates/content/index-v8.json'   # build 119: online alone
    assert mods.CATALOGUE_URL_V7 == 'https://play.defjam.online/updates/content/index-v7.json'   # build 96: groups
    assert mods.CATALOGUE_URL_V6 == 'https://play.defjam.online/updates/content/index-v6.json'   # build 94: credits
    assert mods.CATALOGUE_URL_V5 == 'https://play.defjam.online/updates/content/index-v5.json'   # build 86: official maps
    assert mods.local_test_url('http://127.0.0.1:8095/updates/content/index.json')
    assert not mods.local_test_url('http://example.com:80/index.json')
    assert not mods.local_test_url('http://127.0.0.1.evil.com:80/x')
    assert mods.local_test_url('http://127.0.0.1:8095')          # a pack's homepage: the bare -public-url
    assert not mods.local_test_url('http://127.0.0.1:8095.evil.com/x')


def test_index_v4_falls_back_to_v3_on_an_older_server(monkeypatch):
    """Build 85 reads index-v4.json; an account service from before it answers 404 there, and the launcher reads
    index-v3.json (the same catalogue without fighters at low places). Any other failure stays a failure."""
    import urllib.error
    served = {mods.CATALOGUE_URL_V3: b'v3', mods.CATALOGUE_URL_V3 + '.sig': b's3'}
    asked = []
    v4 = mods.CATALOGUE_URL_V4

    def fetch(url, limit):
        asked.append(url)
        if url not in served:
            raise urllib.error.HTTPError(url, 404, 'Not Found', None, None)
        return served[url]
    monkeypatch.setattr(mods, 'fetch_small', fetch)
    assert mods.fetch_index(mods.CATALOGUE_URL) == (b'v3', b's3', mods.CATALOGUE_URL_V3)
    served.update({mods.CATALOGUE_URL_V4: b'v4', mods.CATALOGUE_URL_V4 + '.sig': b's4'})
    assert mods.fetch_index(mods.CATALOGUE_URL) == (b'v4', b's4', mods.CATALOGUE_URL_V4)     # before build 86's server
    assert mods.fetch_index(mods.CATALOGUE_URL_V4) == (b'v4', b's4', mods.CATALOGUE_URL_V4)
    served.update({mods.CATALOGUE_URL_V5: b'v5', mods.CATALOGUE_URL_V5 + '.sig': b's5'})
    assert mods.fetch_index(mods.CATALOGUE_URL) == (b'v5', b's5', mods.CATALOGUE_URL_V5)     # before build 94's server
    served.update({mods.CATALOGUE_URL_V6: b'v6', mods.CATALOGUE_URL_V6 + '.sig': b's6'})
    assert mods.fetch_index(mods.CATALOGUE_URL) == (b'v6', b's6', mods.CATALOGUE_URL_V6)     # before build 96's server
    served.update({mods.CATALOGUE_URL_V7: b'v7', mods.CATALOGUE_URL_V7 + '.sig': b's7'})
    assert mods.fetch_index(mods.CATALOGUE_URL) == (b'v7', b's7', mods.CATALOGUE_URL_V7)     # before build 119's server
    served.update({mods.CATALOGUE_URL: b'v8', mods.CATALOGUE_URL + '.sig': b's8'})
    assert mods.fetch_index(mods.CATALOGUE_URL) == (b'v8', b's8', mods.CATALOGUE_URL)
    with pytest.raises(urllib.error.HTTPError):       # another index (a local test catalogue) does not fall back
        mods.fetch_index('https://play.defjam.online/updates/content/other.json')


def body_package(tmp, game, name='new-body', new=b'modder body'):
    """A fighter-body pack as Studio submits it: install.json and one delta against the player's v2ip.viv."""
    import hashlib, io, zipfile
    sys.path.insert(0, str(ROOT / 'setup'))
    from ffnycontent import delta, viv
    sys.path.pop(0)
    original = b'\x7fELF' + bytes(range(256)) * 2
    (game / 'assets').mkdir(parents=True, exist_ok=True)
    (game / 'assets' / 'v2ip.viv').write_bytes(viv.build_archive([('V2IP_109A.o', viv.refpack_store(original))],
                                                                 align=128))
    result = original + new
    install = {'schema': 1, 'type': 'fighter-body', 'ops': [], 'entries': [{
        'archive': 'assets/v2ip.viv', 'entry': 'V2IP_109A.o', 'mode': 'replace', 'base_archive': 'assets/v2ip.viv',
        'base_entry': 'V2IP_109A.o', 'delta': 'deltas/V2IP_109A.o.ffdelta',
        'original_sha256': hashlib.sha256(original).hexdigest(), 'result_sha256': hashlib.sha256(result).hexdigest(),
        'result_size': len(result)}]}
    entries = {name + '/install.json': json.dumps(install).encode(),
               name + '/deltas/V2IP_109A.o.ffdelta': delta.encode(original, result)}
    path = tmp / (name + '.zip')
    with zipfile.ZipFile(path, 'w') as archive:
        for key, data in entries.items():
            archive.writestr(key, data)
    _, mod = base.package(tmp, name=name)
    mod['versions'][0]['archive'] = dict(root=name, size=path.stat().st_size, sha256=mods.sha(path),
                                         unpacked_size=sum(map(len, entries.values())), file_count=len(entries),
                                         urls=['https://example.invalid/body.zip'])
    mod['versions'][0]['capabilities'] = ['content-v1']
    return path, mod, result


def test_sync_composes_a_fighter_body_pack_and_marks_it_composed(tmp_path, monkeypatch):
    monkeypatch.setenv('RECOMP_SETTINGS', 'none')
    key = Ed25519PrivateKey.generate()
    game = tmp_path / 'game'
    manager = mods.Manager(tmp_path / 'data', '0.13.0', ['textures-v1', 'language-v1', 'content-v1'],
                           keys=[key.public_key().public_bytes_raw().hex()], game_dir=game)
    path, mod, result = body_package(tmp_path, game)
    ffny(key, path, mod, kind='replacement', type_='fighter-body')
    raw, sig = publish(key, [mod], 1)
    run_sync(manager, raw, sig, {mod['versions'][0]['archive']['sha256']: path})
    assert 'composed=1' in content_ini(manager) and 'type=fighter-body' in content_ini(manager)
    files = manager.root / 'content-files'
    assert 'applied=new-body' in (files / 'files.ini').read_text(encoding='utf-8')
    sys.path.insert(0, str(ROOT / 'setup'))
    from ffnycontent import viv
    sys.path.pop(0)
    assert viv.Archive(files / 'assets' / 'v2ip.viv').read('V2IP_109A.o') == result
    # a launcher without content-v1 does not take it
    old = mods.Manager(tmp_path / 'old', '0.13.0', ['textures-v1'], keys=[key.public_key().public_bytes_raw().hex()],
                       game_dir=game)
    run_sync(old, raw, sig, {mod['versions'][0]['archive']['sha256']: path})
    assert not (old.mods / 'new-body').exists() and 'Paper test needs a newer FFNY Online' in old.message
    # dropped from the catalogue: the pack and the composed files go
    raw, sig = publish(key, [], 2)
    run_sync(manager, raw, sig, {})
    assert not files.exists() and not (manager.mods / 'new-body').exists()


def test_removing_a_synced_composed_pack_updates_content_ini_and_the_composed_files(tmp_path, monkeypatch):
    monkeypatch.setenv('RECOMP_SETTINGS', 'none')
    key = Ed25519PrivateKey.generate()
    game = tmp_path / 'game'
    manager = mods.Manager(tmp_path / 'data', '0.13.0', ['textures-v1', 'language-v1', 'content-v1'],
                           keys=[key.public_key().public_bytes_raw().hex()], game_dir=game)
    path, mod, _ = body_package(tmp_path, game)
    ffny(key, path, mod, kind='replacement', type_='fighter-body')
    raw, sig = publish(key, [mod], 3)
    run_sync(manager, raw, sig, {mod['versions'][0]['archive']['sha256']: path})
    assert (manager.root / 'content-files').is_dir()
    manager.remove('new-body')
    assert '[pack.new-body]' not in content_ini(manager) and 'revision=3' in content_ini(manager)
    assert not (manager.root / 'content-files').exists()


def test_install_json_pack_validation(tmp_path):
    game = tmp_path / 'game'
    path, mod, _ = body_package(tmp_path, game)
    import zipfile
    folder = tmp_path / 'unpacked'
    with zipfile.ZipFile(path) as archive:
        archive.extractall(folder)
    pack = folder / 'new-body'
    assert mods.validate_pack(pack)['capabilities'] == ['content-v1']
    (pack / 'deltas' / 'extra.ffdelta').write_bytes(b'FFDL\x01\x00\x00\x00')
    with pytest.raises(mods.ModError, match='not listed'):
        mods.validate_pack(pack)
    (pack / 'deltas' / 'extra.ffdelta').unlink()
    (pack / 'deltas' / 'V2IP_109A.o.ffdelta').write_bytes(b'nope')
    with pytest.raises(mods.ModError, match='Not an FFNY delta'):
        mods.validate_pack(pack)
    (pack / 'install.json').write_text('{"schema": 1, "type": "fighter-body", "entries": [], "ops": [{"op": "item"}]}')
    with pytest.raises(mods.ModError, match='Invalid install.json'):
        mods.validate_pack(pack)


# -- packs of several mods ("Pack (N mods)", index-v3.json) ---------------------------------------------------

V3 = 'https://play.defjam.online/updates/content/index-v3.json'


def bundle_items(key, tmp_path, sign_ok=(True, True), version='1.0.0', bundle='winter-set', title='Winter set'):
    """Two mods of one pack as the account service lists them: ordinary entries plus bundle / bundle_name."""
    rows, archives = [], {}
    for n, (name, color, ok) in enumerate(zip(('doc-coat', 'doc-hat'), ('red', 'blue'), sign_ok)):
        path, mod = base.package(tmp_path, name=name, version=version, color=color)
        ffny(key, path, mod, order=10 + n, sign_ok=ok)
        mod.update(bundle=bundle, bundle_name=title)
        rows.append(mod)
        archives[mod['versions'][0]['archive']['sha256']] = path
    return rows, archives


def single_item(key, tmp_path, archives):
    path, mod = base.package(tmp_path, name='lone-skin', color='green')
    ffny(key, path, mod, order=1)
    archives[mod['versions'][0]['archive']['sha256']] = path
    return mod


def sync_v3(manager, raw, sig, archives, url=V3):
    def fetch(fetched, limit):
        if fetched.endswith('/' + mods.OFFLINE_LIST):           # build 118: no offline list yet
            raise mods.urllib.error.HTTPError(fetched, 404, 'not found', {}, None)
        assert fetched in (url, url + '.sig')
        return sig if fetched.endswith('.sig') else raw

    def download(self, archive):
        return archives[archive['sha256']]
    with patch.object(mods, 'fetch_small', fetch), patch.object(mods.Manager, 'download', download):
        manager.sync(url)


def test_contract_bundle_fields_only_together(setup, tmp_path):
    manager, key = setup
    rows, _ = bundle_items(key, tmp_path)
    mods.contract.validate_mod(rows[0])
    for change in ({'bundle': None}, {'bundle_name': None}, {'bundle': 'Not A Slug'}, {'bundle_name': ''},
                   {'bundle_name': 'two\nlines'}, {'bundle': 'doc-coat'}, {'bundle': 7}):
        bad = json.loads(json.dumps(rows[0]))
        for k, v in change.items():
            if v is None:
                del bad[k]
            else:
                bad[k] = v
        with pytest.raises(ValueError):
            mods.contract.validate_mod(bad)


def test_sync_installs_a_pack_of_two_mods_and_writes_its_fields(setup, tmp_path):
    manager, key = setup
    rows, archives = bundle_items(key, tmp_path)
    single = single_item(key, tmp_path, archives)
    raw, sig = publish(key, rows + [single], 1)
    sync_v3(manager, raw, sig, archives)
    installed = manager.state()['installed']
    assert installed['doc-coat']['bundle'] == 'winter-set' and installed['doc-hat']['bundle_name'] == 'Winter set'
    assert installed['doc-coat']['bundle_items'] == ['doc-coat', 'doc-hat'] and 'bundle' not in installed['lone-skin']
    text = content_ini(manager)
    coat = text[text.index('[pack.doc-coat]'):text.index('[pack.doc-hat]')]
    assert 'bundle=winter-set\n' in coat and 'bundle_name=Winter set\n' in coat
    lone = text[text.index('[pack.lone-skin]'):text.index('[pack.doc-coat]')]
    assert 'bundle=\n' in lone and 'bundle_name=\n' in lone
    manager.view()
    view = (manager.root / 'view.ini').read_text(encoding='utf-8')
    assert 'bundle=winter-set' in view and 'bundle_name=Winter set' in view
    sync_v3(manager, raw, sig, {})                  # unchanged: nothing downloaded, the pack stays
    assert 'up to date: 3 pack(s)' in manager.message


def test_a_failing_mod_leaves_its_whole_pack_out(setup, tmp_path):
    manager, key = setup
    rows, archives = bundle_items(key, tmp_path, sign_ok=(True, False))
    single = single_item(key, tmp_path, archives)
    raw, sig = publish(key, rows + [single], 1)
    sync_v3(manager, raw, sig, archives)
    assert not (manager.mods / 'doc-coat').exists() and not (manager.mods / 'doc-hat').exists()
    assert set(manager.state()['installed']) == {'lone-skin'} and '[pack.doc-' not in content_ini(manager)
    assert 'Winter set: not installed (Paper test: Pack signature is invalid)' in manager.message
    assert 'doc-hat:' not in manager.message        # reported once, for the pack


def test_a_failing_update_removes_the_installed_pack(setup, tmp_path):
    manager, key = setup
    rows, archives = bundle_items(key, tmp_path)
    raw, sig = publish(key, rows, 1)
    sync_v3(manager, raw, sig, archives)
    assert (manager.mods / 'doc-coat').is_dir() and (manager.mods / 'doc-hat').is_dir()
    (tmp_path / 'v2').mkdir()
    rows2, archives2 = bundle_items(key, tmp_path / 'v2', sign_ok=(True, False), version='1.1.0')
    raw, sig = publish(key, rows2, 2)
    sync_v3(manager, raw, sig, archives2)
    assert manager.state()['installed'] == {}
    assert not (manager.mods / 'doc-coat').exists() and not (manager.mods / 'doc-hat').exists()
    assert 'Winter set: not installed' in manager.message


def test_remove_by_pack_id_or_mod_id_removes_every_mod_of_the_pack(setup, tmp_path):
    manager, key = setup
    rows, archives = bundle_items(key, tmp_path)
    single = single_item(key, tmp_path, archives)
    raw, sig = publish(key, rows + [single], 4)
    for target in ('winter-set', 'doc-hat'):
        sync_v3(manager, raw, sig, archives)
        assert set(manager.state()['installed']) == {'doc-coat', 'doc-hat', 'lone-skin'}
        manager.remove(target)
        assert set(manager.state()['installed']) == {'lone-skin'}
        assert not (manager.mods / 'doc-coat').exists() and not (manager.mods / 'doc-hat').exists()
        assert '[pack.doc-' not in content_ini(manager) and '[pack.lone-skin]' in content_ini(manager)
    manager.remove('lone-skin')                     # a single goes alone, as before
    assert manager.state()['installed'] == {}
    with pytest.raises(mods.ModError, match='Only managed mods'):
        manager.remove('winter-set')


def test_remove_command_line_takes_the_pack_id(setup, tmp_path, monkeypatch):
    manager, key = setup
    rows, archives = bundle_items(key, tmp_path)
    raw, sig = publish(key, rows, 1)
    sync_v3(manager, raw, sig, archives)
    monkeypatch.setattr(sys, 'argv', ['mods.py', 'remove', '--data-dir', str(manager.data), '--id', 'winter-set'])
    assert mods.main() == 0
    assert mods.Manager(manager.data).state()['installed'] == {}


def test_an_interrupted_sync_never_leaves_half_a_pack(setup, tmp_path):
    manager, key = setup
    rows, archives = bundle_items(key, tmp_path)
    raw, sig = publish(key, rows, 1)
    real = mods.Manager.install

    def install(self, mod_id, *args, **kwargs):
        if mod_id == 'doc-hat':
            raise mods.ModError('Operation cancelled; previous installation preserved')
        return real(self, mod_id, *args, **kwargs)
    with patch.object(mods.Manager, 'install', install), pytest.raises(mods.ModError, match='cancelled'):
        sync_v3(manager, raw, sig, archives)
    assert manager.state()['installed'] == {} and not (manager.mods / 'doc-coat').exists()
    assert '[pack.' not in content_ini(manager)
    sync_v3(manager, raw, sig, archives)            # the next sync installs it whole
    assert set(manager.state()['installed']) == {'doc-coat', 'doc-hat'}


def test_v3_after_v2_at_the_same_revision_is_not_a_changed_catalogue(setup, tmp_path):
    manager, key = setup
    rows, archives = bundle_items(key, tmp_path)
    single = single_item(key, tmp_path, archives)
    raw2, sig2 = publish(key, [single], 7)          # index-v2.json: no pack items
    sync_v3(manager, raw2, sig2, archives, url=mods.CATALOGUE_URL_V2)
    raw3, sig3 = publish(key, rows + [single], 7)   # index-v3.json, same revision
    sync_v3(manager, raw3, sig3, archives)
    assert set(manager.state()['installed']) == {'doc-coat', 'doc-hat', 'lone-skin'}
    raw3b, sig3b = publish(key, [single], 7)        # the same file changed without a new revision
    sync_v3(manager, raw3b, sig3b, archives)
    assert 'changed without a new revision' in manager.message


def test_composed_packs_carry_the_pack(tmp_path, monkeypatch):
    monkeypatch.setenv('RECOMP_SETTINGS', 'none')
    key = Ed25519PrivateKey.generate()
    game = tmp_path / 'game'
    manager = mods.Manager(tmp_path / 'data', '0.13.0', ['textures-v1', 'language-v1', 'content-v1'],
                           keys=[key.public_key().public_bytes_raw().hex()], game_dir=game)
    path, mod, result = body_package(tmp_path, game)
    ffny(key, path, mod, kind='content', type_='fighter-body', order=3)
    mod.update(bundle='body-set', bundle_name='Body set')
    other_path, other = base.package(tmp_path, name='body-set-look')
    ffny(key, other_path, other, order=4)
    other.update(bundle='body-set', bundle_name='Body set')
    raw, sig = publish(key, [mod, other], 1)
    sync_v3(manager, raw, sig, {mod['versions'][0]['archive']['sha256']: path,
                                other['versions'][0]['archive']['sha256']: other_path})
    packs = manager.composed_packs()
    assert [(p['id'], p['bundle'], p['bundle_name']) for p in packs] == [('new-body', 'body-set', 'Body set')]
    assert 'applied=new-body' in (manager.root / 'content-files' / 'files.ini').read_text(encoding='utf-8')


def test_a_pack_for_a_newer_build_is_named_in_plain_words(setup, tmp_path):
    """A pack whose only version needs a capability this launcher lacks (voice-v1 before build 83) is not
    "No compatible, nonrevoked version available for this runtime/channel" on the Content page but
    "<name> needs a newer FFNY Online - update to get it"; the others still sync."""
    manager, key = setup
    a_path, a = base.package(tmp_path, name='good')
    b_path, b = base.package(tmp_path, name='voiced', color='blue')
    ffny(key, a_path, a, order=1)
    ffny(key, b_path, b, order=2)
    b['name'] = 'CJ'
    b['versions'][0]['capabilities'] = ['textures-v1', 'voice-v1']
    raw, sig = publish(key, [a, b], 1)
    run_sync(manager, raw, sig, {a['versions'][0]['archive']['sha256']: a_path,
                                 b['versions'][0]['archive']['sha256']: b_path})
    assert (manager.mods / 'good').is_dir() and not (manager.mods / 'voiced').exists()
    assert 'Not synced: CJ needs a newer FFNY Online - update to get it' in manager.message
    assert 'nonrevoked' not in manager.message
