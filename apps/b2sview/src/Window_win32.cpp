// license:GPLv3+
//
// Win32 presentation layer: a plain window class, frames presented through GDI (StretchDIBits
// on resize, BitBlt on the fast path). The window client size drives the CPU blitter framebuffer.

#include "Window.h"
#include "Host.h"
#include "Blitter.h"

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>
#include <vector>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "stb_image_write.h"
#include <windows.h>

namespace B2SView
{

namespace
{
   HWND s_hwnd = nullptr;
   HDC s_memDc = nullptr;
   HBITMAP s_memBmp = nullptr;
   BITMAPINFO s_bmpInfo { };
   std::vector<uint8_t> s_scratch; // B,G,R,A copy of the framebuffer for GDI
   int s_fbW = 0, s_fbH = 0;
   bool s_wantClose = false;
   std::atomic<int> s_pressedKey = 0;
   Blitter* s_blitter = nullptr;
   bool s_autoSize = false;
   bool s_sizeApplied = false;

   void CreateOrUpdateBitmap(const int width, const int height)
   {
      if (width == s_fbW && height == s_fbH && s_memBmp != nullptr)
         return;
      if (s_memBmp != nullptr)
      {
         DeleteObject(s_memBmp);
         s_memBmp = nullptr;
      }
      if (width <= 0 || height <= 0)
         return;
      if (s_memDc != nullptr)
      {
         DeleteDC(s_memDc);
         s_memDc = nullptr;
      }
      s_fbW = width;
      s_fbH = height;
      HDC screenDc = GetDC(s_hwnd);
      s_memDc = CreateCompatibleDC(screenDc);
      s_memBmp = CreateCompatibleBitmap(screenDc, width, height);
      ReleaseDC(s_hwnd, screenDc);
      SelectObject(s_memDc, s_memBmp);
      s_bmpInfo = BITMAPINFO { };
      s_bmpInfo.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
      s_bmpInfo.bmiHeader.biWidth = width;
      s_bmpInfo.bmiHeader.biHeight = -height; // top down rows, matching the blitter framebuffer
      s_bmpInfo.bmiHeader.biPlanes = 1;
      s_bmpInfo.bmiHeader.biBitCount = 32;
      s_bmpInfo.bmiHeader.biCompression = BI_RGB;
      s_scratch.resize(static_cast< size_t >(width) * static_cast< size_t >(height) * 4);
      if (!s_sizeApplied)
      {
         // First sized frame: grow the window client area to the frame (auto size mode)
         s_sizeApplied = true;
         if (s_autoSize)
         {
            const LONG style = GetWindowLong(s_hwnd, GWL_STYLE);
            RECT rc { 0, 0, width, height };
            AdjustWindowRect(&rc, style, FALSE);
            MoveWindow(s_hwnd, 0, 0, rc.right - rc.left, rc.bottom - rc.top, TRUE);
         }
      }
   }

   // The blitter framebuffer is byte ordered R,G,B,A, GDI BI_RGB 32 bit DIBs are B,G,R,A: swap the
   // red and the blue channel into the scratch buffer (a red backglass turned blue without this)
   const std::vector<uint8_t>* ToBgra(const std::vector<uint8_t>& frame)
   {
      const size_t n = frame.size();
      if (s_scratch.size() != n)
         return &frame;
      for (size_t i = 0; i < n; i += 4)
      {
         s_scratch[i] = frame[i + 2];
         s_scratch[i + 1] = frame[i + 1];
         s_scratch[i + 2] = frame[i];
         s_scratch[i + 3] = frame[i + 3];
      }
      return &s_scratch;
   }

