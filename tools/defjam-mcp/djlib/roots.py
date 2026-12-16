# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 sweeax-exe (FFNY Online)
"""Disposable data roots, one per test copy.

A root is <parent of data>\\data-dj-<owner>-<name>: junctions to <data>\\extracted, online-art and
override (read only: the game never writes there), a copy of the small save files (never the cache
partition images, 5 GB, unless asked; the runtime makes sparse new ones) and, optionally, a save
fixture copied over them (a folder of save files, or one with a `save` folder in it). A marker file
(.dj-root) says who made it; destroy() refuses anything without one, takes the junctions out with
`cmd /c rmdir` first (removing the link only) and checks the dump is still there before it deletes
the rest. Nothing is ever written into <data> itself.
"""
import datetime
import json
import os
import shutil
import subprocess

from . import machine

MARKER = ".dj-root"
LINKED = ("extracted", "online-art", "override")
PARTITIONS = tuple("Partition%d.img" % i for i in range(1, 6))


def parent():
    return os.path.dirname(machine.DATA.rstrip("\\/"))


def owner_tag():
    a = machine.agent_id()
    return a[-8:] if a.startswith("agent-") else a[:16]


def root_path(name):
    return os.path.join(parent(), "data-dj-%s-%s" % (owner_tag(), name))


def is_link(path):
    """A junction or a symbolic link (never to be recursed into)."""
    try:
        if os.path.islink(path):
            return True
        return bool(getattr(os.path, "isjunction", lambda p: False)(path))
    except OSError:
        return False


def make_junction(link, target):
    if machine.WINDOWS:
        r = subprocess.run(["cmd", "/c", "mklink", "/J", link, target], capture_output=True)
        if r.returncode or not os.path.isdir(link):
            raise OSError("mklink /J %s failed: %s" % (link, (r.stdout + r.stderr).decode("utf-8", "replace").strip()))
    else:
        os.symlink(target, link)


def remove_link(link):
    if machine.WINDOWS and os.path.isdir(link):
        subprocess.run(["cmd", "/c", "rmdir", link], capture_output=True)
    else:
        os.unlink(link)
    if os.path.lexists(link):
        raise OSError("could not remove the link " + link)


def _copy_save(src, dst, partitions):
    def ignore(d, names):
        return [n for n in names if not partitions and n in PARTITIONS]
    shutil.copytree(src, dst, ignore=ignore, dirs_exist_ok=True)


# the new fighters' places (setup/ffnycontent/newfighter.py PLACES, src/hooks/new_fighter_places.h)
NEW_FIGHTER_PLACES = tuple(range(100, 128)) + (5, 15, 29, 37, 39, 42, 49, 53, 63, 66, 79, 86, 87, 88, 89, 90, 94, 95,
                                               96, 97)


def content_for(i):
    """The community-content root of test copy i from DJ_CONTENT (dj.py --content-root): one folder for every
    copy, or one per copy comma-separated ('' = none). A content root is a data folder that `setup/mods.py
    sync` / `compose` filled (mods/, mod-manager/)."""
    items = os.environ.get("DJ_CONTENT", "").split(",")
    if not any(x.strip() for x in items):
        return None
    pick = items[0] if len(items) == 1 else (items[i] if i < len(items) else "")
    return os.path.abspath(pick.strip()) if pick.strip() else None


def _content(root, content):
    """A content root's packs in the copy's root: mods/ and mod-manager/ copied (small: manifests, PNGs,
    deltas, content.ini), the composed files (mod-manager/content-files, hundreds of MB) as a junction. A pack that
    is a link there (the HD texture packs, 6 GB) is a junction to the same folder here: copytree would copy it whole."""
    for n in ("mods", "mod-manager"):
        if not os.path.isdir(os.path.join(content, n)):
            raise FileNotFoundError("no %s in the content root %s (run setup/mods.py sync)" % (n, content))
    mods = os.path.join(content, "mods")
    links = [n for n in os.listdir(mods) if is_link(os.path.join(mods, n))]
    shutil.copytree(mods, os.path.join(root, "mods"),
                    ignore=lambda d, names: [n for n in names if n in links] if os.path.samefile(d, mods) else [])
    for n in links:
        make_junction(os.path.join(root, "mods", n), os.path.realpath(os.path.join(mods, n)))
    skip = ("content-files", "content-files.new", "downloads", "staging", "rollback", "runtime.lock", "writer.lock")
    shutil.copytree(os.path.join(content, "mod-manager"), os.path.join(root, "mod-manager"),
                    ignore=lambda d, names: [n for n in names if n in skip] if os.path.samefile(
                        d, os.path.join(content, "mod-manager")) else [])
    files = os.path.join(content, "mod-manager", "content-files")
    if os.path.isdir(files):
        make_junction(os.path.join(root, "mod-manager", "content-files"), files)
    # A new fighter's hub portrait: compose writes it to <data>/online-art/fighters/<feID>.png (its place:
    # NEW_FIGHTER_PLACES, 100..127 and the 20 low IDs of build 85).
    # The root's online-art is a junction to <data>'s, never to be written: with such portraits in the content
    # root it becomes a copy of it (about 6 MB) with them added, so the hub's fighter list shows them.
    art = os.path.join(content, "online-art", "fighters")
    new = [n for n in (os.listdir(art) if os.path.isdir(art) else [])
           if n.endswith(".png") and n[:-4].isdigit() and int(n[:-4]) in NEW_FIGHTER_PLACES]
    # Build 85: a skin's picture, <data>/online-art/skins/<pack id>.png, the same way.
    skins = os.path.join(content, "online-art", "skins")
    skin_art = [n for n in (os.listdir(skins) if os.path.isdir(skins) else []) if n.endswith(".png")]
    if new or skin_art:
        link = os.path.join(root, "online-art")
        if os.path.lexists(link) and is_link(link):
            src = os.path.realpath(link)
            remove_link(link)
            shutil.copytree(src, link)
        os.makedirs(os.path.join(link, "fighters"), exist_ok=True)
        for n in new:
            shutil.copy2(os.path.join(art, n), os.path.join(link, "fighters", n))
        if skin_art:
            os.makedirs(os.path.join(link, "skins"), exist_ok=True)
            for n in skin_art:
                shutil.copy2(os.path.join(skins, n), os.path.join(link, "skins", n))


