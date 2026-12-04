# AGENTS.md — deploying a100-unlock-lite

Audience: an AI agent, or an operator who wants the full decision tree. Human
overview: [`README.md`](README.md). CLI reference: [`docs/CONFIG.md`](docs/CONFIG.md).
Risk register: [`docs/RISKS.md`](docs/RISKS.md) — read it before you change
anything on a real machine.

This file tells you what to check, what to run, how to know it worked, and when
to stop. Follow it in order. Every step has a pass criterion; if a step does not
meet its criterion, stop there and report, do not "try the next step anyway".

## 0. Hard rules

These are not style preferences. Breaking one can leave a machine unbootable or
silently mislead the person you are working for.

1. **Never write VBIOS, fuses, or memory geometry.** The module does not, and
   neither do you. Nothing in this repository needs it.
2. **Never touch InfoROM.** The ECC counters are invisible because this card's
   InfoROM has no A100 EEN object. Grafting one buys visibility only; it is out
   of scope and it is how cards get bricked. The one exception is
   `tools/inforom/patch_inforom.py` run deliberately by an operator who read
   [`docs/INFOROM.md`](docs/INFOROM.md) — an agent must not run it without an
   explicit owner instruction.
3. **Never widen the target list to a device-id wildcard to "make it work".**
   `--targets detect` emits full BDFs on purpose: a `10de:20b5` wildcard would
   silently unlock a third card added later. If detection finds nothing, the
   problem is upstream of the target list.
4. **Use exactly one parameter channel.** Either the kernel command line
   (`a100-config`) or `/etc/modprobe.d/a100-unlock.conf`. If both carry
   parameters, which one wins depends on kernel parse order and comparison
   experiments become meaningless. `verify` and `doctor` warn about this.
5. **A cold boot means power off, not `reboot`.** The PLM overrides are only
   accepted while the card is still in its pre-nvidia cold-boot state. A warm
   reboot or a driver reload can keep the old state (RISKS R10).
6. **Do not claim driver-side success from module logs.** `unlocked` and matching
   readbacks prove the writes landed, not that an application sees FP64, P2P or
   ECC. See the verification matrix in §3.
7. **Never run `remove.sh` as a "reset" while relying on the machine staying
   usable.** It rewrites the bootloader. Back up first, and expect to cold boot.
8. **Report what you did not verify.** This project's own docs distinguish
   "configured and read back" from "observed in an application"; keep that
   distinction in whatever you report to the user.

## 1. Preflight — all of these must pass before installing

Run as root (`sudo -n` is fine). Record the output; you will compare against it
later.

```sh
# 1. Card identity. Must show 20b5, not the pre-conversion 170HX id.
lspci -Dn | grep -i '10de:'

# 2. Secure Boot state.
mokutil --sb-state 2>/dev/null || dmesg | grep -i 'secure boot'

# 3. IOMMU grouping for the card.
for d in /sys/kernel/iommu_groups/*/devices/*; do echo "$d"; done 2>/dev/null | grep -i '41:00\|81:00'

# 4. Build tree for the running kernel.
ls -d "/lib/modules/$(uname -r)/build"

# 5. dkms. It lives in /sbin, which is NOT in a non-root PATH.
sudo -n command -v dkms

# 6. Any module already loaded.
lsmod | grep a100_unlock

# 7. Current command line — note whether a100_unlock.* is already there.
cat /proc/cmdline

# 8. Firmware, if a previous install put it there.
ls /usr/lib/firmware/a100-unlock/ 2>/dev/null
```

Decision points:

- **Card reports anything other than `10de:20b5`** → stop. The module refuses
  cards it does not recognise (`no supported card`) and that is correct
  behaviour, not a bug to work around.
- **Secure Boot enabled and the module unsigned** → stop and ask. Signing is the
  operator's call.
- **Card sits in an IOMMU group and `iommu=pt` is absent** → the DMA must bypass
  the IOMMU. Either the BIOS disables IOMMU (then nothing is needed) or the
  command line needs `iommu=pt`. The criterion is "DMA passes through", not "the
  flag is present" (RISKS R5). This is a bootloader change of its own, outside
  what `a100-config` manages — ask before making it.
- **`a100_unlock` already loaded** → do not reinstall over it blindly. Read
  `dmesg | grep a100_unlock` first and find out which version is running.

## 2. Deploy

```sh
cd <repo>                                  # root of this repository
./packaging/install.sh --dry-run           # read every line it prints
sudo ./packaging/install.sh                # then for real
```

