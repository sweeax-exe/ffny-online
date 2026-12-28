#!/usr/bin/env python3
"""Validate the narrow game-free setup release exception, never game binaries."""
import argparse
import hashlib
import importlib.util
import json
from pathlib import Path
import re
import sys
import tempfile
import zipfile

ROOT = Path(__file__).resolve().parents[1]


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


engine = load('asset_setup_engine', ROOT / 'setup/engine.py')
package = load('asset_setup_package', ROOT / 'scripts/package-setup.py')
reader = load('asset_setup_appimage', ROOT / 'scripts/appimage.py')


def inspect_payload(archive):
    with tempfile.TemporaryDirectory() as temporary:
        folder = Path(temporary)
        package.safe_unpack(archive, folder)
        manifest = engine.verify_payload(folder, platform_of(archive))
        for name in package.HD_SOURCES + package.MOD_SOURCES:
            if 'source/' + name not in manifest['files']:
                raise ValueError('Required HD setup source missing: ' + name)
        for name in manifest['files']:
            if name.startswith('source/setup-deps/'):
                continue  # exact, hashed upstream SDL/ImGui source archives
            if name.startswith('source/'):
                relative = name[len('source/'):]
                toolkit = relative.startswith('tools/xboxrecomp/')
                if toolkit:
                    relative = relative[len('tools/xboxrecomp/'):]
                if relative == 'src/recomp/gen/.gitkeep':
                    continue
                if not package.source_allowed(relative, toolkit):
                    raise ValueError('Disallowed setup source input: ' + name)
            elif manifest['platform'] == 'linux-x64':
                if not name.startswith(('python/', 'engine/', 'tools/', 'deps/', 'licenses/')) \
                        and name not in {'launcher/launcher.sh', 'dependencies.json'}:
                    raise ValueError('Unexpected setup component: ' + name)
            elif manifest['platform'] == 'macos-arm64':
                if not name.startswith(('python/', 'engine/', 'tools/', 'deps/', 'licenses/')) \
                        and not name.startswith('launcher/FFNY Online.app/') and name != 'dependencies.json':
                    raise ValueError('Unexpected setup component: ' + name)
            elif not name.startswith(('python/', 'engine/')) and name not in {'DefJamLauncher.exe', 'dependencies.json'}:
                raise ValueError('Unexpected setup component: ' + name)
        # Probe the actual embedded runtime without generating new payload files.
        if manifest['platform'] == 'linux-x64':
            if sys.platform.startswith('linux'):
                import subprocess
                python = folder / 'python/bin/python3'
                python.chmod(0o755)   # safe_unpack keeps no modes; the shipped folder does
                subprocess.run([python, '-B', '-c',
                    'import capstone, xbe, PIL, numpy, tools.disasm, tools.recomp, tools.xiso; from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PublicKey; print("Bundled runtime imports OK")'],
                    check=True, env={'PATH': '/usr/bin:/bin'})
                subprocess.run([python, '-B', folder / 'source/scripts/build-hd-pack.py', '--help'], check=True,
                               stdout=subprocess.DEVNULL, env={'PATH': '/usr/bin:/bin'})
                check_linux_toolchain(folder)
        elif manifest['platform'] == 'macos-arm64':
            if sys.platform == 'darwin':
                import subprocess
                python = folder / 'python/bin/python3'
                subprocess.run([python, '-B', '-c',
                    'import capstone, xbe, PIL, numpy, tools.disasm, tools.recomp, tools.xiso; from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PublicKey; print("Bundled runtime imports OK")'],
                    check=True, env={'PATH': '/usr/bin:/bin'})
                subprocess.run([python, '-B', folder / 'source/scripts/build-hd-pack.py', '--help'], check=True,
                               stdout=subprocess.DEVNULL, env={'PATH': '/usr/bin:/bin'})
                subprocess.run([folder / 'tools/bin/cmake', '--version'], check=True, stdout=subprocess.DEVNULL)
                subprocess.run([folder / 'tools/bin/ninja', '--version'], check=True, stdout=subprocess.DEVNULL)
        elif sys.platform == 'win32':
            import subprocess
            subprocess.run([folder / 'python/python.exe', '-B', '-c',
                'import capstone, xbe, PIL, numpy, tools.disasm, tools.recomp, tools.xiso; from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PublicKey; print("Embedded runtime imports OK")'], check=True)
            subprocess.run([folder / 'python/python.exe', '-B',
                            folder / 'source/scripts/build-hd-pack.py', '--help'], check=True,
                           stdout=subprocess.DEVNULL)
            subprocess.run([folder / 'python/python.exe', '-B',
                            folder / 'source/setup/mods.py', '--help'], check=True,
                           stdout=subprocess.DEVNULL)
        return manifest


