/*
 * Copyright (C) 2020 The Android Open Source Project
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

#include "GenericCompositionPlanner.h"

#include <drm/drm_fourcc.h>

#include <algorithm>
#include <cstdint>
#include <tuple>
#include <vector>

#include "compositor/FlatteningController.h"
#include "compositor/LayerData.h"
#include "drm/DrmPlane.h"
#include "hwc/HwcLayer.h"
#include "utils/log.h"
#include "utils/properties.h"

namespace android::drm_hwcomposer {

namespace {

const HwcLayer* GetCursorLayer(const std::vector<const HwcLayer*>& layers) {
  auto it = std::find_if(layers.begin(), layers.end(),
                         [&](auto* layer) -> bool {
                           return layer->GetSfType() ==
                                  CompositionType::kCursor;
                         });
  if (it == layers.end()) {
    return nullptr;
  }
  return *it;
}

}  // namespace

auto GenericCompositionPlanner::ValidateDisplay(
    const ICompositorDisplay* display) -> ValidatedComposition {
  const auto layers = display->GetOrderLayersByZPos();

  const FlatteningController* flatcon = display->GetFlatCon();
  if (flatcon != nullptr && flatcon->ShouldFlatten()) {
    return GetFlattenedComposition(layers, FlattenReason::kStaticScene);
  }

  if (display->CtmByGpu()) {
    return GetFlattenedComposition(layers, FlattenReason::kCtmWithOffset);
  }

  bool use_cursor_plane = false;
  const auto* cursor_layer = GetCursorLayer(layers);
  const auto cursor_plane = display->GetCursorPlane();
  if (cursor_layer != nullptr && cursor_plane != nullptr &&
      !IsClientLayer(display, cursor_layer) &&
      cursor_plane->Get()->IsValidForLayer(&cursor_layer->GetLayerData())) {
    // Create and test a composition using only cursor plane and all other
    // layers client-composited to infer whether the cursor plane can be used.
    ValidatedComposition cursor_composition{
        .composition_types = GetCompositionTypes(layers, 0, layers.size() - 1,
                                                 /*use_cursor_plane=*/true)};
    use_cursor_plane = display->TestComposition(cursor_composition);
  }

  size_t client_start = 0;
  size_t client_size = 0;
  ValidatedComposition validated_composition{};

  // Populates and tests |validated_composition|, returning whether it
  // succeeded.
  auto validate_and_test = [&]() -> bool {
    validated_composition
        .composition_types = GetCompositionTypes(layers, client_start,
                                                 client_size, use_cursor_plane);

    bool testing_needed = client_start != 0 || client_size != layers.size();
    if (testing_needed) {
      return display->TestComposition(validated_composition);
    }

    // Reset the plan in case it was set during a previous test.
    validated_composition.composition_plan.reset();

    return true;
  };

  // Initial composition attempt.
  std::tie(client_start, client_size) = GetClientLayers(display, layers,
                                                        use_cursor_plane);
  bool success = validate_and_test();

  // Cursor fallback: convert all non-cursor layers to client composition and
  // reattempt. (Cursor layer is preserved as _either_ cursor _or_ device
  // composited.)
  if (!success && cursor_layer != nullptr) {
    if (layers.back()->GetSfType() != CompositionType::kCursor) {
      ALOGE("Cursor layer was not found at highest z-order");
      // Continue to next fallback.
    } else {
      client_start = 0;
      client_size = layers.size() - 1;
      success = validate_and_test();
    }
  }

  // Final fallback: convert all layers to client composition.
  if (!success) {
    validated_composition = GetFlattenedComposition(layers,
                                                    FlattenReason::
                                                        kValidateFailed);
  }

  if (use_cursor_plane) {
    validated_composition.cursor_plane_validated = success;
  }

  return validated_composition;
}

std::tuple<size_t, size_t> GenericCompositionPlanner::GetClientLayers(
    const ICompositorDisplay* display,
    const std::vector<const HwcLayer*>& layers, bool use_cursor_plane) {
  size_t client_start = 0;
  size_t client_size = 0;

  for (size_t z_order = 0; z_order < layers.size(); ++z_order) {
    if (IsClientLayer(display, layers[z_order])) {
      if (client_size == 0) {
        client_start = z_order;
      }
      client_size = (z_order - client_start) + 1;
    }
  }

  std::tie(client_start, client_size) = GetExtraClientRange(display, layers,
                                                            client_start,
                                                            client_size,
                                                            use_cursor_plane);

  const int max_stacked = Properties::MaxStackedPlanes();
  if (max_stacked > 0) {
    std::tie(client_start, client_size) = LimitStackedPlanes(
        display, layers, client_start, client_size, use_cursor_plane,
        static_cast<size_t>(max_stacked));
  }

  return std::make_tuple(client_start, client_size);
}

/* Bytes per pixel as the scanout DMA fetches it. Layers without a buffer
 * (solid colour) are scanned out from an XRGB8888 buffer. */
