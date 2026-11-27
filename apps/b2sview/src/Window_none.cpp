// license:GPLv3+
//
// Window layer for builds without a windowing backend (Linux dev host, CI): the windowed loop is
// not available, only the PNG dump mode (see RunHeadlessPng in main.cpp).

#include "Window.h"
#include "Host.h"
#include "Blitter.h"

#include <cstdio>

namespace B2SView
{

int RunWindowLoop(Host& host, Blitter& blitter, const std::string& title)
{
   (void)host; (void)blitter; (void)title;
   std::fprintf(stderr, "b2sview: no windowing backend in this build, use --headless\n");
   return 3;
}

}
