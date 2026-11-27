// license:GPLv3+

#include "TextureHost.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#define STB_IMAGE_IMPLEMENTATION
#define STBI_NO_THREAD_LOCALS
#include "stb_image.h"

namespace B2SView::Tex
{

namespace
{
   // 10 bit domain sRGB -> linear LUT, sampled by the blitter for every fetched texel
   struct SrgbLut
   {
      float toLinear[1024] {};
      SrgbLut()
      {
         for (int i = 0; i < 1024; i++)
            toLinear[i] = SrgbToLinear(static_cast<float>(i) * (1.f / 1023.f));
      }
   };
   const SrgbLut s_srgbLut;

}

unsigned int BytesPerPixel(const VPXTextureFormat format)
{
   switch (format)
   {
   case VPXTEXFMT_BW32F:  return 4;
   case VPXTEXFMT_sRGB8:  return 3;
   case VPXTEXFMT_sRGBA8: return 4;
   case VPXTEXFMT_sRGB565: return 2;
   default: return 0;
   }
}

TextureBlock* AsBlock(const VPXTexture texture)
{
   return reinterpret_cast<TextureBlock*>(texture);
}

VPXTexture Decode(const uint8_t* data, const int size)
{
   if (data == nullptr || size <= 0)
      return nullptr;
   int w = 0, h = 0, comps = 0;
   stbi_uc* const pixels = stbi_load_from_memory(data, size, &w, &h, &comps, 0); // 0: native channel count
   if (pixels == nullptr)
      return nullptr;
   auto* block = new TextureBlock();
   block->info.width = static_cast<unsigned int>(w);
   block->info.height = static_cast<unsigned int>(h);
   block->info.format = (comps == 4) ? VPXTEXFMT_sRGBA8 : (comps == 3 ? VPXTEXFMT_sRGB8 : VPXTEXFMT_sRGBA8);
   if (comps == 1) // Grey images: expand to sRGBA
   {
      block->info.format = VPXTEXFMT_sRGBA8;
      block->data.resize(static_cast<size_t>(w) * h * 4);
      for (size_t i = 0; i < static_cast<size_t>(w) * h; i++)
      {
         uint8_t* const dst = block->data.data() + i * 4;
         dst[0] = dst[1] = dst[2] = pixels[i];
         dst[3] = 255;
      }
   }
   else
      block->data.assign(pixels, pixels + static_cast<size_t>(w) * h * comps);
   stbi_image_free(pixels);
   block->info.data = block->data.data();
   return reinterpret_cast<VPXTexture>(block);
}

void Update(VPXTexture* texture, const int width, const int height, const VPXTextureFormat format, const void* image)
{
   if (texture == nullptr || width <= 0 || height <= 0 || BytesPerPixel(format) == 0)
      return;
   TextureBlock* block = AsBlock(*texture);
   if (block == nullptr)
      block = new TextureBlock();
   const size_t byteCount = static_cast<size_t>(width) * static_cast<size_t>(height) * BytesPerPixel(format);
   block->data.resize(byteCount);
   if (image != nullptr)
      memcpy(block->data.data(), image, byteCount);
   else
      memset(block->data.data(), 0, byteCount);
   block->info.width = static_cast<unsigned int>(width);
   block->info.height = static_cast<unsigned int>(height);
   block->info.format = format;
   block->info.data = block->data.data();
   *texture = reinterpret_cast<VPXTexture>(block);
}

void Delete(VPXTexture texture)
{
   delete AsBlock(texture);
}

void SampleTexel(const TextureBlock& tex, const int x, const int y, const float* srgbToLinear, float out[4])
{
   const unsigned int w = tex.info.width, h = tex.info.height;
   const int cx = std::clamp(x, 0, static_cast<int>(w) - 1), cy = std::clamp(y, 0, static_cast<int>(h) - 1);
   const size_t stride = BytesPerPixel(tex.info.format);
   const uint8_t* const px = tex.data.data() + (static_cast<size_t>(cy) * w + cx) * stride;
   switch (tex.info.format)
   {
   case VPXTEXFMT_sRGBA8:
      out[0] = srgbToLinear[px[0] << 2];
      out[1] = srgbToLinear[px[1] << 2];
      out[2] = srgbToLinear[px[2] << 2];
      out[3] = px[3] * (1.f / 255.f);
      break;
   case VPXTEXFMT_sRGB8:
      out[0] = srgbToLinear[px[0] << 2];
      out[1] = srgbToLinear[px[1] << 2];
      out[2] = srgbToLinear[px[2] << 2];
      out[3] = 1.f;
      break;
   case VPXTEXFMT_sRGB565:
      {
         const uint16_t v = static_cast<uint16_t>(px[0] | (px[1] << 8));
         const int r = (v >> 11) & 0x1F, g = (v >> 5) & 0x3F, b = v & 0x1F;
         out[0] = srgbToLinear[r << 5];
         out[1] = srgbToLinear[g << 4];
         out[2] = srgbToLinear[b << 5];
         out[3] = 1.f;
      }
      break;
   case VPXTEXFMT_BW32F:
      {
         float lum = 0.f;
         memcpy(&lum, px, sizeof(float));
         out[0] = out[1] = out[2] = std::clamp(lum, 0.f, 1e4f); // linear luminance, unclamped for HDR emitters
         out[3] = 1.f;
      }
      break;
   default:
      out[0] = out[1] = out[2] = 0.f;
      out[3] = 0.f;
      break;
   }
}

}