   void Present(const std::vector<uint8_t>& frameIn, const int clientW, const int clientH)
   {
      if (s_memDc == nullptr || s_fbW <= 0 || s_fbH <= 0)
         return;
      const std::vector<uint8_t>& frame = *ToBgra(frameIn);
      const int wndW = std::max(1, clientW), wndH = std::max(1, clientH);
      // Fast path: 1:1, blit the whole frame
      if (wndW == s_fbW && wndH == s_fbH)
      {
         SetDIBitsToDevice(s_memDc, 0, 0, static_cast<UINT>(wndW), static_cast<UINT>(wndH), 0, 0, 0, static_cast<UINT>(s_fbH), frame.data(), &s_bmpInfo, DIB_RGB_COLORS);
         BitBlt(s_memDc, 0, 0, wndW, wndH, s_memDc, 0, 0, SRCCOPY);
      }
      else
      {
         SetDIBitsToDevice(s_memDc, 0, 0, static_cast<UINT>(s_fbW), static_cast<UINT>(s_fbH), 0, 0, 0, static_cast<UINT>(s_fbH), frame.data(), &s_bmpInfo, DIB_RGB_COLORS);
         SetStretchBltMode(s_memDc, HALFTONE);
         StretchBlt(s_memDc, 0, 0, wndW, wndH, s_memDc, 0, 0, s_fbW, s_fbH, SRCCOPY);
      }
      HDC wndDc = GetDC(s_hwnd);
      BitBlt(wndDc, 0, 0, wndW, wndH, s_memDc, 0, 0, SRCCOPY);
      ReleaseDC(s_hwnd, wndDc);
   }

   LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
   {
      switch (msg)
      {
      case WM_KEYDOWN:
         s_pressedKey = static_cast<int>(wParam);
         if (wParam == VK_ESCAPE)
            s_wantClose = true;
         return 0;
      case WM_CLOSE:
         s_wantClose = true;
         return 0;
      case WM_DESTROY:
         s_wantClose = true;
         return 0;
      case WM_ERASEBKGND:
         return 1;
      default:
         return DefWindowProc(hwnd, msg, wParam, lParam);
      }
   }
}

int RunWindowLoop(Host& host, Blitter& blitter, const std::string& title)
{
   const Options& options = host.GetOptions();
   s_blitter = &blitter;
   s_autoSize = options.width <= 0 || options.height <= 0;

   const std::wstring wTitle = [] (const std::string& s)
   {
      const int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
      std::wstring w(static_cast<size_t>(std::max(0, n - 1)), L'\0');
      MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, w.data(), n);
      return w;
   }(title);

   static const wchar_t* className = L"B2SViewWindow";
   WNDCLASSEX wc { };
   wc.cbSize = sizeof(wc);
   wc.style = CS_HREDRAW | CS_VREDRAW;
   wc.lpfnWndProc = &WndProc;
   wc.hInstance = GetModuleHandle(nullptr);
   wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
   wc.hbrBackground = reinterpret_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
   wc.lpszClassName = className;
   RegisterClassEx(&wc);

   int winW = options.width > 0 ? options.width : 800;
   int winH = options.height > 0 ? options.height : 600;
   const LONG style = WS_OVERLAPPEDWINDOW;
   RECT rc { 0, 0, winW, winH };
   AdjustWindowRect(&rc, style, FALSE);

   int x = CW_USEDEFAULT, y = CW_USEDEFAULT;
   HMONITOR monitor = nullptr;
   if (options.screenIndex > 0)
   {
      struct Enum { int index; HMONITOR* out; } e { options.screenIndex, &monitor };
      EnumDisplayMonitors(nullptr, nullptr, [](HMONITOR monitor, HDC, LPRECT, LPARAM lp) -> BOOL
      {
         auto* e = reinterpret_cast<Enum*>(lp);
         if (--e->index <= 0) { *e->out = monitor; return FALSE; }
         return TRUE;
      }, reinterpret_cast<LPARAM>(&e));
      if (monitor != nullptr)
      {
         MONITORINFO mi { sizeof(mi) };
         GetMonitorInfo(monitor, &mi);
         x = mi.rcMonitor.left + ((mi.rcMonitor.right - mi.rcMonitor.left) - (rc.right - rc.left)) / 2;
         y = mi.rcMonitor.top + ((mi.rcMonitor.bottom - mi.rcMonitor.top) - (rc.bottom - rc.top)) / 2;
      }
   }

   s_hwnd = CreateWindowEx(0, className, wTitle.c_str(), style, x, y, rc.right - rc.left, rc.bottom - rc.top,
      nullptr, nullptr, wc.hInstance, nullptr);
   if (s_hwnd == nullptr)
   {
      std::fprintf(stderr, "b2sview: failed to create the window (error %lu)\n", GetLastError());
      return 2;
   }
   ShowWindow(s_hwnd, SW_SHOW);
   UpdateWindow(s_hwnd);

