/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef A100_UNLOCK_ECC_H
#define A100_UNLOCK_ECC_H

#include <linux/types.h>

struct device;
struct gu_ecc_recipe;

int gu_ecc_decode(const u8 *een, size_t size, bool *enabled);

/* What the board itself asks for, from the InfoROM EEN object, plus the
 * recipe's silicon prerequisite (min_subrevision) verified against the OPT
 * block. The prerequisite is checked whatever EEN says, so a board that has no
 * EEN object or keeps it disabled cannot be forced past it: an absent or
 * disabled EEN is a policy the ecc=2 parameter may override, the mask revision
 * is not. Returns 0 with *enabled as the board's own request, and a negative
 * errno whenever the enable recipe must not be written at all. The caller may
 * only substitute its own request for a 0 result; it must treat -EOPNOTSUPP
 * (subrevision below the recipe minimum), -EIO and -ERANGE (the subrevision
 * register not readable) as refusal, for ecc=1 and ecc=2 alike. */
int gu_ecc_read_mode(struct device *dev, void __iomem *bar, resource_size_t len,
		     const struct gu_ecc_recipe *recipe, bool *enabled);

/* True when hardware fuses (OPT_ECC_EN + OPT_ROW_REMAPPER_EN) and VBIOS
 * devinit have already enabled sideband HBM ECC on this card, so the software
 * ECC register recipe and NISO scrub should be skipped. Returns false (fail
 * safe to the caller's normal ECC policy) if any register is unreadable. */
bool gu_ecc_hw_active(struct device *dev, void __iomem *bar, resource_size_t len);

/* Caller must quiesce firmware and retire its framebuffer state first.
 * Scrub the final memory range when ECC is enabled; never retry a trigger. */
int gu_ecc_scrub(struct device *dev, void __iomem *bar, resource_size_t len,
		 u64 usable_bytes);
void gu_ecc_log(struct device *dev, void __iomem *bar,
		resource_size_t len, const char *stage);

#endif
