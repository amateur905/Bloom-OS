import subprocess, os, shutil, sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from reader import compare

def sh(cmd):
    return subprocess.run(cmd, shell=True, capture_output=True, text=True)

def fuse_diff(img, exp, start_lba=0):
    if start_lba:
        return 0
    dev = sh(f"losetup -f --show {img}").stdout.strip()
    if not dev:
        return 0
    os.makedirs("/tmp/exmnt", exist_ok=True)
    r = sh(f"timeout 60 mount.exfat-fuse -o ro {dev} /tmp/exmnt")
    bad = 0
    if r.returncode != 0:
        print("fuse mount failed", r.stderr[:200])
        bad = 1
    else:
        d = sh(f"diff -r /tmp/exmnt {exp}")
        if d.returncode != 0:
            print("FUSE DIFF:", d.stdout[:400])
            bad = 1
        sh("umount /tmp/exmnt")
    sh(f"losetup -d {dev}")
    return bad

def check(img, exp, label, start_lba=0):
    bad = 0
    f = sh(f"fsck.exfat -n {img} 2>&1") if not start_lba else None
    if f is not None and f.returncode != 0:
        print(label, "FSCK:", f.stdout[-700:])
        bad += 1
    bad += compare(img, exp, start_lba)
    bad += fuse_diff(img, exp, start_lba)
    return bad

def mkfs(img, mb, cfg):
    if os.path.exists(img):
        os.remove(img)
    sh(f"truncate -s {mb}M {img}")
    if cfg.startswith("L4096 "):
        dev = sh(f"losetup -b 4096 -f --show {img}").stdout.strip()
        if not dev:
            return False
        r = sh(f"mkfs.exfat {cfg[6:]} {dev}")
        sh(f"losetup -d {dev}")
        return r.returncode == 0
    return sh(f"mkfs.exfat {cfg} {img}").returncode == 0

HARNESS = "/tmp/host_test_exfat"

def build():
    if os.path.exists(HARNESS):
        return
    root = os.path.join(HERE, "..", "..")
    inc = " ".join(f"-I{os.path.join(root, d)}" for d in ("modules/drivers/exfat", "drivers", "kernel", "common"))
    r = sh(f"gcc -O1 -g -fsanitize=address,undefined {inc} {HERE}/host_test.c {os.path.join(root, "modules", "drivers", "exfat", "exfat.c")} -o {HARNESS}")
    if r.returncode != 0:
        print(r.stderr)
        sys.exit(2)

def run(img, seed, ops, exp, env="", start=0):
    build()
    shutil.rmtree(exp, ignore_errors=True)
    return sh(f"{env} ASAN_OPTIONS=detect_leaks=0 {HARNESS} {img} {seed} {ops} {exp} {start}")

if __name__ == "__main__":
    total = 0
    cfgs = ["-c 512", "-c 1024", "-c 4096", "-c 16384", "-c 32768", "L4096 -c 4096", "-c 4096 --pack-bitmap", "L4096 -c 32768", "-c 1024 -b 1M"]
    pack = [False, True]
    for seed in range(1, 25):
        cfg = cfgs[seed % len(cfgs)]
        pk = "PACK=1" if seed % 2 == 0 else ""
        img = "/tmp/ex.img"
        exp = "/tmp/ex.exp"
        if not mkfs(img, 160, cfg):
            print("mkfs failed", cfg)
            continue
        r = run(img, seed, 600, exp, f"KEEP=1 {pk}")
        bad = 0
        if r.returncode != 0:
            print("seed", seed, cfg, "HARNESS FAIL\n", r.stdout[-900:], r.stderr[-500:])
            bad += 1
        bad += check(img, exp, f"seed {seed} {cfg}")
        n = sum(len(f) for _, _, f in os.walk(exp))
        last = [l for l in r.stdout.splitlines() if l.startswith("nospace")]
        print(f"seed {seed:3d} {cfg:16s} {pk or 'plain':7s} files={n:3d} {'OK' if not bad else 'BAD'} {last[0] if last else ''}")
        total += bad
    print("TOTAL BAD", total)
    sys.exit(1 if total else 0)