   const auto start = std::chrono::steady_clock::now();
   auto last = start;
   int framesSinceSizeCheck = 0;
   while (!s_wantClose)
   {
      MSG msg;
      while (PeekMessage(&msg, nullptr, 0, 0, PM_REMOVE))
      {
         TranslateMessage(&msg);
         DispatchMessage(&msg);
         if (msg.message == WM_QUIT)
            s_wantClose = true;
      }
      if (s_wantClose)
         break;

      const auto now = std::chrono::steady_clock::now();
      const float dt = std::chrono::duration<float>(now - last).count();
      last = now;

      RECT client { };
      GetClientRect(s_hwnd, &client);
      const int clientW = client.right - client.left, clientH = client.bottom - client.top;

      // Keyboard demo controls
      const int key = s_pressedKey.exchange(0);
      if (key == 'P')
         host.GetServer().Call("B2SSetScorePlayer1", 1000000 + static_cast<int>(std::chrono::duration<float>(now - start).count() * 137000.f));
      else if (key == 'A')
         host.GetServer().Call("B2SPulseData", 1);
      else if (key == 'S')
      {
         // Write the blitter framebuffer to a PNG: separates "the renderer drew nothing" from
         // "the renderer drew, the window shows nothing"
         const char* name = "b2sview-shot.png";
         const int res = stbi_write_png(name, blitter.GetWidth(), blitter.GetHeight(), 4, blitter.GetFrame().data(), blitter.GetWidth() * 4);
         std::fprintf(stderr, "b2sview: screenshot %s (%s, %dx%d)\n", name, res ? "written" : "FAILED", blitter.GetWidth(), blitter.GetHeight());
      }
      else if (key == VK_SPACE)
      {
         // Manually trigger a lamp sweep pulse
         host.GetServer().Call("B2SPulseData", 1);
      }

      // Keep the blitter framebuffer and the GDI surface at the client size. The window is grown
      // to the artwork extent (the renderer reports it) on the first frame which rendered
      // something, the file being loaded asynchronously by the plugin
      blitter.Resize(clientW, clientH);
      const int rendered = host.RenderFrame(blitter, dt);
      CreateOrUpdateBitmap(clientW, clientH);
      Present(blitter.GetFrame(), clientW, clientH);

      if (s_autoSize && !s_sizeApplied && rendered > 0)
      {
         // The renderer reported its artwork extent, match the window client area to it
         const float srcW = blitter.GetLastSrcWidth(), srcH = blitter.GetLastSrcHeight();
         if (srcW > 1.f && srcH > 1.f)
         {
            const int w = static_cast<int>(std::lround(srcW)), h = static_cast<int>(std::lround(srcH));
            RECT rc2 { 0, 0, w, h };
            AdjustWindowRect(&rc2, style, FALSE);
            MoveWindow(s_hwnd, x, y, rc2.right - rc2.left, rc2.bottom - rc2.top, TRUE);
            s_sizeApplied = true;
            if (getenv("B2SVIEW_DEBUG_RENDER") != nullptr)
               std::fprintf(stderr, "b2sview: window resized to the artwork %dx%d\n", w, h);
         }
      }
      if (getenv("B2SVIEW_DEBUG_RENDER") != nullptr && (framesSinceSizeCheck++ & 127) == 0)
         std::fprintf(stderr, "b2sview: frame %d rendered=%d client=%dx%d src=%.0fx%.0f\n", framesSinceSizeCheck, rendered, clientW, clientH, blitter.GetLastSrcWidth(), blitter.GetLastSrcHeight());

      if (options.exitAfterS > 0 && std::chrono::duration<float>(now - start).count() >= static_cast<float>(options.exitAfterS))
         break;

      std::this_thread::sleep_for(std::chrono::milliseconds(6));
   }

   if (s_memBmp != nullptr)
      DeleteObject(s_memBmp);
   if (s_memDc != nullptr)
      ReleaseDC(s_hwnd, s_memDc);
   DestroyWindow(s_hwnd);
   s_hwnd = nullptr;
   return 0;
}

}
