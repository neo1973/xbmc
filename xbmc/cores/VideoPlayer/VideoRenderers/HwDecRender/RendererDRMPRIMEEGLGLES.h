/*
 *  Copyright (C) 2007-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "DRMPRIMEEGL.h"
#include "cores/VideoPlayer/VideoRenderers/LinuxRendererGLES.h"

#include <array>
#include <memory>

namespace KODI
{
namespace UTILS
{
namespace EGL
{
class CEGLFence;
}
} // namespace UTILS
} // namespace KODI

class CRendererDRMPRIMEEGLGLES : public CLinuxRendererGLES
{
public:
  CRendererDRMPRIMEEGLGLES();
  ~CRendererDRMPRIMEEGLGLES() override;

  static CBaseRenderer* Create(CVideoBuffer* buffer);
  static void Register(EGLDisplay eglDisplay);

  bool Configure(const VideoPicture& picture, float fps, unsigned int orientation) override;

  // Player functions
  bool ConfigChanged(const VideoPicture& picture) override;
  void ReleaseBuffer(int idx) override;
  bool NeedBuffer(int idx) override;

protected:
  bool LoadShadersHook() override;
  bool RenderHook(int idx) override;
  void AfterRenderHook(int idx) override;

  // textures
  bool UploadTexture(int index) override;
  void DeleteTexture(int index) override;
  bool CreateTexture(int index) override;

  EShaderFormat GetShaderFormat() override;

  bool m_isDmaBuf = true;
  bool m_nv12Allocated[NUM_BUFFERS]{};
  uint32_t m_fourcc{0};
  CDRMPRIMETexturePool m_texturePool;
  std::array<CDRMPRIMETextureYUV*, NUM_BUFFERS> m_textures{};
  std::array<std::unique_ptr<KODI::UTILS::EGL::CEGLFence>, NUM_BUFFERS> m_fences;
  static EGLDisplay m_eglDisplay;
};