The installer has seven steps. What each one must leave behind:

| Step | Leaves behind | Check |
|---|---|---|
| build + dkms | module in `/lib/modules/$(uname -r)/updates/dkms/` | `modinfo -p a100_unlock` lists 8 parameters |
| firmware | 4 binaries under `/usr/lib/firmware/a100-unlock/<ver>/` | `ls` shows them |
| modprobe drop-in | `softdep nvidia pre: a100_unlock`, no `options` line | `cat /etc/modprobe.d/a100-unlock.conf` |
| initramfs hook | `scripts/init-top/a100-unlock` | `lsinitramfs /boot/initrd.img-$(uname -r) \| grep a100` |
| CLI | `/usr/sbin/a100-config`, `/usr/share/a100-unlock/lib/`, `/etc/default/a100-unlock` | `sudo a100-config doctor` |
| initramfs rebuild | module inside the initramfs | `sudo lsinitramfs /boot/initrd.img-$(uname -r) \| grep a100_unlock.ko` |
| (prompt) | tells the operator the next step | — |

Then, still before touching the bootloader:

```sh
sudo a100-config doctor
```

`doctor` must pass. It checks the installed copies, the dkms tree, and whether
the running module accepts the parameter names. A failure here means the install
is inconsistent; fix it before writing the bootloader.

Now record the intent:

```sh
sudo a100-config set --preset unlocked --targets detect
```

`--targets detect` prints the BDFs it found. **Compare them to your `lspci`
output from §1.** If they differ, stop — you are about to arm the wrong cards.
Zero cards found is a refusal, not a silent no-op.

Then review and apply:

```sh
sudo a100-config apply --dry-run     # inspect the diff it prints
sudo a100-config apply               # no --yes on a real terminal; read it
```

What `apply` does, and what to confirm in its output:

1. Refuses any backend other than `/etc/default/grub` + `update-grub`. If it
   refuses, use the hand-edit route it prints (§7) and cold boot.
2. Prints the token diff. Only `a100_unlock.*` tokens are touched; every other
   parameter on `GRUB_CMDLINE_LINUX` is preserved byte for byte.
3. Backs up to `/var/backups/a100-unlock/grub.<UTC>`.
4. Writes via temp file + atomic `mv`, preserving mode and owner.
5. Regenerates, then reads the generated `grub.cfg` back. If the tokens are not
   there it restores the backup *and* regenerates again.

Do not proceed past a readback failure. Report it with the path of the backup.

Then **power cycle** (not `reboot`), and verify:

```sh
sudo a100-config verify
```

`verify` is the single self-check. A non-zero exit or any `✗` means the boot did
not do what was asked; see §4.

## 3. Verification matrix

Never report more than this table supports.

| Feature | Read | Pass | Does NOT prove |
|---|---|---|---|
| boot transaction | `dmesg \| grep a100_unlock` | `unlocked` once per card, timestamped before nvidia's first log line | that any feature works in an application |
| transaction steps | `dmesg \| grep pass=` | `pass=66/66` when `sm_reconfig=1`, `pass=61/61` when `0` (see §6) | — |
| FP64 / SM speed | `ss0`/`ss1` readback, or `nvidia-smi -q -d CLOCK` | `readout_1=0`; optionally a DGEMM A/B comparison | that a given framework uses FP64 |
| P2P | `nvidia-smi topo -m` | P2P path appears between the cards | that a transfer actually used it (bandwidth test needed) |
| ECC | `nvidia-smi -q \| grep -i ecc` | **will say `N/A`. This is expected, not a failure.** | anything, on this card — see below |
| memory clock | `cat /sys/kernel/a100_unlock/<bdf>/mclk_mhz` | matches the NDIV you set (`freq = 27 × NDIV`) | `nvidia-smi` will still say 1512; that field is a fixed RM report |
| idle downclock | `mclk_mhz` after 30 s idle | drops to the idle NDIV | that it saves power — A100 HBM does not drop voltage |

ECC is the one that trips people up. `nvidia-smi` reports `N/A` for ECC on this
card because the driver's `GPU_QUERY_ECC_STATUS` returns `NOT_SUPPORTED` for
GA100: the InfoROM has no EEN object. The module's own readback shows
`hbm_ecc=1`, `ltc=1`, `dram=1`, `sideband=1` and a completed 80 GiB scrub. Keep
`ecc=2`; protection runs whether or not the counters are visible, and marginal
cells above roughly 93 °C produce silent DEDs with no Xid.

