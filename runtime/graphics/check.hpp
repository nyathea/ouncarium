// SPDX-License-Identifier: GPL-2.0-or-later
/* Draws a few things whose pixels are known, with the commands that a guest sends. */
#pragma once

#include "runtime/graphics/renderer.hpp"

namespace ouncarium::graphics {

/* Says what it finds, and returns whether all of it is right. After the pixels it
 * shows a turning triangle for so many seconds, as fast as it can. */
bool check(Renderer &renderer, double seconds, const std::function<void(const char *)> &say);

} // namespace ouncarium::graphics
