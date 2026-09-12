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

#pragma once

#include <cstdint>
#include <memory>

#include "bufferinfo/BufferInfo.h"
#include "drm/DrmFbImporter.h"

namespace android::drm_hwcomposer {

struct DrmDisplayPipeline;

/* An opaque XRGB8888 scanout buffer filled with a single colour. It backs
 * SolidColor layers on display controllers without a solid fill plane
 * property. The layer alpha is applied through the plane alpha property.
 */
class DrmSolidColorBuffer {
 public:
  static auto CreateInstance(DrmDisplayPipeline &pipe, uint32_t width,
                             uint32_t height, uint32_t xrgb)
      -> std::shared_ptr<DrmSolidColorBuffer>;

  auto Matches(uint32_t width, uint32_t height, uint32_t xrgb) const {
    return width_ == width && height_ == height && xrgb_ == xrgb;
  }

  auto &GetBufferInfo() const {
    return bi_;
  }

  auto &GetFb() const {
    return fb_;
  }

 private:
  DrmSolidColorBuffer() = default;

  uint32_t width_{};
  uint32_t height_{};
  uint32_t xrgb_{};

  BufferInfo bi_{};
  /* Keeps the dumb buffer's prime fd alive; the FB holds its own GEM handle. */
  std::shared_ptr<DrmFbIdHandle> fb_;
};

}  // namespace android::drm_hwcomposer
