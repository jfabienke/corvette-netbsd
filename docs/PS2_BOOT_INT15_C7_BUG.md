# NetBSD/i386 IBM PS/2 Bootloader Bug (`INT 15h AH=0xC7` Stack Overflow) — Independent Convergence

During Stage 2 full-system bring-up of NetBSD 11.99.11 (`PS2_CORVETTE`) on an emulated **IBM PS/2 Model 80 Type 3** (`ibmps2_m80_type3`) in 86Box, we independently encountered and diagnosed the exact same 23-year-old upstream NetBSD `/boot` bug that **Dave W. Plummer** (`@davepl1968`) independently hit on a physical **IBM PS/2 Model 95** (486DX-50, 64 MB RAM, IBM Corvette F/W SCSI) while bringing up NetBSD 11.1.

## 1. Identical Failure Mode

On both the emulated PS/2 Model 80 Type 3 (86Box, IBM BIOS `64F4355`/`64F4356`) and the physical PS/2 Model 95:

1. NetBSD's second-stage bootloader (`/usr/mdec/boot`) loads the entire ELF kernel cleanly to physical address `0x00100000` and prints the final hex size (e.g., `]=0x300550` for `PS2_CORVETTE` or `]=0x19da804` for `GENERIC_CORVETTE`).
2. Immediately after printing the byte count, `/boot` invokes `startprog()` to jump into the kernel — and the machine instantly resets in a loop.

## 2. Independent Root-Cause Traces

### 86Box PS/2 Model 80 Type 3 Trace (This Project)

Instrumenting `softresetx86_from()` and `pmodeint()` in Stage 2 86Box captured the exact fault immediately after `loadfile()` completed:

```text
PMODEINT num=06 soft=0 CS=0008(base=00000000) PC=00000003 oldpc=00000003
  CR0=60000011 CR3=00000000 ESP=0009efe0 EAX=00025c94 a20=2 m100k=66c70572 idtlim=03ff
UD: ECX=00000000 EDX=0000000a EBX=00000010 ESI=00025c7c EDI=0009efe4 EBP=00025c4c
  ESP=0009efe0 ivt0=f0002c1e st=00000000 00000010 00000000 00000000 00000000 00052fe4 00000000 003fffc0
```

- `a20=2` and `m100k=66c70572` confirmed A20 was enabled and `start()` (`movw $0x1234, 0x472`) was intact at `0x00100000`.
- `ECX=00000000` (`marks[MARK_ENTRY]`) and `st[5]=00000000` (`marks[MARK_END]`) showed `startprog()` had jumped to `0x00000000` instead of `0x00100000`.
- Executing the real-mode IVT at `0x00000000` (`1e 2c 00 f0`: `push %ds`, `sub $0, %al`, `LOCK` prefix `0xf0`) raised `#UD` (`num=06`) at `PC=00000003` with real-mode `idtlim=03ff`, cascading `#UD -> #GP -> #DF -> SOFT_RESET_SHUTDOWN`.
- Blocking `INT 15h AH=0xC7` (`getextmemps2()`) immediately resolved the reboot loop and booted `PS2_CORVETTE` cleanly into NetBSD 11.99.11.

### Physical PS/2 Model 95 Trace (Dave W. Plummer)

Instrumenting `/boot` directly to VGA memory on real Model 95 hardware (and reproducing the BIOS response in QEMU) pinned down the exact stack-overwrite geometry:

- NetBSD's `sys/arch/i386/stand/lib/getextmemx.c` allocates a **64-byte** stack struct for IBM PS/2 `INT 15h AH=0xC7` (*Return Memory-Map Information*):
  ```c
  #ifdef SUPPORT_PS2
  	struct {
  		uint16_t len;
  		uint32_t dta[8];
  		/* pad to 64 bytes - without this, machine would reset */
  		uint8_t __pad[30];
  	} __packed bufps2;
  #endif
  ```
- `sizeof(bufps2) == 2 + 32 + 30 == 64` bytes, whereas IBM's PS/2 BIOS specification requires **66 bytes minimum** (and **68 bytes** including the 2-byte length word).
- The 2–4 extra bytes written by `INT 15h AH=0xC7` overflowed directly into **saved `%ebx`** immediately adjacent on the stack — which held the caller's pointer to `marks[]` (`exec_netbsd`), corrupting it from `0x25998` to `0x20000` (zeroed memory).
- Consequently, `marks[MARK_ENTRY]` and `marks[MARK_END]` both read back as `0x00000000`, and `startprog()` jumped to `0x00000000` after loading the kernel to `0x00100000`.

## 3. Side-by-Side Comparison

| Observation | This Project (86Box Model 80 Type 3) | Dave W. Plummer (Physical Model 95) |
| :--- | :--- | :--- |
| Kernel loaded to `0x00100000` | Confirmed (`m100k=66c70572`, `]=0x300550`) | Confirmed (`0x00100000` intact after byte count) |
| Jump target in `startprog()` | `0x00000000` (`ECX=00000000`, `#UD` at `PC=00000003`) | `0x00000000` (corrupted `marks` pointer `0x25998 -> 0x20000`) |
| Offending BIOS call | `INT 15h AH=0xC7` (`getextmemps2()` in `getextmemx.c`) | `INT 15h AH=0xC7` (`getextmemps2()` in `getextmemx.c`) |
| Buffer shortfall | `bufps2` = 64 bytes (`2 + 32 + 30`) | `bufps2` = 64 bytes vs 66-byte min / 68-byte full table |
| Workaround / Fix | Blocked `INT 15h AH=0xC7` in Stage 2 kickstart floppy (86Box harness only) | Increased `bufps2` allocation to 68 bytes (3-byte binary patch / C fix `__pad[34]`) |

## 4. Upstream Fix & Stage 3 Physical Hardware Implications

1. **NetBSD `/usr/mdec/boot` fix required for real PS/2 hardware**: Because stock NetBSD 11 `/usr/mdec/boot` triggers this overflow on real IBM PS/2 Model 80/90/95 systems (not only unconfigured NVRAM), Stage 3 physical-hardware boot media should patch `sys/arch/i386/stand/lib/getextmemx.c` to expand `bufps2` to at least 68 bytes (e.g., `uint8_t __pad[34];` or `uint8_t __pad[38];` for 72-byte safety margin) and rebuild `/usr/mdec/boot`.
2. **PS/2 Model 95 `fdc0` level-triggered IRQ 6**: Plummer also hit an independent kernel issue with the floppy controller (`fdc0`) and MCA level-triggered IRQ 6 on the Model 95; disabling `fdc0` (via `userconf` `disable fdc` or `no fdc0` in a PS/2 kernel config) bypassed it.
3. **SCSI synchronous transfer on real Corvette silicon**: Plummer noted resolving a SCSI synchronous transfer issue before completing full read/write boot on physical Corvette hardware — an important checkpoint to verify during Stage 3 testing on physical 80C186/Cutlass silicon.
