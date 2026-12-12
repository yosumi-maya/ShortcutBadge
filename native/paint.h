#pragma once

#include "core.h"
#include <objidl.h>
#include <propidl.h>
#include <gdiplus.h>

namespace badge {
void DrawImage(Gdiplus::Graphics& graphics, const Image& image, const Gdiplus::RectF& area);
}