def create(name, fixture=None, partitions=False, data=None, content=None):
    """Make (or remake) the managed root `name`. Returns its path. `content`: a content root whose
    community packs the copy gets (_content)."""
    data = data or machine.DATA
    root = root_path(name)
    if os.path.exists(root):
        destroy(root)
    if not os.path.isfile(os.path.join(data, "extracted", "default.xbe")):
        raise FileNotFoundError("no dump at %s\\extracted (default.xbe)" % data)
    os.makedirs(root)
    with open(os.path.join(root, MARKER), "w", encoding="utf-8") as f:
        json.dump({"owner": machine.agent_id(), "pid": os.getpid(), "data": data,
                   "created": datetime.datetime.now().isoformat(timespec="seconds")}, f)
    extra = os.environ.get("DJ_OVERRIDE", "")
    for n in LINKED:
        if n == "override" and extra:
            _merged_override(os.path.join(root, n), os.path.join(data, n), extra)
        elif os.path.isdir(os.path.join(data, n)):
            make_junction(os.path.join(root, n), os.path.join(data, n))
    save = os.path.join(root, "save")
    if os.path.isdir(os.path.join(data, "save")):
        _copy_save(os.path.join(data, "save"), save, partitions)
    else:
        os.makedirs(save)
    if fixture:
        src = os.path.join(fixture, "save") if os.path.isdir(os.path.join(fixture, "save")) else fixture
        if not os.path.isdir(src):
            raise FileNotFoundError("save fixture not found: " + fixture)
        shutil.copytree(src, save, dirs_exist_ok=True)
    if content:
        _content(root, content)
    return root


def _merged_override(link, base, extra):
    """The root's override folder when DJ_OVERRIDE names a test override (FFNY Studio's rebuilt archives,
    e.g. ``assets/v2ip.viv``): a real folder of junctions, each top-level entry from the test override,
    else from <data>/override, so neither is written to and <data> keeps its own override."""
    if not os.path.isdir(extra):
        raise FileNotFoundError("DJ_OVERRIDE is not a folder: " + extra)
    os.makedirs(link)
    names = set(os.listdir(base)) if os.path.isdir(base) else set()
    for n in sorted(names | set(os.listdir(extra))):
        src = os.path.join(extra, n) if os.path.exists(os.path.join(extra, n)) else os.path.join(base, n)
        if os.path.isdir(src):
            make_junction(os.path.join(link, n), src)
        else:
            shutil.copy2(src, os.path.join(link, n))


def _links_under(root):
    """Every junction/symlink below root, without entering any of them."""
    out = []
    for cur, dirs, files in os.walk(root, topdown=True, followlinks=False):
        links = [d for d in dirs if is_link(os.path.join(cur, d))]
        out += [os.path.join(cur, d) for d in links]
        dirs[:] = [d for d in dirs if d not in links]
        out += [os.path.join(cur, f) for f in files if is_link(os.path.join(cur, f))]
    return out


def destroy(root, data=None):
    """Delete a managed root: links first (rmdir), then a check that the dump survived, then the rest."""
    data = data or machine.DATA
    root = os.path.abspath(root)
    if not os.path.isfile(os.path.join(root, MARKER)):
        raise PermissionError("not a managed data root (no %s): %s" % (MARKER, root))
    if os.path.normcase(root) == os.path.normcase(os.path.abspath(data)) or machine.inside(data, root):
        raise PermissionError("refusing to delete the data folder itself")
    for n in LINKED:
        p = os.path.join(root, n)
        if os.path.lexists(p) and is_link(p):
            remove_link(p)
    for p in _links_under(root):
        remove_link(p)
    if not os.path.isfile(os.path.join(data, "extracted", "default.xbe")):
        raise RuntimeError("the dump at %s\\extracted is missing after removing the links; root kept: %s" % (data, root))
    shutil.rmtree(root)
    return root


def listing():
    """Managed roots of this owner: [(path, marker dict)]."""
    out = []
    pre = "data-dj-%s-" % owner_tag()
    for n in sorted(os.listdir(parent())):
        p = os.path.join(parent(), n)
        if n.startswith(pre) and os.path.isfile(os.path.join(p, MARKER)):
            try:
                with open(os.path.join(p, MARKER), encoding="utf-8") as f:
                    out.append((p, json.load(f)))
            except (OSError, ValueError):
                out.append((p, {}))
    return out