## 4. Troubleshooting

| Symptom | Likely cause | What to do |
|---|---|---|
| `verify`: module not loaded | not in initramfs, or dkms drift | `lsinitramfs /boot/initrd.img-$(uname -r) \| grep a100_unlock.ko`; if absent, rebuild initramfs |
| `verify`: no `unlocked` in dmesg | module loaded too late, or `targets` empty | check `cat /proc/cmdline`; check the module's log line for its target list |
| `verify`: `pass=N/M` with N<M | some optional writes were refused | read the `optional privileged write ... readable=0` lines that follow; a refusal is not fatal |
| `doctor`: `unknown parameter` in dmesg | module version older than the parameter names | compare `modinfo -p a100_unlock` with `/usr/src/a100-unlock-*/main.c` |
| `status`: `⚠ config changed, not applied` | `set` without `apply` | run `apply`, then cold boot |
| `status`: `⚠ applied, needs a reboot` | applied, boot did not see it | cold boot |
| `status`: runtime row differs from config | a runtime knob was written by hand | re-`set` it, or reset to default |
| `apply`: `not a terminal; pass --yes` | non-interactive shell | that guard is intentional; review the diff and pass `--yes` deliberately |
| `apply`: refuses backend | systemd-boot, `grub2-mkconfig`, no `/etc/default/grub` | hand-edit route (§7) |
| `update-grub: not found` but it exists | non-login `su` / limited PATH | the CLI falls back to `/usr/sbin/update-grub`, `/sbin/update-grub`; if you call it yourself, use `sudo` |
| `a100-config: command not found` | `/usr/sbin` not in PATH | `sudo a100-config ...` |
| `tee` to a cold-boot parameter: `Permission denied` | those five are `0444` by design | use `a100-config set` + `apply` + cold boot; they are read once at module init |
| dkms says installed but no `.ko` | dkms record drifted from the filesystem | `dkms remove a100-unlock/<ver> --all`, reinstall (RISKS R16b) |

When you are stuck, `sudo a100-config doctor` answers most of "is this machine
in the state I think it is" in one command. `status` answers "does the config
match this boot, and what does the hardware say".

## 5. Rollback

Three levels, cheapest first.

1. **Disable, keep installed:** `sudo a100-config set --targets clear`, `apply`,
   cold boot. The module still loads but names no card and stays inert.
2. **Uninstall:** `sudo ./packaging/remove.sh`. Removes dkms module, firmware,
   drop-ins, CLI and config, strips `a100_unlock.*` from the bootloader and
   regenerates. `--keep-config` keeps `/etc/default/a100-unlock`. Cold boot
   afterwards so the register state goes away.
3. **Panic path:** cut power. Nothing persistent is written; VBIOS, fuses and
   memory geometry are untouched, so the card comes back in its unlocked state.

There is nothing to reflash. If someone suggests flashing a VBIOS to "undo" this
module, they are wrong and the action is out of scope.

## 6. Facts you will need

Eight module parameters. Five are read once at module init (**read-only in
sysfs, `0444`**); three are read on every poll (`0644`).

| Parameter | Default | When | Notes |
|---|---|---|---|
| `targets=<BDF,...>` | empty | cold boot | empty = inert. Accepts full BDF or `vendor:device`; no `all` |
| `fma=0/1` | 1 | cold boot | FP64 + full SM speed |
| `sm_reconfig=0/1` | 1 | cold boot | the last 4 SM units — CUDA reports 122 SM with it on. The off/on comparison itself is not recorded here; failure of these optional writes is not a transaction failure |
| `ecc=0/1/2` | 1 | cold boot | `2` = force; can only override "board says no", not missing silicon prerequisites |
| `p2p=0/1` | 1 | cold boot | PCIe peer-to-peer |
| `a100_mclk_ndiv=0..80` | 0 | runtime | 0 = follow boot frequency; `freq = 27 × NDIV` MHz |
| `a100_hbm_idle_ms` | 0 | runtime | 0 = off; experimental, saves no power |
| `a100_hbm_idle_ndiv` | 20 | runtime | 20 = 540 MHz |

Transaction step count: `total = roundup(keep, 5) + 11`. With `sm_reconfig=1`
and ECC on, `keep=54` → **66**. With `sm_reconfig=0`, `keep=46` → **61**. The
delta is 5, not 8: the ECC prefix rounds up to a 5-slot boundary. If your count
is 61 when you asked for `sm_reconfig=1`, the parameter did not reach the module.

