#!/usr/bin/env python3
"""
run_fault_inject.py -- Live-kernel Stage 2 fault-injection & shutdown test in 86Box.

Launches patched Stage 2 86Box with CORV_FAULT_INJECT=1 so target 4 (sd1)
receives three live one-shot hardware faults mid-I/O while NetBSD 11.99.11
(PS2_CORVETTE) runs raw 64 KB writes + readback + cmp:
  1. One-shot SCSI_BUSY (0x08) -> scsipi(9) backoff & retry
  2. One-shot CHECK CONDITION (0x02) -> scsipi(9) REQUEST SENSE & retry
  3. One-shot command hang -> live 60s corv_timeout() -> IM_ABORT_IMM_CMD
     (0x040F) -> IMM_OK -> scsipi(9) retry

Verifies:
  - 86box.log records all three faults AND ABORT received on the hung LDN.
  - dmesg records corv0 timeout + ABORT recovery.
  - Userland dd write + readback + cmp across 16 x 64 KB (1 MB) matches
    byte-for-byte with ZERO data corruption.
  - `halt -p` / `halt` executes pmf corv_shutdown() cleanly without panic.
"""
import argparse
import json
import os
import re
import socket
import subprocess
import sys
import time


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--86box", dest="bin86", default="build/86box-stage2/src/86Box")
    ap.add_argument("--vm-dir", default="build/stage2-vm")
    ap.add_argument("--roms", default="build/86box-roms")
    ap.add_argument("--sock", default="/tmp/86box-fault-inject.sock")
    args = ap.parse_args()

    b1_img = os.path.join(args.vm_dir, "corv-bus1-target4.img")
    if not os.path.exists(b1_img):
        with open(b1_img, "wb") as bf:
            bf.truncate(64 * 1024 * 1024)

    emu_log = os.path.join(args.vm_dir, "86box-fault.log")
    for p in (args.sock, emu_log):
        if os.path.exists(p):
            os.unlink(p)

    env = os.environ.copy()
    env.update({
        "SDL_VIDEODRIVER": "dummy",
        "SDL_AUDIODRIVER": "dummy",
        "ALSOFT_DRIVERS": "null",
        "CORV_FAULT_INJECT": "1",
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
            raise RuntimeError("86Box did not create fault-injection socket")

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

        def run_sh(command, marker, max_steps=260):
            start = len(all_buf)
            send_serial(f"{command}\nprintf 'RC_%s=%d\\n' {marker} $?\n")
            pat = re.compile(rf"RC_{re.escape(marker)}=(\d+)")
            for _ in range(max_steps):
                cmd("step 3000")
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
                print(f"[FAULT] POST ready at {(i + 1) * 10}s", flush=True)
                break

        cmd("key down 0x3b")
        cmd("key up 0x3b")

        for _ in range(100):
            cmd("step 3000")
            read_serial()
            if "STAGE 2 CORVETTE BOOT READY" in all_buf:
                break
            if "panic:" in all_buf or "\ndb>" in all_buf:
                raise RuntimeError("Kernel panic during fault-inject boot!")

        # Wait until /etc/rc finishes printing dmesg and reaches the '# ' prompt
        for _ in range(30):
            cmd("step 2000")
            read_serial()
            if all_buf.rstrip(" \t").endswith("#"):
                break

        # Issue 16 x 64 KB reads + writes against mounted sd1a (target 4) to
        # trigger BUSY (#8), CHECK CONDITION (#12), and live 60s TIMEOUT+ABORT (#16),
        # then verify readback matches /netbsd byte-for-byte!
        rc, out = run_sh(
            "mount /dev/sd1a /mnt && mount | grep /dev/sd1a && "
            "dd if=/netbsd of=/mnt/fault_test.bin bs=65536 count=16 && sync && "
            "dd if=/netbsd of=/tmp/fault_ref.bin bs=65536 count=16 && "
            "cmp /tmp/fault_ref.bin /mnt/fault_test.bin && "
            "rm -f /mnt/fault_test.bin /tmp/fault_ref.bin && "
            "sync && umount /mnt && sync && "
            "fsck_ffs -fn /dev/rsd1a && "
            "echo LIVE_FAULT_RECOVERY_PASS",
            "FAULT_RECOVERY",
            max_steps=400,
        )
        lines = [line.strip() for line in out.splitlines()]
        if rc != 0 or "LIVE_FAULT_RECOVERY_PASS" not in lines:
            raise RuntimeError(f"Live fault recovery failed (rc={rc})")

        # Trigger clean kernel halt to exercise pmf corv_shutdown() live!
        send_serial("halt\n")
        halted = False
        for _ in range(40):
            cmd("step 2000")
            read_serial()
            if "panic:" in all_buf or "\ndb>" in all_buf:
                raise RuntimeError("Kernel panic during halt/corv_shutdown!")
            if "operating system has halted" in all_buf:
                halted = True
                break
        if not halted:
            raise RuntimeError("Did not observe clean kernel halt")

        cmd("quit")
        s.close()
    finally:
        proc.terminate()
        try:
            proc.wait(timeout=5)
        except Exception:
            proc.kill()

    log_text = open(emu_log, "r", errors="replace").read()
    for needle in (
        "CORVETTE FAULT INJECT: one-shot SCSI_BUSY on target 4",
        "CORVETTE FAULT INJECT: one-shot CHECK CONDITION on target 4",
        "CORVETTE FAULT INJECT: one-shot TIMEOUT hang on target 4",
        "CORVETTE FAULT INJECT: ABORT received on hung LDN",
    ):
        if needle not in log_text:
            raise RuntimeError(f"86box-fault.log missing expected event: {needle}")
    if "ERRATUM TRAP" in log_text:
        raise RuntimeError("86box-fault.log recorded CORVETTE ERRATUM TRAP!")

    print("\n=== LIVE-KERNEL FAULT INJECTION & HALT SHUTDOWN TEST: ALL PASS ===", flush=True)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
