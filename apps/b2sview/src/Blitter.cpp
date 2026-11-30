// license:GPLv3+

#include "Blitter.h"
#include "TextureHost.h"

#include <algorithm>
#include <cmath>

#ifndef M_PI
#define M_PI 3.14159265358979323846 // MSVC does not provide it without _USE_MATH_DEFINES
#endif
#include <cstring>
#include <cstdlib>

namespace B2SView
{
   // A/B knob: B2SVIEW_BLEND=linear blends in linear space (premultiplied), the default blends
   // in 8-bit sRGB space with straight alpha, matching the exclusive-fullscreen B2S client look
   const bool kBlendLinearSpace = getenv("B2SVIEW_BLEND") != nullptr && strcmp(getenv("B2SVIEW_BLEND"), "linear") == 0;

namespace
{
   struct SrgbLutStore
   {
      float toLinear[1024];
      SrgbLutStore()
      {
         for (int i = 0; i < 1024; i++)
            toLinear[i] = Tex::SrgbToLinear(static_cast<float>(i) * (1.f / 1023.f));
      }
   };
   const SrgbLutStore s_lut;

   // Fast sRGB encode (0..1 in and out), polynomial approximation of the 2.4 gamma branch
   inline float EncodeSrgb(const float c)
   {
      const float x = std::clamp(c, 0.f, 1.f);
      if (x <= 0.0031308f)
         return x * 12.92f;
      const float s = std::sqrt(x);
      const float q = std::sqrt(s);
      return std::clamp(1.055f * (0.612227f * x + 0.294729f * s + 0.0930445f * q) - 0.055f, 0.f, 1.f);
   }