static int ScanoutBytesPerPixel(const LayerData& layer_data) {
  if (!layer_data.bi) {
    return 4;
  }

  switch (layer_data.bi->format) {
    case DRM_FORMAT_RGB565:
    case DRM_FORMAT_BGR565:
    case DRM_FORMAT_XRGB1555:
    case DRM_FORMAT_XBGR1555:
    case DRM_FORMAT_ARGB1555:
    case DRM_FORMAT_ABGR1555:
    case DRM_FORMAT_XRGB4444:
    case DRM_FORMAT_ARGB4444:
      return 2;
    default:
      return 4;
  }
}

bool GenericCompositionPlanner::IsClientLayer(const ICompositorDisplay* display,
                                              const HwcLayer* layer) {
  const int min_plane_width_bytes = Properties::MinPlaneWidthBytes();
  const int min_plane_height_lines = Properties::MinPlaneHeightLines();
  if (min_plane_width_bytes > 0 || min_plane_height_lines > 0) {
    const auto& layer_data = layer->GetLayerData();
    const auto& i_rect = layer_data.pi.display_frame.i_rect;
    /* nullopt means the whole display, which is never smaller than the
     * minimum. */
    if (i_rect &&
        (i_rect->Width() * ScanoutBytesPerPixel(layer_data) <
             min_plane_width_bytes ||
         i_rect->Height() < min_plane_height_lines)) {
      return true;
    }
  }

  return !HardwareSupportsLayerType(layer->GetSfType()) ||
         !layer->IsLayerUsableAsDevice() || display->CtmByGpu() ||
         (layer->GetLayerData().pi.RequireScalingOrPhasing() &&
          display->ForcedScalingWithGpu());
}

bool GenericCompositionPlanner::HardwareSupportsLayerType(
    CompositionType comp_type) {
  return comp_type == CompositionType::kDevice ||
         comp_type == CompositionType::kCursor ||
         (comp_type == CompositionType::kSolidColor &&
          Properties::UseSolidColorPlanes());
}

uint32_t GenericCompositionPlanner::CalcPixOps(
    const std::vector<const HwcLayer*>& layers, size_t first_z, size_t size) {
  uint32_t pixops = 0;
  ALOGE_IF(first_z + size > layers.size(),
           "CalcPixOps provided range outside of layers");
  for (size_t z_order = first_z;
       z_order < std::min(first_z + size, layers.size()); ++z_order) {
    pixops += layers[z_order]->GetPixOps();
  }
  return pixops;
}

auto GenericCompositionPlanner::GetCompositionTypes(
    const std::vector<const HwcLayer*>& layers, size_t client_first_z,
    size_t client_size, bool use_cursor_plane) -> CompositionTypeMap {
  CompositionTypeMap composition_types;
  for (size_t z_order = 0; z_order < layers.size(); ++z_order) {
    if (z_order >= client_first_z && z_order < client_first_z + client_size) {
      composition_types[layers[z_order]] = CompositionType::kClient;
    } else if (use_cursor_plane &&
               layers[z_order]->GetSfType() == CompositionType::kCursor) {
      composition_types[layers[z_order]] = CompositionType::kCursor;
    } else if (layers[z_order]->GetSfType() == CompositionType::kSolidColor) {
      // Reporting kDevice for a SolidColor layer would be a type change.
      composition_types[layers[z_order]] = CompositionType::kSolidColor;
    } else {
      composition_types[layers[z_order]] = CompositionType::kDevice;
    }
  }
  return composition_types;
}

std::tuple<size_t, size_t> GenericCompositionPlanner::GetExtraClientRange(
    const ICompositorDisplay* display,
    const std::vector<const HwcLayer*>& layers, size_t client_start,
    size_t client_size, bool use_cursor_plane) {
  size_t avail_planes = display->GetNumAvailablePlanes();
  size_t layers_size = layers.size();

  // Cursor plane is not counted among |avail_planes|, so the cursor layer
  // shouldn't be counted in |layers_size|.
  if (use_cursor_plane) {
    ALOGE_IF(layers.empty() ||
                 layers.back()->GetSfType() != CompositionType::kCursor,
             "Cursor layer was not found at highest z-order");
    --layers_size;
  }

  // If there are more layers than planes, save one plane for client composited
  // layers.
  if (avail_planes < layers_size) {
    avail_planes--;
  }

  // If the cursor plane isn't being used, and the cursor layer isn't already
  // in the client range, reserve a plane for it to be device composited.
  if (!use_cursor_plane && avail_planes > 0 && layers_size > 0 &&
      client_start + client_size < layers_size &&
      layers.back()->GetSfType() == CompositionType::kCursor) {
    avail_planes--;
    layers_size--;
  }

  ALOGE_IF(client_start + client_size > layers.size(),
           "GetExtraClientRange provided client range outside of layers");
  // If extra layers need to be added to the client range, prepare to perform a
  // sliding window search.
  if (layers_size - client_size > avail_planes) {
    const size_t extra_client = (layers_size - client_size) - avail_planes;
    size_t start = 0;
    size_t steps = 0;
    if (client_size != 0) {
      // There are already client layers present, so the window needs to
      // encompass them. Determine the maximum offsets of the ensuing search.
      const size_t prepend = std::min(client_start, extra_client);
      const size_t append = std::min(layers_size - (client_start + client_size),
                                     extra_client);
      start = client_start - prepend;
      client_size += extra_client;
      steps = 1 + std::min(std::min(append, prepend),
                           layers_size - (start + client_size));
    } else {
      // There are no other client layers present, so the window may search the
      // entire range.
      client_size = extra_client;
      steps = 1 + layers_size - extra_client;
    }

    // Use a sliding window to determine the client range that results in the
    // fewest GPU pixops.
    uint32_t gpu_pixops = UINT32_MAX;
    for (size_t i = 0; i < steps; i++) {
      const uint32_t po = CalcPixOps(layers, start + i, client_size);
      if (po < gpu_pixops) {
        gpu_pixops = po;
        client_start = start + i;
      }
    }
  }

  return std::make_tuple(client_start, client_size);
}

