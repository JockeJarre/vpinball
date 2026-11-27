// license:GPLv3+
//
// Built in demo driver: animates the loaded backglass without any ROM/controller connected,
// through the very same B2S.Server script entry points a table script uses.

#pragma once

namespace B2SView
{
class Host;

// Advance the demo animation by dt seconds (writes lamps / scores / animations through the
// B2S.Server object of the given host)
void DemoUpdate(Host& host, float dt);
}
