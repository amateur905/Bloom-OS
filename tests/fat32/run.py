import subprocess, sys, os, shutil, hashlib

def sh(cmd, **kw):
    return subprocess.run(cmd, shell=True, capture_output=True, text=True, **kw)

def verify_mtools(img, expected, offset_arg=""):
    bad = 0
    env = dict(os.environ, MTOOLS_SKIP_CHECK="1")
    entries = 0
    for root, dirs, files in os.walk(expected):
        entries += len(dirs) + len(files)
        rel = os.path.relpath(root, expected)
        mrel = "" if rel == "." else rel
        for f in files:
            src = os.path.join(root, f)
            out = "/tmp/mt_out.bin"
            if os.path.exists(out): os.remove(out)
            rp = (mrel + "/" + f) if mrel else f
            r = subprocess.run(["mcopy", "-n", "-i", img, "::/" + rp, out], capture_output=True, text=True, env=env)
            if r.returncode != 0 or not os.path.exists(out):
                print("mcopy failed:", rp[:80], r.stderr.strip()[:100]); bad += 1; continue
            if open(src, "rb").read() != open(out, "rb").read():
                print("mtools content mismatch:", rp[:80]); bad += 1
    r = subprocess.run(["mdir", "-/", "-b", "-i", img, "::"], capture_output=True, text=True, env=env)
    listed = len([l for l in r.stdout.splitlines() if l.startswith("::/")])
    if listed != entries:
        print("mtools entry count", listed, "model", entries); bad += 1
    return bad

def run_case(name, mkfs, size_mb, seed, ops, partition=False):
    img = f"/tmp/{name}.img"
    exp = f"/tmp/{name}.exp"
    shutil.rmtree(exp, ignore_errors=True)
    if os.path.exists(img): os.remove(img)
    sh(f"truncate -s {size_mb}M {img}")
    start = 0
    if partition:
        sh(f"sgdisk -n 1:2048:0 -t 1:0700 {img}")
        sz = (size_mb * 2048) - 2048 - 34
        sh(f"mkfs.fat -F 32 {mkfs} --offset 2048 {img} {sz//2} >/dev/null 2>&1")
        start = 2048
    else:
        r = sh(f"mkfs.fat -F 32 {mkfs} {img}")
        if r.returncode != 0:
            print("mkfs failed", r.stderr); return 1
    pre = sh(f"fsck.fat -n {'--offset' if False else ''} {img} 2>&1")
    if not partition and pre.returncode != 0:
        print("fresh image fsck failed", pre.stdout); return 1
    r = sh(f"./host_test {img} {seed} {ops} {exp} {start}")
    print(r.stdout.strip().splitlines()[-1] if r.stdout.strip() else "", r.stderr[-300:] if r.returncode else "")
    fails = 0
    if r.returncode != 0:
        print(r.stdout[-1500:]); fails += 1
    if not partition:
        f = sh(f"fsck.fat -n -v {img} 2>&1")
        if f.returncode != 0:
            print("FSCK FAILED:\n", f.stdout[-1500:]); fails += 1
        fails += verify_mtools(img, exp)
    return fails

if __name__ == "__main__":
    total = 0
    cases = [
        ("c512_s1", "-s 1 -S 512", 64, 1, 400),
        ("c512_s8", "-s 8 -S 512", 128, 2, 500),
        ("c512_s2", "-s 2", 64, 3, 500),
        ("c512_s64", "-s 64", 512, 4, 300),
        ("c4096_s1", "-s 1 -S 4096", 128, 5, 400),
        ("c512_s4_fat2", "-s 4 -f 2", 96, 6, 500),
    ]
    for c in cases:
        print("==", c[0])
        total += run_case(*c)
    print("TOTAL FAILS", total)
