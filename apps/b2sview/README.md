# b2sview — standalone DirectB2S backglass viewer

Small standalone executable that statically links the VPX B2S plugin, loads a
`.directb2s` file and renders the backglass in a window, animating lamps, score
reels, animations and the DMD through the plugin's own scripting API. No VPX
engine, no physics, no script engine: the host implements the five `VPXPluginAPI`
texture/render functions with a CPU blitter.

## Build (Linux dev host)

```sh
cmake -S apps/b2sview -B build-b2sview
cmake --build build-b2sview -j
```

Requires a C++23 compiler, a base64 implementation providing
`base64_decode(std::string_view)` (built from `visualpinball/base64.*`) and
`third-party/include/stb_image{,_write}.h`.

## Build (Windows, native or cross)

```sh
cmake -S apps/b2sview -B build-b2sview-win -DCMAKE_TOOLCHAIN_FILE=make/mingw-w64-x86_64.toolchain.cmake
cmake --build build-b2sview-win -j
```

The Win32 window backend (`src/Window_win32.cpp`) presents the framebuffer with
GDI (`StretchDIBits`/`BitBlt`).

## Run

```sh
./build-b2sview/b2sview "Table.directb2s" [--demo] [--frames N] [--fps F] [--headless --out DIR]
```

- Windowed: renders at ~60 fps, the demo drives lamps/scores/animations.
  Keys: Escape close, Space score pulse, A next animation.
- Headless: dumps `frame%04d.png` per frame, for CI/dev validation on Linux.
- `--width/--height` set the DMD-area size, the backglass aspect is letterboxed
  into it (the plugin computes the quad layout from `srcWidth/srcHeight`).

## Architecture

```
main.cpp          CLI, headless PNG dump, window loop dispatch
Host.{h,cpp}      VPXPluginAPI implementation (textures, table info, async
                  callbacks), plugin registration, B2S.Server object creation,
                  ancillary renderer discovery, per-frame render
TextureHost.{h,cpp} CPU texture store: PNG decode (stb), VPX formats, sRGB LUT,
                  bilinear texel sampling
Blitter.{h,cpp}   VPXRenderContext2D software implementation: DrawImage
                  (affine bilinear, tint, alpha, pivot/rotation), DrawDisplay
                  (DMD glass + additive emitters), DrawSegDisplay (capsule
                  segments), capsule/polygon fills
Demo.{h,cpp}      Drives B2S.Server script members: lamp chase, score
                  increments, status displays, animation playback
Window_win32.cpp  Win32 window + GDI presentation
Window_none.cpp   Non-Windows stub (use --headless there)
```

The B2S plugin sources (`plugins/b2s/**`, `plugins/plugins/MsgPluginManager.*`,
tinyxml2) are compiled directly into the executable, so no plugin DLL is needed.

## Render model notes

- DrawImage blends in 8-bit sRGB space with straight alpha
  (`src*alpha + dst*(1-alpha)`, src modulated in linear space), which matches
  the exclusive-fullscreen B2S client. `B2SVIEW_BLEND=linear` selects linear-space
  premultiplied blending for A/B comparison.
- The VPX render source space is y-up, origin bottom left; framebuffer rows are
  y-down. Texture row 0 (v=0) maps to the source quad top edge.
- The `.directb2s` file is loaded on a worker thread by the plugin; the renderer
  starts drawing once the future is ready (a second or two for large files).

## Known limitations

- DMD plasma/LED dot styles are approximated: emitters are drawn as additive
  rectangles through DrawDisplay's point quad list.
- HDR: no bloom pass, values are clamped at 1.0.
- Score reel physics/intermediate frames are rendered as the static digit images.
- Audio, Flex/POUP, PinMAME controller state (ROM-driven lamps) are not driven;
  the demo animates lamp ids 1..30, scores and file-declared animations.
- Frame rate on the dev host was ~15 fps for a 960x540 output, single threaded.
