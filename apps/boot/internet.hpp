// SPDX-License-Identifier: GPL-2.0-or-later
/* The console's own connection to the network, for the guest's router. */
#pragma once

#include "runtime/network/router.hpp"

#include <string>

/* False if the system does not let the program use the network. More than once is fine. */
bool open_internet();
/* When no router is left. */
void close_internet();
/* Who answers for names, and this console. Any thread. */
ouncarium::network::Outside find_outside();
/* "192.168.1.5", or nothing without a network. */
std::string own_address();
/* A line for the log. */
std::string describe_internet();