Paths that matter:

```
/etc/default/grub                          the only bootloader file a100-config writes
/etc/default/a100-unlock                   config file; keys are A100_UNLOCK_*
/etc/modprobe.d/a100-unlock.conf           the OTHER channel — softdep only, no options
/etc/initramfs-tools/scripts/init-top/a100-unlock   loads the module before nvidia
/sys/module/a100_unlock/parameters/        5 read-only (0444), 3 writable (0644)
/sys/kernel/a100_unlock/<bdf>/             per-card status, mclk_mhz, mclk_ndiv
/var/backups/a100-unlock/                  grub backups, named by UTC timestamp
/usr/lib/firmware/a100-unlock/<ver>/       the 4 firmware binaries
```

`a100-config` three layers: `set` writes the config file, `apply` writes the
bootloader, a cold boot makes the kernel see it. A command exiting 0 means only
its own layer succeeded.

## 7. Hand-edit route (when `apply` refuses)

For systemd-boot, `grub2-mkconfig` machines, or any setup `apply` does not
recognise. Add to `GRUB_CMDLINE_LINUX` (or the systemd-boot entry's options),
then regenerate, then **cold boot**:

```text
a100_unlock.targets=0000:41:00.0,0000:81:00.0 a100_unlock.fma=1 a100_unlock.sm_reconfig=1 a100_unlock.p2p=1 a100_unlock.ecc=2
```

One line, no backslashes. Use every card's BDF, comma-separated. On this route
you must remember `ecc=2` yourself — `1` will not open ECC on a converted card.

The alternative channel is `/etc/modprobe.d/a100-unlock.conf`:

```sh
options a100_unlock targets=0000:41:00.0 fma=1 p2p=1 ecc=2
```

That route requires rebuilding the initramfs (`update-initramfs -u -k all` or
`dracut -f`) because the initramfs carries a copy of this configuration. Pick one
channel, never both.

## 8. Working on the repository

The development machine may be macOS with no kernel tree. Two checks cover most
mistakes:

```sh
./scripts/build-in-docker.sh              # compiles the module in a container
bash packaging/tests/test-a100-config.sh  # 20 cases, runs in a fake root
```

`build-in-docker.sh` wipes `build/kmod/` first and runs `modinfo` against *this*
build's `.ko`, exiting 3 if the artifact is missing and 4 if `modinfo` fails —
so a stale artifact can never be reported as a success.

`test-a100-config.sh` drives the CLI through `A100_ROOT` and
`A100_GRUB_CFG` injection; it never reads or writes a real `/etc`. Keep that
contract when adding tests: a test that touches the host is worse than no test.

**The SIGPIPE trap.** Every script here runs under `set -o pipefail`. Never write
`some_command | grep -q pattern`: `grep -q` exits on first match, the producer
takes SIGPIPE, and the pipeline reports 141 — so "present" reads as "absent".
This is not theoretical; it made `verify` report a missing module on a machine
that had just booted with it. Capture first, then match in the shell:

```sh
out=$(cmd 2>/dev/null || true)
[[ $'\n'${out}$'\n' == *$'\n'"prefix"* ]]
```

The library provides `a100_output_has_line` for the prefix form. Small
`printf | grep` pipelines are fine (one atomic write, under the pipe buffer) and
say so where they appear.

Style: the CLI, library, installer, remover, tests and all documentation are
**English**. Chinese is only in `README_zh.md`, which mirrors `README.md`.

## 9. Documentation map

| File | Purpose |
|---|---|
| `README.md` / `README_zh.md` | human entry point: what it is, install, risk, uninstall |
| `AGENTS.md` | this file: checks, decision points, troubleshooting |
| `docs/CONFIG.md` | every CLI command, config keys, apply's safety mechanisms |
| `docs/VALIDATION.md` | staged acceptance tests, and the measurement records |
| `docs/RISKS.md` | risk register (R1–R20); referenced from code comments |
| `docs/FEATURES.md` | per-feature register recipes and why |
| `docs/ARCHITECTURE.md` | two layers, transaction stages, runtime gating |
| `docs/BUILD-ON-TARGET.md` | building on the target, firmware extraction |
| `docs/INFOROM.md` | EEN provisioning for ECC visibility (`tools/inforom/`); optional, out of the module's scope |
