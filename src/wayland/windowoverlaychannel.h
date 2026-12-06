/*
    SPDX-FileCopyrightText: 2026 KDE contributors

    SPDX-License-Identifier: LGPL-2.1-only OR LGPL-3.0-only OR LicenseRef-KDE-Accepted-LGPL
*/
#pragma once

#include <cstdint>

namespace KWin
{

/**
 * An input channel of xx_window_overlay_v1. Overlays choose their input behaviour per channel.
 */
enum class WindowOverlayChannel : uint32_t {
    Pointer = 0,
    Keyboard = 1,
    Touch = 2,
};

} // namespace KWin
