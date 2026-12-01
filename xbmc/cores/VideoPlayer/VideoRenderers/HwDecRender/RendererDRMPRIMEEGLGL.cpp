/*
 *  Copyright (C) 2007-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "RendererDRMPRIMEEGLGL.h"

#include "../RenderFactory.h"
#include "cores/VideoPlayer/Buffers/VideoBufferDRMPRIME.h"
#include "utils/GLUtils.h"

#include <drm_fourcc.h>

EGLDisplay CRendererDRMPRIMEEGLGL::m_eglDisplay = EGL_NO_DISPLAY;

namespace
{

// pictures in system memory instead of a dma-buf, e.g. from VAAPI with ffmpeg deinterlacing
bool IsSystemMemoryPicture(CVideoBufferDRMPRIME& buffer)
{
  return !buffer.IsValid() && buffer.GetFormat() == AV_PIX_FMT_NV12;
}

uint32_t GetLayerFourcc(CVideoBufferDRMPRIME& buffer)
{
  if (!buffer.AcquireDescriptor())
    return 0;

  const AVDRMFrameDescriptor* descriptor = buffer.GetDescriptor();
  const uint32_t fourcc =
      descriptor && descriptor->nb_layers == 1 ? descriptor->layers[0].format : 0;
  buffer.ReleaseDescriptor();
  return fourcc;
}

// the GL shaders only take semi-planar 4:2:0; its R and RG textures are sampled normalized, so
// the bit depth doesn't matter
bool IsSemiPlanar420(uint32_t fourcc)
{
  return fourcc == DRM_FORMAT_NV12 || fourcc == DRM_FORMAT_P010 || fourcc == DRM_FORMAT_P012 ||
         fourcc == DRM_FORMAT_P016;
}

} // namespace

CBaseRenderer* CRendererDRMPRIMEEGLGL::Create(CVideoBuffer* buffer)
{
  auto* buf = dynamic_cast<CVideoBufferDRMPRIME*>(buffer);
  if (buf && (IsSystemMemoryPicture(*buf) || IsSemiPlanar420(GetLayerFourcc(*buf))))
    return new CRendererDRMPRIMEEGLGL();

  return nullptr;
}

void CRendererDRMPRIMEEGLGL::Register(EGLDisplay eglDisplay)
{
  m_eglDisplay = eglDisplay;

  VIDEOPLAYER::CRendererFactory::RegisterRenderer("drm_prime_egl", CRendererDRMPRIMEEGLGL::Create);
}

CRendererDRMPRIMEEGLGL::CRendererDRMPRIMEEGLGL() = default;

CRendererDRMPRIMEEGLGL::~CRendererDRMPRIMEEGLGL()
{
  for (int i = 0; i < NUM_BUFFERS; ++i)
  {
    DeleteTexture(i);
  }
  // renderer destruction runs on the render thread with the GL context current
  m_texturePool.ReleaseAll();
}

bool CRendererDRMPRIMEEGLGL::Configure(const VideoPicture& picture,
                                       float fps,
                                       unsigned int orientation)
{
  auto* buffer = static_cast<CVideoBufferDRMPRIME*>(picture.videoBuffer);
  m_isDmaBuf = !IsSystemMemoryPicture(*buffer);

  if (m_isDmaBuf)
  {
    m_fourcc = GetLayerFourcc(*buffer);

    m_texturePool.ReleaseAll();
    m_texturePool.Init(m_eglDisplay);
    m_textures.fill(nullptr);
  }

  for (auto& fence : m_fences)
  {
    fence = {};
  }

  return CLinuxRendererGL::Configure(picture, fps, orientation);
}

bool CRendererDRMPRIMEEGLGL::Flush(bool saveBuffers)
{
  if (m_isDmaBuf)
    m_textures.fill(nullptr);
  return CLinuxRendererGL::Flush(saveBuffers);
}

bool CRendererDRMPRIMEEGLGL::ConfigChanged(const VideoPicture& picture)
{
  // a decoder can fall back to another buffer type, or change the format, at the same size
  auto* buffer = dynamic_cast<CVideoBufferDRMPRIME*>(picture.videoBuffer);
  if (!buffer)
    return true;

  if (IsSystemMemoryPicture(*buffer))
    return m_isDmaBuf;

  return !m_isDmaBuf || GetLayerFourcc(*buffer) != m_fourcc;
}

bool CRendererDRMPRIMEEGLGL::Supports(ERENDERFEATURE feature) const
{
  return CLinuxRendererGL::Supports(feature);
}

bool CRendererDRMPRIMEEGLGL::Supports(ESCALINGMETHOD method) const
{
  return CLinuxRendererGL::Supports(method);
}

EShaderFormat CRendererDRMPRIMEEGLGL::GetShaderFormat()
{
  return SHADER_NV12;
}

bool CRendererDRMPRIMEEGLGL::LoadShadersHook()
{
  return false;
}

bool CRendererDRMPRIMEEGLGL::RenderHook(int idx)
{
  return false;
}

bool CRendererDRMPRIMEEGLGL::CreateTexture(int index)
{
  if (!m_isDmaBuf)
  {
    return CreateNV12Texture(index);
  }

  CPictureBuffer& buf = m_buffers[index];
  YuvImage& im = buf.image;
  CYuvPlane(&planes)[YuvImage::MAX_PLANES] = buf.fields[0];

  DeleteTexture(index);

  memset(&im, 0, sizeof(im));
  memset(&planes, 0, sizeof(CYuvPlane[YuvImage::MAX_PLANES]));
  im.height = m_sourceHeight;
  im.width = m_sourceWidth;
  im.cshift_x = 1;
  im.cshift_y = 1;

  planes[0].id = 1;

  return true;
}

void CRendererDRMPRIMEEGLGL::DeleteTexture(int index)
{
  ReleaseBuffer(index);

  if (!m_isDmaBuf)
  {
    DeleteNV12Texture(index);
    return;
  }

  CPictureBuffer& buf = m_buffers[index];
  buf.fields[FIELD_FULL][0].id = 0;
  buf.fields[FIELD_FULL][1].id = 0;
  buf.fields[FIELD_FULL][2].id = 0;
}

bool CRendererDRMPRIMEEGLGL::UploadTexture(int index)
{
  CPictureBuffer& buf = m_buffers[index];
  auto* buffer = dynamic_cast<CVideoBufferDRMPRIME*>(buf.videoBuffer);

  if (!buffer)
  {
    return false;
  }

  if (!m_isDmaBuf)
  {
    if (!m_buffers[index].loaded)
    {
      YuvImage& dst = m_buffers[index].image;
      YuvImage src;
      buffer->GetPlanes(src.plane);
      if (!src.plane[0])
        return false;
      buffer->GetStrides(src.stride);
      UnBindPbo(m_buffers[index]);
      CVideoBuffer::CopyNV12Picture(&dst, &src);
      BindPbo(m_buffers[index]);
    }
    CalculateTextureSourceRects(index, 3);
    return UploadNV12Texture(index);
  }

  if (!buffer->IsValid())
    return false;

  m_textures[index] = m_texturePool.GetYUV(buffer, m_textures);
  if (!m_textures[index])
    return false;

  const YuvImage& im = buf.image;
  CYuvPlane(&planes)[3] = buf.fields[0];

  auto size = m_textures[index]->GetTextureSize();
  planes[0].texwidth = size.Width();
  planes[0].texheight = size.Height();

  planes[1].texwidth = planes[0].texwidth >> im.cshift_x;
  planes[1].texheight = planes[0].texheight >> im.cshift_y;
  planes[2].texwidth = planes[1].texwidth;
  planes[2].texheight = planes[1].texheight;

  for (int p = 0; p < 3; p++)
  {
    planes[p].pixpertex_x = 1;
    planes[p].pixpertex_y = 1;
  }

  // set textures
  planes[0].id = m_textures[index]->GetTexture(0);
  planes[1].id = m_textures[index]->GetTexture(1);
  planes[2].id = m_textures[index]->GetTexture(1);

  for (int p = 0; p < 2; p++)
  {
    glBindTexture(m_textureTarget, planes[p].id);
    glTexParameteri(m_textureTarget, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(m_textureTarget, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(m_textureTarget, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(m_textureTarget, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

    glBindTexture(m_textureTarget, 0);
    VerifyGLState();
  }

  CalculateTextureSourceRects(index, 3);
  return true;
}

void CRendererDRMPRIMEEGLGL::AfterRenderHook(int idx)
{
  if (glIsSync(m_fences[idx]))
  {
    glDeleteSync(m_fences[idx]);
    m_fences[idx] = {};
  }
  m_fences[idx] = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
}

bool CRendererDRMPRIMEEGLGL::NeedBuffer(int idx)
{
  if (glIsSync(m_fences[idx]))
  {
    GLint state;
    GLsizei length;
    glGetSynciv(m_fences[idx], GL_SYNC_STATUS, 1, &length, &state);
    if (state == GL_SIGNALED)
    {
      glDeleteSync(m_fences[idx]);
      m_fences[idx] = {};
    }
    else
    {
      return true;
    }
  }

  return false;
}

void CRendererDRMPRIMEEGLGL::ReleaseBuffer(int idx)
{
  if (glIsSync(m_fences[idx]))
  {
    glDeleteSync(m_fences[idx]);
    m_fences[idx] = {};
  }
  if (m_isDmaBuf)
    m_textures[idx] = nullptr;

  CLinuxRendererGL::ReleaseBuffer(idx);
}
