# Stage 3 — Real-Hardware Community Testing

Once `corv_mca` passes `newfs`, `fsck_ffs -fn`, and sustained I/O stress tests under Stage 2 86Box (`scsi_corvette.c`), package bootable NetBSD/i386 test media containing the lean **`PS2_CORVETTE`** kernel (default, ~3 MB, `options MCAVERBOSE`, `options SCSIDEBUG`, `DDB`) — or `CORV_KERNEL=GENERIC_CORVETTE` — together with the patched `/usr/mdec/boot` bootloader (`INT 15h AH=0xC7` fix):

- **Bootable CD-ROM ISO** (also cross-compiles and bundles `/usr/sbin/corvstat`):
  ```sh
  ./harness/stage3-release/build-test-iso.sh
  ```
- **Bootable 3.5" PS/2 Floppy Image** (1.44 MB HD default or `FLOPPY_KB=2880` for native 2.88 MB Model 90/95 ED drives with full unstripped DDB symbols):
  ```sh
  ./harness/stage3-release/build-test-floppy.sh
  FLOPPY_KB=2880 ./harness/stage3-release/build-test-floppy.sh
  ```

## What Testers Should Capture
1. Boot with serial console (`consdev com0` at the NetBSD boot prompt) or photograph the VGA console. If `fdc0` hangs on a PS/2 Model 95, select the boot menu entry with `userconf disable fdc`.
2. Collect the `corv0 at mca0 slot X` attach line, the `GET_POS_INFO` / `VPD` lines, `scsibus*` / `sd*` probe lines, and a `/usr/sbin/corvstat -1 -a` snapshot (or run `corvstat -a` interactively on an 80×24 VGA/serial console).
3. If any SCSI command fails, capture the `TSB err` line logged by `corv_intr_locked()` (or `Last TSB` in `corvstat`), and press `s` in `corvstat` (`sysctl -w hw.corv0.nosync=1`) if synchronous negotiation exhibits bus errors.
4. Share logs on [GitHub Issues](https://github.com/jfabienke/corvette-netbsd/issues), the VCFed IBM PS/2 forum, `comp.sys.ibm.ps2.hardware`, and `port-i386@netbsd.org`.

