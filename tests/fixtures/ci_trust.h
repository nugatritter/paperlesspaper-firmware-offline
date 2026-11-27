#pragma once

// Compile-only CI profile: the reserved hostname cannot reach a deployed service.
#include "../../profiles/eyellowboard_image.h"

static constexpr char panelHost[] = "panel.invalid";
static constexpr uint16_t panelPort = 443;
static constexpr auto &panelRoot = fixedImageRoot;
