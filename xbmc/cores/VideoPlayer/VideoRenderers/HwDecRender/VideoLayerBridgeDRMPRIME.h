/*
 *  Copyright (C) 2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "cores/VideoPlayer/Buffers/DmaBufIdentityCache.h"
#include "cores/VideoPlayer/Interface/StreamInfo.h"
#include "windowing/gbm/VideoLayerBridge.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include <drm_mode.h>

namespace KODI
{
namespace WINDOWING
{
namespace GBM
{
class CDRMAtomic;
}
} // namespace WINDOWING
} // namespace KODI

class CVideoBufferDRMPRIME;

class CVideoLayerBridgeDRMPRIME : public KODI::WINDOWING::GBM::CVideoLayerBridge
{
public:
  CVideoLayerBridgeDRMPRIME(std::shared_ptr<KODI::WINDOWING::GBM::CDRMAtomic> drm);
  ~CVideoLayerBridgeDRMPRIME() override;
  void Disable() override;
  void CommitRefused() override;

  //! \param canFallBack whether another renderer can show the video when the plane refuses it
  virtual void Configure(CVideoBufferDRMPRIME* buffer, bool canFallBack);
  //! \brief Show \p srcRect of \p buffer, in the buffer's own pixels, at \p destRect on screen.
  virtual void SetVideoPlane(CVideoBufferDRMPRIME* buffer,
                             const CRect& srcRect,
                             const CRect& destRect);
  virtual void UpdateVideoPlane();

  //! \brief Whether the video plane refused a picture since Configure()
  bool Refused() const { return m_refused.has_value(); }

  //! \brief Whether the video plane refused to show pictures of this size
  bool Refuses(uint32_t width, uint32_t height) const
  {
    return m_refused == std::make_pair(width, height);
  }

protected:
  std::shared_ptr<KODI::WINDOWING::GBM::CDRMAtomic> m_DRM;

private:
  void Acquire(CVideoBufferDRMPRIME* buffer, uint32_t fbId);
  void Release(CVideoBufferDRMPRIME* buffer);
  bool PrepareBuffer(CVideoBufferDRMPRIME* buffer);
  //! \brief Convert the buffer's descriptor to a framebuffer; 0 on failure.
  uint32_t CreateFramebuffer(CVideoBufferDRMPRIME* buffer);

  static constexpr size_t MAX_FB_CACHE = 32;

  DRMPRIME::CDmaBufIdentityCache m_fbCache{MAX_FB_CACHE, "bridge-fb"};
  CVideoBufferDRMPRIME* m_buffer = nullptr;
  CVideoBufferDRMPRIME* m_prev_buffer = nullptr;
  uint32_t m_fb_id{0};
  uint32_t m_prev_fb_id{0};

  //! what the video plane was last set to, empty when there is nothing to repeat
  std::vector<std::pair<const char*, uint64_t>> m_properties;

  //! picture size the video plane refused
  std::optional<std::pair<uint32_t, uint32_t>> m_refused;
  bool m_canFallBack{false};
};
