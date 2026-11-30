// license:GPLv3+

#include "Demo.h"
#include "Host.h"

#include <cmath>
#include <cstdio>
#include <numeric>

namespace B2SView
{

namespace
{
   struct DemoState
   {
      float time = 0.f;
      int animIndex = -1;
      int score = -1;
      std::vector<int> lampState; // per id last written value (lamp ids and special ids block)
   };
   DemoState s_demo;

   int s_lampForce = -1; // B2SVIEW_LAMPS=0/1: force every lamp write to this value (probing)

   void SetLamp(ServerBridge& server, const int id, const bool on)
   {
      const bool wanted = s_lampForce >= 0 ? (s_lampForce == 1) : on;
      if (s_demo.lampState.size() <= static_cast<size_t>(id))
         s_demo.lampState.resize(static_cast<size_t>(id) + 1, -1);
      const int value = wanted ? 1 : 0;
      if (s_demo.lampState[id] == value)
         return;
      s_demo.lampState[id] = value;
      server.Call("B2SSetData", id, value);
   }
}

void DemoUpdate(Host& host, const float dt)
{
   ServerBridge& server = host.GetServer();
   if (!server.HasObject())
      return;
   static bool envRead = false;
   if (!envRead)
   {
      envRead = true;
      if (const char* e = getenv("B2SVIEW_LAMPS"); e != nullptr)
         s_lampForce = (e[0] == '1') ? 1 : 0;
      if (const char* e = getenv("B2SVIEW_DEMO_DUAL"); e != nullptr)
         server.Call("B2SActivateDualMode", atoi(e)); // 0 = off, 1 = dark, 2 = lit
      else if (getenv("B2SVIEW_DEMO_DUAL_NAMES") != nullptr)
         server.Call("B2SActivateDualModeByName", "Lit");
   }

   s_demo.time += dt;
   const float t = s_demo.time;

   // Scoring: a steadily increasing player 1 score drives the reels / segment displays / DMD
   const int score = static_cast<int>(1250000. + t * 137000.);
   if (score != s_demo.score)
   {
      s_demo.score = score;
      server.Call("B2SSetScorePlayer1", score);
      server.Call("B2SSetScorePlayer2", static_cast<int>(score * 0.83));
      server.Call("B2SSetCredits", (score / 500000) % 10);
   }

   // Lamp chase: a moving window of lit lamps over the lamp id space (the plugin maps the ids to
   // the document lamp channels, unknwon ids are simply ignored)
   const int lampCount = 30, window = 5;
   const int head = static_cast<int>(t * 8.) % (lampCount + window);
   for (int i = 0; i < lampCount; i++)
      SetLamp(server, i + 1, head >= i && head < i + window);

   // Flashing specials: the special id block (25..30: rollover, ball in play, player up,
   // can play, tilt, match) drives the matching backglass flash effects
   for (int i = 0; i < 6; i++)
      SetLamp(server, 25 + i, ((static_cast<int>(t * 2.) + i) % 4) < 2);

   // Rollover / ball in play / player up status displays
   server.Call("B2SSetScoreRolloverPlayer1", (static_cast<int>(t) % 4 == 0) ? 1 : 0);
   server.Call("B2SSetBallInPlay", 1 + (static_cast<int>(t / 8.f) % 3));
   server.Call("B2SSetPlayerUp", 1 + (static_cast<int>(t / 4.f) % 2));
   server.Call("B2SSetCanPlay", 1);

   // Play each document declared animation in sequence (through the document animation names)
   const auto& names = host.GetAnimationNames();
   if (!names.empty())
   {
      const int index = static_cast<int>(t / 7.f) % static_cast<int>(names.size());
      if (index != s_demo.animIndex)
      {
         if (s_demo.animIndex >= 0 && s_demo.animIndex < static_cast<int>(names.size()))
            server.Call("B2SStopAnimation", names[s_demo.animIndex].c_str());
         s_demo.animIndex = index;
         server.Call("B2SStartAnimation", names[index].c_str());
         std::ignore = std::fprintf(stderr, "b2sview demo: playing animation '%s' (%d/%zu)\n", names[index].c_str(), index + 1, names.size());
      }
   }
}

}
