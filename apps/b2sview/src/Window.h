// license:GPLv3+
//
// Window layer interface. The frame is produced by the CPU blitter (Blitter.h), the window layer
// only presents it: GDI blit on Windows, PNG dump on headless builds.

#pragma once

#include <string>

namespace B2SView
{
class Host;
class Blitter;

// Run the windowed loop (blocking). Returns the process exit code. Not available in headless
// builds (no windowing backend compiled in), in which case it returns an error code.
int RunWindowLoop(Host& host, Blitter& blitter, const std::string& title);

}
