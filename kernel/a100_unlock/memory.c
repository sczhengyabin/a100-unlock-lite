// SPDX-License-Identifier: GPL-2.0-only
#include <linux/device.h>
#include <linux/mm.h>
#include <linux/io.h>
#include <linux/slab.h>
#include <linux/timekeeping.h>

#include "memory.h"
#include "recipes.h"
#include "registers.h"

int gu_memory_decode_range(u32 range, struct gu_memory_info *info)
{
	u64 physical;

	/* Supported recipes use the lower range only. Reject other encodings
	 * rather than silently underestimating the scrub coverage. */
	if (!info || (range & ~0x400003ffu) || !((range >> 4) & 0x3f))
		return -ERANGE;
	physical = (u64)((range >> 4) & 0x3f) << ((range & 0xf) + 20);
	info->physical_bytes = physical;
	info->usable_bytes = range & (1u << 30) ? physical / 16 * 15 : physical;
	return 0;
}

static bool inaccessible(u32 value)
{
	return value == ~0u || (value & 0xffff0000u) == 0xbadf0000u;
}

static int memory_read(void __iomem *bar, resource_size_t len, u32 offset, u32 *value)
{
	if (!bar || (u64)offset + 4 > len)
		return -ERANGE;
	*value = readl(bar + offset);
	if (inaccessible(*value))
		return -EIO;
	return 0;
}

/*
 * gu_host_writes(): apply a table of host BAR0 writes in order and read each
 * one back.
 *
 * A register becomes (current & keep) | value; check_mask selects the bits
 * compared against that resolved value. An optional entry whose readback
 * disagrees is logged and skipped (all-ones PLMs legitimately read back as
 * absent once locked), any other mismatch stops the table and every register
 * already written this table put back. bar maps len bytes of BAR0 from offset
 * 0. This is the GA100-only host path the recipes' memory and handover tables
 * share; it lives next to their other table user.
 */
struct gu_host_write_log {
	u32 addr;
	u32 value;
};

int gu_host_writes(struct device *dev, void __iomem *bar, resource_size_t len,
		   const struct gu_write_table *table, const char *stage)
{
	struct gu_host_write_log *history;
	size_t i, written = 0;
	int ret = 0;

	if (!table || !table->count)
		return 0;
	if (!bar)
		return -EINVAL;

	history = kvcalloc(table->count, sizeof(*history), GFP_KERNEL);
	if (!history)
		return -ENOMEM;

	for (i = 0; i < table->count; i++) {
		const struct gu_reg_write *write = &table->entries[i];
		bool readable;
		u32 pre, target, observed;

		if (!write->check_mask) {
			dev_err(dev, "a100_unlock: host write %s[%zu] target=%#x has an empty check mask\n",
				stage, i, write->addr);
			ret = -EINVAL;
			goto out;
		}
		if ((u64)write->addr + 4 > len) {
			dev_err(dev, "a100_unlock: host write %s[%zu] target=%#x outside BAR0 (len=%#llx)\n",
				stage, i, write->addr, (unsigned long long)len);
			ret = -ERANGE;
			goto out;
		}

		/* Only an RMW entry needs the pre-write value; a plain write can
		 * still program its absolute value when the register first reads
		 * back inaccessible, so a read error fails just an RMW and an
		 * optional entry never fails at all. */
		pre = readl(bar + write->addr);
		readable = !inaccessible(pre);
		if (!readable && write->optional) {
			dev_info(dev, "a100_unlock: optional host write %s[%zu] target=%#x pre-write read=%#x\n",
				 stage, i, write->addr, pre);
			continue;
		}
		if (!readable && write->keep) {
			dev_err(dev, "a100_unlock: host write %s[%zu] target=%#x pre-write read failed=%#x\n",
				stage, i, write->addr, pre);
			ret = -EIO;
			goto out;
		}

		target = (pre & write->keep) | write->value;
		if (readable) {
			history[written].addr = write->addr;
			history[written].value = pre;
			written++;
		}
		writel(target, bar + write->addr);
		observed = readl(bar + write->addr);
		if ((observed & write->check_mask) != (target & write->check_mask)) {
			if (write->optional) {
				dev_info(dev, "a100_unlock: optional host write %s[%zu] target=%#x wrote=%#x expected=%#x observed=%#x\n",
					 stage, i, write->addr, target, write->value, observed);
				continue;
			}
			dev_err(dev, "a100_unlock: host write %s[%zu] target=%#x wrote=%#x expected=%#x observed=%#x\n",
				stage, i, write->addr, target, write->value, observed);
			ret = -EIO;
			goto out;
		}
		dev_dbg(dev, "a100_unlock: host write %s[%zu] target=%#x wrote=%#x observed=%#x\n",
			stage, i, write->addr, target, observed);
	}

out:
	if (ret) {
		while (written--)
			writel(history[written].value, bar + history[written].addr);
		dev_warn(dev, "a100_unlock: host-write sequence %s rolled back (%d)\n",
			 stage, ret);
	}
	kvfree(history);
	return ret;
}

/*
 * GA100 sizes FB from the local memory range register (family->memory is
 * GU_MEMORY_RANGE), so before the stock driver loads, decoding that register
 * and reconciling the layout is the whole memory-finalization step: enabling
 * in-band HBM ECC does not reduce usable capacity the way a GDDR inline-ECC
 * would. Firmware is quiesced and the Booter's temporary layout has been
 * retired by the caller before this runs.
 */
int gu_memory_finalize(struct device *dev, void __iomem *bar, resource_size_t len,
		       const struct gu_family *family, bool ecc_enabled,
		       struct gu_memory_info *info)
{
	struct gu_memory_info result = { };
	u32 range;
	int ret;

	if (!family || !info)
		return -EINVAL;
	ret = memory_read(bar, len, GU_LOCAL_MEMORY_RANGE_OFFSET, &range);
	if (!ret)
		ret = gu_memory_decode_range(range, &result);
	if (ret)
		return ret;
	if (result.usable_bytes < 256ull << 20)
		return -ERANGE;
	*info = result;
	dev_info(dev, "a100_unlock: stage=memory physical=%#llx usable=%#llx ecc=%u\n",
		 (unsigned long long)info->physical_bytes,
		 (unsigned long long)info->usable_bytes, ecc_enabled);
	return 0;
}
