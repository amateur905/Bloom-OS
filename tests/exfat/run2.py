import os, sys, shutil, random
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from run import sh, mkfs, run, check

total = 0

print("--- full disk")
for seed, cfg, pk in [(31, "-c 4096", ""), (32, "-c 512", "PACK=1"), (33, "-c 32768", "PACK=1")]:
    img, exp = "/tmp/full.img", "/tmp/full.exp"
    mkfs(img, 10, cfg)
    r = run(img, seed, 500, exp, f"BIG=1 {pk}")
    bad = 0
    if r.returncode != 0:
        print(r.stdout[-900:], r.stderr[-400:]); bad += 1
    bad += check(img, exp, f"full {seed}")
    last = [l for l in r.stdout.splitlines() if l.startswith("nospace")]
    print(seed, cfg, pk or "plain", "OK" if not bad else "BAD", last[0] if last else "")
    total += bad

print("--- populated by exfat-fuse (foreign NoFatChain files)")
for seed, cfg in [(41, "-c 4096"), (42, "-c 512"), (43, "-c 16384")]:
    img, exp = "/tmp/pop.img", "/tmp/pop.exp"
    mkfs(img, 160, cfg)
    dev = sh(f"losetup -f --show {img}").stdout.strip()
    os.makedirs("/tmp/popmnt", exist_ok=True)
    r = sh(f"timeout 60 mount.exfat-fuse {dev} /tmp/popmnt")
    if r.returncode != 0:
        print("fuse rw mount failed", r.stderr[:200]); sh(f"losetup -d {dev}"); continue
    rnd = random.Random(seed)
    for d in range(12):
        dp = f"/tmp/popmnt/dir{d}" + (f"/sub{d}" if d % 3 == 0 else "")
        os.makedirs(dp, exist_ok=True)
        for f in range(rnd.randint(3, 25)):
            n = rnd.choice([0, 10, 700, 5000, 70000, 400000, 1500000])
            open(f"{dp}/File {d}-{f}.dat", "wb").write(rnd.randbytes(n))
    for f in range(150):
        open(f"/tmp/popmnt/a-fairly-long-file-name-number-{f:04d}.txt", "wb").write(rnd.randbytes(rnd.randint(0, 9000)))
    sh("sync"); sh("umount /tmp/popmnt"); sh(f"losetup -d {dev}")
    fs = sh(f"fsck.exfat -n {img} 2>&1")
    if fs.returncode != 0:
        print("populated image not clean?", fs.stdout[-300:])
    r = run(img, seed, 500, exp, "LOAD=1 PACK=1 KEEP=1")
    bad = 0
    if r.returncode != 0:
        print(r.stdout[-900:], r.stderr[-400:]); bad += 1
    bad += check(img, exp, f"pop {seed}")
    print(seed, cfg, "OK" if not bad else "BAD", [l for l in r.stdout.splitlines() if l.startswith("ops")][-1:])
    total += bad

print("--- partition at offset 2048")
img, part, exp = "/tmp/p.img", "/tmp/p_part.img", "/tmp/p.exp"
sh(f"rm -f {img}; truncate -s 130M {img}; sgdisk -n 1:2048:0 -t 1:0700 {img} >/dev/null")
mkfs(part, 128, "-c 4096")
sh(f"dd if={part} of={img} bs=512 seek=2048 conv=notrunc 2>/dev/null")
r = run(img, 99, 500, exp, "PACK=1", 2048)
bad = 0 if r.returncode == 0 else 1
if bad: print(r.stdout[-600:])
sh(f"dd if={img} of={part} bs=512 skip=2048 count=262144 2>/dev/null")
bad += check(part, exp, "partition")
print("partition", "OK" if not bad else "BAD")
total += bad
print("TOTAL BAD", total)
sys.exit(1 if total else 0)
