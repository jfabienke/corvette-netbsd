#!/usr/bin/env python3
"""
build_kickstart.py -- Generate the reproducible 1.44 MB Stage 2 MCA kickstart
floppy image (mca-kickstart.flp) for 86Box IBM PS/2 Model 80 Type 3.

Because headless 86Box boots without an IBM Reference Diskette configuring the
8 KB extended NVRAM (POST 161/163/165), this minimal 223-byte real-mode boot
sector:
  1. Relocates itself from 0x0000:0x7C00 to 0x0000:0x0600.
  2. Enables MCA POS registers via port 0x96:
     - Slot 1 (0x08): POS2 = 0x01
     - Slot 2 (0x09, IBM ESDI): POS3 = 0x02, POS2 = 0x0D (enabled, ROM C800)
     - Slot 3 (0x0A, IBM Corvette 0x8EFC): POS3 = 0xEC (ID 7, arb C),
       POS4 = 0x3C, POS2 = 0x01 (enabled, I/O 0x3540)
  3. Initializes the ESDI option ROM at C800:0003.
  4. Installs a 29-byte INT 15h TSR in 1 KB stolen from BDA [0x413] that
     answers AX=0xE801 with 32 MB (AX=CX=0x3C00 = 15 MB, BX=DX=0x0100 = 16 MB)
     so NetBSD sees the full 32 MB configured in 86box.cfg despite unconfigured
     NVRAM. Native IBM BIOS INT 15h AH=0xC7 is left 100% UNBLOCKED so the
     patched NetBSD /usr/mdec/boot (getextmemx.c) is exercised end-to-end.
  5. Reads MBR (LBA 0) from BIOS drive 0x80 (ESDI) to 0x0000:0x7C00 and jumps.
"""
import sys

def build_boot_sector() -> bytes:
    code = bytearray()
    # 0x0000: cli; xor ax,ax; mov ds,ax; mov es,ax; mov ss,ax; mov sp,0x7c00
    code += b"\xfa\x31\xc0\x8e\xd8\x8e\xc0\x8e\xd0\xbc\x00\x7c"
    # Relocate 256 words from 0x7c00 -> 0x0600 and far-jump to 0x0000:0x061d
    code += b"\xbe\x00\x7c\xbf\x00\x06\xb9\x00\x01\xfc\xf3\xa5"
    code += b"\xea\x1d\x06\x00\x00"
    assert len(code) == 0x1d

    # Enable MCA slots via port 0x96 and POS ports 0x102..0x104
    # Slot 1 (0x08): POS2 = 0x01
    code += b"\xb0\x08\xe6\x96\xba\x02\x01\xb0\x01\xee"
    # Slot 2 (0x09, ESDI): POS3 = 0x02, POS2 = 0x0D
    code += b"\xb0\x09\xe6\x96\xba\x03\x01\xb0\x02\xee\xba\x02\x01\xb0\x0d\xee"
    # Slot 3 (0x0A, Corvette): POS3 = 0xEC, POS4 = 0x3C, POS2 = 0x01
    code += b"\xb0\x0a\xe6\x96\xba\x03\x01\xb0\xec\xee\xba\x04\x01\xb0\x3c\xee\xba\x02\x01\xb0\x01\xee"
    # Exit MCA setup mode (port 0x96 = 0) and sti
    code += b"\x30\xc0\xe6\x96\xfb"

    # Verify ESDI option ROM signature 0xAA55 at C800:0000 and call C800:0003
    code += b"\xb8\x00\xc8\x8e\xc0\x26\x81\x3e\x00\x00\x55\xaa\x75\x58"
    code += b"\x9a\x03\x00\x00\xc8"

    # Steal 1 KB from BDA 0040:0013 (0x0413) for INT 15h AX=0xE801 TSR
    code += b"\xfa\x31\xc0\x8e\xd8\xa1\x13\x04\x48\xa3\x13\x04\xc1\xe0\x06\x8e\xc0"
    # Copy 29-byte TSR from 0x06C7 -> ES:0000
    code += b"\xbe\xc7\x06\x31\xff\xb9\x1d\x00\xfc\xf3\xa4"
    # Save old INT 15h vector (0000:0054..0057) into ES:0019..001C and hook it
    code += b"\x8b\x1e\x54\x00\x26\x89\x1e\x19\x00"
    code += b"\x8b\x1e\x56\x00\x26\x89\x1e\x1b\x00"
    code += b"\xc7\x06\x54\x00\x00\x00\xa3\x56\x00\xfb"

    # Read ESDI MBR (drive 0x80, C=0 H=0 S=1) -> 0000:7C00 and jump
    code += b"\x31\xc0\x8e\xc0\xb8\x01\x02\xb9\x01\x00\xba\x80\x00\xbb\x00\x7c\xcd\x13"
    code += b"\x72\x0e\xb2\x80\xea\x00\x7c\x00\x00"

    # Error halts ('1' = no ESDI ROM, '2' = INT 13h read error)
    assert len(code) == 0xb8
    code += b"\xb8\x31\x0e\xcd\x10\xeb\x05"
    code += b"\xb8\x32\x0e\xcd\x10\xf4\xeb\xfd"

    # 29-byte INT 15h TSR (copied to ES:0000; offset 0x06C7 in sector):
    #   cmp ax, 0xE801; je .e801; jmp far cs:[0x19]
    # .e801:
    #   mov ax, 0x3C00; mov bx, 0x0100; mov cx, ax; mov dx, bx; sti; clc; retf 2
    assert len(code) == 0xc7
    tsr = bytearray()
    tsr += b"\x3d\x01\xe8\x74\x05"          # cmp ax, 0xe801; je +5
    tsr += b"\x2e\xff\x2e\x19\x00"          # jmp far ptr cs:[0x0019]
    tsr += b"\xb8\x00\x3c\xbb\x00\x01"      # ax=15360 KB (15M), bx=256*64 KB (16M)
    tsr += b"\x89\xc1\x89\xda"              # cx=ax, dx=bx
    tsr += b"\xfb\xf8\xca\x02\x00"          # sti; clc; retf 2
    tsr += b"\x00\x00\x00\x00"              # 0x19: old INT 15h off/seg patched at runtime
    assert len(tsr) == 29
    code += tsr

    sector = bytes(code) + b"\x00" * (510 - len(code)) + b"\x55\xaa"
    assert len(sector) == 512
    return sector

def main() -> int:
    out = sys.argv[1] if len(sys.argv) > 1 else "mca-kickstart.flp"
    sector = build_boot_sector()
    with open(out, "wb") as f:
        f.write(sector)
        f.write(b"\x00" * (1474560 - 512))
    print(f"Wrote {out} (1474560 bytes, native INT 15h AH=0xC7 unblocked)")
    return 0

if __name__ == "__main__":
    raise SystemExit(main())
