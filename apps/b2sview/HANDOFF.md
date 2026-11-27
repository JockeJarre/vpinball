# b2sview handoff (2025-11-27, branch b2s-standalone-viewer)

## State
- Builds clean (g++ 15.2, C++23): `cmake -S apps/b2sview -B build-b2sview && cmake --build build-b2sview -j8`
- Verified rendering headless on 4 fixtures in /home/jrl/git/vpxtool/b2s-testdata:
  1-2-3 (score reels animate + change), AFM full-dmd (artwork+DMD monitor layout),
  Transformers (1 file animation plays), AC_DC (lit art). Commits 589c1de, a0d6171.
- Plugin tree untouched (all debug instrumentation reverted; `git diff plugins/` empty).

## Key facts learned
- AncillaryRendererDef::Render returns TRUE when it drew; host checks rc != 0.
- B2S file loads on std::async worker; first ~10 frames are black for big files.
- Source space y-up/bottom-left; framebuffer y-down; texture v=0 = source quad TOP.
- Default blend: 8-bit sRGB straight alpha (src modulated in linear);
  B2SVIEW_BLEND=linear switches to linear premultiplied. Fixtures look right;
  linear looked dimmer than the classic B2S client.
- AFM 2.0.1 has empty <Animations/> (0 animations is correct); lamps are RomID-driven
  (no PinMAME => they stay off, demo lamp ids 1..30 do not map).
- Blitter ~60 ms/frame single threaded at 960x540 for AFM.

## Left to do
1. Windows build: mingw-w64 not installable here (no sudo). Native/cross build
   untested; Window_win32.cpp reviewed by eye only.
2. DMD plasma/LED dot styles are rectangles-through-glass; improve via the
   DrawDisplay point quads if DMD content matters.
3. Demo: RomID-driven lamps need a controller feed; consider a scripted
   RomID->value map to light AFM-like tables.
4. Perf: parallelize blitQuad rows (per-frame, threads) if >15 fps matters.
5. Optional: top-level BUILD_B2SVIEW option (top level includes plugins through
   make/CMakeLists_plugins.txt; b2sview is standalone configure for now).