def check_linux_toolchain(folder):
    """The payload's build tools run, and its compiler builds a C++ program for glibc 2.31 that runs."""
    import subprocess
    tools = folder / 'tools'
    for path in [tools / 'zig/zig', *(tools / 'bin').iterdir()]:
        path.chmod(0o755)   # safe_unpack keeps no modes; the shipped folder does
    for name in ('libSDL3.a', 'libshaderc_combined.a', 'libcurl.a', 'libssl.a', 'libcrypto.a'):
        if not (folder / 'deps/lib' / name).is_file():
            raise ValueError('The Linux payload has no ' + name)
    subprocess.run([tools / 'bin/cmake', '--version'], check=True, stdout=subprocess.DEVNULL)
    subprocess.run([tools / 'bin/ninja', '--version'], check=True, stdout=subprocess.DEVNULL)
    with tempfile.TemporaryDirectory(prefix='toolchain-probe-') as temporary:
        check_compiler(tools, Path(temporary))
    print('Bundled toolchain OK')


def check_compiler(tools, probe):
    import subprocess
    (probe / 'check.cpp').write_text('#include <string>\nint main() { return std::string("ok").size() != 2; }\n')
    env = {'PATH': '/usr/bin:/bin', 'ZIG_GLOBAL_CACHE_DIR': str(probe / 'cache'), 'ZIG_LOCAL_CACHE_DIR': str(probe / 'cache')}
    subprocess.run([tools / 'bin/zig-c++', '-o', probe / 'check', probe / 'check.cpp'], check=True, env=env)
    subprocess.run([probe / 'check'], check=True)
    newest = max((tuple(map(int, v.split('.'))) for v in re.findall(
        r'GLIBC_([0-9.]+)', subprocess.run(['objdump', '-T', probe / 'check'], capture_output=True, text=True,
                                           check=True).stdout)), default=(0,))
    if newest > (2, 31):
        raise ValueError('The bundled compiler links newer glibc symbols than 2.31: ' + '.'.join(map(str, newest)))
    # With Zig's runtime pulled in (a 128-bit division by a variable does), these must still be called in
    # glibc, not in Zig's generic copies (setup/linux/glibc-symbols.h): every call goes through the PLT.
    (probe / 'bind.c').write_text(
        '#include <math.h>\n#include <stdlib.h>\n#include <string.h>\n'
        'int main(int c, char **v) { char b[64]; volatile unsigned __int128 n = (unsigned)c + 1000, d = c + 6;\n'
        '  size_t k = strlen(v[0]) % 32; memcpy(b, v[0], k); memset(b + k, 0, k);\n'
        '  return (int)(n / d) + (int)floor(atof(v[0])) + (int)fmod(c, 3.0) + b[9]; }\n')
    subprocess.run([tools / 'bin/zig-cc', '-O2', '-o', probe / 'bind', probe / 'bind.c', '-lm'], check=True, env=env)
    code = subprocess.run(['objdump', '-d', '--no-show-raw-insn', probe / 'bind'], capture_output=True, text=True,
                          check=True).stdout
    if not re.search(r'call +[0-9a-f]+ <__udivti3>', code):
        raise ValueError("The glibc binding probe did not pull in Zig's runtime (__udivti3)")
    for name in ('memcpy', 'memset', 'strlen', 'floor', 'fmod'):
        calls = re.findall(rf'(?:call|jmp) +[0-9a-f]+ <{name}(@plt)?>', code)
        if not calls or not all(calls):
            raise ValueError(f'The bundled compiler does not take {name} from glibc (setup/linux/glibc-symbols.h)')


def platform_of(archive):
    with zipfile.ZipFile(archive) as package_zip:
        return json.loads(package_zip.read('manifest.json'))['platform']


INSTALLER_EXTENSION = {'windows-x64': '.exe', 'macos-arm64': '.dmg', 'linux-x64': '.AppImage'}


def validate_asset_names(version, names, platform='windows-x64'):
    if not re.fullmatch(r'\d+\.\d+\.\d+', version):
        raise ValueError('Invalid setup release version')
    stem = f'DefJamSetup-{version}-{platform}'
    extension = INSTALLER_EXTENSION[platform]
    expected = {stem + extension, stem + '.sha256', stem + '.provenance.json'}
    if set(names) != expected:
        raise ValueError('Release assets must be exactly the approved setup installer, checksum and provenance')


def verify_embedded_payload(installer, archive):
    """Inspect resource bytes without executing the installer or trusting its name."""
    if sys.platform != 'win32':
        raise ValueError('Setup PE resource inspection requires Windows')
    import ctypes
    kernel = ctypes.WinDLL('kernel32', use_last_error=True)
    kernel.LoadLibraryExW.argtypes = [ctypes.c_wchar_p, ctypes.c_void_p, ctypes.c_uint32]
    kernel.LoadLibraryExW.restype = ctypes.c_void_p
    kernel.FindResourceW.argtypes = [ctypes.c_void_p, ctypes.c_void_p, ctypes.c_void_p]
    kernel.FindResourceW.restype = ctypes.c_void_p
    kernel.LoadResource.argtypes = [ctypes.c_void_p, ctypes.c_void_p]
    kernel.LoadResource.restype = ctypes.c_void_p
    kernel.LockResource.argtypes = [ctypes.c_void_p]
    kernel.LockResource.restype = ctypes.c_void_p
    kernel.SizeofResource.argtypes = [ctypes.c_void_p, ctypes.c_void_p]
    kernel.SizeofResource.restype = ctypes.c_uint32
    kernel.FreeLibrary.argtypes = [ctypes.c_void_p]
    handle = kernel.LoadLibraryExW(str(installer.resolve()), None, 2)  # LOAD_LIBRARY_AS_DATAFILE
    if not handle:
        raise ValueError('Installer is not a readable Windows executable')
    try:
        resource = kernel.FindResourceW(handle, 101, 10)  # RCDATA
        if not resource:
            raise ValueError('Installer payload resource missing')
        size = kernel.SizeofResource(handle, resource)
        pointer = kernel.LockResource(kernel.LoadResource(handle, resource))
        if not pointer or hashlib.sha256(ctypes.string_at(pointer, size)).hexdigest() != engine.digest(archive):
            raise ValueError('Installer resource does not match the inspected payload')
    finally:
        kernel.FreeLibrary(handle)


