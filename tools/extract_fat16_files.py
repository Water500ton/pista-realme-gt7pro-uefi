#!/usr/bin/env python3
"""Extract selected files from the Qualcomm 4K-sector FAT16 modem image."""
from pathlib import Path
import argparse
import struct

class Fat16:
    def __init__(self, image):
        self.image = image.read_bytes()
        b = self.image
        self.bps = struct.unpack_from('<H', b, 11)[0]
        self.spc = b[13]
        self.reserved = struct.unpack_from('<H', b, 14)[0]
        self.fats = b[16]
        self.root_entries = struct.unpack_from('<H', b, 17)[0]
        self.spf = struct.unpack_from('<H', b, 22)[0]
        self.root_sectors = (self.root_entries * 32 + self.bps - 1) // self.bps
        self.data_sector = self.reserved + self.fats * self.spf + self.root_sectors
        self.fat_off = self.reserved * self.bps

    def fat(self, cluster):
        return struct.unpack_from('<H', self.image, self.fat_off + cluster * 2)[0]

    def cluster_data(self, cluster):
        sector = self.data_sector + (cluster - 2) * self.spc
        off = sector * self.bps
        return self.image[off:off + self.spc * self.bps]

    def chain(self, cluster):
        seen = set()
        while 2 <= cluster < 0xfff8 and cluster not in seen:
            seen.add(cluster)
            yield self.cluster_data(cluster)
            cluster = self.fat(cluster)

    @staticmethod
    def short_name(e):
        stem = e[:8].decode('ascii', 'replace').rstrip()
        ext = e[8:11].decode('ascii', 'replace').rstrip()
        return stem + ('.' + ext if ext else '')

    def entries(self, cluster=None):
        chunks = self.chain(cluster) if cluster is not None else [
            self.image[(self.reserved + self.fats * self.spf) * self.bps:
                       (self.reserved + self.fats * self.spf + self.root_sectors) * self.bps]
        ]
        lfn = []
        for chunk in chunks:
            for off in range(0, len(chunk), 32):
                e = chunk[off:off + 32]
                if len(e) < 32 or e[0] == 0:
                    return
                if e[0] == 0xe5:
                    lfn = []
                    continue
                if e[11] == 0x0f:
                    chars = []
                    for a, z in ((1, 11), (14, 26), (28, 32)):
                        for p in range(a, z, 2):
                            c = struct.unpack_from('<H', e, p)[0]
                            if c not in (0, 0xffff):
                                chars.append(chr(c))
                    lfn.append(''.join(chars))
                    continue
                name = ''.join(reversed(lfn)) if lfn else self.short_name(e)
                lfn = []
                yield name, (e[11] == 0x10), struct.unpack_from('<H', e, 26)[0], struct.unpack_from('<I', e, 28)[0]

    def find(self, path):
        cluster = None
        for part in [p for p in path.strip('/').split('/') if p]:
            found = None
            for name, directory, child, size in self.entries(cluster):
                if name.lower() == part.lower():
                    found = (directory, child, size)
                    break
            if found is None:
                raise FileNotFoundError(path)
            directory, cluster, size = found
            if part != path.strip('/').split('/')[-1] and not directory:
                raise NotADirectoryError(part)
        return cluster, size

    def read_file(self, path):
        cluster, size = self.find(path)
        data = b''.join(self.chain(cluster))
        return data[:size]


def main():
    p = argparse.ArgumentParser()
    p.add_argument('image', type=Path)
    p.add_argument('output', type=Path)
    p.add_argument('paths', nargs='+')
    args = p.parse_args()
    fs = Fat16(args.image)
    for path in args.paths:
        data = fs.read_file(path)
        target = args.output / Path(path).name
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_bytes(data)
        print(f'{path}: {len(data)} bytes -> {target}')

if __name__ == '__main__':
    main()
