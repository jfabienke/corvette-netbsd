# Stage 3 — Real-Hardware Community Testing

Once `corv_mca` passes `newfs`, `fsck`, and sustained I/O stress tests under Stage 2 86Box (`scsi_corvette.c`), use `build-test-iso.sh` to package a self-contained NetBSD/i386 bootable ISO containing `GENERIC_CORVETTE` (`options MCAVERBOSE`, `options SCSIDEBUG`, `DDB`).

## What Testers Should Capture
1. Boot with serial console (`consdev com0` at the NetBSD boot prompt) or photograph the VGA console.
2. Collect the `corv0 at mca0 slot X` attach line, the `GET_POS_INFO` dump, and `scsibus*` / `sd*` probe lines.
3. If any SCSI command fails, capture the `TSB err` line logged by `corv_intr_locked()`.
4. Share logs on the VCFed IBM PS/2 forum, `comp.sys.ibm.ps2.hardware`, and `port-i386@netbsd.org`.