def verify_embedded_payload_macos(image, archive):
    """Mount the disk image read-only and compare the payload inside the app with the inspected one."""
    import subprocess
    with tempfile.TemporaryDirectory() as mountpoint:
        subprocess.run(['/usr/bin/hdiutil', 'attach', '-readonly', '-nobrowse', '-noverify', '-mountpoint', mountpoint,
                        str(image)], check=True, stdout=subprocess.DEVNULL)
        try:
            bundled = Path(mountpoint) / 'FFNY Online Setup.app/Contents/Resources/payload.zip'
            if not bundled.is_file() or engine.digest(bundled) != engine.digest(archive):
                raise ValueError('Installer payload does not match the inspected payload')
        finally:
            subprocess.run(['/usr/bin/hdiutil', 'detach', '-force', mountpoint], check=True, stdout=subprocess.DEVNULL)


def verify_embedded_payload_linux(appimage, archive, binary_checks=sys.platform.startswith('linux')):
    """The AppImage holds the approved files and links (reader.read_appimage) and, under payload/,
    exactly the inspected payload's files, byte for byte, keeping their execute bits. Its program
    holds no lifted game code and loads only the C library (package-appimage.py check_program)."""
    with zipfile.ZipFile(archive) as payload_zip:
        expected = {}
        for member in payload_zip.infolist():
            if not member.filename.endswith('/'):
                expected[member.filename] = (hashlib.sha256(payload_zip.read(member)).hexdigest(),
                                             bool((member.external_attr >> 16) & 0o111))
    image, entries = reader.read_appimage(Path(appimage).read_bytes())
    found = {path[len('payload/'):]: (hashlib.sha256(image.read(details)).hexdigest(), bool(mode & 0o111))
             for path, (kind, mode, details) in entries.items() if kind == 'file' and path.startswith('payload/')}
    if {k: v[0] for k, v in found.items()} != {k: v[0] for k, v in expected.items()}:
        raise ValueError('The payload inside the AppImage does not match the inspected payload')
    if any(found[name][1] != executable for name, (_, executable) in expected.items() if executable):
        raise ValueError('The payload inside the AppImage lost an execute bit')
    kind, mode, details = entries[reader.PROGRAM]
    if not mode & 0o100:
        raise ValueError('The setup program is not executable')
    if binary_checks:
        appimage_package = load('asset_package_appimage', ROOT / 'scripts/package-appimage.py')
        with tempfile.TemporaryDirectory() as temporary:
            program = Path(temporary) / reader.PROGRAM
            program.write_bytes(image.read(details))
            appimage_package.check_program(program)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--payload', type=Path, required=True)
    parser.add_argument('--installer', type=Path, required=True)
    parser.add_argument('--output-dir', type=Path, required=True)
    parser.add_argument('--development', action='store_true')
    args = parser.parse_args(argv)
    manifest = inspect_payload(args.payload)
    platform = manifest['platform']
    {'macos-arm64': verify_embedded_payload_macos, 'linux-x64': verify_embedded_payload_linux}.get(
        platform, verify_embedded_payload)(args.installer, args.payload)
    if manifest.get('development') and not args.development:
        raise ValueError('A development payload cannot be published')
    args.output_dir.mkdir(parents=True, exist_ok=True)
    stem = f'DefJamSetup-{manifest["version"]}-{platform}'
    import shutil
    exe = args.output_dir / (stem + INSTALLER_EXTENSION[platform])
    shutil.copyfile(args.installer, exe)
    shutil.copymode(args.installer, exe)     # an AppImage has to stay executable
    sha = engine.digest(exe)
    (args.output_dir / (stem + '.sha256')).write_text(sha + '  ' + exe.name + '\n', encoding='utf-8')
    (args.output_dir / (stem + '.provenance.json')).write_text(json.dumps(
        {'installer_sha256': sha, 'payload_sha256': engine.digest(args.payload), **manifest}, indent=2) + '\n', encoding='utf-8')
    validate_asset_names(manifest['version'], [p.name for p in args.output_dir.iterdir()], platform)
    print('Verified game-free setup assets:', stem)
    return 0


if __name__ == '__main__':
    sys.exit(main())
