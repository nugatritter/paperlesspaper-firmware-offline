#pragma once

#ifdef EPD_TYPE_13INCH

#include <stdint.h>
#include "stored_picture.h"

class GFXcanvas1;
class SPIClass;

constexpr int BATTERY_CONDITIONING_STEP = -1;
constexpr int BATTERY_IMAGE_STEPS = 4;

bool padImageErrorBackground13(GFXcanvas1 &textMask, GFXcanvas1 &backgroundMask);

// Turns both masks and their panel position with the picture when it is rotated by 180 degrees.
void orientImageErrorMasks13(GFXcanvas1 &textMask, GFXcanvas1 &backgroundMask, bool rotate180,
                             int &maskLeft, int &maskTop);

bool writeImageErrorRegion13(SPIClass &spi, StoredPictureFile &image, uint32_t imageOffset,
                            GFXcanvas1 &textMask, GFXcanvas1 &backgroundMask,
                            int maskLeft, int maskTop, bool rotate180, bool doRefresh, bool showOverlay, bool blankBacking = false);

bool writeBatteryImageStep13(SPIClass &spi, StoredPictureFile &image, uint32_t offset, bool rotate180, int step);

#endif
