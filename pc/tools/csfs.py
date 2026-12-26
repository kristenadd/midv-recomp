#!/usr/bin/env python3
"""csfs.py <raw disk image> <output folder>: unpacks California Speed's disk (Atari's file system, 'feedf00d').

Sector 1 is the partition's header: +44, +48, +4C the sectors of three copies of file 0's header. A header sector: +0 the
magic (f00dface file 0, c0edbabe others), +4 the size in bytes, +8 the sectors, +C the type, from +18 pairs (first sector,
number of sectors). File 0 lists the header sectors of all files, three copies each. A directory is a run of entries:
the file's number (24 bits), a generation byte, the name's length with its zero, the name."""
import os
import struct
import sys

MAGIC = (0xf00dface, 0xc0edbabe)


class Disk:
    def __init__(self, path):
        self.f = open(path, 'rb')
        self.table = struct.unpack('<%dI' % (len(self.data_at(self.header(self.sector(1), 0x44)[0])) // 4),
                                   self.data_at(self.header(self.sector(1), 0x44)[0]))

    def sector(self, lba, n=1):
        self.f.seek(lba * 512)
        return self.f.read(512 * n)

    def header(self, sec, at):
        return struct.unpack_from('<3I', sec, at)

    def head(self, lba):
        h = self.sector(lba)
        return h if len(h) == 512 and struct.unpack_from('<I', h)[0] in MAGIC else None

    def data_at(self, lba):
        h = self.head(lba)
        size = struct.unpack_from('<I', h, 4)[0]
        out = b''
        for i in range(0x18, 512 - 7, 8):
            first, n = struct.unpack_from('<II', h, i)
            if not n or len(out) >= size:
                break
            out += self.sector(first, n)
        if len(out) < size:
            raise ValueError('header %x: %d of %d bytes' % (lba, len(out), size))
        return out[:size]

    def file(self, number):
        return self.data_at(self.table[3 * number])

    def is_dir(self, number):
        d = self.head(self.table[3 * number])
        return d is not None and struct.unpack_from('<I', d, 12)[0] & 0xff

    def entries(self, number):
        d, p = self.file(number), 0
        while p + 5 <= len(d):
            n, ln = d[p] | d[p + 1] << 8 | d[p + 2] << 16, d[p + 4]
            if not n or not ln:
                break
            yield n, d[p + 5:p + 5 + ln].split(b'\0')[0].decode('latin1')
            p += 5 + ln


def main():
    disk = Disk(sys.argv[1])
    done, bad = [0, 0], []

    def walk(number, path, up):
        for n, name in disk.entries(number):
            if name in ('.', '..'):
                continue
            to = os.path.join(path, name.replace('/', '_'))
            try:
                sub = [e for e in disk.entries(n)][:2] if disk.is_dir(n) else []
                if n not in up and any(e[1] in ('.', '..') for e in sub + list(disk.entries(n))) and any(e == (n, '.') for e in disk.entries(n)):
                    os.makedirs(to, exist_ok=True)
                    walk(n, to, up | {n})
                    continue
                data = disk.file(n)
                with open(to, 'wb') as f:
                    f.write(data)
                done[0] += 1
                done[1] += len(data)
            except (ValueError, TypeError, IndexError) as e:
                bad.append((to, str(e)))
    os.makedirs(sys.argv[2], exist_ok=True)
    walk(2, sys.argv[2], {2})
    print('%d files, %d bytes' % tuple(done))
    for b in bad:
        print('not read: %s (%s)' % b)


main()
