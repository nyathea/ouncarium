// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include "runtime/devices/battery.hpp"

#include <string>

/* The battery as the console's own menu shows it. Any thread. */
ouncarium::devices::BatteryState read_battery();
std::string describe_battery();
