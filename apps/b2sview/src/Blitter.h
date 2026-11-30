// license:GPLv3+
//
// CPU implementation of the VPXRenderContext2D 2D draw surface used by the host.
//
// The plugin renders the backglass through three entry points (see plugins/VPXPlugin.h):
//  - DrawImage: the whole backglass artwork, bulbs, reels, score images and the rasterized
//    segment displays go through it. Fully implemented: bilinear sampling, tint, alpha, pivot
//    rotation, source/target surface mapping, linear light blending.
//  - DrawDisplay: the DMD overlay layer (glass + emitter). Implemented as a tinted glass quad
//    plus an additive emitter quad (no stylized plasma/LED filters, no scanlines).
//  - DrawSegDisplay: the stylized segment renderer (upgraded segment rendering). Implemented as
//    capsule shaped segments in the 7/9/14 element layouts, dark segments plus additive emitters.
//
// The render space follows the VPX convention: the source surface is y up, origin bottom left,
// the target framebuffer is y down, origin top left.

#pragma once

#include <vector>

#include "plugins/VPXPlugin.h"

namespace B2SView
{

class Blitter final
{
public:
   Blitter() { InitFromEnv(); }
   void InitFromEnv();

   // Framebuffer: RGBA8 bytes in R,G,B,A order, top left origin, tightly packed
   void Resize(int width, int height);
   int GetWidth() const { return m_width; }
   int GetHeight() const { return m_height; }
   const std::vector<uint8_t>& GetFrame() const { return m_frame; }
   std::vector<uint8_t>& GetFrame() { return m_frame; }

   void Clear(float r = 0.f, float g = 0.f, float b = 0.f);

   // Fill the drawing entry points of a render context for a target window of outW x outH pixels
   void SetupContext(VPXRenderContext2D& ctx, VPXWindowId window, float outWidth, float outHeight);

   // Artwork extent reported by the renderers through ctx->srcWidth/srcHeight (the B2S renderer
   // fills these in, see B2SRenderer::RenderBackglass), 0 until the first render
   float GetLastSrcWidth() const { return m_lastSrcWidth; }
   float GetLastSrcHeight() const { return m_lastSrcHeight; }

   static void DrawImage(VPXRenderContext2D* ctx, VPXTexture texture, float tintR, float tintG, float tintB, float alpha, float texX, float texY, float texW, float texH,
      float pivotX, float pivotY, float rotation, float srcX, float srcY, float srcW, float srcH);
   static void DrawDisplay(VPXRenderContext2D* ctx, VPXDisplayRenderStyle style, VPXTexture glassTex, float glassTintR, float glassTintG, float glassTintB, float glassRoughness,
      float glassAreaX, float glassAreaY, float glassAreaW, float glassAreaH, float glassAmbientR, float glassAmbientG, float glassAmbientB, VPXTexture dispTex, float dispTintR,
      float dispTintG, float dispTintB, float brightness, float alpha, float dispPadL, float dispPadT, float dispPadR, float dispPadB, float srcX, float srcY, float srcW, float srcH);
   static void DrawSegDisplay(VPXRenderContext2D* ctx, VPXSegDisplayRenderStyle style, VPXSegDisplayHint shapeHint, VPXTexture glassTex, float glassTintR, float glassTintG,
      float glassTintB, float glassRoughness, float glassAreaX, float glassAreaY, float glassAreaW, float glassAreaH, float glassAmbientR, float glassAmbientG, float glassAmbientB,
      SegElementType type, const float* state, float dispTintR, float dispTintG, float dispTintB, float brightness, float alpha, float dispPadL, float dispPadT, float dispPadR,
      float dispPadB, float srcX, float srcY, float srcW, float srcH);

   // 10 bit domain sRGB -> linear LUT (shared with the texture sampling)
   static const float* SrgbLut();

   // Artwork extent reported by the renderers, updated by the host after each rendered frame
   float m_lastSrcWidth = 0.f, m_lastSrcHeight = 0.f;

   struct Surface
   {
      std::vector<uint8_t>* frame;
      int width, height;
      float srcWidth, srcHeight;
      float outWidth, outHeight;
   };

private:
   void blitQuad(const Surface& target, const class TextureBlock& tex, float tintR, float tintG, float tintB, float alpha, float texX, float texY, float texW, float texH,
      float pivotX, float pivotY, float rotation, float srcX, float srcY, float srcW, float srcH, bool additive, float brightness) const;
   void fillCapsule(const Surface& target, float x0, float y0, float x1, float y1, float radius, float tintR, float tintG, float tintB, float intensity, bool additive) const;
   void fillPoly(const Surface& target, const float* pts, int n, float tintR, float tintG, float tintB, float intensity, bool additive) const;

   int m_width = 0, m_height = 0;
   std::vector<uint8_t> m_frame;
   bool m_srcYIsDown = false; // source space y axis direction (probed through the environment)
   bool m_texIsFlippedV = false; // textures stored vertically flipped (engine upload convention)
};

}
