import os, shutil, socket, subprocess, sys, time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OVMF_CODE = os.environ.get("OVMF_CODE", "/usr/share/OVMF/OVMF_CODE_4M.fd")
OVMF_VARS = os.environ.get("OVMF_VARS", "/usr/share/OVMF/OVMF_VARS_4M.fd")

KEYS = {" ": "spc", ".": "dot", "-": "minus", "\n": "ret", "_": "shift-minus", ":": "shift-semicolon", "/": "slash"}


RUN_COMMAND = os.environ.get("BLOOM_TEST_COMMAND", "modules test.mod")


def build_image(path, files):
    if os.path.exists(path):
        os.remove(path)
    subprocess.run(["truncate", "-s", "64M", path], check=True)
    subprocess.run(["mkfs.fat", "-F", "32", path], check=True, capture_output=True)
    env = dict(os.environ, MTOOLS_SKIP_CHECK="1")
    dirs = set()
    for dst in files:
        parts = dst.split("/")[:-1]
        for i in range(1, len(parts) + 1):
            dirs.add("/".join(parts[:i]))
    for d in sorted(dirs):
        subprocess.run(["mmd", "-i", path, "::/" + d], check=True, capture_output=True, env=env)
    for dst, src in files.items():
        subprocess.run(["mcopy", "-i", path, src, "::/" + dst], check=True, env=env)


def monitor(sock, cmd, wait=0.05):
    sock.sendall((cmd + "\n").encode())
    time.sleep(wait)
    try:
        sock.recv(65536)
    except Exception:
        pass


def type_text(sock, text):
    for ch in text:
        key = KEYS.get(ch, ch)
        monitor(sock, "sendkey " + key, 0.06)


def run(name, files, commands, boot_wait=22, shots=None):
    img = f"/tmp/bt_{name}.img"
    build_image(img, files)
    vars_copy = f"/tmp/bt_{name}_vars.fd"
    shutil.copy(OVMF_VARS, vars_copy)
    sockpath = f"/tmp/bt_{name}.sock"
    if os.path.exists(sockpath):
        os.remove(sockpath)
    q = subprocess.Popen([
        "qemu-system-x86_64", "-machine", "q35", "-m", "512", "-display", "none", "-vga", "std",
        "-drive", f"if=pflash,format=raw,readonly=on,file={OVMF_CODE}",
        "-drive", f"if=pflash,format=raw,file={vars_copy}",
        "-drive", f"format=raw,file={img}",
        "-monitor", f"unix:{sockpath},server,nowait",
    ] + (["-drive", "if=none,id=nv0,format=raw,file=" + os.environ["BLOOM_TEST_NVME"], "-device", "nvme,drive=nv0,serial=bloom"] if os.environ.get("BLOOM_TEST_NVME") else []) + (["-device", "qemu-xhci,id=xhci", "-drive", "if=none,id=ud0,format=raw,file=" + os.environ["BLOOM_TEST_USB"], "-device", "usb-storage,bus=xhci.0,drive=ud0"] if os.environ.get("BLOOM_TEST_USB") else []) + ([] if os.environ.get("BLOOM_TEST_NO_AUDIO") else [
        "-audiodev", os.environ.get("BLOOM_TEST_AUDIODEV", "none,id=snd0"), "-device", "intel-hda", "-device", "hda-duplex,audiodev=snd0",
    ]), stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    shots = shots or {}
    try:
        for _ in range(100):
            if os.path.exists(sockpath):
                break
            time.sleep(0.1)
        s = socket.socket(socket.AF_UNIX)
        s.connect(sockpath)
        s.settimeout(0.3)
        time.sleep(0.3)
        time.sleep(shots.get("early_at", 0))
        if "early" in shots:
            monitor(s, f"screendump {shots['early']}", 0.5)
        time.sleep(boot_wait)
        for cmd, out in commands:
            if cmd.startswith("!"):
                monitor(s, cmd[1:], 0.3)
            elif cmd.startswith("@"):
                for key in cmd[1:].split(","):
                    monitor(s, "sendkey " + key, 0.15)
            else:
                type_text(s, cmd + "\n")
            time.sleep(1.5)
            if out:
                monitor(s, f"screendump {out}", 0.7)
    finally:
        q.kill()
        q.wait()


def ppm_to_png(ppm, png):
    from PIL import Image
    Image.open(ppm).save(png)


if __name__ == "__main__":
    flash = os.path.join(ROOT, "flash")
    base = {
        "EFI/BOOT/BOOTX64.EFI": os.path.join(flash, "EFI/BOOT/BOOTX64.EFI"),
        "KERNEL.BIN": os.path.join(flash, "KERNEL.BIN"),
    }
    scenario = sys.argv[1] if len(sys.argv) > 1 else "normal"
    files = dict(base)
    if scenario in ("normal", "required_missing"):
        for extra in ("TEST.MOD", "AHCI.BDR", "NVME.BDR", "HDA.BDR", "HELLO.BDR", "HELLO.BAP"):
            files["BLOOM/" + extra] = os.path.join(flash, "BLOOM/" + extra)
    if scenario == "normal":
        files["BLOOM/MODULES.CFG"] = os.path.join(flash, "BLOOM/MODULES.CFG")
    elif scenario == "required_missing":
        cfg = "/tmp/bt_req.cfg"
        open(cfg, "w").write("# test\nrequired TEST.MOD\nrequired GONE.MOD\noptional ALSO_GONE.MOD\noptional ..\\EVIL.MOD\nbogus line here\n  optional   TEST.MOD  # again\n")
        files["BLOOM/MODULES.CFG"] = cfg
    elif scenario == "no_cfg":
        files["BLOOM/TEST.MOD"] = os.path.join(flash, "BLOOM/TEST.MOD")
    elif scenario == "no_dir":
        pass
    run(scenario, files, [("modules", f"/tmp/bt_{scenario}_a.ppm"), (RUN_COMMAND, f"/tmp/bt_{scenario}_b.ppm")],
        shots={"early": f"/tmp/bt_{scenario}_boot.ppm", "early_at": 4})
    for suffix in ("boot", "a", "b"):
        p = f"/tmp/bt_{scenario}_{suffix}.ppm"
        if os.path.exists(p):
            ppm_to_png(p, p.replace(".ppm", ".png"))
            print("shot", p.replace(".ppm", ".png"))
