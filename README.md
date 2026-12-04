# a100-unlock-lite

A Linux kernel module for a **CMP 170HX that has already been flashed to A100**
(GA100, `10de:20b5`). It does not touch the NVIDIA driver. Before the driver
binds the card, it runs one register transaction that turns on what the
conversion left off:

| Capability | Switch |
|---|---|
| FP64 and full SM speed | `fma` |
| 4 extra SM units | `sm_reconfig` |
| PCIe P2P | `p2p` |
| HBM ECC | `ecc` |
| Memory clock control | `a100_mclk_ndiv` + sysfs |
| HBM idle downclocking | `a100_hbm_idle_ms` / `a100_hbm_idle_ndiv` (off by default) |

FP64, P2P and ECC are written in one transaction at boot. The memory clock and
the idle governor are driven by the same module after the driver has bound.

Chinese: [`README_zh.md`](README_zh.md).

## What is actually verified

Measured on a converted CMP 170HX (A100 80GB PCIe), Debian 13, kernel 6.12.118,
driver 615.71.09:

- The boot transaction succeeded and logged `unlocked`; the FP64, P2P and ECC
  configuration writes read back correctly.
- Memory clock went from 1512 MHz to **1728 MHz** (NDIV 64), PLL coefficient
  `0x00014001` confirmed by readback.
- CUDA reports **122 SM** with `sm_reconfig` on. That is above A100 80GB PCIe's
  spec-sheet 108 and below a whole GA100's 128: the fuses on a converted card
  set their own floor, and this switch adds the last 4 on top of it.
- **Driver-side behaviour is not verified** for FP64, P2P and ECC. Configured
  and read back is not the same as observed in an application — see
  [`docs/VALIDATION.md`](docs/VALIDATION.md) before you rely on any of them.

Two things that surprise people:

- `nvidia-smi` will **not** show the overclocked memory clock. A100's memory
  clock field is a fixed value reported by RM (always 1512). Read
  `/sys/kernel/a100_unlock/<bdf>/mclk_mhz` instead.
- `nvidia-smi` reports ECC as `N/A`, always. ECC is genuinely on
  (`hbm_ecc=1`, and a full 80 GiB scrub runs), but this card's InfoROM has no
  A100 EEN object, so the driver's ECC query returns `NOT_SUPPORTED`. Keep
  `ecc=2` anyway: protection runs whether or not the counters are visible.
  If you want counters instead of `N/A`, the EEN object can be provisioned
  with a persistent InfoROM write — see [`docs/INFOROM.md`](docs/INFOROM.md).

## What your card must be

1. **Already an A100.** Fuses changed, genuine A100 VBIOS (92.00.A0.00.03)
   flashed, `lspci -nd ::0302` reports `10de:20b5`. A card still reporting as
   CMP 170HX is not supported and the module will say `no supported card`.
2. **Secure Boot off**, or you sign the module yourself.
3. **That card's DMA bypasses the IOMMU.** Often this means `iommu=pt` on the
   command line; if the BIOS has IOMMU disabled and the card is in no group,
   you do not need it. The test is "DMA passes through", not "the flag is
   present" — see [`docs/RISKS.md`](docs/RISKS.md) R5.
4. A build tree for the running kernel, plus `dkms`, on the target machine.

## Install

From the repository root, on the target machine:

```sh
./packaging/install.sh --dry-run    # see what it would do, touch nothing
sudo ./packaging/install.sh         # build, dkms, firmware, initramfs, CLI
```

The installer never touches the bootloader and never loads or unloads the
driver, so nothing disturbs the card until you reboot.

## Turn the features on

```sh
sudo a100-config set --preset unlocked --targets detect   # record what to enable
sudo a100-config apply                                    # shows a diff, then asks
# full power cycle (not reboot), then:
sudo a100-config verify
```

Three layers, one job each: `set` writes the config file, `apply` writes the
bootloader, a cold boot makes it real. A command exiting 0 does not mean the
card changed.

`--preset unlocked` is `fma=on sm_reconfig=on p2p=on ecc=2`. Memory clock and
idle downclocking are **not** included; ask for them explicitly.

`apply` only writes the one backend it can back out of — `/etc/default/grub`
plus `update-grub`. It backs up first, re-reads the generated config, and
restores the backup if they disagree. On a systemd-boot or `grub2-mkconfig`
machine it refuses and prints the hand-edit route instead. Full command
reference: [`docs/CONFIG.md`](docs/CONFIG.md).

### `set` options

| Option | Values | What it sets |
|---|---|---|
| `--preset unlocked` | — | the four cold-boot switches at once: `fma=on sm_reconfig=on p2p=on ecc=force` |
| `--targets detect` | — | scan `lspci -Dn` for `10de:20b5`, write the full BDFs |
| `--targets clear` | — | name no card; the module stays inert even when loaded |
| `--target <bdf\|vendor:device>` | repeatable | name one card; each occurrence replaces the whole list |
| `--fma` | `on` `off` `default` | FP64 and full SM speed |
| `--sm-reconfig` | `on` `off` `default` | the 4 extra SM units |
| `--p2p` | `on` `off` `default` | PCIe peer-to-peer |
| `--ecc` | `off` `auto` `force` `default` | HBM ECC. `auto` = `ecc=1` (only if the board asks), `force` = `ecc=2` — what a converted card needs |
| `--mclk <MHz>` | `default` | memory clock; MHz is converted to NDIV (`27 × NDIV`) |
| `--hbm-idle <ms>` | `default` | idle time before downclocking, `0` = off |
| `--hbm-idle-ndiv <n>` | `default` | NDIV used while idle |
| `--once` | — | with the three runtime options: write sysfs only, persist nothing |
| `--dry-run` | — | print what would happen, write neither file nor sysfs |

