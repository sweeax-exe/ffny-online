"""Read our AppImage in Python, with nothing run: scripts/package-appimage.py checks what it made and
scripts/check-setup-assets.py compares it with the inspected payload. Taken over from upstream's app
(setup/releases.py at 989d0f03, MIT, see LICENSE); the file names are FFNY Online's."""
import struct
import zlib

PROGRAM = 'ffny-setup'
FILES = {PROGRAM, 'FFNY-Online.desktop', 'FFNY-Online.png', 'fonts/Anton-Regular.ttf', 'fonts/D-DIN.ttf', 'fonts/D-DIN-Bold.ttf'}
LINKS = {'AppRun': PROGRAM, '.DirIcon': 'FFNY-Online.png'}
FOLDERS = {'fonts', 'payload'}


def appimage_offset(data):
    """Where the squashfs starts in a type 2 AppImage: the end of its ELF runtime, as appimagetool
    and the runtime itself compute it (the section header table or the last section, whichever ends
    later)."""
    if len(data) < 64 or data[:4] != b'\x7fELF' or data[4] != 2 or data[5] != 1:
        raise ValueError('Not a 64-bit Linux program')
    if data[8:11] != b'AI\x02':
        raise ValueError('Not a type 2 AppImage')
    shoff, = struct.unpack_from('<Q', data, 0x28)
    shentsize, shnum = struct.unpack_from('<HH', data, 0x3A)
    end = shoff + shentsize * shnum
    if shentsize < 64 or end > len(data):
        raise ValueError('Malformed AppImage runtime')
    for k in range(shnum):
        kind, = struct.unpack_from('<I', data, shoff + k * shentsize + 4)
        offset, size = struct.unpack_from('<QQ', data, shoff + k * shentsize + 24)
        if kind != 8:                                       # SHT_NOBITS takes no room in the file
            end = max(end, offset + size)
    if end > len(data):
        raise ValueError('Malformed AppImage runtime')
    return end


class _SquashTable:
    """A squashfs metadata table (inodes or directories), decompressed block by block as far as a
    reference into it needs. `ref_block` is a block's position from the table's start."""
    LIMIT = 256 * 1024**2

    def __init__(self, fs, start):
        self.fs, self.start, self.pos = fs, start, start
        self.buf, self.at = bytearray(), {0: 0}

    def _grow(self):
        if self.pos + 2 > self.fs.end or len(self.buf) > self.LIMIT:
            raise ValueError('Malformed squashfs metadata')
        header, = struct.unpack_from('<H', self.fs.data, self.fs.base + self.pos)
        size = header & 0x7FFF
        raw = self.fs.data[self.fs.base + self.pos + 2:self.fs.base + self.pos + 2 + size]
        if len(raw) != size:
            raise ValueError('Malformed squashfs metadata')
        self.buf += raw if header & 0x8000 else self.fs.inflate(raw, 8192)
        self.pos += 2 + size
        self.at[self.pos - self.start] = len(self.buf)

    def read(self, ref_block, offset, size):
        while ref_block not in self.at:
            if self.pos - self.start > ref_block:
                raise ValueError('Malformed squashfs reference')
            self._grow()
        begin = self.at[ref_block] + offset
        while len(self.buf) < begin + size:
            self._grow()
        return bytes(self.buf[begin:begin + size])