   // Affine mapping from texture space (pixels, top left origin) to target pixels
   struct Affine
   {
      float ax = 1.f, ay = 1.f, bx = 0.f, by = 0.f, ox = 0.f, oy = 0.f;
      // Inverse (target pixels -> texture pixels), precomputed
      float ia = 1.f, ib = 0.f, ic = 0.f, id = 0.f, iox = 0.f, ioy = 0.f;
      void Invert()
      {
         const float det = ax * by - bx * ay;
         const float inv = (std::fabs(det) < 1e-12f) ? 0.f : 1.f / det;
         ia = by * inv;
         ib = -bx * inv;
         ic = -ay * inv;
         id = ax * inv;
         iox = -(ia * ox + ic * oy);
         ioy = -(ib * ox + id * oy);
      }
   };
}

const float* Blitter::SrgbLut() { return s_lut.toLinear; }

void Blitter::InitFromEnv()
{
   // The contract the plugin draws with (verified against the fixtures): the source space quads use
   // the .directb2S file coordinates, origin top left, y growing downwards, and the texture V axis
   // runs from the bottom of the image (as an engine uploading images to a y up render target
   // stores them), which is what makes the grill crop (texY = grillHeight) cut the bottom band.
   // Set the environment variables to 0 to probe the other conventions.
   m_srcYIsDown = getenv("B2SVIEW_SRC_YDOWN") == nullptr || getenv("B2SVIEW_SRC_YDOWN")[0] != '0';
   m_texIsFlippedV = getenv("B2SVIEW_TEX_FLIP") == nullptr || getenv("B2SVIEW_TEX_FLIP")[0] != '0';
}

void Blitter::Resize(const int width, const int height)
{
   if (width == m_width && height == m_height)
      return;
   m_width = std::max(1, width);
   m_height = std::max(1, height);
   m_frame.assign(static_cast<size_t>(m_width) * m_height * 4, 0xFF);
}

void Blitter::Clear(const float r, const float g, const float b)
{
   const uint8_t sr = static_cast<uint8_t>(EncodeSrgb(r) * 255.f + 0.5f);
   const uint8_t sg = static_cast<uint8_t>(EncodeSrgb(g) * 255.f + 0.5f);
   const uint8_t sb = static_cast<uint8_t>(EncodeSrgb(b) * 255.f + 0.5f);
   for (size_t i = 0; i < m_frame.size(); i += 4)
   {
      m_frame[i + 0] = sr;
      m_frame[i + 1] = sg;
      m_frame[i + 2] = sb;
      m_frame[i + 3] = 255;
   }
}

void Blitter::SetupContext(VPXRenderContext2D& ctx, const VPXWindowId window, const float outWidth, const float outHeight)
{
   ctx = VPXRenderContext2D {
      window, outWidth, outHeight, 1, outWidth, outHeight,
      &Blitter::DrawImage, &Blitter::DrawDisplay, &Blitter::DrawSegDisplay,
      this
   };
}

void Blitter::DrawImage(VPXRenderContext2D* ctx, VPXTexture texture, const float tintR, const float tintG, const float tintB, const float alpha, const float texX, const float texY,
   const float texW, const float texH, const float pivotX, const float pivotY, const float rotation, const float srcX, const float srcY, const float srcW, const float srcH)
{
   if (alpha <= 0.f)
      return;
   Blitter* self = static_cast<Blitter*>(ctx->rendererData);
   const TextureBlock* const tex = Tex::AsBlock(const_cast<VPXTexture>(texture));
   if (tex == nullptr || tex->data.empty() || tex->info.width == 0 || tex->info.height == 0)
      return;
   const Surface target { &self->m_frame, self->m_width, self->m_height, ctx->srcWidth, ctx->srcHeight, ctx->outWidth, ctx->outHeight };
   self->blitQuad(target, *tex, tintR, tintG, tintB, alpha, texX, texY, texW, texH, pivotX, pivotY, rotation, srcX, srcY, srcW, srcH, false, 1.f);
}

void Blitter::blitQuad(const Surface& target, const TextureBlock& tex, const float tintR, const float tintG, const float tintB, const float alpha, const float texX, const float texY,
   const float texW, const float texH, const float pivotX, const float pivotY, const float rotation, const float srcX, const float srcY, const float srcW, const float srcH,
   const bool additive, const float brightness) const
{
   if (texW <= 0.f || texH <= 0.f)
      return;
   const float sx = target.srcWidth > 0.f ? target.outWidth / target.srcWidth : 1.f;
   const float sy = target.srcHeight > 0.f ? target.outHeight / target.srcHeight : 1.f;
   // Source space is y up, origin bottom left (VPX render space), the target framebuffer is y
   // down, origin top left: the source y axis is flipped by this mapping
   const float eA = m_srcYIsDown ? srcY * sy : (target.srcHeight - srcY) * sy;
   const float eB = m_srcYIsDown ? (srcY + srcH) * sy : (target.srcHeight - srcY - srcH) * sy;
   const float px = srcX * sx, py = eA;
   const float qx = (srcX + srcW) * sx, qy = eB;

   // Texture space is y down (row 0 at the top of the image), the source space is y up: texture v
   // increases towards the source quad bottom. The transform maps texture pixels to target pixels,
   // rotation happens in the (y down) image space, clockwise on screen (VPX DrawImage convention)
   float ax, ay, bx, by, ox, oy;
   if (rotation == 0.f)
   {
      ax = (qx - px) / texW;   ay = 0.f;
      bx = 0.f;                 by = (m_texIsFlippedV ? (qy - py) : (py - qy)) / texH;
      ox = px - ax * texX;      oy = (m_texIsFlippedV ? py : qy) - by * texY;
   }
   else
   {
      // Pivot: (pivotX, pivotY) in texture space, mapped to target pixels through the unrotated quad
      const float pivotPx = (srcX + (srcW * (pivotX - texX)) / (texW != 0.f ? texW : 1.f)) * sx;
      const float pivotPy = (m_srcYIsDown ? srcY + (srcH * (pivotY - texY)) / (texH != 0.f ? texH : 1.f)
                                         : target.srcHeight - srcY - (srcH * (pivotY - texY)) / (texH != 0.f ? texH : 1.f)) * sy;
      const float r = rotation * static_cast<float>(M_PI / 180.0), cs = std::cos(r), sn = std::sin(r);
      const float vx1 = (qx - px) / texW, vy1 = 0.f;
      const float vx2 = 0.f, vy2 = (m_texIsFlippedV ? (qy - py) : (py - qy)) / texH;
      ax = cs * vx1 - sn * vy1;   ay = sn * vx1 + cs * vy1;
      bx = cs * vx2 - sn * vy2;   by = sn * vx2 + cs * vy2;
      ox = pivotPx - ax * texX - bx * texY;
      oy = pivotPy - ay * texX - by * texY;
   }
   Affine m { ax, ay, bx, by, ox, oy };
   m.Invert();
   if (m.ia == 0.f && m.ib == 0.f && m.ic == 0.f && m.id == 0.f)
      return; // Degenerate quad

   // Target pixel bounding box of the (rotated) quad
   const float c0x = ox + ax * texX + bx * texY, c0y = oy + ay * texX + by * texY;
   const float c1x = c0x + ax * texW, c1y = c0y + ay * texW;
   const float c2x = c1x + bx * texH, c2y = c1y + by * texH;
   const float c3x = c0x + bx * texH, c3y = c0y + by * texH;
   const float fMinX = std::min(std::min(c0x, c1x), std::min(c2x, c3x)) - 1.f;
   const float fMaxX = std::max(std::max(c0x, c1x), std::max(c2x, c3x)) + 1.f;
   const float fMinY = std::min(std::min(c0y, c1y), std::min(c2y, c3y)) - 1.f;
   const float fMaxY = std::max(std::max(c0y, c1y), std::max(c2y, c3y)) + 1.f;
   const int minX = std::max(0, static_cast<int>(std::floor(fMinX)));
   const int maxX = std::min(target.width - 1, static_cast<int>(std::ceil(fMaxX)));
   const int minY = std::max(0, static_cast<int>(std::floor(fMinY)));
   const int maxY = std::min(target.height - 1, static_cast<int>(std::ceil(fMaxY)));

   const float* const lut = s_lut.toLinear;
   const unsigned int tw = tex.info.width, th = tex.info.height;
   std::vector<uint8_t>& frame = *target.frame;
   const float scale = brightness * alpha;

   for (int y = minY; y <= maxY; y++)
   {
      const float fy = static_cast<float>(y) + 0.5f;
      for (int x = minX; x <= maxX; x++)
      {
         const float fx = static_cast<float>(x) + 0.5f;
         const float txp = m.ia * fx + m.ic * fy + m.iox; // texture pixel coordinates (top left origin)
         const float typ = m.ib * fx + m.id * fy + m.ioy;
         // Bilinear sampling with edge clamping, outside of the sampled texture rectangle the
         // nearest edge texel is used (VPX uses clamped edge wrapping too)
         const float u = txp - 0.5f, v = typ - 0.5f;
         const int i0 = static_cast<int>(std::floor(u)), j0 = static_cast<int>(std::floor(v));
         const float du = u - static_cast<float>(i0), dv = v - static_cast<float>(j0);
         const int i1 = i0 + 1, j1 = j0 + 1;
         const int ci0 = std::clamp(i0, 0, static_cast<int>(tw) - 1), ci1 = std::clamp(i1, 0, static_cast<int>(tw) - 1);
         const int cj0 = std::clamp(j0, 0, static_cast<int>(th) - 1), cj1 = std::clamp(j1, 0, static_cast<int>(th) - 1);
         float s[4][4];
         Tex::SampleTexel(tex, ci0, cj0, lut, s[0]);
         Tex::SampleTexel(tex, ci1, cj0, lut, s[1]);
         Tex::SampleTexel(tex, ci0, cj1, lut, s[2]);
         Tex::SampleTexel(tex, ci1, cj1, lut, s[3]);
         float src[4];
         for (int c = 0; c < 4; c++)
            src[c] = (s[0][c] * (1.f - du) + s[1][c] * du) * (1.f - dv) + (s[2][c] * (1.f - du) + s[3][c] * du) * dv;

         const float a = std::clamp(src[3] * scale, 0.f, 1.f);
         // Premultiplied source-over: the (linear, modulated) source color is scaled by its alpha,
         // so fully transparent texels never paint black over the background
         const float sr = src[0] * tintR * a, sg = src[1] * tintG * a, sb = src[2] * tintB * a;

         const size_t p = (static_cast<size_t>(y) * target.width + static_cast<size_t>(x)) * 4;
         if (!kBlendLinearSpace)
         {
            // Blend in 8-bit sRGB space, Direct2D style: src color modulated in linear space,
            // straight (non premultiplied) alpha over the destination, like the VPX client path
            const float sr8 = EncodeSrgb(std::min(src[0] * tintR, 1.f)) * 255.f,
                        sg8 = EncodeSrgb(std::min(src[1] * tintG, 1.f)) * 255.f,
                        sb8 = EncodeSrgb(std::min(src[2] * tintB, 1.f)) * 255.f;
            frame[p + 0] = static_cast<uint8_t>(sr8 * a + frame[p + 0] * (1.f - a) + 0.5f);
            frame[p + 1] = static_cast<uint8_t>(sg8 * a + frame[p + 1] * (1.f - a) + 0.5f);
            frame[p + 2] = static_cast<uint8_t>(sb8 * a + frame[p + 2] * (1.f - a) + 0.5f);
            frame[p + 3] = 255;
            continue;
         }
         const float dr = lut[frame[p + 0] << 2], dg = lut[frame[p + 1] << 2], db = lut[frame[p + 2] << 2];
         float outR, outG, outB;
         if (additive)
         {
            outR = dr + sr;
            outG = dg + sg;
            outB = db + sb;
         }
         else
         {
            const float invA = 1.f - a;
            outR = sr + dr * invA;
            outG = sg + dg * invA;
            outB = sb + db * invA;
         }
         frame[p + 0] = static_cast<uint8_t>(EncodeSrgb(outR) * 255.f + 0.5f);
         frame[p + 1] = static_cast<uint8_t>(EncodeSrgb(outG) * 255.f + 0.5f);
         frame[p + 2] = static_cast<uint8_t>(EncodeSrgb(outB) * 255.f + 0.5f);
         frame[p + 3] = 255;
      }
   }
}

void Blitter::DrawDisplay(VPXRenderContext2D* ctx, const VPXDisplayRenderStyle style, VPXTexture glassTex, const float glassTintR, const float glassTintG, const float glassTintB,
   const float glassRoughness, const float glassAreaX, const float glassAreaY, const float glassAreaW, const float glassAreaH, const float glassAmbientR, const float glassAmbientG,
   const float glassAmbientB, VPXTexture dispTex, const float dispTintR, const float dispTintG, const float dispTintB, const float brightness, const float alpha, const float dispPadL,
   const float dispPadT, const float dispPadR, const float dispPadB, const float srcX, const float srcY, const float srcW, const float srcH)
{
   if (srcW <= 0.f || srcH <= 0.f)
      return;
   Blitter* self = static_cast<Blitter*>(ctx->rendererData);
   const Surface target { &self->m_frame, self->m_width, self->m_height, ctx->srcWidth, ctx->srcHeight, ctx->outWidth, ctx->outHeight };

   // Glass layer: the textured (or plain tinted) glass over the display area
   const float glassW = srcW * (1.f - dispPadL - dispPadR);
   const float glassH = srcH * (1.f - dispPadT - dispPadB);
   if (glassTex != nullptr && Tex::AsBlock(const_cast<VPXTexture>(glassTex)) != nullptr && glassAreaW > 0.f && glassAreaH > 0.f)
   {
      const TextureBlock* const glass = Tex::AsBlock(const_cast<VPXTexture>(glassTex));
      const float areaX = glassAreaX * static_cast<float>(glass->info.width), areaY = glassAreaY * static_cast<float>(glass->info.height);
      const float areaW = glassAreaW * static_cast<float>(glass->info.width), areaH = glassAreaH * static_cast<float>(glass->info.height);
      // The ambient light scales the glass, the roughness softly dims it (stylized, no BRDF here)
      const float amb = std::clamp((glassAmbientR + glassAmbientG + glassAmbientB) * (1.f / 3.f), 0.f, 4.f);
      const float rough = 1.f - std::clamp(glassRoughness, 0.f, 1.f) * 0.5f;
      self->blitQuad(target, *glass, glassTintR * amb, glassTintG * amb, glassTintB * amb, 1.f, areaX, areaY, areaW, areaH, 0.f, 0.f, 0.f, srcX, srcY + srcH - glassH, glassW, glassH,
         false, rough);
   }

   // Emitter layer: additive, matching VPX (SRC_ALPHA / ONE) for the DMD emitters
   const TextureBlock* const disp = Tex::AsBlock(const_cast<VPXTexture>(dispTex));
   if (disp == nullptr || disp->data.empty())
      return;
   const float eX = srcX + srcW * dispPadL, eY = srcY + srcH * dispPadB;
   const float eW = srcW * (1.f - dispPadL - dispPadR), eH = srcH * (1.f - dispPadT - dispPadB);
   // Stylized device response: the pixelated/LCD styles keep hard pixels, the plasma/CRT styles are
   // softened by the bilinear sampling; the ambient light lifts the glass over the emitter area
   const float ambient = (style == VPXDMDStyle_Pixelated || style == VPXDMDStyle_Smoothed) ? 0.f : 0.02f;
   self->blitQuad(target, *disp, dispTintR, dispTintG, dispTintB, alpha, 0.f, 0.f, static_cast<float>(disp->info.width), static_cast<float>(disp->info.height), 0.f, 0.f, 0.f, eX, eY, eW,
      eH, true, brightness + ambient);
}

void Blitter::DrawSegDisplay(VPXRenderContext2D* ctx, const VPXSegDisplayRenderStyle style, const VPXSegDisplayHint shapeHint, VPXTexture glassTex, const float glassTintR,
   const float glassTintG, const float glassTintB, const float glassRoughness, const float glassAreaX, const float glassAreaY, const float glassAreaW, const float glassAreaH,
   const float glassAmbientR, const float glassAmbientG, const float glassAmbientB, SegElementType type, const float* state, const float dispTintR, const float dispTintG,
   const float dispTintB, const float brightness, const float alpha, const float dispPadL, const float dispPadT, const float dispPadR, const float dispPadB, const float srcX,
   const float srcY, const float srcW, const float srcH)
{
   if (srcW <= 0.f || srcH <= 0.f || state == nullptr)
      return;
   Blitter* self = static_cast<Blitter*>(ctx->rendererData);
   const Surface target { &self->m_frame, self->m_width, self->m_height, ctx->srcWidth, ctx->srcHeight, ctx->outWidth, ctx->outHeight };
   (void)style; (void)shapeHint; (void)glassTex; (void)glassTintR; (void)glassTintG; (void)glassTintB; (void)glassRoughness;
   (void)glassAreaX; (void)glassAreaY; (void)glassAreaW; (void)glassAreaH; (void)glassAmbientR; (void)glassAmbientG; (void)glassAmbientB;

   // Element area, honoring the emitter padding of the display
   const float eX = srcX + srcW * dispPadL, eY = srcY + srcH * dispPadB;
   const float eW = srcW * (1.f - dispPadL - dispPadR), eH = srcH * (1.f - dispPadT - dispPadB);

   // Segment endpoints in the normalized element box (x right, y down), CTLPI segment bit order:
   // 0 top, 1 top left, 2 top right, 3 middle, 4 bottom, 5 bottom left, 6 bottom right,
   // 7 bottom middle, 8 middle left, 9 middle right, 10 top middle, 11/12 upper diagonals,
   // 13/14 lower diagonals, 15 center dot
   struct Seg { float x0, y0, x1, y1; };
   static constexpr Seg segs[16] = {
      { 0.14f, 0.03f, 0.86f, 0.03f }, // 0 top
      { 0.06f, 0.10f, 0.06f, 0.46f }, // 1 top left
      { 0.94f, 0.10f, 0.94f, 0.46f }, // 2 top right
      { 0.14f, 0.50f, 0.86f, 0.50f }, // 3 middle
      { 0.14f, 0.97f, 0.86f, 0.97f }, // 4 bottom
      { 0.06f, 0.54f, 0.06f, 0.90f }, // 5 bottom left
      { 0.94f, 0.54f, 0.94f, 0.90f }, // 6 bottom right
      { 0.50f, 0.54f, 0.50f, 0.90f }, // 7 bottom middle (9/16 element layouts)
      { 0.06f, 0.50f, 0.44f, 0.50f }, // 8 middle left (14/16 element layouts)
      { 0.56f, 0.50f, 0.94f, 0.50f }, // 9 middle right (14/16 element layouts)
      { 0.50f, 0.06f, 0.50f, 0.44f }, // 10 top middle (14/16 element layouts)
      { 0.14f, 0.10f, 0.40f, 0.40f }, // 11 upper left diagonal
      { 0.86f, 0.10f, 0.60f, 0.40f }, // 12 upper right diagonal
      { 0.14f, 0.90f, 0.40f, 0.60f }, // 13 lower left diagonal
      { 0.86f, 0.90f, 0.60f, 0.60f }, // 14 lower right diagonal
      { 0.50f, 0.50f, 0.50f, 0.50f }, // 15 center dot
   };
   const int nSegs = std::min(static_cast<int>(type), 16);
   const float radius = std::min(eW, eH) * 0.045f;
   // The stylized styles embed their own color in the VPX shaders; here the emitter tint is always
   // applied, so the generic styles and the styled ones only differ by a slight bloom on lit segments
   const float lit = std::clamp(brightness, 0.f, 4.f);
   const float dark = 0.08f;

   for (int i = 0; i < nSegs; i++)
   {
      const float v = std::clamp(state[i], 0.f, 1.f);
      // Normalized element box (y down) mapped to target pixels: the element box top edge is the
      // top of the display area (source space y up: eY + eH), its bottom edge is eY
      const float x0 = eX + segs[i].x0 * eW, x1 = eX + segs[i].x1 * eW;
      const float py0 = (eY + eH) - segs[i].y0 * eH, py1 = (eY + eH) - segs[i].y1 * eH;
      // Unlit segment body first, then the lit contribution additively
      self->fillCapsule(target, x0, py0, x1, py1, radius, 0.25f, 0.25f, 0.25f, dark, false);
      if (v > 0.001f)
         self->fillCapsule(target, x0, py0, x1, py1, radius, dispTintR, dispTintG, dispTintB, v * lit * alpha, true);
   }
}

// Capsule (thick line with round caps) fill, target pixels (y down)
void Blitter::fillCapsule(const Surface& target, const float x0, const float y0, const float x1, const float y1, const float radius, const float tintR, const float tintG,
   const float tintB, const float intensity, const bool additive) const
{
   std::vector<uint8_t>& frame = *target.frame;
   const float minX = std::min(x0, x1) - radius, maxX = std::max(x0, x1) + radius;
   const float minY = std::min(y0, y1) - radius, maxY = std::max(y0, y1) + radius;
   const int ix0 = std::max(0, static_cast<int>(std::floor(minX))), ix1 = std::min(target.width - 1, static_cast<int>(std::ceil(maxX)));
   const int iy0 = std::max(0, static_cast<int>(std::floor(minY))), iy1 = std::min(target.height - 1, static_cast<int>(std::ceil(maxY)));
   const float dx = x1 - x0, dy = y1 - y0;
   const float len2 = dx * dx + dy * dy;
   const float invLen2 = len2 > 1e-6f ? 1.f / len2 : 0.f;
   const float* const lut = s_lut.toLinear;
   const float a = std::clamp(intensity, 0.f, 4.f);
   for (int y = iy0; y <= iy1; y++)
   {
      const float fy = static_cast<float>(y) + 0.5f;
      for (int x = ix0; x <= ix1; x++)
      {
         const float fx = static_cast<float>(x) + 0.5f;
         const float t = std::clamp(((fx - x0) * dx + (fy - y0) * dy) * invLen2, 0.f, 1.f);
         const float cpx = x0 + t * dx, cpy = y0 + t * dy;
         const float d2 = (fx - cpx) * (fx - cpx) + (fy - cpy) * (fy - cpy);
         // Soft edge over one pixel for antialiasing
         const float d = std::sqrt(d2);
         const float cov = std::clamp(radius + 0.5f - d, 0.f, 1.f);
         if (cov <= 0.f)
            continue;
         const size_t p = (static_cast<size_t>(y) * target.width + static_cast<size_t>(x)) * 4;
         const float dr = lut[frame[p + 0] << 2], dg = lut[frame[p + 1] << 2], db = lut[frame[p + 2] << 2];
         const float w = cov * a;
         const float outR = additive ? dr + tintR * w : dr + (tintR - dr) * std::clamp(w, 0.f, 1.f);
         const float outG = additive ? dg + tintG * w : dg + (tintG - dg) * std::clamp(w, 0.f, 1.f);
         const float outB = additive ? db + tintB * w : db + (tintB - db) * std::clamp(w, 0.f, 1.f);
         frame[p + 0] = static_cast<uint8_t>(EncodeSrgb(outR) * 255.f + 0.5f);
         frame[p + 1] = static_cast<uint8_t>(EncodeSrgb(outG) * 255.f + 0.5f);
         frame[p + 2] = static_cast<uint8_t>(EncodeSrgb(outB) * 255.f + 0.5f);
         frame[p + 3] = 255;
      }
   }
}

void Blitter::fillPoly(const Surface& target, const float* pts, const int n, const float tintR, const float tintG, const float tintB, const float intensity, const bool additive) const
{
   std::vector<uint8_t>& frame = *target.frame;
   const float* const lut = s_lut.toLinear;
   float minY = 1e9f, maxY = -1e9f, minX = 1e9f, maxX = -1e9f;
   for (int i = 0; i < n; i++)
   {
      minY = std::min(minY, pts[i * 2 + 1]);
      maxY = std::max(maxY, pts[i * 2 + 1]);
      minX = std::min(minX, pts[i * 2]);
      maxX = std::max(maxX, pts[i * 2]);
   }
   const int iy0 = std::max(0, static_cast<int>(std::floor(minY))), iy1 = std::min(target.height - 1, static_cast<int>(std::ceil(maxY)));
   const float w = std::clamp(intensity, 0.f, 4.f);
   for (int y = iy0; y <= iy1; y++)
   {
      const float fy = static_cast<float>(y) + 0.5f;
      // Even odd scanline coverage
      float xs[64];
      int nX = 0;
      for (int i = 0; i < n; i++)
      {
         const float axp = pts[i * 2], ayp = pts[i * 2 + 1];
         const float bxp = pts[((i + 1) % n) * 2], byp = pts[((i + 1) % n) * 2 + 1];
         if ((ayp <= fy && byp > fy) || (byp <= fy && ayp > fy))
         {
            const float t = (fy - ayp) / (byp - ayp);
            if (nX < 64)
               xs[nX++] = axp + t * (bxp - axp);
         }
      }
      std::sort(xs, xs + nX);
      for (int i = 0; i + 1 < nX; i += 2)
      {
         const int xa = std::max(0, static_cast<int>(std::floor(xs[i]))), xb = std::min(target.width - 1, static_cast<int>(std::ceil(xs[i + 1])));
         for (int x = xa; x <= xb; x++)
         {
            const size_t p = (static_cast<size_t>(y) * target.width + static_cast<size_t>(x)) * 4;
            const float dr = lut[frame[p + 0] << 2], dg = lut[frame[p + 1] << 2], db = lut[frame[p + 2] << 2];
            const float outR = additive ? dr + tintR * w : dr + (tintR - dr) * w;
            const float outG = additive ? dg + tintG * w : dg + (tintG - dg) * w;
            const float outB = additive ? db + tintB * w : db + (tintB - db) * w;
            frame[p + 0] = static_cast<uint8_t>(EncodeSrgb(outR) * 255.f + 0.5f);
            frame[p + 1] = static_cast<uint8_t>(EncodeSrgb(outG) * 255.f + 0.5f);
            frame[p + 2] = static_cast<uint8_t>(EncodeSrgb(outB) * 255.f + 0.5f);
            frame[p + 3] = 255;
         }
      }
   }
}

}
