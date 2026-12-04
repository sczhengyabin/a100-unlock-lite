/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef A100_UNLOCK_RECIPES_H
#define A100_UNLOCK_RECIPES_H
#include "payload.h"
#include "memory.h"
#include <linux/types.h>

struct pci_dev;
struct device;

/* Firmware blobs live in a directory of their own, which is what the image
 * hooks copy into the initramfs (see packaging/boot/dracut.conf) and what
 * MODULE_FIRMWARE() in firmware.c declares. The GA100 GSP image keeps
 * NVIDIA's own file name: GA100 shares the TU10x GSP-RM image.
 *
 * The version in these paths is the BLOB-SOURCE version (NV_VERSION, the
 * NVIDIA installer the blobs were extracted from), not the runtime driver
 * version. The two may legitimately differ: blobs extracted from a 615
 * installer staged under the 610.43.03 directory name work, because the
 * request path is compiled in and the loader does not check that the
 * directory name matches the blob's internal version. Keep packaging's
 * NV_VERSION, firmware/extract.py's VERSION and these strings in sync, and
 * stage hand-copied blobs under THIS directory name -- not under "the
 * version of the driver you run". (Measured: 615.71.09 blobs under the
 * 610.43.03 name, transaction 66/66 and ECC scrub 100% on 10x CMP 170HX,
 * 2026-12-04.) */
#define GU_FW_GSP_GA100    "a100-unlock/610.43.03/gsp_tu10x.bin"
#define GU_FW_BOOT_GA100   "a100-unlock/610.43.03/gsp_boot_ga100.bin"
#define GU_FW_DESC_GA100   "a100-unlock/610.43.03/gsp_boot_desc_ga100.bin"
#define GU_FW_BOOTER_GA100 "a100-unlock/610.43.03/booter_load_ga100.bin"

struct gu_write_table { const struct gu_reg_write *entries; size_t count; };

/* Apply a table of host BAR0 writes in order and read each back. bar maps
 * len bytes of BAR0 from offset 0. A mismatch on an optional entry is logged;
 * on any other entry it stops the table and restores every register the
 * table already wrote. Implemented in memory.c next to its own table user. */
int gu_host_writes(struct device *dev, void __iomem *bar, resource_size_t len,
		   const struct gu_write_table *table, const char *stage);

/* Permissions precede an aligned enable block; handover closes only the
 * temporary host permissions after memory finalization and scrub. */
struct gu_ecc_recipe {
	u32 carveout_reg;
	u8 min_subrevision; /* silicon prerequisite for the enable recipe */
	struct gu_write_table prepare, enabled, handover;
};

struct gu_feature_layout {
	u32 plm, ss0, ss1, readout;
	u32 ecc, ecc_readout;
};

/* Header fields that differ between signed Booter images. The common checks
 * stay in the validator. */
struct gu_booter_expect {
	u32 image_size, num_sigs, sig_bytes;
	u32 os_data_off, os_data_size, app_code_size, patch_loc;
	u32 ucode_id;
};

enum gu_sec2_launch {
	GU_SEC2_DIRECT, /* IMEM copy. GA100's Booter is started this way. */
	GU_SEC2_HS,
};

/* One signed SEC2 Booter image. The family selects the Booter, and the Booter
 * selects its payload: the payload's offsets only mean something for the DMEM
 * frame layout of this image. Families that share a pointer share one loaded
 * slot. */
struct gu_booter {
	const char *file;
	struct gu_booter_expect expect;
	enum gu_sec2_launch launch; /* how this image is started */
	const struct gu_payload *payload;
};

/* Immutable file set for one GSP image. Families that share a pointer share
 * one loaded bundle. */
struct gu_fw_desc {
	const char *gsp, *boot, *desc, *signature_section;
	u32 boot_size;
};

/* Fuse block of one generation, read for the boot snapshot. The per-GPC
 * arrays hold absolute BAR0 addresses, one entry per GPC of the full chip.
 * The unlock itself never fuses anything: this is the read-only layout the
 * boot snapshot (and the runtime layer) decodes. */
