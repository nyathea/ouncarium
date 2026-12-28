// SPDX-License-Identifier: GPL-2.0-or-later
/* The console's speakers, headphones or television. */
#pragma once

#include "runtime/devices/sound.hpp"

std::unique_ptr<ouncarium::devices::Speaker> open_speaker();
