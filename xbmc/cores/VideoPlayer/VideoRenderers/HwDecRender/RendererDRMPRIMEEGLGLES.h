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

class CRenderSystemGLES;

class CRendererDRMPRIMEEGLGLES : public CLinuxRendererGLES
{
public:
  CRendererDRMPRIMEEGLGLES();
  ~CRendererDRMPRIMEEGLGLES() override;

  static CBaseRenderer* Create(CVideoBuffer* buffer);
  static void Register(EGLDisplay eglDisplay);

  //! \brief Draw an external image texture as a quad at dest (4 points, full-frame texcoords).
  static void DrawTexture(CRenderSystemGLES& renderSystem, GLuint texture, const CPoint dest[4]);

  bool Configure(const VideoPicture& picture, float fps, unsigned int orientation) override;

  // Player functions
  void AddVideoPicture(const VideoPicture& picture, int index) override;
  bool ConfigChanged(const VideoPicture& picture) override;
  void ReleaseBuffer(int idx) override;
  bool NeedBuffer(int idx) override;

  // Feature support
  bool Supports(ERENDERFEATURE feature) const override;
  bool Supports(ESCALINGMETHOD method) const override;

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
  // the driver converts the whole buffer to RGB as a GL_TEXTURE_EXTERNAL_OES texture
  bool m_isExternal = false;
  bool m_nv12Allocated[NUM_BUFFERS]{};
  uint32_t m_fourcc{0};
  uint64_t m_modifier{DRM_FORMAT_MOD_INVALID};
  CDRMPRIMETexturePool m_texturePool;
  std::array<CDRMPRIMETextureYUV*, NUM_BUFFERS> m_textures{};
  std::array<std::unique_ptr<KODI::UTILS::EGL::CEGLFence>, NUM_BUFFERS> m_fences;
  static EGLDisplay m_eglDisplay;
};
