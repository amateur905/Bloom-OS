import struct, os, sys

class Exfat:
    def __init__(self, path, start=0):
        self.f = open(path, "rb")
        self.start = start * 512
        b = self.rd(0, 512)
        self.bps = 1 << b[0x6C]
        self.spc = 1 << b[0x6D]
        self.fat_off = struct.unpack_from("<I", b, 0x50)[0]
        self.heap_off = struct.unpack_from("<I", b, 0x58)[0]
        self.clusters = struct.unpack_from("<I", b, 0x5C)[0]
        self.root = struct.unpack_from("<I", b, 0x60)[0]
        self.flags = struct.unpack_from("<H", b, 0x6A)[0]
        self.cb = self.bps * self.spc

    def rd(self, off, n):
        self.f.seek(self.start + off)
        return self.f.read(n)

    def fat(self, c):
        return struct.unpack("<I", self.rd(self.fat_off * self.bps + c * 4, 4))[0]

    def cluster_data(self, c):
        return self.rd(self.heap_off * self.bps + (c - 2) * self.cb, self.cb)

    def read_chain(self, first, size, nochain):
        if size == 0 or first < 2:
            return b""
        out = bytearray()
        c = first
        n = (size + self.cb - 1) // self.cb
        for i in range(n):
            out += self.cluster_data(first + i if nochain else c)
            if not nochain and i + 1 < n:
                c = self.fat(c)
                if c < 2 or c >= self.clusters + 2:
                    raise Exception("broken chain")
        return bytes(out[:size])

    def dir_raw(self, first, size, nochain):
        if nochain:
            return self.read_chain(first, size, True)
        out = bytearray()
        c = first
        while 2 <= c < self.clusters + 2:
            out += self.cluster_data(c)
            c = self.fat(c)
        return bytes(out)

    def listdir(self, first, size, nochain):
        raw = self.dir_raw(first, size, nochain)
        res = []
        i = 0
        while i + 32 <= len(raw):
            t = raw[i]
            if t == 0:
                break
            if t == 0x85:
                sec = raw[i + 1]
                attr = struct.unpack_from("<H", raw, i + 4)[0]
                st = raw[i + 32:i + 64]
                nlen = st[3]
                flags = st[1]
                fc = struct.unpack_from("<I", st, 20)[0]
                dl = struct.unpack_from("<Q", st, 24)[0]
                vdl = struct.unpack_from("<Q", st, 8)[0]
                name = b""
                for k in range(2, sec + 1):
                    name += raw[i + 32 * k + 2:i + 32 * k + 32]
                name = name[:nlen * 2].decode("utf-16-le")
                res.append((name, attr, fc, dl, vdl, bool(flags & 2)))
                i += 32 * (sec + 1)
            else:
                i += 32
        return res

    def walk(self, first=None, size=0, nochain=False, prefix=""):
        if first is None:
            first = self.root
        out = {}
        for name, attr, fc, dl, vdl, nc in self.listdir(first, size, nochain):
            p = prefix + "/" + name
            if attr & 0x10:
                out[p] = None
                out.update(self.walk(fc, dl, nc, p))
            else:
                out[p] = (self.read_chain(fc, dl, nc), vdl == dl)
        return out

def compare(img, expdir, start=0):
    fs = Exfat(img, start)
    got = fs.walk()
    exp = {}
    for root, dirs, files in os.walk(expdir):
        rel = os.path.relpath(root, expdir)
        base = "" if rel == "." else "/" + rel
        for d in dirs:
            exp[base + "/" + d] = None
        for f in files:
            exp[base + "/" + f] = open(os.path.join(root, f), "rb").read()
    bad = 0
    for k in exp:
        if k not in got:
            print("missing on disk:", k[:80]); bad += 1
        elif exp[k] is None:
            if got[k] is not None:
                print("expected dir:", k[:80]); bad += 1
        else:
            if got[k] is None or got[k][0] != exp[k]:
                print("content mismatch:", k[:80]); bad += 1
            elif not got[k][1]:
                print("vdl mismatch:", k[:80]); bad += 1
    for k in got:
        if k not in exp:
            print("extra on disk:", k[:80]); bad += 1
    return bad

if __name__ == "__main__":
    sys.exit(1 if compare(sys.argv[1], sys.argv[2], int(sys.argv[3]) if len(sys.argv) > 3 else 0) else 0)
