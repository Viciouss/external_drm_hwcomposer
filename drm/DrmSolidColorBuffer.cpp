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

#define LOG_TAG "drmhwc"

#include "DrmSolidColorBuffer.h"

#include <sys/mman.h>
#include <xf86drm.h>
#include <xf86drmMode.h>

#include <cerrno>
#include <cstring>

#include "drm/DrmDevice.h"
#include "drm/DrmDisplayPipeline.h"
#include "utils/fd.h"
#include "utils/log.h"

namespace android::drm_hwcomposer {

namespace {

/* Keeps the exported prime fd alive for as long as the BufferInfo/FB needs
 * it, mirroring DrmDevice::CreateBufferForModeset's DumbBufferFd. */
class DumbBufferFd : public PrimeFdsSharedBase {
 public:
  SharedFd fd;
};

auto FillDumbBuffer(int fd, const drm_mode_create_dumb &dumb, uint32_t xrgb)
    -> bool {
  struct drm_mode_map_dumb map {};
  map.handle = dumb.handle;
  if (drmIoctl(fd, DRM_IOCTL_MODE_MAP_DUMB, &map) != 0) {
    ALOGE("Failed to map dumb buffer errno=%d", errno);
    return false;
  }

  void *addr = mmap(nullptr, dumb.size, PROT_READ | PROT_WRITE, MAP_SHARED,
                    fd, static_cast<off_t>(map.offset));
  if (addr == MAP_FAILED) {
    ALOGE("Failed to mmap dumb buffer errno=%d", errno);
    return false;
  }

  /* Fill the first row, then replicate it. */
  auto *pixels = static_cast<uint8_t *>(addr);
  const uint32_t pixel = 0xFF000000U | xrgb;
  const size_t row_bytes = size_t(dumb.width) * sizeof(pixel);
  for (size_t x = 0; x < row_bytes; x += sizeof(pixel)) {
    memcpy(&pixels[x], &pixel, sizeof(pixel));
  }
  for (size_t y = 1; y < dumb.height; y++) {
    memcpy(&pixels[y * dumb.pitch], pixels, row_bytes);
  }

  munmap(addr, dumb.size);
  return true;
}

}  // namespace

auto DrmSolidColorBuffer::CreateInstance(DrmDisplayPipeline &pipe,
                                         uint32_t width, uint32_t height,
                                         uint32_t xrgb)
    -> std::shared_ptr<DrmSolidColorBuffer> {
  constexpr uint32_t kDumbBufferBpp = 32;
  const int fd = *pipe.device->GetFd();

  struct drm_mode_create_dumb dumb {};
  dumb.width = width;
  dumb.height = height;
  dumb.bpp = kDumbBufferBpp;
  if (drmIoctl(fd, DRM_IOCTL_MODE_CREATE_DUMB, &dumb) != 0) {
    ALOGE("Failed to create %ux%u dumb buffer errno=%d", width, height, errno);
    return {};
  }

  int prime_fd = -1;
  if (!FillDumbBuffer(fd, dumb, xrgb)) {
    ALOGE("Failed to fill %ux%u dumb buffer", width, height);
  } else if (drmPrimeHandleToFD(fd, dumb.handle, DRM_CLOEXEC | DRM_RDWR,
                                &prime_fd) != 0) {
    ALOGE("Failed to export dumb buffer as FD errno=%d", errno);
    prime_fd = -1;
  }

  /* Drop the dumb handle before importing, like CreateBufferForModeset. On
   * the same DRM fd the import would return this very handle without taking
   * a reference, so destroying it afterwards would free a handle number the
   * importer's FB cache is keyed on. The next imported buffer would then get
   * that number and be handed this FB, and the FB's own GEM_CLOSE would close
   * the other buffer's handle. The prime fd keeps the object alive.
   */
  struct drm_mode_destroy_dumb destroy {};
  destroy.handle = dumb.handle;
  drmIoctl(fd, DRM_IOCTL_MODE_DESTROY_DUMB, &destroy);

  if (prime_fd < 0) {
    return {};
  }

  auto dumb_buffer_fd = std::make_shared<DumbBufferFd>();
  dumb_buffer_fd->fd = MakeSharedFd(prime_fd);

  // NOLINTNEXTLINE(cppcoreguidelines-owning-memory): private constructor.
  auto buf = std::shared_ptr<DrmSolidColorBuffer>(new DrmSolidColorBuffer());
  buf->width_ = width;
  buf->height_ = height;
  buf->xrgb_ = xrgb;

  auto &bi = buf->bi_;
  bi.width = width;
  bi.height = height;
  bi.format = DRM_FORMAT_XRGB8888;
  bi.pitches[0] = dumb.pitch;
  for (auto &pfd : bi.prime_fds) {
    pfd = -1;
  }
  bi.prime_fds[0] = prime_fd;
  bi.modifiers[0] = DRM_FORMAT_MOD_NONE;
  bi.color_encoding = BufferColorEncoding::kUndefined;
  bi.sample_range = BufferSampleRange::kUndefined;
  bi.blend_mode = BufferBlendMode::kNone;
  bi.fds_shared = dumb_buffer_fd;

  buf->fb_ = pipe.importer->GetOrCreateFbId(&bi);
  if (!buf->fb_) {
    ALOGE("Failed to create FB for %ux%u solid colour buffer", width, height);
    buf.reset();
  }

  return buf;
}

}  // namespace android::drm_hwcomposer