struct gu_fuse_layout {
	u32 base;
	u8 addr_bits; /* FUSEADDR and IFF_RECORD field width */
	u8 tpc_bits;  /* TPC mask bits per GPC */
	u8 gpcs;
	bool ampere;  /* IFF_SW_FUSING, DISABLE_SW_OVERRIDE_STATUS and TPC_FLOORSWEEP_PLM exist */
	const u32 *tpc_disable, *tpc_defect;
};

/* GA100-only recipe table. The const table below is the stock policy; each
 * card gets a writable copy in main.c (struct gu_device::family), from which
 * the module parameters remove whole tables or, for SM-RECONFIG, one group
 * inside the privileged table. Structural pointers (fw, booter, feat, fuse)
 * are never edited, only the tables and the switches. */
struct gu_family {
	const char *name;
	const struct gu_fuse_layout *fuse;
	/* selectors: optional feature overrides (SS0/SS1), first in the Booter
	 * sequence. Written at level 3 under the default PLMs, so the host never
	 * needs FEAT permission opened for them.
	 * privileged: all ordinary configuration through Booter, before ECC.
	 * handover: restore temporary state and lock what an FLR would reset.
	 *           Deliberately leaves 0x9a0168 and 0x9a3c7c open: the runtime
	 *           layer's memory-clock and HBM-idle NDIV writes depend on them. */
	struct gu_write_table selectors, privileged, handover;
	/* PCIe generation to retrain to. Always 0 here: this module has no
	 * relink path (pcie.c is not built), the field only records that fact. */
	u8 link_speed;
	const struct gu_fw_desc *fw;
	const struct gu_booter *booter;
	const char *loader; /* NULL: GA100 has no stock GSP-FRTS to launch */
	u8 fwsec_version;
	bool frts; /* stock GSP-FRTS exists for this chip */
	bool pmu_riscv; /* PMU has the RISC-V/Falcon core selector */
	const struct gu_feature_layout *feat;
	const struct gu_ecc_recipe *ecc; /* NULL when ECC writes are not wanted */
	bool p2p; /* verify the secure-option read after the privileged writes */
	/* write the per-GPC SM-RECONFIG TPC overrides that sit inside the
	 * privileged table (sm_reconfig=0 drops that group in place) */
	bool sm_reconfig;
	enum gu_memory_kind memory;
	bool scrub_via_dmactl; /* post-reset scrub status in DMACTL, not HWCFG2 */
};

struct gu_card {
	u16 device;
	u32 chip; /* PMC_BOOT_0 architecture + implementation */
	const struct gu_family *family;
};

/* All writes verify a nonzero mask. RMW keeps the bits selected by kept. */
#define GU_WRITE(reg, val) \
	{ .addr = (reg), .value = (val), .check_mask = ~0u }
#define GU_WRITE_MASK(reg, val, kept, mask) \
	{ .addr = (reg), .value = (val), .keep = (kept), .check_mask = (mask) }
#define GU_OPTIONAL(reg, val) \
	{ .addr = (reg), .value = (val), .check_mask = ~0u, .optional = true }
#define GU_OPTIONAL_RMW(reg, val, kept) \
	{ .addr = (reg), .value = (val), .keep = (kept), .check_mask = ~0u, .optional = true }
#define GU_WRITE_TABLE(t) { .entries = (t), .count = sizeof(t) / sizeof((t)[0]) }

const struct gu_card *gu_card_find(u16 device);

/* Allocates the complete privileged sequence; caller owns *writes. Takes the
 * card's writable family copy so the module parameters decide, by emptying
 * selectors, p2p and ecc and by dropping the SM-RECONFIG group, how much of
 * the recipe is assembled. */
int gu_recipe_prepare(const struct gu_family *family, bool ecc_enabled,
		      struct gu_reg_write **writes, size_t *count);

#endif
