# INFOROM — ECC visibility and the EEN object

`a100_unlock` reads the card's ECC request from InfoROM (`gu_inforom_read()`,
`EEN` object) and, with `ecc=2`, forces ECC regardless of what it says.
Protection never depends on this: `ecc=2` writes the same registers with or
without EEN. What EEN changes is **visibility** — `nvidia-smi` reports ECC as
`N/A` on a card whose InfoROM has no A100 EEN object, because the driver's
`GPU_QUERY_ECC_STATUS` control call is a GA100 stub that reports
`NOT_SUPPORTED`. See [RISKS.md](RISKS.md#r2--ecc-已开但不可见没有可用的错误观测只能压低出险概率) for the full
mechanism.

This document is about the one thing that restores visibility: provisioning the
InfoROM with the EEN object, using `tools/inforom/patch_inforom.py`.

## What the tool does

`tools/inforom/patch_inforom.py` (brought over from gpu-unlock 3.0, where it
was validated on CMP 170HX cards converted to A100) performs one persistent
InfoROM write through NVFlash:

1. `--save` the current IFR to `original.ifr`, fsync it, and make it
   read-only. This is the only rollback path; the tool never attempts
   automatic rollback.
2. Parse the IFR (native NVFlash format, ROM directory v1.2) and reject
   anything ambiguous — duplicate/overlapping objects, unexpected
   `totalDataSize`, an IMG object it cannot validate.
3. Add the missing `EEN`/`ECC` objects, and optionally enable EEN
   (`--enable-ecc`): EEN is a journal where enabling means clearing one set
   bit in the first nonzero dword, preserving parity — the tool refuses an
   exhausted journal rather than guessing.
4. Update the IMG object's PCI identity to match the sysfs identity of the
   card in the machine. On a converted card (fuses say A100 `0x20b5`, InfoROM
   IMG still says the factory `0x20c2`) NVFlash refuses the write with
   "ID mismatch"; updating IMG makes the image consistent with the card.
   This is what makes a converted card writable at all — measured on ten
   CMP 170HX → A100 conversions, where every card hit the mismatch before the
   IMG update and none after it.
5. `--flashinforom`, then `--save` a fresh readback and verify **every**
   object against the patched image before reporting success. A failed write
   is never retried automatically: even a failed command may have written
   something, and the correct next step is a human reading `nvflash.log`.

The write is serialized machine-wide by an flock on
`/run/lock/a100-unlock-inforom.lock`, refuses to run with the NVIDIA driver
loaded (check both `/proc/modules` and the driver symlink), and refuses to
flash if the device identity, `original.ifr`, or `patched.ifr` changed between
the patch step and the flash step.

## What it does not do

- It does not flash the VBIOS. `--flashinforom` writes the InfoROM region
  only.
- It does not change ECC behaviour of the module. A card without EEN and
  `ecc=2` gets the same registers written as a card with EEN and `ecc=1`.
- It does not make counters appear by itself: visibility needs the driver to
  see EEN at init, which happens on the next cold boot after the flash.
- It has no rollback mode. `original.ifr` can be restored with
  `nvflash --flashinforom original.ifr` by hand; keep the backup directory on
  persistent storage.

## When to use it

Only if you want `nvidia-smi` to report ECC instead of `N/A`. Protection is
already there with `ecc=2`. The reasons people still provision EEN:

- ECC error counters (CE/UCE) become observable through NVML, so a silent
  DED storm is no longer invisible.
- `ecc=1` (board-consent mode) becomes meaningful.

Measured on the ten-card conversion host (2026-12-04): after provisioning,
`nvidia-smi --query-gpu=ecc.mode.current` reports `Enabled` on every card and
`dmesg` shows `ECC requested=enabled source=EEN` instead of
`source=EEN absent`.

## Usage

NVFlash (5.867.0 was used for the measurement above) and root are required.
The GPU must be unbound and the NVIDIA modules unloaded — the tool checks and
refuses otherwise. Boot with `modprobe.blacklist=nvidia` or run from a live
environment.

```sh
# Offline: inspect what would change, touching nothing
python3 tools/inforom/patch_inforom.py patch saved.ifr patched.ifr --enable-ecc

# On the target: backup + patch + flash + verify
sudo python3 tools/inforom/patch_inforom.py apply --bdf 0000:c1:00.0 \
    --backup-dir /root/vbios-backup --enable-ecc

# Everything but the flash
sudo python3 tools/inforom/patch_inforom.py apply --bdf 0000:c1:00.0 \
    --backup-dir /root/vbios-backup --enable-ecc --dry-run
```

Keep the whole backup directory (`original.ifr`, `patched.ifr`,
`readback.ifr`, `backup.json`, `nvflash.log`, and `verified.txt` after a
successful run). `/tmp` loses it on the next reboot.

## Tests

`tests/test_patch_inforom.py` covers the IMG identity rewrite, the EEN journal
parity, the directory/object validation rejections, and the flash workflow
(including the refuse-to-flash paths) against a mocked NVFlash — no GPU
needed. It needs Python ≥ 3.10 (`int.bit_count`).

```sh
python3 tests/test_patch_inforom.py
```

## Provenance

- Tool: gpu-unlock 3.0 `tools/patch_inforom.py` (same file, adapted paths and
  lock name), validated upstream on Ampere/Ada and validated here on
  CMP 170HX → A100 conversions (DEVID 0x20b5) on 2026-12-04: one first proof
  on a single card, then a 9-card batch (9/9 flashed, readback-verified, zero
  failures, zero bricks), every card hitting and surviving the IMG
  identity fix.
- The ID-mismatch mechanism and the manual fallback (patching the IMG device
  word at IFR offset 0x88 by hand when the tool is unavailable) are described
  in the CMP 170HX project notes; the tool supersedes the manual patch.
