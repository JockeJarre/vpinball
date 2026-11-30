// license:GPLv3+
//
// b2sview: a tiny standalone viewer for .directb2s backglass files, statically linking the B2S
// plugin (design option A: the plugin runs against a minimal host, no VPX engine).
//
// Usage:
//   b2sview <file.directb2s> [--width N] [--height N] [--screen N] [--no-demo]
//                            [--keep-aspect] [--grill] [--no-seg-upgraded]
//                            [--headless [--frames N] [--fps F] [--out DIR]]
//                            [--exit-after SECONDS]
//
// Windowed (Windows): renders the backglass in a window, the built in demo animates lamps,
// scores, status displays and the document declared animations. Escape closes.
//
// Headless: renders frames with the CPU blitter and writes them as PNG files in --out, which
// allows testing the whole pipeline (plugin, document, rendering, demo) without any display.

#include "Host.h"
#include "Blitter.h"
#include "Window.h"

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <iostream>
#include <string>
#include <thread>

#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "stb_image_write.h"

using namespace B2SView;

namespace
{
   void PrintUsage()
   {
      std::cout <<
         "b2sview: standalone .directb2s backglass viewer (statically linked B2S plugin)\n"
         "usage: b2sview <file.directb2s> [options]\n"
         "  --width N          window width (default: artwork width)\n"
         "  --height N         window height (default: artwork height)\n"
         "  --screen N         monitor index, 0 = primary (Windows)\n"
         "  --no-demo          do not drive the built in lamp/score/animation demo\n"
         "  --keep-aspect      keep the artwork aspect ratio (letterbox bars)\n"
         "  --grill            show the grill overlay\n"
         "  --no-seg-upgraded  use the plugin legacy segment renderers\n"
         "  --headless         no window, dump PNG frames\n"
         "  --frames N         number of dumped frames (default 60)\n"
         "  --fps F            virtual frame pacing of the dumped frames (default 60)\n"
         "  --out DIR          PNG output directory (default 'b2sview-out')\n"
         "  --exit-after S     windowed: close after S seconds\n";
   }

   // returns true to run, false on a usage error, 2 when only the usage was requested
   int ParseArgs(const int argc, char* argv[], Options& options)
   {
      for (int i = 1; i < argc; i++)
      {
         const std::string arg = argv[i];
         auto next = [&argc, &argv, &i](int& value)
         {
            if (i + 1 >= argc)
               return false;
            value = std::atoi(argv[++i]);
            return true;
         };
         auto nextD = [&argc, &argv, &i](double& value)
         {
            if (i + 1 >= argc)
               return false;
            value = std::atof(argv[++i]);
            return true;
         };
         if (arg == "--help" || arg == "-h")
         {
            PrintUsage();
            return 2;
         }
         else if (arg == "--width") { if (!next(options.width)) return false; }
         else if (arg == "--height") { if (!next(options.height)) return false; }
         else if (arg == "--screen") { if (!next(options.screenIndex)) return false; }
         else if (arg == "--frames") { if (!next(options.headlessFrames)) return false; }
         else if (arg == "--exit-after") { if (!next(options.exitAfterS)) return false; }
         else if (arg == "--fps") { if (!nextD(options.headlessFps)) return false; }
         else if (arg == "--no-demo") options.demo = false;
         else if (arg == "--keep-aspect") options.keepAspectRatio = true;
         else if (arg == "--grill") options.showGrill = true;
         else if (arg == "--no-grill") options.showGrill = false;
         else if (arg == "--no-seg-upgraded") options.upgradedSegRendering = false;
         else if (arg == "--headless") options.headless = true;
         else if (arg == "--out") { if (i + 1 >= argc) return false; options.outDir = argv[++i]; }
         else if (!arg.empty() && arg[0] == '-')
         {
            std::cerr << "b2sview: unknown option '" << arg << "'\n";
            PrintUsage();
            return false;
         }
         else if (options.b2sPath.empty())
            options.b2sPath = arg;
         else
         {
            std::cerr << "b2sview: unexpected argument '" << arg << "'\n";
            return false;
         }
      }
      if (options.b2sPath.empty())
      {
         PrintUsage();
         return false;
      }
      return true;
   }

   int RunHeadlessPng(Host& host, Blitter& blitter)
   {
      const Options& options = host.GetOptions();
      std::filesystem::create_directories(options.outDir);
      const float dt = 1.f / static_cast<float>(options.headlessFps);
      int width = options.width > 0 ? options.width : 960, height = options.height > 0 ? options.height : 540;
      for (int frame = 0; frame < options.headlessFrames; frame++)
      {
         blitter.Resize(width, height);
         host.RenderFrame(blitter, dt);
         if (frame == 0 && options.width <= 0)
         {
            // Derive the dump size from the artwork extent on the first rendered frame
            const float srcW = blitter.GetLastSrcWidth(), srcH = blitter.GetLastSrcHeight();
            if (srcW > 1.f && srcH > 1.f)
            {
               const float scale = std::min(960.f / srcW, 540.f / std::max(srcH * 0.5625f, 1.f));
               const float s = std::min(scale, 1.f) * 0.f + std::min(1.f, std::min(1920.f / srcW, 1080.f / srcH));
               width = static_cast<int>(srcW * s);
               height = static_cast<int>(srcH * s);
            }
         }
         char frameName[64];
         std::snprintf(frameName, sizeof(frameName), "frame%04d.png", frame);
         const std::filesystem::path path = std::filesystem::path(options.outDir) / frameName;
         if (stbi_write_png(path.string().c_str(), blitter.GetWidth(), blitter.GetHeight(), 4, blitter.GetFrame().data(), blitter.GetWidth() * 4) == 0)
         {
            std::cerr << "b2sview: failed to write " << path.string() << '\n';
            return 4;
         }
         if (frame % 10 == 0 || frame + 1 == options.headlessFrames)
            std::cout << "b2sview: frame " << frame << " -> " << path.string() << " (" << blitter.GetWidth() << "x" << blitter.GetHeight()
            << ", " << host.GetOptions().demo << " demo, renderers=" << blitter.GetLastSrcWidth() << "x" << blitter.GetLastSrcHeight() << ")\n";
      }
      return 0;
   }
}

int main(int argc, char* argv[])
{
   Options options;
   const int args = ParseArgs(argc, argv, options);
   if (args == 2)
      return 0; // usage only
   if (args == 0)
      return 1;

   Host host(options);
   if (!host.Start())
      return 2;

   Blitter& blitter = GetBlitter();
   const std::string title = "b2sview - " + std::filesystem::path(options.b2sPath).stem().string();
   const int code = options.headless ? RunHeadlessPng(host, blitter) : RunWindowLoop(host, blitter, title);

   host.Stop();
   return code;
}