size_t GenericCompositionPlanner::GetMaxStackDepth(
    const ICompositorDisplay* display,
    const std::vector<const HwcLayer*>& layers, size_t client_start,
    size_t client_size) {
  const auto [width, height] = display->GetSize();
  const IRect screen{.left = 0,
                     .top = 0,
                     .right = static_cast<int32_t>(width),
                     .bottom = static_cast<int32_t>(height)};

  std::vector<IRect> rects;
  // The client target is scanned out as one full-screen plane.
  if (client_size != 0) {
    rects.push_back(screen);
  }
  for (size_t z_order = 0; z_order < layers.size(); ++z_order) {
    if (z_order >= client_start && z_order < client_start + client_size) {
      continue;
    }
    const auto& i_rect = layers[z_order]->GetLayerData().pi.display_frame.i_rect;
    IRect rect = i_rect ? *i_rect : screen;
    rect.left = std::max(rect.left, screen.left);
    rect.top = std::max(rect.top, screen.top);
    rect.right = std::min(rect.right, screen.right);
    rect.bottom = std::min(rect.bottom, screen.bottom);
    if (rect.left < rect.right && rect.top < rect.bottom) {
      rects.push_back(rect);
    }
  }

  // Split the screen at every rect edge; the depth is constant inside each
  // cell of the resulting grid.
  std::vector<int32_t> xs;
  std::vector<int32_t> ys;
  for (const auto& rect : rects) {
    xs.push_back(rect.left);
    xs.push_back(rect.right);
    ys.push_back(rect.top);
    ys.push_back(rect.bottom);
  }
  std::sort(xs.begin(), xs.end());
  xs.erase(std::unique(xs.begin(), xs.end()), xs.end());
  std::sort(ys.begin(), ys.end());
  ys.erase(std::unique(ys.begin(), ys.end()), ys.end());

  size_t max_depth = 0;
  for (size_t i = 0; i + 1 < xs.size(); ++i) {
    for (size_t j = 0; j + 1 < ys.size(); ++j) {
      const size_t depth = std::count_if(
          rects.begin(), rects.end(), [&](const IRect& rect) {
            return rect.left <= xs[i] && xs[i] < rect.right &&
                   rect.top <= ys[j] && ys[j] < rect.bottom;
          });
      max_depth = std::max(max_depth, depth);
    }
  }
  return max_depth;
}

std::tuple<size_t, size_t> GenericCompositionPlanner::LimitStackedPlanes(
    const ICompositorDisplay* display,
    const std::vector<const HwcLayer*>& layers, size_t client_start,
    size_t client_size, bool use_cursor_plane, size_t max_stacked) {
  if (layers.empty() ||
      GetMaxStackDepth(display, layers, client_start, client_size) <=
          max_stacked) {
    return std::make_tuple(client_start, client_size);
  }

  // As in GetExtraClientRange, the layer on the cursor plane stays out of the
  // client range.
  const size_t layers_size = use_cursor_plane ? layers.size() - 1
                                              : layers.size();
  const size_t client_end = client_start + client_size;

  // Grow the client range one layer at a time. Among the ranges of the
  // smallest size that satisfy the limit, pick the one with the fewest GPU
  // pixops.
  for (size_t size = client_size + 1; size <= layers_size; ++size) {
    bool found = false;
    size_t best_start = 0;
    uint32_t best_pixops = UINT32_MAX;
    for (size_t start = 0; start + size <= layers_size; ++start) {
      // The new range must still cover the layers that were already client.
      if (client_size != 0 &&
          (start > client_start || start + size < client_end)) {
        continue;
      }
      if (GetMaxStackDepth(display, layers, start, size) > max_stacked) {
        continue;
      }
      const uint32_t pixops = CalcPixOps(layers, start, size);
      if (!found || pixops < best_pixops) {
        found = true;
        best_start = start;
        best_pixops = pixops;
      }
    }
    if (found) {
      return std::make_tuple(best_start, size);
    }
  }

  // Not even full client composition fits, e.g. a limit of 1 with the cursor
  // plane in use. Use the deepest client range available.
  return std::make_tuple(size_t{0}, layers_size);
}

}  // namespace android::drm_hwcomposer