class SquashFS:
    """A read-only view of a squashfs 4.0 image compressed with gzip, enough to list it and read its
    files: what scripts/package-appimage.py makes (mksquashfs -comp gzip)."""

    def __init__(self, data, base=0):
        self.data, self.base = data, base
        if len(data) < base + 96:
            raise ValueError('No squashfs image')
        (magic, _, _, self.block_size, _, compressor, _, _, _, major, _, self.root, used, _, _, inode_table,
         dir_table, self.frag_table, _) = struct.unpack_from('<IIIIIHHHHHHQQQQQQQQ', data, base)
        if magic != 0x73717368 or major != 4:
            raise ValueError('Not a squashfs 4.0 image')
        if compressor != 1:
            raise ValueError('The app image must be compressed with gzip')
        if not 4096 <= self.block_size <= 1024**2 or base + used > len(data):
            raise ValueError('Malformed squashfs image')
        self.end = used
        self.inodes = _SquashTable(self, inode_table)
        self.dirs = _SquashTable(self, dir_table)

    def inflate(self, raw, limit):
        engine = zlib.decompressobj()
        out = engine.decompress(raw, limit)
        if engine.unconsumed_tail:
            raise ValueError('Malformed squashfs block')
        return out

    def inode(self, ref):
        """(kind, mode, details) of an inode reference: kind 'dir', 'file' or 'link'."""
        block, offset = ref >> 16, ref & 0xFFFF
        kind, mode = struct.unpack('<HH', self.inodes.read(block, offset, 4))
        body = offset + 16
        if kind == 1:
            index, _, size, block_offset, _ = struct.unpack('<IIHHI', self.inodes.read(block, body, 16))
            return 'dir', mode, (index, block_offset, size)
        if kind == 8:
            _, size, index, _, _, block_offset, _ = struct.unpack('<IIIIHHI', self.inodes.read(block, body, 24))
            return 'dir', mode, (index, block_offset, size)
        if kind in (2, 9):
            if kind == 2:
                start, fragment, frag_offset, size = struct.unpack('<IIII', self.inodes.read(block, body, 16))
                head = 16
            else:
                start, size, _, _, fragment, frag_offset, _ = struct.unpack('<QQQIIII', self.inodes.read(block, body, 40))
                head = 40
            whole = size // self.block_size if fragment != 0xFFFFFFFF else -(-size // self.block_size)
            if size > 2 * 1024**3:
                raise ValueError('Squashfs file too large')
            sizes = struct.unpack('<%dI' % whole, self.inodes.read(block, body + head, 4 * whole))
            return 'file', mode, (start, size, sizes, fragment, frag_offset)
        if kind in (3, 10):
            _, length = struct.unpack('<II', self.inodes.read(block, body, 8))
            if length > 4096:
                raise ValueError('Malformed squashfs link')
            return 'link', mode, self.inodes.read(block, body + 8, length).decode('utf-8')
        raise ValueError('Unsupported squashfs entry (devices, pipes and sockets are refused)')

    def listing(self, details):
        """The (name, inode reference) pairs of a directory."""
        index, block_offset, size = details
        data = self.dirs.read(index, block_offset, max(size - 3, 0))
        at, out = 0, []
        while at + 12 <= len(data):
            count, start, _ = struct.unpack_from('<III', data, at)
            at += 12
            for _ in range(count + 1):
                offset, _, _, length = struct.unpack_from('<HhHH', data, at)
                name = data[at + 8:at + 9 + length].decode('utf-8')
                at += 9 + length
                if name in ('', '.', '..') or '/' in name:
                    raise ValueError('Malformed squashfs name')
                out.append((name, (start << 16) | offset))
        return out

    def walk(self):
        """Every entry below the root: (path, kind, mode, details), parents before children."""
        pending, seen = [('', self.root)], 0
        while pending:
            prefix, ref = pending.pop()
            kind, _, details = self.inode(ref)
            if kind != 'dir':
                raise ValueError('Malformed squashfs directory')
            for name, child in sorted(self.listing(details)):
                seen += 1
                if seen > 100000:
                    raise ValueError('Squashfs image holds too many entries')
                path = prefix + name
                kind, mode, info = self.inode(child)
                yield path, kind, mode, info
                if kind == 'dir':
                    pending.append((path + '/', child))

    def read(self, details):
        start, size, sizes, fragment, frag_offset = details
        out, pos = bytearray(), self.base + start
        for word in sizes:
            length = word & 0xFFFFFF
            if length == 0:
                out += bytes(self.block_size)
                continue
            raw = self.data[pos:pos + length]
            out += raw if word & 0x1000000 else self.inflate(raw, self.block_size)
            pos += length
        if fragment != 0xFFFFFFFF:
            where, = struct.unpack_from('<Q', self.data, self.base + self.frag_table + 8 * (fragment // 512))
            table = _SquashTable(self, where)
            frag_start, frag_size, _ = struct.unpack('<QII', table.read(0, (fragment % 512) * 16, 16))
            length = frag_size & 0xFFFFFF
            raw = self.data[self.base + frag_start:self.base + frag_start + length]
            block = raw if frag_size & 0x1000000 else self.inflate(raw, self.block_size)
            out += block[frag_offset:frag_offset + size - len(out)]
        if len(out) < size:
            raise ValueError('Malformed squashfs file')
        return bytes(out[:size])


def read_appimage(data):
    """The setup's AppImage, checked for shape: (squashfs, {path: (kind, mode, details)}). Only the
    approved files and links at the top and plain files and folders under payload/."""
    image = SquashFS(data, appimage_offset(data))
    entries = {}
    for path, kind, mode, details in image.walk():
        if path.startswith('payload/'):
            if kind == 'link':
                raise ValueError('The AppImage holds a link in its setup files: ' + path)
        elif kind == 'link':
            if LINKS.get(path) != details:
                raise ValueError('Unexpected link in the AppImage: ' + path)
        elif (kind == 'dir' and path not in FOLDERS) or (kind == 'file' and path not in FILES):
            raise ValueError('Unexpected file in the AppImage: ' + path)
        entries[path] = (kind, mode, details)
    if not FILES | set(LINKS) | FOLDERS <= set(entries):
        raise ValueError('The AppImage is incomplete')
    return image, entries
