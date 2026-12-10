import subprocess, os, shutil, sys
from run import sh, verify_mtools

def mk(img, mb, mkfs):
    if os.path.exists(img): os.remove(img)
    sh(f"truncate -s {mb}M {img}")
    r = sh(f"mkfs.fat -F 32 {mkfs} {img}")
    return r.returncode == 0

def check(img, exp, label):
    f = sh(f"fsck.fat -n {img} 2>&1")
    bad = 0
    if f.returncode != 0:
        print(label, "FSCK:", f.stdout[-600:]); bad += 1
    bad += verify_mtools(img, exp)
    return bad

total = 0
cfgs = ["-s 1", "-s 4", "-s 8", "-s 16 -S 512", "-s 1 -S 4096", "-s 2 -f 2"]
for seed in range(10, 34):
    cfg = cfgs[seed % len(cfgs)]
    img = f"/tmp/r2.img"; exp = "/tmp/r2.exp"
    shutil.rmtree(exp, ignore_errors=True)
    if not mk(img, 160, cfg): print("mkfs fail", cfg); continue
    r = sh(f"./host_test {img} {seed} 700 {exp}")
    last = r.stdout.strip().splitlines()[-1] if r.stdout.strip() else ""
    bad = 0
    if r.returncode != 0:
        print("seed", seed, cfg, "HARNESS FAIL\n", r.stdout[-800:], r.stderr[-400:]); bad += 1
    bad += check(img, exp, f"seed {seed} {cfg}")
    nfiles = sum(len(f) for _, _, f in os.walk(exp))
    print(f"seed {seed:3d} {cfg:16s} files={nfiles:3d} {'OK' if not bad else 'BAD'}")
    total += bad

print("--- partition at offset 2048")
img = "/tmp/p.img"; part = "/tmp/p_part.img"; exp = "/tmp/p.exp"
shutil.rmtree(exp, ignore_errors=True)
sh(f"rm -f {img}; truncate -s 130M {img}; sgdisk -n 1:2048:0 -t 1:0700 {img} >/dev/null")
sh(f"truncate -s 128M {part}; mkfs.fat -F 32 -s 4 {part} >/dev/null 2>&1")
sh(f"dd if={part} of={img} bs=512 seek=2048 conv=notrunc 2>/dev/null")
r = sh(f"./host_test {img} 99 600 {exp} 2048")
print(r.stdout.strip().splitlines()[-1], "rc", r.returncode)
sh(f"dd if={img} of={part} bs=512 skip=2048 count=262144 2>/dev/null")
total += check(part, exp, "partition")
print("TOTAL BAD", total)
