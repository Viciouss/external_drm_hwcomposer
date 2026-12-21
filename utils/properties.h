/*
 * Copyright (C) 2022 The Android Open Source Project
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

#pragma once

#include <optional>
#include <string>

namespace android::drm_hwcomposer {

enum class CtmHandling {
  kDrmOrGpu,    /* Handled by DRM is possible, otherwise by GPU */
  kDrmOrIgnore, /* Handled by DRM is possible, otherwise displayed as is */
};

class Properties {
 public:
  static auto IsPresentFenceNotReliable() -> bool;
  static auto InternalDisplayNames() -> std::string;
  static auto UseOverlayPlanes() -> bool;

  /**
   * Cursor planes are usually restricted in size, format or scaling
   * capability. Devices whose cursor plane is a fully-featured window can opt
   * in to use it as a regular overlay plane.
   * Default: 0 (disabled).
   */
  static auto UseCursorPlaneAsOverlay() -> bool;
  static auto ScaleWithGpu() -> bool;

  /**
   * Minimum layer display-frame width, in bytes of the buffer format, allowed
   * onto a plane. Some SOCs (e.g. Exynos FIMD) scan a plane out with a fixed
   * DMA burst length; once the visible width drops below a single burst,
   * output can get corrupted or the DMA engine can take the display block
   * down with it. Samsung's Exynos4 fb driver requires 128 bytes (32 pixels
   * at 32bpp, 64 at 16bpp). Layers narrower than this fall back to client
   * composition.
   * Default: 0 (disabled).
   */
  static auto MinPlaneWidthBytes() -> int;

  /**
   * Minimum layer display-frame height, in lines, allowed onto a plane.
   * The display frame is already clipped to the screen, so this also catches
   * a layer that slides off the top or bottom edge and leaves only a few
   * scanlines visible. Exynos FIMD can stop scanning out on such windows;
   * Samsung's Exynos4 HWC keeps windows under 32x32 on the GPU.
   * Layers shorter than this fall back to client composition.
   * Default: 0 (disabled).
   */
  static auto MinPlaneHeightLines() -> int;

  /**
   * Maximum number of planes, counting the client target, allowed to cover
   * any single display pixel. Scanout DMA fetches every enabled plane in a
   * scanline whether or not it's occluded, so deep stacks can exceed the
   * display bus throughput and underrun the display FIFO. Samsung's Exynos4
   * HWC limits FIMD to 2. Layers are moved into the client range until the
   * limit holds.
   * Default: 0 (disabled).
   */
  static auto MaxStackedPlanes() -> int;

  /* SolidColor layers are scanned out from a filled buffer on a plane,
   * instead of always falling back to client composition. */
  static auto UseSolidColorPlanes() -> bool;
  static auto EnableVirtualDisplay() -> bool;
  static auto GetCtmHandling() -> CtmHandling;
  static auto GetBackendOverride() -> std::string;
  static auto GetDevicePath() -> std::string;
  static auto UseColorPipeline() -> bool;
  static auto DropDrmMasterAfterInit() -> bool;
  static auto ForcedHolePunchingEnabled() -> bool;
  static auto ForceP3Support() -> bool;
};

}  // namespace android::drm_hwcomposer
