#!/usr/bin/env python3
"""
run_stage2_acceptance.py -- Hardened Stage 2 86Box Acceptance Runner (S2.3-S2.8).

Addresses all R18 hardening requirements:
  1. Strict error checking: fails non-zero if dmesg contains ANY corv0
     timeout/abort/reset/offline/error line (no `grep || echo` false positive).
  2. Genuine 1/2/3-byte SCSI DATA OUT erratum test: runs `corv_shortwrite`
     (raw SCIOCCOMMAND 1-, 2-, and 3-byte SCCMD_WRITE) on /dev/rsd1d while
     concurrent `dd` streams on /dev/rsd2d, and verifies in 86box.log that
     all three lengths crossed the MCA bus serialized with zero erratum traps.
  3. Forced read-only filesystem consistency check: after a full cold reboot,
     runs `fsck_ffs -fn` (no automatic repairs!) on BOTH /dev/rsd1a and
     /dev/rsd2a before mounting and verifying all cksum & sha256 digests.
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


class Stage2Runner:
    def __init__(self, sock_path: str, log_path: str):
        self.s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.s.connect(sock_path)
        self.f = self.s.makefile("rw", buffering=1)
        self.logf = open(log_path, "w")
        self.ser_pos = 0
        self.all_buf = ""

    def close(self):
        try:
            self.cmd("quit")
        except Exception:
            pass
        try:
            self.s.close()
        except Exception:
            pass
        self.logf.close()

    def cmd(self, c: str):
        self.f.write(c + "\n")
        return json.loads(self.f.readline())

    def screen(self):
        t = self.cmd("text")
        return [
            bytes.fromhex(h).decode("latin1").rstrip()
            for h in t.get("chars", [])
            if bytes.fromhex(h).strip()
        ]

    def read_serial(self) -> str:
        r = self.cmd(f"serial read 1 {self.ser_pos}")
        data = bytes.fromhex(r.get("data", "")).decode("latin1", errors="replace")
        self.ser_pos = r.get("next", self.ser_pos)
        if data:
            sys.stdout.write(data)
            sys.stdout.flush()
            self.logf.write(data)
            self.logf.flush()
            self.all_buf += data
        return data

    def send_serial(self, text: str):
        raw = text.encode("latin1")
        for off in range(0, len(raw), 48):
            chunk = raw[off : off + 48].hex()
            self.cmd(f"serial write 1 {chunk}")
            self.cmd("step 150")
            self.read_serial()

    def boot_to_shell(self, label: str) -> str:
        start_pos = len(self.all_buf)
        print(f"\n================ {label} ================", flush=True)
        for i in range(8):
            self.cmd("step 10000")
            if any("161" in l or "163" in l or "165" in l for l in self.screen()):
                print(f"[{label}] POST ready at {(i + 1) * 10}s", flush=True)
                break
        self.cmd("key down 0x3b")
        self.cmd("key up 0x3b")
        for _ in range(90):
            self.cmd("step 3000")
            self.read_serial()
            chunk = self.all_buf[start_pos:]
            if "STAGE 2 CORVETTE BOOT READY" in chunk:
                self.cmd("step 3000")
                self.read_serial()
                return self.all_buf[start_pos:]
            if "panic:" in chunk or "\ndb>" in chunk:
                raise RuntimeError(f"Kernel panic during {label}")
        raise RuntimeError(f"Timeout waiting for shell during {label}")

    def run_sh(self, command: str, marker: str, max_steps: int = 180):
        start_pos = len(self.all_buf)
        self.send_serial(f"{command}\nprintf 'RC_%s=%d\\n' {marker} $?\n")
        pat = re.compile(rf"RC_{re.escape(marker)}=(\d+)")
        for _ in range(max_steps):
            self.cmd("step 2000")
            self.read_serial()
            chunk = self.all_buf[start_pos:]
            if "panic:" in chunk or "\ndb>" in chunk:
                raise RuntimeError(f"Kernel panic during {marker}")
            m = pat.search(chunk)
            if m:
                return int(m.group(1)), chunk
        raise RuntimeError(f"Timeout waiting for {marker}")


def check_dmesg_clean(runner: Stage2Runner, tag: str):
    """Strict negative check: fails non-zero if ANY corv0 error appears."""
    rc, out = runner.run_sh(
        "if dmesg | grep -iE 'corv0:.*(timeout|abort|reset|offline|error)'; then "
        "echo CORV_ERRORS_FOUND; false; else echo CORV_DMESG_CLEAN_OK; fi",
        tag,
        max_steps=60,
    )
    lines = [line.strip() for line in out.splitlines()]
    if rc != 0 or "CORV_ERRORS_FOUND" in lines or "CORV_DMESG_CLEAN_OK" not in lines:
        raise RuntimeError(f"{tag}: unexpected corv0 error in dmesg (rc={rc})")


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--86box", dest="bin86", default="build/86box-stage2/src/86Box")
    ap.add_argument("--vm-dir", default="build/stage2-vm")
    ap.add_argument("--roms", default="build/86box-roms")
    ap.add_argument("--sock", default="/tmp/86box-stage2-accept.sock")
    ap.add_argument("--log", default="build/stage2-vm/acceptance.log")
    args = ap.parse_args()

    shutil.copyfile("harness/stage2-corvette/vm/86box.cfg",
                    os.path.join(args.vm_dir, "86box.cfg"))
    b1_img = os.path.join(args.vm_dir, "corv-bus1-target4.img")
    if not os.path.exists(b1_img):
        with open(b1_img, "wb") as bf:
            bf.truncate(64 * 1024 * 1024)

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

    def launch_vm():
        if os.path.exists(args.sock):
            os.unlink(args.sock)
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
        for _ in range(80):
            if os.path.exists(args.sock):
                return proc
            time.sleep(0.1)
        proc.terminate()
        raise RuntimeError(f"86Box did not create socket {args.sock}")

    # Phase 1: Boot, run concurrent real 1/2/3-byte SCIOCCOMMAND + dual-bus R/W + clean unmount
    proc = launch_vm()
    try:
        r = Stage2Runner(args.sock, args.log)
        boot1 = r.boot_to_shell("BOOT 1: Native AH=C7 + Dual-Bus scsibus0/1 + 1/2/3B SCIOCCOMMAND")
        for needle in (
            "total memory = 32380 KB",
            "corv0 at mca0 slot 3 iobase 0x3540 irq 14 scsi-id 7",
            "corv0: 32-bit zero-copy DMA (17 S/G segments)",
            "scsibus0 at corv0 channel 0: 16 targets, 8 luns per target",
            "scsibus1 at corv0 channel 1: 16 targets, 8 luns per target",
            "sd0 at scsibus0 target 0 lun 0",
            "sd1 at scsibus0 target 4 lun 0",
            "sd2 at scsibus0 target 11 lun 0",
            "sd3 at scsibus1 target 4 lun 0",
        ):
            if needle not in boot1:
                raise RuntimeError(f"Missing expected boot line: {needle}")

        # Initialize sd3 (External Bus 1, Target 4) on first run, preen any prior
        # interrupted mount flag, then verify strict read-only fsck_ffs -fn on all 3
        rc, out = r.run_sh(
            "if ! fsck_ffs -fn /dev/rsd3a 2>&1 | grep -q 'Phase 5 - Check Cyl groups'; then "
            "disklabel sd1 > /tmp/dl3 && disklabel -R -r sd3 /tmp/dl3 && "
            "newfs -O 2 /dev/rsd3a >/dev/null; fi && "
            "fsck_ffs -p /dev/rsd1a /dev/rsd2a /dev/rsd3a >/dev/null && "
            "fsck_ffs -fn /dev/rsd1a && fsck_ffs -fn /dev/rsd2a && fsck_ffs -fn /dev/rsd3a",
            "PRE_FSCK_FN",
            max_steps=180,
        )
        if rc != 0 or out.count("** File system is already clean") < 3:
            raise RuntimeError(f"Pre-test read-only fsck_ffs -fn failed (rc={rc})")

        # Run genuine 1/2/3-byte SCIOCCOMMAND DATA OUT writes concurrently with raw 64 KB reads across buses
        rc, out = r.run_sh(
            "(dd if=/dev/rsd2d of=/dev/null bs=65536 count=64 2>/dev/null) & PID_DD2=$!; "
            "(dd if=/dev/rsd3d of=/dev/null bs=65536 count=64 2>/dev/null) & PID_DD3=$!; "
            "/usr/local/bin/corv_shortwrite /dev/rsd1d 5; RC_SW=$?; "
            "wait $PID_DD2; RC_DD2=$?; wait $PID_DD3; RC_DD3=$?; "
            "test $RC_SW -eq 0 && test $RC_DD2 -eq 0 && test $RC_DD3 -eq 0",
            "REAL_SHORTWRITE_CONCURRENT",
            max_steps=180,
        )
        if rc != 0 or "CORV_SHORTWRITE_OK" not in out:
            raise RuntimeError(f"Real 1/2/3-byte SCIOCCOMMAND test failed (rc={rc})")

        # Mount all 3 disks (scsibus0 t4 & t11 + scsibus1 t4), verify non-aliasing & live ldn_audit
        rc, _ = r.run_sh(
            "mkdir -p /tmp/mnt3 && "
            "mount /dev/sd1a /mnt && mount /dev/sd2a /mnt2 && mount /dev/sd3a /tmp/mnt3 && "
            "dd if=/netbsd of=/mnt/r18_verify.bin bs=65536 && "
            "dd if=/netbsd of=/mnt2/r18_verify.bin bs=65536",
            "R18_WRITE_B0",
            max_steps=180,
        )
        if rc != 0:
            raise RuntimeError(f"Bus 0 write failed (rc={rc})")

        rc, _ = r.run_sh(
            "{ printf 'CORV_BUS1_TARGET4_DISTINCT_HEADER\\n'; cat /netbsd; } > /tmp/mnt3/bus1_t4.bin && "
            "cmp /netbsd /mnt/r18_verify.bin && cmp /netbsd /mnt2/r18_verify.bin && "
            "! cmp -s /mnt/r18_verify.bin /tmp/mnt3/bus1_t4.bin && "
            "tail -c +35 /tmp/mnt3/bus1_t4.bin | cmp - /netbsd",
            "R18_WRITE_B1",
            max_steps=180,
        )
        if rc != 0:
            raise RuntimeError(f"Bus 1 write / non-aliasing check failed (rc={rc})")

        rc, cs_out = r.run_sh(
            "(dd if=/dev/rsd2d of=/dev/null bs=65536 count=64 2>/dev/null &) ; "
            "/usr/sbin/corvstat -n 2 -i 1 -a -m </dev/null",
            "CORVSTAT_LIVE",
            max_steps=120,
        )
        for cs_needle in (
            "corv0 [MCA 0x8efc Rev 0x077]",
            "ONLINE 32b Zero-Copy",
            "VPD1 IBM SCSI-2 F/W CORVETTE REV77",
            "ShortW(<4B): 15",
            "audit=0 (100% HW/SW parity)",
            "[8004 OK ]",
            "[8104 OK ]",
        ):
            if rc != 0 or cs_needle not in cs_out:
                raise RuntimeError(
                    f"Live corvstat check failed (rc={rc}, missing {cs_needle!r})"
                )

        rc, out = r.run_sh(
            "sha256 /mnt/r18_verify.bin /mnt2/r18_verify.bin > /mnt/r18_sha.txt && "
            "sha256 /tmp/mnt3/bus1_t4.bin > /tmp/mnt3/bus1_sha.txt && "
            "sysctl hw.corv0.ldn_audit && "
            "sync && umount /mnt && umount /mnt2 && umount /tmp/mnt3 && "
            "rm -rf /tmp/dl3 /tmp/mnt3 && sync && mount -u -r /",
            "R18_SYNC_AUDIT",
            max_steps=180,
        )
        if rc != 0 or "hw.corv0.ldn_audit = 0" not in out:
            raise RuntimeError(f"Dual-bus R18 sync / ldn_audit failed (rc={rc})")

        check_dmesg_clean(r, "BOOT1_DMESG_CLEAN")
        r.close()
    finally:
        proc.terminate()
        try:
            proc.wait(timeout=5)
        except Exception:
            proc.kill()

    # Check 86box.log from Boot 1 for genuine serialized 1-, 2-, and 3-byte DATA OUT + zero traps
    log1_text = open(emu_log, "r", errors="replace").read()
    if "ERRATUM TRAP" in log1_text:
        raise RuntimeError("86box.log recorded CORVETTE ERRATUM TRAP!")
    for nbytes in (1, 2, 3):
        needle = f"CORVETTE SHORT-WRITE SERIALIZED: {nbytes}-byte DATA OUT"
        if needle not in log1_text:
            raise RuntimeError(f"86box.log missing expected short-write proof: {needle}")
    print("[PASS] 86box.log verified genuine serialized 1-, 2-, and 3-byte SCSI DATA OUT (0 traps)", flush=True)

    # Phase 2: Full cold power-cycle -> forced read-only `fsck_ffs -fn` -> remount -> verify digests
    proc = launch_vm()
    try:
        r = Stage2Runner(args.sock, args.log + ".cold")
        r.boot_to_shell("BOOT 2: Cold Power-Cycle + Forced Read-Only fsck_ffs -fn (scsibus0 + scsibus1)")
        rc, fsck_out = r.run_sh(
            "fsck_ffs -fn /dev/rsd1a && fsck_ffs -fn /dev/rsd2a && fsck_ffs -fn /dev/rsd3a",
            "COLD_FSCK_FN",
            max_steps=180,
        )
        if rc != 0 or fsck_out.count("** File system is already clean") < 3:
            raise RuntimeError(f"Cold boot read-only fsck_ffs -fn failed (rc={rc})")

        rc, _ = r.run_sh(
            "mkdir -p /tmp/mnt3 && "
            "mount /dev/sd1a /mnt && mount /dev/sd2a /mnt2 && mount /dev/sd3a /tmp/mnt3 && "
            "cmp /netbsd /mnt/r18_verify.bin && cmp /netbsd /mnt2/r18_verify.bin && "
            "! cmp -s /mnt/r18_verify.bin /tmp/mnt3/bus1_t4.bin && "
            "tail -c +35 /tmp/mnt3/bus1_t4.bin | cmp - /netbsd",
            "COLD_CMP",
            max_steps=180,
        )
        if rc != 0:
            raise RuntimeError(f"Cold boot dual-bus cmp failed (rc={rc})")

        rc, _ = r.run_sh(
            "sha256 /mnt/r18_verify.bin /mnt2/r18_verify.bin > /tmp/r18_sha_cold.txt && "
            "cmp /mnt/r18_sha.txt /tmp/r18_sha_cold.txt && "
            "sha256 /tmp/mnt3/bus1_t4.bin > /tmp/bus1_sha_cold.txt && "
            "cmp /tmp/mnt3/bus1_sha.txt /tmp/bus1_sha_cold.txt && "
            "cksum /mnt/t4_*.bin > /tmp/t4_ck.txt && cmp /mnt/s27_cksum.txt /tmp/t4_ck.txt && "
            "cksum /mnt2/t11_*.bin > /tmp/t11_ck.txt && cmp /mnt2/s27_cksum.txt /tmp/t11_ck.txt",
            "COLD_DIGESTS",
            max_steps=180,
        )
        if rc != 0:
            raise RuntimeError(f"Cold boot digest verification failed (rc={rc})")

        rc, out = r.run_sh(
            "sysctl hw.corv0.ldn_audit && echo STAGE2_HARDENED_ACCEPTANCE_PASS && "
            "umount /mnt && umount /mnt2 && umount /tmp/mnt3 && "
            "rm -rf /tmp/*_cold.txt /tmp/*_ck.txt /tmp/mnt3 && sync && mount -u -r /",
            "COLD_AUDIT_UMOUNT",
            max_steps=180,
        )
        if rc != 0 or "STAGE2_HARDENED_ACCEPTANCE_PASS" not in out or "hw.corv0.ldn_audit = 0" not in out:
            raise RuntimeError(f"Cold boot ldn_audit / unmount failed (rc={rc})")

        check_dmesg_clean(r, "BOOT2_DMESG_CLEAN")
        r.close()
    finally:
        proc.terminate()
        try:
            proc.wait(timeout=5)
        except Exception:
            proc.kill()

    log2_text = open(emu_log, "r", errors="replace").read()
    if "ERRATUM TRAP" in log2_text:
        raise RuntimeError("86box.log recorded CORVETTE ERRATUM TRAP during cold boot!")

    print("\n=== STAGE 2 HARDENED ACCEPTANCE SUITE: ALL CHECKS PASSED ===", flush=True)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
