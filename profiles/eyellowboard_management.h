#pragma once
#include "eyellowboard_image.h"

// The isolated WLAN has no DNS. Authenticate the name in the Pi certificate.
static constexpr char panelHost[] = "eYellowboard.local";
static constexpr uint16_t panelPort = 8443;
static constexpr auto &panelRoot = fixedImageRoot;
#define PANEL_CONNECT_ADDRESS IPAddress(192, 168, 50, 1)
#define PANEL_MANAGEMENT_CERT_SHA256 fixedImageFingerprint
