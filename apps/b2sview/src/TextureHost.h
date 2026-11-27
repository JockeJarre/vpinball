// license:GPLv3+
//
// CPU texture store backing the host VPXPluginAPI texture functions.
//
// The plugin only ever touches textures through the VPXPluginAPI (CreateTexture from the base64
// image blobs of the .directb2s document, UpdateTexture for the rasterized segment displays and
// the DMD frames, GetTextureInfo for the sizes, DeleteTexture) and the VPXRenderContext2D draw
// calls. So, unlike VPX which uploads to the GPU, a texture here is a plain CPU pixel buffer,
// decoded from the embedded images with stb_image (PNG/JPG/BMP/GIF, the formats found in the
// community directb2s files) and kept in the VPX texture formats.

#pragma once

#include <cmath>
#include <cstdint>
#include <vector>

#include "plugins/VPXPlugin.h"

namespace B2SView
{

struct TextureBlock
{
   VPXTextureInfo info {};
   std::vector<uint8_t> data;
};

namespace Tex
{

// Decode encoded image bytes (PNG/JPG/BMP/GIF/...), producing an SRGB / SRGBA texture
VPXTexture Decode(const uint8_t* data, int size);
// Create/replace a texture from flat data in the given format (see VPXPluginAPI::UpdateTexture)
void Update(VPXTexture* texture, int width, int height, VPXTextureFormat format, const void* image);
void Delete(VPXTexture texture);

TextureBlock* AsBlock(VPXTexture texture);

// Texel size in bytes for a VPX texture format (0 for unsupported formats)
unsigned int BytesPerPixel(VPXTextureFormat format);

// Sample a texel as linear RGB (0..1) plus alpha (0..1). Out of range coordinates clamp to the edge.
// sRGB encoded formats are decoded through the 10 bit LUT (srgbToLinear).
void SampleTexel(const TextureBlock& tex, int x, int y, const float* srgbToLinear, float out[4]);

// sRGB encoding/decoding helpers (single value, 0..1 domain)
inline float LinearToSrgb(const float c)
{
   const float x = (c < 0.f) ? 0.f : (c > 1.f ? 1.f : c);
   return (x <= 0.0031308f) ? x * 12.92f : 1.055f * std::pow(x, 1.f / 2.4f) - 0.055f;
}
inline float SrgbToLinear(const float c)
{
   return (c <= 0.04045f) ? c * (1.f / 12.92f) : std::pow((c + 0.055f) * (1.f / 1.055f), 2.4f);
}

} // namespace Tex
} // namespace B2SView
