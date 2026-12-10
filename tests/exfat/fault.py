import os, sys, collections
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from run import sh, mkfs, build, HARNESS
build()

res = collections.Counter()
samples = {}
for n in list(range(3, 400, 9)) + [700, 1500, 3000]:
    img = "/tmp/fault.img"
    mkfs(img, 64, "-c 4096")
    r = sh(f"FAULT=1 PACK=1 KEEP=1 ASAN_OPTIONS=detect_leaks=0 {HARNESS} {img} {n % 17 + 5} 250 /tmp/fault.exp 0 {n}")
    f = sh(f"fsck.exfat -n {img} 2>&1")
    out = f.stdout
    if f.returncode == 0:
        kind = "clean"
    else:
        kind = "needs-repair"
        for key in ["bitmap", "checksum", "hash", "invalid", "size", "cluster", "unused", "orphan"]:
            if key in out.lower():
                kind += ":" + key
                break
    res[kind] += 1
    samples.setdefault(kind, (n, out[-400:]))
for k, v in res.most_common():
    print(v, k)
for k, (n, o) in samples.items():
    if k != "clean":
        print("--- sample", k, "cut", n); print(o)
