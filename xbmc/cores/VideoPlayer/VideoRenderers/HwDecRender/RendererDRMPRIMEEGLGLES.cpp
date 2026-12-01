/*
 *  Copyright (C) 2007-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "RendererDRMPRIMEEGLGLES.h"

#include "../RenderFactory.h"
#include "ServiceBroker.h"
#include "cores/VideoPlayer/Buffers/VideoBufferDRMPRIME.h"
#include "rendering/gles/RenderSystemGLES.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "utils/EGLFence.h"
#include "utils/EGLImage.h"
#include "utils/GLUtils.h"
#include "utils/log.h"
#include "windowing/WinSystem.h"

#include <memory>

#include <drm_fourcc.h>

using namespace KODI::UTILS::EGL;

EGLDisplay CRendererDRMPRIMEEGLGLES::m_eglDisplay = EGL_NO_DISPLAY;

namespace
{

// pictures in system memory instead of a dma-buf, e.g. from VAAPI with ffmpeg deinterlacing
bool IsSystemMemoryPicture(CVideoBufferDRMPRIME& buffer)
{
  return !buffer.IsValid() && buffer.GetFormat() == AV_PIX_FMT_NV12;
}

struct LayerFormat
{
  uint32_t fourcc{0};
  uint64_t modifier{DRM_FORMAT_MOD_INVALID};
};

LayerFormat GetLayerFormat(CVideoBufferDRMPRIME& buffer)
{
  if (!buffer.AcquireDescriptor())
    return {};

  LayerFormat format;
  const AVDRMFrameDescriptor* descriptor = buffer.GetDescriptor();
  if (descriptor && descriptor->nb_layers == 1)
    format = {descriptor->layers[0].format, descriptor->objects[0].format_modifier};
  buffer.ReleaseDescriptor();
  return format;
}

EShaderFormat GetShaderFormatForFourcc(uint32_t fourcc)
{
  // the semi-planar 4:2:0 formats import as R and RG textures whose sampled values are normalized,
  // so one shader covers all bit depths; the packed formats each have their own channel layout
  switch (fourcc)
  {
    case DRM_FORMAT_NV12:
    case DRM_FORMAT_P010:
    case DRM_FORMAT_P012:
    case DRM_FORMAT_P016:
      return SHADER_NV12_RRG;
    // the YV12 high bit depth formats sample one channel per plane; the texture bits set the scale
    case DRM_FORMAT_YUV420:
#if defined(DRM_FORMAT_S010)
    case DRM_FORMAT_S010:
#endif
#if defined(DRM_FORMAT_S012)
    case DRM_FORMAT_S012:
#endif
#if defined(DRM_FORMAT_S016)
    case DRM_FORMAT_S016:
#endif
      return SHADER_YV12_16;
#if defined(DRM_FORMAT_Y210)
    case DRM_FORMAT_Y210:
#endif
#if defined(DRM_FORMAT_Y212)
    case DRM_FORMAT_Y212:
#endif
#if defined(DRM_FORMAT_Y216)
    case DRM_FORMAT_Y216:
#endif
      return SHADER_Y210;
#if defined(DRM_FORMAT_AYUV)
    case DRM_FORMAT_AYUV:
#endif
#if defined(DRM_FORMAT_XYUV8888)
    case DRM_FORMAT_XYUV8888:
#endif
      return SHADER_AYUV;
#if defined(DRM_FORMAT_Y410)
    case DRM_FORMAT_Y410:
      return SHADER_Y410;
#endif
#if defined(DRM_FORMAT_Y412)
    case DRM_FORMAT_Y412:
#endif
#if defined(DRM_FORMAT_Y416)
    case DRM_FORMAT_Y416:
#endif
      return SHADER_Y412;
    default:
      return SHADER_NONE;
  }
}

bool IsLsbAligned(uint32_t fourcc)
{
  switch (fourcc)
  {
#if defined(DRM_FORMAT_S010)
    case DRM_FORMAT_S010:
#endif
#if defined(DRM_FORMAT_S012)
    case DRM_FORMAT_S012:
#endif
#if defined(DRM_FORMAT_S016)
    case DRM_FORMAT_S016:
#endif
      return true;
    default:
      return false;
  }
}

// whether the per-plane import and a shader take the buffer
bool CanImportPlanes(CVideoBufferDRMPRIME& buffer, EGLDisplay eglDisplay)
{
  if (!buffer.AcquireDescriptor())
    return false;

  const AVDRMFrameDescriptor* descriptor = buffer.GetDescriptor();
  const bool result =
      descriptor && descriptor->nb_layers == 1 &&
      CDRMPRIMETextureYUV::SupportsFormat(descriptor->layers[0].format) &&
      GetShaderFormatForFourcc(descriptor->layers[0].format) != SHADER_NONE &&
      CDRMPRIMETextureYUV::TestImport(eglDisplay, *descriptor, static_cast<int>(buffer.GetWidth()),
                                      static_cast<int>(buffer.GetHeight()));
  buffer.ReleaseDescriptor();
  return result;
}

// whether EGL takes the whole buffer as one external image
bool CanImportExternal(EGLDisplay eglDisplay, const LayerFormat& format)
{
  if (!format.fourcc)
    return false;

#if defined(EGL_EXT_image_dma_buf_import_modifiers)
  CEGLImage image{eglDisplay};
  return image.SupportsFormatAndModifier(format.fourcc, format.modifier);
#else
  return true;
#endif
}

} // namespace

CBaseRenderer* CRendererDRMPRIMEEGLGLES::Create(CVideoBuffer* buffer)
{
  auto* buf = dynamic_cast<CVideoBufferDRMPRIME*>(buffer);
  if (!buf)
    return nullptr;

  if (!IsSystemMemoryPicture(*buf) && !CanImportPlanes(*buf, m_eglDisplay) &&
      !CanImportExternal(m_eglDisplay, GetLayerFormat(*buf)))
    return nullptr;

  return new CRendererDRMPRIMEEGLGLES();
}

void CRendererDRMPRIMEEGLGLES::Register(EGLDisplay eglDisplay)
{
  m_eglDisplay = eglDisplay;

  // renderers are tried by id in alphabetical order: after the "drm_prime" plane renderer
  VIDEOPLAYER::CRendererFactory::RegisterRenderer("drm_prime_egl",
                                                  CRendererDRMPRIMEEGLGLES::Create);
}

CRendererDRMPRIMEEGLGLES::CRendererDRMPRIMEEGLGLES() = default;

CRendererDRMPRIMEEGLGLES::~CRendererDRMPRIMEEGLGLES()
{
  for (int i = 0; i < NUM_BUFFERS; ++i)
  {
    DeleteTexture(i);
  }
  // renderer destruction runs on the render thread with the GL context current
  m_texturePool.ReleaseAll();
}

bool CRendererDRMPRIMEEGLGLES::Configure(const VideoPicture& picture,
                                         float fps,
                                         unsigned int orientation)
{
  auto* buffer = static_cast<CVideoBufferDRMPRIME*>(picture.videoBuffer);
  m_isDmaBuf = !IsSystemMemoryPicture(*buffer);
  m_isExternal = m_isDmaBuf && !CanImportPlanes(*buffer, m_eglDisplay);

  if (m_isDmaBuf)
  {
    const LayerFormat format = GetLayerFormat(*buffer);
    m_fourcc = format.fourcc;
    m_modifier = format.modifier;

    m_texturePool.ReleaseAll();
    m_texturePool.Init(m_eglDisplay);
    m_textures.fill(nullptr);

    for (auto& fence : m_fences)
    {
      fence = std::make_unique<CEGLFence>(m_eglDisplay);
    }

    if (m_isExternal && CServiceBroker::GetWinSystem()->UseLimitedColor())
    {
      CLog::Log(LOGERROR,
                "RendererDRMPRIMEEGLGLES::Configure: fourcc {:#x} cannot be converted to limited "
                "range; switching the limited colour range off so the GUI matches the video",
                m_fourcc);
      const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
      settings->SetBool(CSettings::SETTING_VIDEOSCREEN_LIMITEDRANGE, false);
      if (settings->GetSetting("videoscreen.colorrange"))
        settings->SetInt("videoscreen.colorrange", 0);
    }
  }

  return CLinuxRendererGLES::Configure(picture, fps, orientation);
}

void CRendererDRMPRIMEEGLGLES::AddVideoPicture(const VideoPicture& picture, int index)
{
  // CDVDVideoCodecDRMPRIME fills its buffers at decode; CVideoBufferDMA arrives unfilled
  auto* buffer = dynamic_cast<CVideoBufferDRMPRIME*>(picture.videoBuffer);
  if (buffer && !dynamic_cast<CVideoBufferDRMPRIMEFFmpeg*>(buffer))
    buffer->SetPictureParams(picture);

  CLinuxRendererGLES::AddVideoPicture(picture, index);
}

bool CRendererDRMPRIMEEGLGLES::ConfigChanged(const VideoPicture& picture)
{
  // a decoder can fall back to another buffer type, or change the format, at the same size
  auto* buffer = dynamic_cast<CVideoBufferDRMPRIME*>(picture.videoBuffer);
  if (!buffer)
    return true;

  if (IsSystemMemoryPicture(*buffer))
    return m_isDmaBuf;

  if (!m_isDmaBuf)
    return true;

  const LayerFormat format = GetLayerFormat(*buffer);
  return format.fourcc != m_fourcc || format.modifier != m_modifier;
}

EShaderFormat CRendererDRMPRIMEEGLGLES::GetShaderFormat()
{
  if (!m_isDmaBuf)
    return SHADER_NV12;

  if (m_isExternal)
    return SHADER_RGB;

  return GetShaderFormatForFourcc(m_fourcc);
}

bool CRendererDRMPRIMEEGLGLES::LoadShadersHook()
{
  if (!m_isExternal)
    return false;

  // RenderHook draws with the GUI's external image shader
  ReleaseShaders();
  m_renderMethod = RENDER_CUSTOM;
  return true;
}

bool CRendererDRMPRIMEEGLGLES::RenderHook(int index)
{
  if (!m_isExternal)
    return false;

  DrawTexture(*m_renderSystem, m_buffers[index].fields[FIELD_FULL][0].id, m_rotatedDestCoords);
  return true;
}

void CRendererDRMPRIMEEGLGLES::DrawTexture(CRenderSystemGLES& renderSystem,
                                           GLuint texture,
                                           const CPoint dest[4])
{
  glBindTexture(GL_TEXTURE_EXTERNAL_OES, texture);

  renderSystem.EnableGUIShader(ShaderMethodGLES::SM_TEXTURE_RGBA_OES);

  glUniform1f(renderSystem.GUIShaderGetDepth(), -1.0f);

  // dest holds the corners of a (possibly rotated) rectangle: top left, top right, bottom right,
  // bottom left.
  const CRect texCoords(0.0f, 0.0f, 1.0f, 1.0f);
  renderSystem.DrawGUIQuad(dest[0], dest[1], dest[3], &texCoords);

  renderSystem.DisableGUIShader();

  glBindTexture(GL_TEXTURE_EXTERNAL_OES, 0);
}

bool CRendererDRMPRIMEEGLGLES::CreateTexture(int index)
{
  if (!m_isDmaBuf)
  {
    DeleteTexture(index);

    if (!CreateNV12Texture(index))
      return false;

    // Allocate backing memory for NV12 plane copy (base class leaves planes null).
    // CFFmpegPostproc AVFrame data may be recycled before upload, so we copy into
    // stable buffers — matching the GL renderer's approach.
    YuvImage& im = m_buffers[index].image;
    for (int i = 0; i < 2; i++)
      im.plane[i] = new uint8_t[im.planesize[i]];

    m_nv12Allocated[index] = true;
    return true;
  }

  CPictureBuffer& buf = m_buffers[index];
  YuvImage& im = buf.image;
  CYuvPlane(&planes)[YuvImage::MAX_PLANES] = buf.fields[0];

  DeleteTexture(index);

  im = {};
  std::fill(std::begin(planes), std::end(planes), CYuvPlane{});
  im.height = m_sourceHeight;
  im.width = m_sourceWidth;
  im.cshift_x = 1;
  im.cshift_y = 1;

  planes[0].id = 1;

  return true;
}

void CRendererDRMPRIMEEGLGLES::DeleteTexture(int index)
{
  ReleaseBuffer(index);

  if (!m_isDmaBuf)
  {
    if (m_nv12Allocated[index])
    {
      YuvImage& im = m_buffers[index].image;
      for (int i = 0; i < 2; i++)
      {
        delete[] im.plane[i];
        im.plane[i] = nullptr;
      }
      m_nv12Allocated[index] = false;
    }
    DeleteNV12Texture(index);
    return;
  }

  CPictureBuffer& buf = m_buffers[index];
  buf.fields[FIELD_FULL][0].id = 0;
  buf.fields[FIELD_FULL][1].id = 0;
  buf.fields[FIELD_FULL][2].id = 0;
}

bool CRendererDRMPRIMEEGLGLES::UploadTexture(int index)
{
  if (!m_isDmaBuf)
  {
    CPictureBuffer& buf = m_buffers[index];
    if (!buf.videoBuffer)
      return false;

    if (!buf.loaded)
    {
      YuvImage& dst = buf.image;
      YuvImage src;
      buf.videoBuffer->GetPlanes(src.plane);
      if (!src.plane[0])
        return false;
      buf.videoBuffer->GetStrides(src.stride);
      CVideoBuffer::CopyNV12Picture(&dst, &src);
    }
    CalculateTextureSourceRects(index, 3);
    return UploadNV12Texture(index);
  }

  CPictureBuffer& buf = m_buffers[index];

  auto* buffer = dynamic_cast<CVideoBufferDRMPRIME*>(buf.videoBuffer);

  if (!buffer || !buffer->IsValid())
  {
    return false;
  }

  if (m_isExternal)
  {
    CDRMPRIMETexture* texture = m_texturePool.GetOES(buffer);
    if (!texture)
      return false;

    buf.fields[FIELD_FULL][0].id = texture->GetTexture();
    return true;
  }

  m_textures[index] = m_texturePool.GetYUV(buffer, m_textures);
  if (!m_textures[index])
    return false;

  YuvImage& im = buf.image;
  CYuvPlane(&planes)[3] = buf.fields[0];

  auto size = m_textures[index]->GetTextureSize();
  planes[0].texwidth = size.Width();
  planes[0].texheight = size.Height();

  // Packed 4:2:2 formats (Y210 / Y212 / Y216) hold two luma per
  // texel, so the GL texture covers half the source width with each texel
  // representing a (Y0, Cb, Y1, Cr) macropixel. Match the LinuxRendererGLES
  // YUYV path: halve texwidth (ceiling for odd widths) and tell the shader
  // pixpertex_x = 2.
  const bool packed422 = GetShaderFormatForFourcc(m_fourcc) == SHADER_Y210;
  if (packed422)
    planes[0].texwidth = (planes[0].texwidth + 1) / 2;

  planes[1].texwidth = planes[0].texwidth >> im.cshift_x;
  planes[1].texheight = planes[0].texheight >> im.cshift_y;
  planes[2].texwidth = planes[1].texwidth;
  planes[2].texheight = planes[1].texheight;

  for (int p = 0; p < 3; p++)
  {
    planes[p].pixpertex_x = packed422 ? 2 : 1;
    planes[p].pixpertex_y = 1;
  }

  // set textures
  const int numPlanes = m_textures[index]->GetNumPlanes();
  planes[0].id = m_textures[index]->GetTexture(0);
  planes[1].id = numPlanes > 1 ? m_textures[index]->GetTexture(1) : 0;
  planes[2].id = numPlanes > 2 ? m_textures[index]->GetTexture(2) : planes[1].id;

  // the S01x formats keep their samples in the low bits of each 16-bit texel
  buf.m_srcTextureBits = IsLsbAligned(m_fourcc) ? buf.m_srcBits : 8;

  for (int p = 0; p < numPlanes; p++)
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

void CRendererDRMPRIMEEGLGLES::AfterRenderHook(int index)
{
  if (m_fences[index])
    m_fences[index]->DestroyFence();
}

bool CRendererDRMPRIMEEGLGLES::NeedBuffer(int index)
{
  if (!m_fences[index])
    return false;

  // Creating a fence flushes, which must not happen before eglSwapBuffers; this runs between frames
  if (!m_fences[index]->HasFence())
    m_fences[index]->CreateFence();

  return !m_fences[index]->IsSignaled();
}

void CRendererDRMPRIMEEGLGLES::ReleaseBuffer(int index)
{
  if (m_fences[index])
    m_fences[index]->DestroyFence();

  if (m_isDmaBuf)
    m_textures[index] = nullptr;

  CLinuxRendererGLES::ReleaseBuffer(index);
}

bool CRendererDRMPRIMEEGLGLES::Supports(ERENDERFEATURE feature) const
{
  if (!m_isExternal)
    return CLinuxRendererGLES::Supports(feature);

  switch (feature)
  {
    case RENDERFEATURE_STRETCH:
    case RENDERFEATURE_ZOOM:
    case RENDERFEATURE_VERTICAL_SHIFT:
    case RENDERFEATURE_PIXEL_RATIO:
    case RENDERFEATURE_ROTATION:
      return true;
    default:
      return false;
  }
}

bool CRendererDRMPRIMEEGLGLES::Supports(ESCALINGMETHOD method) const
{
  if (!m_isExternal)
    return CLinuxRendererGLES::Supports(method);

  return method == VS_SCALINGMETHOD_LINEAR || method == VS_SCALINGMETHOD_AUTO;
}
