# SPDX-License-Identifier: GPL-3.0-or-later
"""Minimal read-only RVZ (Dolphin WIA/RVZ) reader for Wii partition data."""
import struct
import hashlib
import zstandard

SECTOR = 0x8000
SECTOR_DATA = 0x7C00
NONE = 0
ZSTD = 5


class RVZ:
    """Parses the RVZ headers, partition, raw-data and group tables of a Wii RVZ image."""

    def __init__(self, path):
        self.f = open(path, 'rb')
        try:
            self._read_headers()
        except BaseException:
            self.f.close()
            raise

    def _read_headers(self):
        """Parses the headers and tables of the open image."""
        h1 = self.f.read(0x48)
        self.magic, self.version, self.version_compat, h2size = struct.unpack('>4sIII', h1[:16])
        if self.magic != b'RVZ\x01':
            raise ValueError('not an RVZ image: magic %r' % self.magic)
        self.iso_size, self.file_size = struct.unpack('>QQ', h1[36:52])
        self.h1_ok = hashlib.sha1(h1[:52]).digest() == h1[52:72]
        h2 = self.f.read(h2size)
        self.h2_ok = hashlib.sha1(h2).digest() == h1[16:36]
        self.disc_type, self.compression, self.level, self.chunk = struct.unpack('>IIiI', h2[:16])
        if self.compression not in (NONE, ZSTD):
            raise ValueError('unsupported RVZ compression type %d' % self.compression)
        self.disc_header = h2[16:0x90]
        o = 0x90
        npe, pesz, peoff = struct.unpack('>IIQ', h2[o:o + 16]); o += 36
        nrd, rdoff, rdsz = struct.unpack('>IQI', h2[o:o + 16]); o += 16
        ngr, groff, grsz = struct.unpack('>IQI', h2[o:o + 16]); o += 16
        self.dctx = zstandard.ZstdDecompressor()
        self.f.seek(peoff)
        pe = self.f.read(npe * pesz)
        self.partitions = []
        for i in range(npe):
            e = pe[i * pesz:(i + 1) * pesz]
            ents = [struct.unpack('>IIII', e[16 + j * 16:32 + j * 16]) for j in range(2)]
            self.partitions.append({'data': ents})
        self.f.seek(rdoff)
        rd = self._table(self.f.read(rdsz), nrd * 24)
        self.raw = [struct.unpack('>QQII', rd[i * 24:(i + 1) * 24]) for i in range(nrd)]
        self.f.seek(groff)
        gr = self._table(self.f.read(grsz), ngr * 12)
        self.groups = [struct.unpack('>III', gr[i * 12:(i + 1) * 12]) for i in range(ngr)]
        self._cache = {}
        self.junk_bytes_seen = 0
        self.junk_bytes_read = 0
        self.nonzero_seed_bytes_read = 0

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        self.f.close()

    def _table(self, data, size):
        """Returns a header table of known size, decompressing it when the image uses zstd."""
        if self.compression != NONE:
            data = self.dctx.decompress(data, max_output_size=size)
        if len(data) != size:
            raise ValueError('RVZ table holds %d bytes, expected %d' % (len(data), size))
        return data

    def _unpack(self, data, out_size):
        """Expands RVZ packed data; junk runs are zero-filled and returned as (start, end) ranges."""
        out = bytearray()
        junk = []
        p = 0
        while len(out) < out_size and p < len(data):
            (n,) = struct.unpack('>I', data[p:p + 4]); p += 4
            if n & 0x80000000:
                n &= 0x7FFFFFFF
                nonzero = any(data[p:p + 68])
                p += 68
                junk.append((len(out), len(out) + n, nonzero))
                out += bytes(n)
                self.junk_bytes_seen += n
            else:
                out += data[p:p + n]; p += n
        return bytes(out[:out_size]), junk

    def group(self, idx, out_size, partition):
        """Returns the decoded payload of one group (hash exception lists stripped for partitions)."""
        if idx in self._cache:
            return self._cache[idx]
        junk = []
        off4, size, packed = self.groups[idx]
        compressed = bool(size & 0x80000000)
        size &= 0x7FFFFFFF
        if size == 0:
            data = bytes(out_size)
        else:
            self.f.seek(off4 << 2)
            blob = self.f.read(size)
            if compressed:
                blob = self.dctx.decompressobj().decompress(blob)
            p = 0
            if partition:
                for _ in range(max(1, self.chunk // 0x200000)):
                    (nexc,) = struct.unpack('>H', blob[p:p + 2])
                    p += 2 + nexc * 22
                if not compressed:
                    p = (p + 3) & ~3
            body = blob[p:]
            data, junk = self._unpack(body, out_size) if packed else (body[:out_size], [])
        if len(self._cache) > 64:
            self._cache.clear()
        self._cache[idx] = (data, junk)
        return data, junk

    def partition_reader(self, pidx):
        """Returns a read(offset, size) callable over a partition's decrypted, hash-free data."""
        ents = self.partitions[pidx]['data']
        base = ents[0][0]
        spg = self.chunk // SECTOR
        gsize = spg * SECTOR_DATA

        def read(offset, size):
            out = bytearray()
            while size > 0:
                sec = base + offset // SECTOR_DATA
                for first, count, gidx, ngroups in ents:
                    if first <= sec < first + count:
                        break
                else:
                    raise ValueError('offset outside partition data: %#x' % offset)
                rel = sec - first
                g = gidx + rel // spg
                last_secs = count - (ngroups - 1) * spg if g == gidx + ngroups - 1 else spg
                gdata, junk = self.group(g, last_secs * SECTOR_DATA if last_secs < spg else gsize, True)
                inner = (rel % spg) * SECTOR_DATA + offset % SECTOR_DATA
                take = min(size, len(gdata) - inner)
                out += gdata[inner:inner + take]
                for js, je, nz in junk:
                    hit = max(0, min(je, inner + take) - max(js, inner))
                    self.junk_bytes_read += hit
                    if nz:
                        self.nonzero_seed_bytes_read += hit
                offset += take
                size -= take
            return bytes(out)

        return read
