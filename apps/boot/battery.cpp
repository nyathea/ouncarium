// SPDX-License-Identifier: GPL-2.0-or-later
#include "battery.hpp"

#include <cstdio>

#include <switch.h>

ouncarium::devices::BatteryState read_battery()
{
	u32 percent = 0;
	PsmChargerType charger = PsmChargerType_Unconnected;
	if (R_FAILED(psmInitialize()))
		return {};
	const bool known = R_SUCCEEDED(psmGetBatteryChargePercentage(&percent)) &&
		R_SUCCEEDED(psmGetChargerType(&charger));
	psmExit();
	if (!known)
		return {};
	/* One that the console does not understand gives power, but does not charge. */
	return {.present = true, .percent = percent,
		.powered = charger != PsmChargerType_Unconnected,
		.charging = charger == PsmChargerType_EnoughPower ||
			charger == PsmChargerType_LowPower};
}

std::string describe_battery()
{
	const auto now = read_battery();
	if (!now.present)
		return "battery: unknown\n";
	char text[64];
	std::snprintf(text, sizeof(text), "battery: %u%%, %s\n", now.percent,
		now.charging ? "charging" : now.powered ? "a charger that does not charge" :
			"no charger");
	return text;
}
