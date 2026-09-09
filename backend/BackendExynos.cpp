/*
 * Copyright (C) 2026 The Android Open Source Project
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *      http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#define LOG_TAG "hwc-backend-exynos"

#include "BackendExynos.h"

#include "BackendManager.h"
#include "utils/log.h"

namespace android {

/*
 * FIMD scans a plane out with a fixed DMA burst length. Once the visible
 * width of the plane drops below a single burst, output can get corrupted,
 * and the DMA engine can even take the whole display block down with it.
 * This happens for example on screen transitions moving in and out planes.
 * Push such layers to client composition instead.
 *
 * The threshold is the exynos kernel driver's MIN_FB_WIDTH_FOR_16WORD_BURST.
 */
constexpr int kMinPlaneWidth = 128;

bool BackendExynos::IsClientLayer(HwcDisplay *display, HwcLayer *layer) {
  const auto &df = layer->GetLayerData().pi.display_frame;
  const int width = df.right - df.left;

  if (width < kMinPlaneWidth) {
    ALOGV("Layer is %d px wide, below the %d px plane minimum: using GPU",
          width, kMinPlaneWidth);
    return true;
  }

  return Backend::IsClientLayer(display, layer);
}

// clang-format off
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables, cert-err58-cpp)
REGISTER_BACKEND("exynos", BackendExynos);
// clang-format on

}  // namespace android
