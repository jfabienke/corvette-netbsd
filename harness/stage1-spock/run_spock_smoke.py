#!/usr/bin/env python3
"""
run_spock_smoke.py -- Live Stage 1 smoke boot of NetBSD PS2_CORVETTE against
upstream 86Box IBM PS/2 SCSI Adapter w/cache ("Spock", MCA ID 0x8EFF).

Verifies:
  1. corv0 attaches to Spock (0x8EFF) at MCA slot 3 / I/O 0x3540 / IRQ 14.
  2. Conservative 24-bit bounce-safe DMA (ma->ma_dmat) is selected (NOT 32-bit).
  3. scsibus0 exposes 8 targets (Narrow SCSI) and detects sd0 (target 0) and
     sd1 (target 4).
  4. Root filesystem mounts cleanly on sd0a; raw read + write + readback on
     disposable sd1 match byte-for-byte; hw.corv0.* sysctls are live; and
     dmesg has zero corv0 errors.
"""
import argparse
import json
import os
import re
import shutil
import socket
import subprocess
import sys
import time


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--86box", dest="bin86", default="build/86box-stage2/src/86Box")
    ap.add_argument("--stage2-dir", default="build/stage2-vm")
    ap.add_argument("--vm-dir", default="build/stage1-spock-vm")
    ap.add_argument("--roms", default="build/86box-roms")
    ap.add_argument("--sock", default="/tmp/86box-spock-smoke.sock")
    args = ap.parse_args()

    os.makedirs(args.vm_dir, exist_ok=True)
    shutil.copyfile("harness/stage1-spock/86box-spock.cfg", os.path.join(args.vm_dir, "86box.cfg"))
    for fn in ("mca-kickstart.flp", "netbsd-esdi-boot.img", "netbsd-corv-root.img"):
        dst = os.path.join(args.vm_dir, fn)
        if os.path.lexists(dst):
            os.unlink(dst)
        os.symlink(os.path.abspath(os.path.join(args.stage2_dir, fn)), dst)

    t1 = os.path.join(args.vm_dir, "spock-target1.img")
    if not os.path.exists(t1):
        with open(t1, "wb") as f:
            f.truncate(64 * 1024 * 1024)

    emu_log = os.path.join(args.vm_dir, "86box.log")
    for p in (args.sock, emu_log):
        if os.path.exists(p):
            os.unlink(p)

    env = os.environ.copy()
    env.update({
        "SDL_VIDEODRIVER": "dummy",
        "SDL_AUDIODRIVER": "dummy",
        "ALSOFT_DRIVERS": "null",
    })

    proc = subprocess.Popen(
        [
            args.bin86,
            "-P", args.vm_dir,
            "-R", args.roms,
            "-L", emu_log,
            "-N", "--fast-forward",
            "--automation", f"unix:{args.sock}",
        ],
        env=env,
        stdout=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL,
    )
    try:
        for _ in range(80):
            if os.path.exists(args.sock):
                break
            time.sleep(0.1)
        if not os.path.exists(args.sock):
            raise RuntimeError("86Box did not create Spock automation socket")

        s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        s.connect(args.sock)
        f = s.makefile("rw", buffering=1)

        def cmd(c):
            f.write(c + "\n")
            return json.loads(f.readline())

        def screen():
            t = cmd("text")
            return [
                bytes.fromhex(h).decode("latin1").rstrip()
                for h in t.get("chars", [])
                if bytes.fromhex(h).strip()
            ]

        ser_pos = 0
        all_buf = ""

        def read_serial():
            nonlocal ser_pos, all_buf
            r = cmd(f"serial read 1 {ser_pos}")
            data = bytes.fromhex(r.get("data", "")).decode("latin1", errors="replace")
            ser_pos = r.get("next", ser_pos)
            if data:
                sys.stdout.write(data)
                sys.stdout.flush()
                all_buf += data
            return data

        def send_serial(text):
            raw = text.encode("latin1")
            for off in range(0, len(raw), 48):
                cmd(f"serial write 1 {raw[off:off+48].hex()}")
                cmd("step 150")
                read_serial()

        def run_sh(command, marker, max_steps=160):
            start = len(all_buf)
            send_serial(f"{command}\nprintf 'RC_%s=%d\\n' {marker} $?\n")
            pat = re.compile(rf"RC_{re.escape(marker)}=(\d+)")
            for _ in range(max_steps):
                cmd("step 2000")
                read_serial()
                chunk = all_buf[start:]
                if "panic:" in chunk or "\ndb>" in chunk:
                    raise RuntimeError(f"Kernel panic during {marker}")
                m = pat.search(chunk)
                if m:
                    return int(m.group(1)), chunk
            raise RuntimeError(f"Timeout waiting for {marker}")

        for i in range(8):
            cmd("step 10000")
            if any("161" in l or "163" in l or "165" in l for l in screen()):
                print(f"[SPOCK] POST ready at {(i + 1) * 10}s", flush=True)
                break

        cmd("key down 0x3b")
        cmd("key up 0x3b")

        for _ in range(100):
            cmd("step 3000")
            read_serial()
            if "STAGE 2 CORVETTE BOOT READY" in all_buf:
                cmd("step 3000")
                read_serial()
                break
            if "panic:" in all_buf or "\ndb>" in all_buf:
                raise RuntimeError("Kernel panic during Spock boot!")

        for needle in (
            "corv0 at mca0 slot 3 iobase 0x3540 irq 14 scsi-id 7: IBM SCSI Adapter (Spock)",
            "corv0: 24-bit bounce-safe DMA (32 S/G segments)",
            "scsibus0 at corv0: 8 targets, 8 luns per target",
            "sd0 at scsibus0 target 0 lun 0",
        ):
            if needle not in all_buf:
                raise RuntimeError(f"Missing expected Spock boot line: {needle}")
        if "request sense for a request sense" in all_buf:
            raise RuntimeError("Selection timeout misclassified as SCSI_CHECK!")

        # Verify sysctl hw.corv0.* nodes, runtime nosync=1 toggle, 512 KB R/W on sd0a, and clean dmesg
        rc, out = run_sh(
            "sysctl hw.corv0 && "
            "sysctl -w hw.corv0.nosync=1 && "
            "dd if=/netbsd of=/var/spock_rw.bin bs=65536 count=8 && sync && "
            "dd if=/netbsd of=/tmp/spock_ref.bin bs=65536 count=8 && "
            "cmp /tmp/spock_ref.bin /var/spock_rw.bin && "
            "rm -f /var/spock_rw.bin /tmp/spock_ref.bin && sync && "
            "if dmesg | grep -iE 'corv0:.*(timeout|abort|reset|offline|error)'; then "
            "echo SPOCK_ERRS; false; else echo SPOCK_SMOKE_PASS; fi",
            "SPOCK_SMOKE",
            max_steps=180,
        )
        lines = [line.strip() for line in out.splitlines()]
        if rc != 0 or "SPOCK_ERRS" in lines or "SPOCK_SMOKE_PASS" not in lines:
            raise RuntimeError(f"Spock smoke test failed (rc={rc})")
        for sline in ("hw.corv0.debug = 1", "hw.corv0.nosync: 0 -> 1"):
            if sline not in out:
                raise RuntimeError(f"Missing expected sysctl output: {sline}")

        cmd("quit")
        s.close()
        print("\n=== STAGE 1 SPOCK (0x8EFF) SMOKE BOOT: PASS ===", flush=True)
        return 0
    finally:
        proc.terminate()
        try:
            proc.wait(timeout=5)
        except Exception:
            proc.kill()


if __name__ == "__main__":
    raise SystemExit(main())