A value of `default` deletes the key, which means "follow the module default".
The other commands are `status` (config / this boot / readback side by side),
`unset <KEY>...`, `verify` (post-boot check), `doctor` (installation diagnosis),
`help` and `version`.

Three things people actually do:

```sh
# full unlock on both cards, no overclock
sudo a100-config set --preset unlocked --targets detect
sudo a100-config apply          # then power-cycle, then verify

# try 1728 MHz for this boot only, keep nothing
sudo a100-config set --mclk 1728 --once
cat /sys/kernel/a100_unlock/0000:41:00.0/mclk_mhz

# stop unlocking, keep everything installed
sudo a100-config set --targets clear && sudo a100-config apply
```

Nothing is enabled out of the box: with an empty `targets` the module returns
before it reads PCI, so an installed module does nothing until you name a card.

## Risk, in three lines

- Do not run work on this machine that you cannot lose. **Power-cycling the
  card returns it to the unlocked state** — this module never writes VBIOS,
  fuses or memory geometry — but a bad memory clock or an ECC event can corrupt
  the job and filesystem on top first, and that part does not come back.
- You need to be able to cut power physically. If the card is left in a bad
  state, `reboot` is not enough.
- The worst case is not "a feature did not turn on", it is a memory controller
  that has to be reset by pulling power.

Read [`docs/RISKS.md`](docs/RISKS.md) before you start. Work through
[`docs/VALIDATION.md`](docs/VALIDATION.md) stage by stage and stop at the first
stage that fails.

## Uninstall

```sh
sudo ./packaging/remove.sh
```

Removes the dkms module, firmware, modprobe and initramfs drop-ins, the CLI and
its config, and strips every `a100_unlock.*` token from the bootloader before
regenerating it. `--keep-config` keeps the config file. **Cold boot afterwards**
so the register state goes away with the power.

To disable temporarily instead: `sudo a100-config set --targets clear`, then
`apply`, then cold boot.

## What it does not do

Changes no memory geometry, timings or capacity; touches no PCIe link, does no
relink, does not resize BAR1; writes no fuses; does not load, unload or patch
the NVIDIA driver; does not replace user-space components. The only bootloader
write that ever happens is the one you trigger with `a100-config apply`.

## Where this fits in the chain

Unlocking a 170HX is a longer job than this module: dump the card, derive a
per-card plan, open the fuse gate, prove the plan volatilely, and only then
decide whether to burn anything. **This module takes the branch that never
burns** — it replays the volatile overlay at every boot, which the community
guide names explicitly as the reversible place to stop.

None of the following is needed to use this module, and none of it is
affiliated with it.

| Project | What it is |
|---|---|
| [Allspark: CMP 170HX to A100 unlock guide](https://cmp.wiki/wiki/Allspark:_CMP_170HX_to_A100_unlock_guide) (cmp.wiki) | The community walkthrough of the whole chain — fuse dump, per-card plan, opening the gate, volatile test, burn, A100 VBIOS. The register-level claims this module implements at boot are argued there. |
| [nvflashk-linux](https://github.com/y0usaf/nvflashk-linux) | An auditable patcher that makes a user-supplied Linux NVFlash accept a mismatched VBIOS: the step that gets a 170HX to report as an A100 in the first place. |
| [cmp170hx-ffcalc](https://github.com/sayhellotojungle/cmp170hx-ffcalc) | Computes and cross-checks a card's FF unlock data, and reports what its fuses could still yield (VRAM / SMs / PCIe). It burns fuses — irreversible, and deliberately out of scope here. |
| [esp32-ga100vfi](https://github.com/sayhellotojungle/esp32-ga100vfi) | An ESP32-S3 voltage-glitch rig for opening that gate on a card that will not open any other way. Same destination, hardware route, fuses burned all the same. |
| [gpu-unlock](https://github.com/Zagitta/gpu-unlock) | Zagitta's module for GeForce 20/30/40 tensor throughput. This repository is derived from its 3.0.0-beta and shares the V67/PLM plus pre-driver-timing approach. |

## More

- [`AGENTS.md`](AGENTS.md) — deployment guide written for an AI agent: checks, decision points, troubleshooting
- [`docs/CONFIG.md`](docs/CONFIG.md) — every `a100-config` command, the config format, apply's safety mechanisms
- [`docs/FEATURES.md`](docs/FEATURES.md) — which registers each feature writes, and why
- [`docs/ARCHITECTURE.md`](docs/ARCHITECTURE.md) — the two layers, transaction stages, runtime gating
- [`docs/RISKS.md`](docs/RISKS.md) — risk register, read before you start
- [`docs/BUILD-ON-TARGET.md`](docs/BUILD-ON-TARGET.md) — building, firmware extraction, target-machine details
- [`firmware/NOTICE.md`](firmware/NOTICE.md) — where the firmware comes from, and its licence

Development happens on macOS. Without a kernel tree, build-check in a container:

```sh
./scripts/build-in-docker.sh          # wipes build/kmod/, fails hard if the .ko is missing
bash packaging/tests/test-a100-config.sh   # runs inside a fake root; never touches /etc
```

## Licence

GPL-2.0-only. Derived from gpu-unlock 3.0.0-beta, carrying cmpunlocker's PLM
tables and Petri Krohn's Booter gadget chain. The NVIDIA firmware binaries are
not part of this repository; `packaging/install.sh` extracts them from an NVIDIA
release under NVIDIA's own terms. See [`licenses/`](licenses/) and
[`firmware/NOTICE.md`](firmware/NOTICE.md).
