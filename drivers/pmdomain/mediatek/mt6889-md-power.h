/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef __MT6889_MD_POWER_H
#define __MT6889_MD_POWER_H

#include <linux/types.h>

struct regmap;

enum mt6889_md_power_state {
	MT6889_MD_POWER_UNKNOWN,
	MT6889_MD_POWER_OFF,
	MT6889_MD_POWER_ON,
	MT6889_MD_POWER_FAULT,
};

/* Serialized by genpd. Supplies and firmware release belong to the consumer. */
struct mt6889_md_power {
	struct regmap *spm;
	struct regmap *infra;
	enum mt6889_md_power_state state;
	const char *step;
	bool inherited_on;
};

int mt6889_md_power_init(struct mt6889_md_power *md, struct regmap *spm,
			 struct regmap *infra);
int mt6889_md_power_set(struct mt6889_md_power *md, bool on);
int mt6889_md_power_adopt(struct mt6889_md_power *md);

#endif
