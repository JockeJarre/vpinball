// license:GPLv3+

#include "common.h"

#include "B2SRenderer.h"
#include "B2SServer.h"

#include "pinmame/PinMAMEPlugin.h"

#include <vector>
#include <algorithm>
#include <cmath>

namespace B2S {

// sRGB to linear conversion (duplicate from the main VPX codebase, see utils/color.h)
static inline float InvsRGB(const float x) { return (x <= 0.04045f) ? (x * (float)(1.0 / 12.92)) : (powf(x * (float)(1.0 / 1.055) + (float)(0.055 / 1.055), 2.4f)); }

MSGPI_BOOL_VAL_SETTING(showGrillProp, "ShowGrill", "Show Grill", "Show the grill part at the bottom of the backglass image (when disabled, it is cropped)", true, false);
MSGPI_BOOL_VAL_SETTING(upgradedSegRenderingProp, "UpgradedSegmentRendering", "Upgraded segment rendering",
   "Render LED score displays with the upgraded segment renderer (turn off for the original B2S segment rendering)", true, true);
// The setting is hand rolled from MSGPI_BOOL_VAL_SETTING: the host composites the less prioritized renderers of the
// window below us (see AncillaryRendererDef::isLayeredOverlay) only while we declare that we leave untouched areas,
// so a change of this setting must be announced: the setter broadcasts the renderer list refresh, which makes the
// host ask us for the renderers again (OnGetRenderer fills the flag from here)
static const MsgPluginAPI* s_msgApi = nullptr;
static unsigned int s_endpointId = 0;
static unsigned int s_auxRendererChgId = 0;
// What the running host announced about its extended API (VPXPI_MSG_HOST_FEATURES, 0 = it announced nothing,
// as the official builds do: they do not know the message). The plugin is built against extended plugin headers
// (isLayered, isLayeredOverlay): fields added at the end of structs the other side allocates are only safe to
// touch on a host that declared the matching feature, an official host reads and writes with its own, smaller
// layouts and never tells us about fields it does not have
static unsigned int s_hostFeatures = 0;
static bool s_hostFeaturesLatched = false; // the layout of the host's structures must not change mid session: one
                                            // collection done at 40 bytes and the next at 48 scrambles both ways
static unsigned int s_hostFeaturesMsgId = 0;
static void OnHostFeatures(const unsigned int, void*, void* msgData)
{
   // Message ids are shared integers recycled once their last user releases them: a handler subscribed to a recycled
   // id gets foreign messages (a broadcasted settings id of 1, for instance, reads as 'ancillary layering supported',
   // and the plugin then strides the host's entry array for a layout the host does not have, which corrupts its
   // heap). Accept only payloads identified as announcements
   if (msgData == nullptr || s_hostFeaturesLatched)
      return;
   const VPXHostFeaturesMsg* msg = static_cast<const VPXHostFeaturesMsg*>(msgData);
   if (msg->magic == VPXPLUGIN_HOSTFEATURES_MAGIC) {
      s_hostFeatures = msg->features & VPXPLUGIN_HOSTFEATURE_ANCILLARY_LAYERING;
      s_hostFeaturesLatched = true;
   }
   // Hosts of the first announcement generation, which announced a 4 bytes long struct with no magic: this plugin
   // holds the message id for its whole life, so nothing else can broadcast on it, and the features field of that
   // struct sits at the same offset: accept it. It can arrive at any time (a host which announces on plugin load,
   // while a collection may already be running), so it is accepted as is: the magic hosts settle the layout at load
   else
      s_hostFeatures = msg->features & VPXPLUGIN_HOSTFEATURE_ANCILLARY_LAYERING;
}
bool HostSupportsAncillaryLayering() { return (s_hostFeatures & VPXPLUGIN_HOSTFEATURE_ANCILLARY_LAYERING) != 0; }
static int shineThroughProp_Val = 0;
static int shineThroughProp_Get() { return shineThroughProp_Val; }
static void shineThroughProp_Set(int v)
{
   if (shineThroughProp_Val == v)
      return;
   shineThroughProp_Val = v;
   if (s_msgApi != nullptr)
      s_msgApi->BroadcastMsg(s_endpointId, s_auxRendererChgId, nullptr);
}
static MsgSettingDef shineThroughProp { .propId = "ShineThrough", .name = "Transparent parts shine through",
   .description = "Leave the areas the backglass images leave transparent unpainted: the displays the artwork opens over "
      "are drawn behind it, like a real backbox showing a display behind its grill. When the window is composited "
      "(the host 'Transparent Plugin Rendering' setting) what the plugins below us shines through those areas. Turned "
      "off the view stays fully opaque: the displays are drawn on top of the artwork, as it always was",
   .isUserEditable = 1, .type = MSGPI_SETTING_TYPE_BOOL, .boolDef = { 0, &shineThroughProp_Get, &shineThroughProp_Set } };

// Whether our own drawing leaves the areas it does not cover untouched: the 'Transparent parts shine through'
// setting. Read by the server when the host collects our window renderers, for
// AncillaryRendererDef::isLayeredOverlay, which is what makes the host composite the window
bool ShineThrough() { return shineThroughProp_Get() != 0; }

// Whether the drawing itself may leave areas untouched, i.e. whether there is anything behind them: the setting
// above, and the host telling us at the render call (VPXRenderContext2D::isLayered) that the window is composited,
// so that the renderers below it are drawn as well. Not composited (the host layering master switch off, no other
// renderer claiming the window), the areas we would leave open show the window clear: the whole window is then
// painted, as it always was. The declaration (ShineThrough) and the drawing (this) can therefore differ, and must:
// we declare the capability, the host decides whether it is used, and we draw for what it decided. The host
// feature check comes first and short circuits: a host which announced nothing hands over contexts built with
// its own, smaller layout, and reading isLayered from one would read past its struct (see VPXPlugin.h)
static bool TransparencyActive(VPXRenderContext2D* ctx) { return HostSupportsAncillaryLayering() && ctx != nullptr && ctx->isLayered != 0 && shineThroughProp_Get() != 0; }

// Set the 'Transparent parts shine through' setting up for the running host and log what the host can do: the
// transparency is a host feature (compositing the window's renderers below ours), a host which announced nothing
// (any official Visual Pinball build) can not honor it. Nothing is drawn differently in that case (the setting
// is hidden below), and the setting is hidden from the settings page: the host reads isUserEditable when it
// builds the page. Called when the first server is created: the host announcement, if the host has one, has been
// sent right after loading the plugin, long before any script runs
void AnnounceHostCapabilities()
{
   const bool layered = HostSupportsAncillaryLayering();
   shineThroughProp.isUserEditable = layered ? 1 : 0;
   if (layered)
      LOGI("Host announces ancillary renderer layering: the 'Transparent parts shine through' setting is available");
   else
      LOGI("The running host does not announce ancillary renderer layering (an official Visual Pinball build): transparency is not available, the backglass is drawn opaque as it always was and the 'Transparent parts shine through' setting is hidden. A Visual Pinball built with the ancillary window renderer compositing brings it back");
}

static const char* dualModeValues[] = { "Authentic", "Fantasy" };
MSGPI_ENUM_VAL_SETTING(dualModeProp, "DualMode", "Dual Mode", "Active mode for dual backglasses (authentic or fantasy)", true, 1, 2, dualModeValues, 1);

B2SRenderer::B2SRenderer(const MsgPluginAPI* const msgApi, const VPXPluginAPI* const vpxApi, const unsigned int endpointId, std::shared_ptr<B2STable> b2s)
   : m_b2s(b2s)
   , m_msgApi(msgApi)
   , m_vpxApi(vpxApi)
   , m_endpointId(endpointId)
   , m_resURIResolver(*msgApi, endpointId, true, false, false)
   , m_pinmameControllers(
        msgApi, endpointId, CTLPI_CONTROLLERS_GET_MSG, CTLPI_CONTROLLERS_ON_CHG_MSG,
        [](std::vector<ControllerDef>& items)
        {
           const string pinmamePrefix(PMPI_GAMEID_PREFIX);
           std::erase_if(items, [&pinmamePrefix](const ControllerDef& src) { return !string(src.gameId).starts_with(pinmamePrefix); });
        },
        nullptr,
        [this]()
        {
           m_stateSources.Refresh();
           m_segSources.Refresh();
        })
   , m_segSources(
        msgApi, endpointId, CTLPI_SEG_GET_SRC_MSG, CTLPI_SEG_ON_SRC_CHG_MSG,
        [this](std::vector<SegSrcId>& items)
        {
           m_pinmameControllers.With(
              [&items](const std::vector<ControllerDef>& controllers)
              {
                 std::erase_if(items,
                    [&controllers](const SegSrcId& source)
                    {
                       return std::find_if(controllers.begin(), controllers.end(), [source](const ControllerDef& ctrl) { return ctrl.endpointId == source.id.endpointId; })
                          == controllers.end();
                    });
              });
        },
        nullptr, nullptr)
   , m_stateSources(
        msgApi, endpointId, CTLPI_STATE_GET_SRC_MSG, CTLPI_STATE_ON_SRC_CHG_MSG,
        [this](std::vector<StateSrcId>& items)
        {
           m_pinmameControllers.With(
              [&items](const std::vector<ControllerDef>& controllers)
              {
                 std::erase_if(items,
                    [&controllers](const StateSrcId& source)
                    {
                       return std::find_if(controllers.begin(), controllers.end(), [source](const ControllerDef& ctrl) { return ctrl.endpointId == source.id.endpointId; })
                          == controllers.end();
                    });
              });
        },
        [this]() { m_stateSources.With([this](const std::vector<StateSrcId>& items) { OnStateSrcChanged({}); }); },
        [this]() { m_stateSources.With([this](const std::vector<StateSrcId>& items) { OnStateSrcChanged(items); }); })
{
   const VPXTextureInfo* dmdTexInfo = nullptr;
   if (m_b2s->m_dmdImage.m_image)
      dmdTexInfo = GetTextureInfo(m_b2s->m_dmdImage.m_image);
   m_dmdWidth = dmdTexInfo ? static_cast<float>(dmdTexInfo->width) : 1024.f;
   m_dmdHeight = dmdTexInfo ? static_cast<float>(dmdTexInfo->height) : 768.f;

   m_segSources.Subscribe();
   m_stateSources.Subscribe();
   m_pinmameControllers.Subscribe();
}

B2SRenderer::~B2SRenderer()
{
   m_segSources.Unsubscribe();
   m_stateSources.Unsubscribe();
   m_pinmameControllers.Unsubscribe();
}

void B2SRenderer::RegisterSettings(const MsgPluginAPI* const msgApi, unsigned int endpointId)
{
   // Needed by the 'Transparent parts shine through' setter to announce a renderer list change, see above. Kept
   // for the whole plugin life (settings are registered once, renderers and servers come and go with tables)
   s_msgApi = msgApi;
   s_endpointId = endpointId;
   s_auxRendererChgId = msgApi->GetMsgID(VPXPI_NAMESPACE, VPXPI_EVT_AUX_RENDERER_CHG);
   // Listen for the host features announcement (see above): the host sends it right after loading the plugin,
   // an official host built without the message never sends it and the feature stays off
   s_hostFeaturesMsgId = msgApi->GetMsgID(VPXPI_NAMESPACE, VPXPI_MSG_HOST_FEATURES);
   msgApi->SubscribeMsg(endpointId, s_hostFeaturesMsgId, &OnHostFeatures, nullptr);
   msgApi->RegisterSetting(endpointId, &showGrillProp);
   msgApi->RegisterSetting(endpointId, &dualModeProp);
   msgApi->RegisterSetting(endpointId, &upgradedSegRenderingProp);
   msgApi->RegisterSetting(endpointId, &shineThroughProp);
}

void B2SRenderer::UnregisterSettings(const MsgPluginAPI* const msgApi)
{
   msgApi->UnsubscribeMsg(s_hostFeaturesMsgId, &OnHostFeatures, nullptr);
   msgApi->ReleaseMsgID(s_hostFeaturesMsgId);
   msgApi->ReleaseMsgID(s_auxRendererChgId);
   s_hostFeaturesMsgId = 0;
   s_auxRendererChgId = 0;
   s_hostFeatures = 0;
   s_hostFeaturesLatched = false;
   s_msgApi = nullptr;
}

namespace
{
   int MSGPIAPI ShowGrillGet(void*) { return showGrillProp_Get(); }
   void MSGPIAPI ShowGrillSet(void*, int v) { showGrillProp_Set(v); }
   int MSGPIAPI DualModeGet(void*) { return dualModeProp_Get(); }
   void MSGPIAPI DualModeSet(void*, int v) { dualModeProp_Set(v); }
   int MSGPIAPI UpgradedSegGet(void*) { return upgradedSegRenderingProp_Get(); }
   void MSGPIAPI UpgradedSegSet(void*, int v) { upgradedSegRenderingProp_Set(v); }
   int MSGPIAPI ShineThroughGet(void*) { return shineThroughProp_Get(); }
   void MSGPIAPI ShineThroughSet(void*, int v) { shineThroughProp_Set(v); }
}

int B2SRenderer::FillSettingsItems(PagedUIItemDef* items)
{
   items[0] = {};
   items[0].type = PAGEDUI_ITEM_BOOL;
   items[0].id = showGrillProp.propId;
   items[0].label = showGrillProp.name;
   items[0].tooltip = showGrillProp.description;
   items[0].storage = PAGEDUI_STORAGE_HOST;
   items[0].boolProp = { showGrillProp.boolDef.defVal, &ShowGrillGet, &ShowGrillSet };
   items[1] = {};
   items[1].type = PAGEDUI_ITEM_ENUM;
   items[1].id = dualModeProp.propId;
   items[1].label = dualModeProp.name;
   items[1].tooltip = dualModeProp.description;
   items[1].storage = PAGEDUI_STORAGE_HOST;
   items[1].enumProp
      = { dualModeProp.intDef.minVal, dualModeProp.intDef.maxVal - dualModeProp.intDef.minVal + 1, dualModeProp.intDef.values, dualModeProp.intDef.defVal, &DualModeGet, &DualModeSet };
   items[2] = {};
   items[2].type = PAGEDUI_ITEM_BOOL;
   items[2].id = upgradedSegRenderingProp.propId;
   items[2].label = upgradedSegRenderingProp.name;
   items[2].tooltip = upgradedSegRenderingProp.description;
   items[2].storage = PAGEDUI_STORAGE_HOST;
   items[2].boolProp = { upgradedSegRenderingProp.boolDef.defVal, &UpgradedSegGet, &UpgradedSegSet };
   items[3] = {};
   items[3].type = PAGEDUI_ITEM_BOOL;
   items[3].id = shineThroughProp.propId;
   items[3].label = shineThroughProp.name;
   items[3].tooltip = shineThroughProp.description;
   items[3].storage = PAGEDUI_STORAGE_HOST;
   items[3].boolProp = { shineThroughProp.boolDef.defVal, &ShineThroughGet, &ShineThroughSet };
   return 4;
}

void B2SRenderer::OnStateSrcChanged(const std::vector<StateSrcId>& items)
{
   if (m_b2s->m_backglassOnImage.m_image)
      m_b2s->m_backglassOnImage.m_romUpdater = []() { /* No ROM source */ };
   for (auto* bulbs : { &m_b2s->m_backglassIlluminations, &m_b2s->m_dmdIlluminations })
      for (auto& bulb : *bulbs)
         bulb->m_romUpdater = []() { /* No ROM source */ };


   // The reference forces TopRomInverted to False for the BackglassOnImage channel
   if (m_b2s->m_backglassOnImage.m_image)
      m_b2s->m_backglassOnImage.m_romUpdater
         = ResolveRomPropUpdater(items, &m_b2s->m_backglassOnImage.m_romProbe, m_b2s->m_backglassOnImage.m_romIdType, m_b2s->m_backglassOnImage.m_romId, false);

   // The reference only defines a matching value (B2SValue as RomIDValue) on B2SID bulbs; ROM events and
   // script writes share the same lamp channel there, so the value filter applies to both paths
   for (auto* bulbs : { &m_b2s->m_backglassIlluminations, &m_b2s->m_dmdIlluminations })
      for (auto& bulb : *bulbs)
      {
         const int romValue = bulb->m_b2sId >= 0 ? bulb->m_b2sValue : 0;
         switch (bulb->m_snippitType)
         {
         case B2SSnippitType::StandardImage: bulb->m_romUpdater = ResolveRomPropUpdater(items, &bulb->m_romProbe, bulb->m_romIdType, bulb->m_romId, bulb->m_romInverted, romValue); break;
         case B2SSnippitType::MechRotatingImage: bulb->m_romUpdater = ResolveRomPropUpdater(items, &bulb->m_mechProbe, bulb->m_romIdType, bulb->m_romId); break;
         case B2SSnippitType::SelfRotatingImage: bulb->m_romUpdater = ResolveRomPropUpdater(items, &bulb->m_romOn, bulb->m_romIdType, bulb->m_romId, bulb->m_romInverted, romValue); break;
         }
      }

   // Reel illumination lamps (ReelIlluB2SID is always a lamp in the reference implementation)
   for (auto* scores : { &m_b2s->m_backglassScores, &m_b2s->m_dmdScores })
      for (auto& score : scores->m_scores)
         score.m_reelIlluUpdater = score.m_reelIlluB2SID > 0 ? ResolveRomPropUpdater(items, &score.m_reelIllu, B2SRomIDType::Lamp, score.m_reelIlluB2SID) : []() { };

   // Rebind the ROM event triggers of all animations (IDJoin)
   const auto resolver = [this, &items](B2SRomIDType romIdType, int romId, bool inverted, float* target) { return ResolveRomPropUpdater(items, target, romIdType, romId, inverted); };
   for (auto& animation : m_b2s->m_backglassAnimations)
      animation.BindRomTriggers(resolver);
   for (auto& animation : m_b2s->m_dmdAnimations)
      animation.BindRomTriggers(resolver);
}

std::function<void()> B2SRenderer::ResolveRomPropUpdater(const std::vector<StateSrcId>& items, float* value, const B2SRomIDType romIdType, const int romId, const bool romInverted, const int romValue) const
{
   int groupId;
   switch (romIdType)
   {
   case B2SRomIDType::Solenoid: groupId = PMPI_GROUP_SOLENOID; break;
   case B2SRomIDType::GIString: groupId = PMPI_GROUP_GI; break;
   case B2SRomIDType::Lamp: groupId = PMPI_GROUP_LAMP; break;
   case B2SRomIDType::Mech: groupId = PMPI_GROUP_MECH; break;
   default: return []() { /* No ROM source */ };
   }
   // Backglass files number the GI strings from 1, as the B2S server reads them (VPinMAME's index + 1), PinMAME from 0
   const int mappingId = romIdType == B2SRomIDType::GIString ? romId - 1 : romId;
   for (const StateSrcId& src : items)
   {
      if (src.id.resId != groupId)
         continue;
      for (unsigned int i = 0; i < src.nStates; i++)
      {
         const auto& def = src.stateDefs[i];
         if (def.mappingId == mappingId && def.dataFormat == CTLPI_STATE_FORMAT_FLOAT && def.GetState)
         {
            return [this, value, def, romInverted, romValue]()
            {
               m_stateSources.With([this, value, &def](const std::vector<StateSrcId>&) { def.GetState(def.callContext, value); });
               if (romValue > 0)
                  *value = (static_cast<int>(*value) == romValue) ? 1.f : 0.f;
               else if (romInverted)
                  *value = 1.f - *value;
            };
         }
      }
   }
   return []() { /* No ROM source */ };
}

bool B2SRenderer::Render(VPXRenderContext2D* ctx, B2SServer* server)
{
   switch (ctx->window)
   {
   case VPXWindowId::VPXWINDOW_Backglass: return RenderBackglass(ctx, server);
   case VPXWindowId::VPXWINDOW_ScoreView: return RenderScoreView(ctx, server);
   default: return false;
   }
}

B2SDualMode B2SRenderer::ActiveDualMode() const { return m_b2s->m_dualBackglass ? static_cast<B2SDualMode>(dualModeProp_Get()) : B2SDualMode::Both; }

void B2SRenderer::UpdateAnimations(vector<B2SAnimation>& animations, float elapsed, B2SServer* server, B2SDualMode dualMode)
{
   B2SAnimationEffects fx;
   if (server)
      fx = server->GetAnimationEffects();
   fx.dualMode = dualMode;
   fx.randomTrigger = [this, &animations](B2SRomIDType romIdType, int romId, bool start, B2SAnimation*) { OnRandomAnimationTrigger(animations, romIdType, romId, start); };
   for (auto& animation : animations)
   {
      // Animation slow downs from the plugin settings (AllAnimationSlowDown takes precedence over per-animation)
      float scaledElapsed = elapsed;
      if (server)
      {
         int slowDown = server->GetAllAnimationSlowDown();
         if (slowDown <= 1)
            slowDown = server->GetAnimationSlowDown(animation.m_name);
         if (slowDown > 1)
            scaledElapsed /= static_cast<float>(slowDown);
      }
      animation.Update(scaledElapsed, fx);
   }
}

// Script B2SSetData writes in the lamp-id space trigger animations bound to that lamp through IDJoin
// (mirrors the reference's MyB2SSetData which treats the B2SID space as lamp space)
void B2SRenderer::DispatchScriptTriggers(B2SServer* server)
{
   for (const auto& [lampId, value] : server->DrainAnimationTriggers())
      for (auto* animations : { &m_b2s->m_backglassAnimations, &m_b2s->m_dmdAnimations })
         for (auto& animation : *animations)
            for (const auto& trigger : animation.GetRomTriggers())
               if (trigger.romIdType == B2SRomIDType::Lamp && trigger.romId == lampId)
               {
                  const bool start = (value != 0) != trigger.inverted;
                  if (animation.m_randomStart)
                     OnRandomAnimationTrigger(*animations, B2SRomIDType::Lamp, lampId, start);
                  else if (start)
                     animation.Start();
                  else
                     animation.Stop();
                  break;
               }
}

void B2SRenderer::OnRandomAnimationTrigger(vector<B2SAnimation>& animations, B2SRomIDType romIdType, int romId, bool start)
{
   if (start)
   {
      // Pick one animation at random among all the random-start animations sharing this ROM trigger,
      // weighted by RandomQuality (the reference adds the animation once per quality point to the pool)
      vector<B2SAnimation*> pool;
      int totalWeight = 0;
      for (B2SAnimation& animation : animations)
         if (animation.m_randomStart
            && std::ranges::any_of(
               animation.GetRomTriggers(), [romIdType, romId](const B2SAnimation::RomTrigger& trigger) { return trigger.romIdType == romIdType && trigger.romId == romId; }))
         {
            pool.push_back(&animation);
            totalWeight += std::max(1, animation.m_randomQuality);
         }
      const bool anyRunning = std::ranges::any_of(pool, [](const B2SAnimation* animation) { return animation->IsRunning(); });
      if (!anyRunning && !pool.empty())
      {
         int pick = std::rand() % totalWeight;
         for (B2SAnimation* animation : pool)
         {
            pick -= std::max(1, animation->m_randomQuality);
            if (pick < 0)
            {
               m_lastRandomAnimation = animation;
               break;
            }
         }
         m_lastRandomAnimation->Start(false);
      }
   }
   else if (m_lastRandomAnimation != nullptr)
   {
      m_lastRandomAnimation->Stop();
      m_lastRandomAnimation = nullptr;
   }
}

void B2SRenderer::RenderBulbs(VPXRenderContext2D* ctx, const B2SServer* server, const vector<std::unique_ptr<B2SBulb>>& bulbs, float elapsed, B2SDualMode dualMode)
{
   for (const auto& bulb : bulbs)
   {
      if (dualMode != B2SDualMode::Both && bulb->m_dualMode != B2SDualMode::Both && bulb->m_dualMode != dualMode)
         continue; // Dual backglass: only render bulbs matching the active mode
      if (bulb->m_bakedIntoBackground)
         continue; // Drawn as part of the lit background image
      const bool locked = server && !bulb->m_name.empty() && server->IsIlluminationLocked(bulb->m_name);
      // ROM polling: a ROM state change counts as a write into the same channel as script writes
      // (the reference routes both through the same shared state, the most recent one wins), so the
      // probe keeps updating even while a script write is in control. Probes are suspended while the
      // illumination group is locked by an animation, and the first observation does not count as a
      // change. Mech values are rotation steps, not visibility writes, and never take the channel.
      if (!locked)
      {
         float* const probe = bulb->m_snippitType == B2SSnippitType::MechRotatingImage ? &bulb->m_mechProbe
            : bulb->m_snippitType == B2SSnippitType::SelfRotatingImage                 ? &bulb->m_romOn
                                                                                       : &bulb->m_romProbe;
         const float prev = *probe;
         bulb->m_romUpdater();
         if (server != nullptr && prev >= 0.f && *probe != prev && bulb->m_romIdType != B2SRomIDType::Mech)
            bulb->m_romStamp = server->NextStamp();
      }
      float state = 0.f;
      bool fromLamp = false;
      const bool scripted = server && server->GetBulbState(*bulb, state, &fromLamp);
      // Script writes on the lamp channel of a rotating image drive its rotation instead of its
      // visibility (reference): for mech images the value selects the rotation step, for self
      // rotating images it toggles the spinning, most recent write between script and ROM wins
      const int lampId = (bulb->m_romIdType == B2SRomIDType::Lamp && bulb->m_romId > 0) ? bulb->m_romId : -1;
      uint64_t lampWriteStamp = 0;
      float lampWriteState = 0.f;
      const bool lampWinsRotation = server != nullptr && !locked && lampId > 0 && server->GetScriptedLampState(lampId, lampWriteState, &lampWriteStamp) && lampWriteStamp > bulb->m_romStamp;
      float rotation = 0.f;
      if (bulb->m_snippitType == B2SSnippitType::MechRotatingImage)
      {
         // Mech rotating images stay visible (the channel value only selects the rotation step);
         // illumination group writes still drive their visibility
         if (scripted && !fromLamp)
            bulb->m_brightness = state;
         if (lampWinsRotation)
            bulb->m_mechRot = lampWriteState;
         else if (bulb->m_mechProbe >= 0.f)
            bulb->m_mechRot = bulb->m_mechProbe;
         rotation = 360.f * (bulb->m_mechRot / static_cast<float>(bulb->m_snippitRotatingSteps));
      }
      else if (bulb->m_snippitType == B2SSnippitType::SelfRotatingImage)
      {
         if (scripted && !fromLamp)
            bulb->m_brightness = state;
         float spin = std::max(0.f, bulb->m_romOn);
         if (lampWinsRotation)
            spin = (bulb->m_b2sId >= 0 && bulb->m_b2sValue > 0) ? (static_cast<int>(lampWriteState) == bulb->m_b2sValue ? 1.f : 0.f)
                                                                : ((lampWriteState != 0.f) != bulb->m_romInverted ? 1.f : 0.f);
         // Rotation only toggles on state transitions so that explicit B2SStartRotation calls keep
         // spinning until B2SStopRotation or a state write (reference behaviour)
         const bool spinOn = spin >= 0.5f;
         if (spinOn != bulb->m_spinDriverOn)
         {
            bulb->m_spinDriverOn = spinOn;
            if (spinOn)
               bulb->StartRotation();
            else
               bulb->StopRotation();
         }
         bulb->UpdateRotation(elapsed);
         rotation = bulb->GetRotationAngle();
      }
      else if (scripted)
         bulb->m_brightness = state;
      else if (bulb->m_romStamp > 0 || (server == nullptr && bulb->m_romProbe >= 0.f))
         // The probe only takes over once a ROM change was actually observed: the first observation
         // is the initial state read, not a write, so InitialState survives until the first event
         bulb->m_brightness = bulb->m_romProbe;
      if (bulb->m_offImage && bulb->m_brightness < 1.f)
      {
         const VPXTextureInfo* const bulbTex = GetTextureInfo(bulb->m_offImage);
         ctx->DrawImage(ctx, bulb->m_offImage, bulb->m_lightColor.x, bulb->m_lightColor.y, bulb->m_lightColor.z, 1.f,
            0.f, 0.f, static_cast<float>(bulbTex->width), static_cast<float>(bulbTex->height),
            static_cast<float>(bulbTex->width) * 0.5f, static_cast<float>(bulbTex->height) * 0.5f, rotation,
            static_cast<float>(bulb->m_locationX), static_cast<float>(bulb->m_locationY), static_cast<float>(bulb->m_width), static_cast<float>(bulb->m_height));
      }
      if (bulb->m_image)
      {
         const VPXTextureInfo* const bulbTex = GetTextureInfo(bulb->m_image);
         ctx->DrawImage(ctx, bulb->m_image, bulb->m_lightColor.x, bulb->m_lightColor.y, bulb->m_lightColor.z, bulb->m_brightness,
            0.f, 0.f, static_cast<float>(bulbTex->width), static_cast<float>(bulbTex->height),
            static_cast<float>(bulbTex->width) * 0.5f, static_cast<float>(bulbTex->height) * 0.5f, rotation,
            static_cast<float>(bulb->m_locationX), static_cast<float>(bulb->m_locationY), static_cast<float>(bulb->m_width), static_cast<float>(bulb->m_height));
      }
   }
}

void B2SRenderer::RenderScores(VPXRenderContext2D* ctx, B2SServer* server, const B2SScores& scores, float elapsed)
{
   if (server == nullptr)
      return;
   // B2SHideScoreDisplays/animations only hide LED score displays, reel displays keep rendering
   const bool ledDisplaysHidden = server->AreScoreDisplaysHidden();

   vector<SegElementType> segTypes;
   vector<float> luminances;
   vector<VPXSegDisplayRenderStyle> styles;
   vector<VPXSegDisplayHint> hints;
   m_segSources.With([&segTypes, &styles, &hints, &luminances, server](const std::vector<SegSrcId>& segDisplays){
      int digitIndex = 1;
      for (const auto& display : segDisplays)
      {
         SegDisplayFrame state = display.GetState(display.callContext);
         for (unsigned int i = 0; i < display.nElements; i++)
         {
            VPXSegDisplayHint hint = VPXSegDisplayHint::Generic;
            VPXSegDisplayRenderStyle style = VPXSegDisplayRenderStyle::VPXSegStyle_Plasma;
            if ((display.hardware & CTLPI_SEG_HARDWARE_FAMILY_MASK) == CTLPI_SEG_HARDWARE_NEON_PLASMA)
               style = VPXSegDisplayRenderStyle::VPXSegStyle_Plasma;
            else if ((display.hardware & CTLPI_SEG_HARDWARE_FAMILY_MASK) == CTLPI_SEG_HARDWARE_VFD_GREEN)
               style = VPXSegDisplayRenderStyle::VPXSegStyle_GreenVFD;
            else if ((display.hardware & CTLPI_SEG_HARDWARE_FAMILY_MASK) == CTLPI_SEG_HARDWARE_VFD_BLUE)
            {
               style = VPXSegDisplayRenderStyle::VPXSegStyle_BlueVFD;
               if (display.hardware == CTLPI_SEG_HARDWARE_GTS1_4DIGIT //
                  || display.hardware == CTLPI_SEG_HARDWARE_GTS1_6DIGIT //
                  || display.hardware == CTLPI_SEG_HARDWARE_GTS80A_7DIGIT //
                  || display.hardware == CTLPI_SEG_HARDWARE_GTS80B_20DIGIT //
               )
                  hint = VPXSegDisplayHint::Gottlieb;
            }
            segTypes.push_back(display.elementType[i]);
            styles.push_back(style);
            hints.push_back(hint);

            int bitState = 0;
            for (int j = 0; j < 16; j++)
            {
               luminances.push_back(state.frame[i * 16 + j]);
               if (state.frame[i * 16 + j] > 0.5f)
                  bitState |= 1 << j;
            }
            int ret;
            switch (bitState & ~0x80) // Remove the comma
            {
            // 7-segment stuff
            case 0x003F: ret = 0; break;
            case 0x0006: ret = 1; break;
            case 0x005B: ret = 2; break;
            case 0x004F: ret = 3; break;
            case 0x0066: ret = 4; break;
            case 0x006D: ret = 5; break;
            case 0x007D: ret = 6; break;
            case 0x0007: ret = 7; break;
            case 0x007F: ret = 8; break;
            case 0x006F: ret = 9; break;
            // Additional 10-segment stuff
            case 0x0300: ret = 1; break;
            case 0x007C: ret = 6; break;
            case 0x0067: ret = 9; break;
            // Default is empty
            default: ret = -1; break;
            }
            server->B2SSetScoreDigit(digitIndex, ret);
            // Keep the raw segment mask: script digits decode to value-only, but frame-fed displays
            // need the full mask (alphanumeric glyphs do not decode to a digit). Must be applied
            // after B2SSetScoreDigit which clears the mask.
            server->ApplyScoreSegments(digitIndex, bitState);
            digitIndex++;
         }
      }
   });

   // Build the per-player score strings: right aligned, space padded on the left, then split
   // across the player displays in file order (each display consuming its digit count)
   ankerl::unordered_dense::map<int, string> playerScoreText;
   ankerl::unordered_dense::map<int, size_t> playerScoreOffset;
   for (const auto& score : scores.m_scores)
      if (score.m_b2sPlayerNo > 0)
         playerScoreText[score.m_b2sPlayerNo].append(static_cast<size_t>(std::max(0, score.m_digits)), ' ');
   for (auto& [player, text] : playerScoreText)
   {
      const string scoreText = std::to_string(abs(server->GetPlayerScore(player)));
      if (scoreText.length() >= text.length())
         text = scoreText.substr(scoreText.length() - text.length());
      else
         text.replace(text.length() - scoreText.length(), scoreText.length(), scoreText);
   }

   for (const auto& reel : scores.m_scores)
   {
      // Skip hidden displays (DisplayState=1), and LED displays when score displays are hidden
      if (reel.IsHidden() || (ledDisplaysHidden && (reel.m_scoreType == B2SScoreRenderer::Dream7 || reel.m_scoreType == B2SScoreRenderer::RenderedLED)))
         continue;

      // Nothing to draw, and the digit width below would divide by zero
      if (reel.m_digits == 0)
         continue;

      // Skip digits located on the grill when the grill is hidden
      if (static_cast<float>(reel.m_locY) > ctx->srcHeight)
      {
         if (reel.m_b2sPlayerNo != 0)
            playerScoreOffset[reel.m_b2sPlayerNo] += static_cast<size_t>(std::max(0, reel.m_digits));
         continue;
      }

      // Legacy segment rendering (opt-out of the upgraded renderer): rasterize like the original
      // B2S server — one Dream7Display per LED display, or one simple LED box per digit
      if (!upgradedSegRenderingProp_Get() && (reel.m_scoreType == B2SScoreRenderer::Dream7 || reel.m_scoreType == B2SScoreRenderer::RenderedLED))
      {
         const int usedLEDType = server->GetUsedLEDType();
         const bool dream7 = (usedLEDType == 2) || (usedLEDType != 1 && reel.m_scoreType == B2SScoreRenderer::Dream7);
         RenderLegacyScoreDisplay(ctx, server, reel, dream7, segTypes, playerScoreText, playerScoreOffset);
         continue;
      }

      const float width = (static_cast<float>(reel.m_width) - 0.5f * static_cast<float>((reel.m_digits - 1) * reel.m_spacing)) / static_cast<float>(reel.m_digits);

      // Reel rolling: resolve the rolling direction, the illuminated image selection and the per-digit
      // hold flags. A digit waits while a less significant digit has a pending 9->0 / 0->9 wrap (carry).
      const bool rollUp = scores.m_reelRollingDirection != B2SReelRollingDirection::Down;
      // ReelIlluB2SID is in lamp-id space: script B2SSetData writes and ROM lamp states share the
      // channel; the most recent change wins
      {
         const float prevIllu = reel.m_reelIllu;
         reel.m_reelIlluUpdater();
         if (server != nullptr && prevIllu >= 0.f && reel.m_reelIllu != prevIllu)
            reel.m_reelIlluStamp = server->NextStamp();
      }
      float illuState = std::max(0.f, reel.m_reelIllu);
      uint64_t illuLampStamp = 0;
      float scriptedIllu = 0.f;
      if (server != nullptr && server->GetScriptedLampState(reel.m_reelIlluB2SID, scriptedIllu, &illuLampStamp) && illuLampStamp > reel.m_reelIlluStamp)
         illuState = scriptedIllu;
      const bool illuminated = reel.m_reelIlluB2SID > 0 && (reel.m_reelIlluB2SValue > 0 ? (static_cast<int>(illuState) == reel.m_reelIlluB2SValue) : (illuState != 0.f));
      vector<char> hold(static_cast<size_t>(std::max(0, reel.m_digits)), 0);
      bool lowerWrapPending = false;
      for (int i = reel.m_digits - 1; i >= 0; i--)
      {
         hold[static_cast<size_t>(i)] = lowerWrapPending ? 1 : 0;
         if (const auto it = m_reelDigits.find(reel.m_resolvedStartDigit + i); it != m_reelDigits.end() && it->second.HasPendingWrap(rollUp))
            lowerWrapPending = true;
      }

      for (int i = 0; i < reel.m_digits; i++)
      {
         const float x = static_cast<float>(reel.m_locX) + static_cast<float>(i) * (width + 0.5f * static_cast<float>(reel.m_spacing));
         int digit = 0;
         const int index = reel.m_resolvedStartDigit + i;
         if (reel.m_b2sPlayerNo != 0)
         {
            const string& text = playerScoreText[reel.m_b2sPlayerNo];
            const size_t offset = playerScoreOffset[reel.m_b2sPlayerNo] + static_cast<size_t>(i);
            const char c = offset < text.length() ? text[offset] : ' ';
            const int raw = (c >= '0' && c <= '9') ? c - '0' : -1;
            digit = (reel.m_scoreType == B2SScoreRenderer::Dream7 || reel.m_scoreType == B2SScoreRenderer::RenderedLED) ? raw : (raw < 0 ? 0 : raw);
            if (i == reel.m_digits - 1)
               playerScoreOffset[reel.m_b2sPlayerNo] += static_cast<size_t>(reel.m_digits);
         }
         else
            digit = server->GetScoreDigit(index);

         switch (reel.m_scoreType)
         {
         case B2SScoreRenderer::LED:
            // Black Pyramid (Bally 1984)
         case B2SScoreRenderer::ImportedLED:
            // Apache! (Taito 1978)
            // LED & ImportedLED seem to be the same as reel but without animation
         case B2SScoreRenderer::Reel:
            // Volkan Steel and Metal (Original 2023), Hang Glider (Bally 1976) => Simple reels, no animations
            // ? => Simple reels with animations & sounds
            {
               int shownDigit = digit;
               int intermediate = 0;
               B2SReelDigit& st = m_reelDigits[index];
               const B2SReelImage* cur = m_b2s->m_reels.GetImage(reel.m_reelType, st.Current(), illuminated, reel.m_reelIlluImageSet);
               const int intermediates = cur ? cur->m_countOfIntermediate : 0;
               st.SetIlluminated(illuminated, intermediates);
               // Player displays are updated from decoded pinmame frames so they always roll;
               // script driven displays roll when B2SSetScore/B2SSetReel raised the roll flag.
               // LED image displays never roll (B2SReelBox::isLED).
               st.SetTarget(digit, reel.m_scoreType == B2SScoreRenderer::Reel && (reel.m_b2sPlayerNo != 0 || server->ConsumeScoreDigitRoll(index)));
               if (!hold[static_cast<size_t>(i)] && st.Update(elapsed, scores.m_reelRollingInterval, intermediates, rollUp))
               {
                  // Reel roll sound: per-digit Sound1..N attribute, or the display wide Sound attribute
                  const string& soundName
                     = (i < static_cast<int>(reel.m_soundNames.size()) && !reel.m_soundNames[static_cast<size_t>(i)].empty()) ? reel.m_soundNames[static_cast<size_t>(i)] : reel.m_soundName;
                  if (!soundName.empty() && soundName != "stille"sv)
                     server->B2SPlaySound(soundName);
               }
               shownDigit = st.Current();
               intermediate = st.Intermediate();
               const B2SReelImage* reelImage = m_b2s->m_reels.GetImage(reel.m_reelType, shownDigit, illuminated, reel.m_reelIlluImageSet);
               const VPXTexture texture = (reelImage && intermediate > 0 && intermediate <= static_cast<int>(reelImage->m_intermediates.size()))
                  ? reelImage->m_intermediates[static_cast<size_t>(intermediate - 1)]
                  : nullptr;
               if (reelImage && (texture != nullptr || reelImage->m_image != nullptr))
               {
                  const VPXTexture img = texture != nullptr ? texture : reelImage->m_image;
                  const VPXTextureInfo* texInfo = GetTextureInfo(img);
                  ctx->DrawImage(ctx, img, 1.f, 1.f, 1.f, 1.f, //
                     0.f, 0.f, static_cast<float>(texInfo->width), static_cast<float>(texInfo->height), //
                     0.f, 0.f, 0.f, // No rotation
                     x, static_cast<float>(reel.m_locY), width, static_cast<float>(reel.m_height));
               }
            }
            break;

         case B2SScoreRenderer::Dream7:
            // Asteroid Annie (Gottlieb 1980)
         case B2SScoreRenderer::RenderedLED:
         {
            std::array<float, 16> brightness;
            // Segment layout declared by the ReelType suffix (Dream7LEDx/RenderedLEDx)
            SegElementType segType = reel.m_ledSegments == 7 ? SegElementType::CTLPI_SEG_LAYOUT_7
               : reel.m_ledSegments == 10                    ? SegElementType::CTLPI_SEG_LAYOUT_9
               : reel.m_ledSegments == 14                    ? SegElementType::CTLPI_SEG_LAYOUT_14
                                                             : SegElementType::CTLPI_SEG_LAYOUT_14;
            VPXSegDisplayRenderStyle style = VPXSegDisplayRenderStyle::VPXSegStyle_Plasma;
            VPXSegDisplayHint hint = VPXSegDisplayHint::Generic;
            if (index > 0 && index * 16 <= (int)luminances.size())
            {
               segType = segTypes[index - 1];
               style = styles[index - 1];
               hint = hints[index - 1];
               memcpy(brightness.data(), luminances.data() + (index - 1) * 16, 16 * sizeof(float));
            }
            else
            {
               // Script driven digit: an explicit B2SSetLED segment mask takes precedence,
               // otherwise the value is mapped to its standard 7 segment pattern
               const int segMask = server->GetScoreDigitSegments(index);
               static constexpr uint16_t digitSegments[10] = { 0x3F, 0x06, 0x5B, 0x4F, 0x66, 0x6D, 0x7D, 0x07, 0x7F, 0x6F };
               const uint16_t bits = segMask >= 0 ? static_cast<uint16_t>(segMask) : (digit >= 0 && digit < 10) ? digitSegments[digit] : 0;
               for (int j = 0; j < 16; j++)
                  brightness[j] = ((bits >> j) & 1) ? 1.f : 0.f;
               if (reel.m_scoreType == B2SScoreRenderer::RenderedLED)
                  style = VPXSegDisplayRenderStyle::VPXSegStyle_GenLED;
            }
            // UsedLEDType plugin setting forces Dream7 (2) or rendered LEDs (1) whatever the table declares
            const int usedLEDType = server->GetUsedLEDType();
            if (usedLEDType == 1)
               style = VPXSegDisplayRenderStyle::VPXSegStyle_GenLED;
            else if (usedLEDType == 2)
               style = VPXSegDisplayRenderStyle::VPXSegStyle_Plasma;
            // The styled profiles embed their own display color so the emitter tint must stay neutral
            // for them (it is multiplied over the profile color, tinting twice); only the generic
            // styles take the authored lit color. Same for the glass: the B2S dark color is the unlit
            // segment color, not a glass tint, and multiplied over the output it darkens the display.
            const vec4 litColor = (style == VPXSegDisplayRenderStyle::VPXSegStyle_GenPlasma || style == VPXSegDisplayRenderStyle::VPXSegStyle_GenLED)
               ? vec4(InvsRGB(reel.m_reelLitColor.x), InvsRGB(reel.m_reelLitColor.y), InvsRGB(reel.m_reelLitColor.z), 1.f)
               : vec4(1.f, 1.f, 1.f, 1.f);
            ctx->DrawSegDisplay(ctx, style, hint,
               // First layer: neutral glass, there is no glass texture
               nullptr, 1.f, 1.f, 1.f, 0.15f, // Glass texture, tint and roughness
               0.f, 0.f, 0.f, 0.f, // Glass texture coordinates (inside overall glass texture, cut for each element)
               0.f, 0.f, 0.f, // Glass lighting from room
               // Second layer: emitter tinted with the lit segment color
               segType, brightness.data(), // Segment emitter type and brightness array
               litColor.x, litColor.y, litColor.z, 1.f, 1.f, // Emitter tint, emitter brightness, emitter alpha
               0.f, 0.f, 0.f, 0.f, // Emitter padding (from glass border)
               // Render quad
               x, ctx->srcHeight - static_cast<float>(reel.m_locY + reel.m_height), width, static_cast<float>(reel.m_height));
         }
            break;
         }
      }
   }
}


// Legacy segment rendering (UpgradedSegmentRendering opt-out), matching the original B2S server
// implementation: a Dream7Display spans the whole score display, rendered LED boxes are one box
// per digit. Both rasterize the segments into a texture which is redrawn only on changes
// Segment count of a CTLPI_SEG_LAYOUT_xxx element type, matching B2SSegmentUntranslateBitCode's 'ledSegments' values
static int SegLayoutSegments(SegElementType type)
{
   switch (type)
   {
   case CTLPI_SEG_LAYOUT_7:
   case CTLPI_SEG_LAYOUT_7C:
   case CTLPI_SEG_LAYOUT_7D: return 7;
   case CTLPI_SEG_LAYOUT_9:
   case CTLPI_SEG_LAYOUT_9C: return 10;
   case CTLPI_SEG_LAYOUT_16: return 16;
   default: return 14;
   }
}

void B2SRenderer::RenderLegacyScoreDisplay(VPXRenderContext2D* ctx, B2SServer* server, const B2SScore& reel, bool dream7, const std::vector<SegElementType>& segTypes,
   const ankerl::unordered_dense::map<int, string>& playerScoreText, ankerl::unordered_dense::map<int, size_t>& playerScoreOffset)
{
   LegacySegDisplay& state = m_legacySegDisplays[&reel];
   if (!state.built || state.dream7 != dream7)
   {
      // (Re)build the display, also on a UsedLEDType mode change
      state = LegacySegDisplay {};
      state.dream7 = dream7;
      const uint8_t litR = static_cast<uint8_t>(std::clamp(reel.m_reelLitColor.x * 255.f + 0.5f, 0.f, 255.f));
      const uint8_t litG = static_cast<uint8_t>(std::clamp(reel.m_reelLitColor.y * 255.f + 0.5f, 0.f, 255.f));
      const uint8_t litB = static_cast<uint8_t>(std::clamp(reel.m_reelLitColor.z * 255.f + 0.5f, 0.f, 255.f));
      const uint8_t darkR = static_cast<uint8_t>(std::clamp(reel.m_reelDarkColor.x * 255.f + 0.5f, 0.f, 255.f));
      const uint8_t darkG = static_cast<uint8_t>(std::clamp(reel.m_reelDarkColor.y * 255.f + 0.5f, 0.f, 255.f));
      const uint8_t darkB = static_cast<uint8_t>(std::clamp(reel.m_reelDarkColor.z * 255.f + 0.5f, 0.f, 255.f));
      const uint32_t litColor = seg::ColorRGB(litR, litG, litB);
      const uint32_t darkColor = seg::ColorRGB(darkR, darkG, darkB);
      if (dream7)
      {
         auto d7 = std::make_unique<seg::Dream7Display>(m_vpxApi);
         d7->SetRect({ reel.m_locX - 1, reel.m_locY, reel.m_width, reel.m_height });
         d7->SetType(reel.m_ledSegments == 10 ? seg::SegmentNumberType_TenSegment : reel.m_ledSegments == 14 ? seg::SegmentNumberType_FourteenSegment : seg::SegmentNumberType_SevenSegment);
         d7->SetScaleMode(seg::ScaleMode_Stretch);
         d7->SetDigits(reel.m_digits);
         d7->SetSpacing(static_cast<float>(reel.m_spacing) * 5.f);
         // Reference color wiring: the glass colors derive from the authored lit segment color
         d7->SetLightColor(litColor);
         d7->SetGlassColor(seg::ColorRGB(static_cast<uint8_t>(std::min(255, litR + 50)), static_cast<uint8_t>(std::min(255, litG + 50)), static_cast<uint8_t>(std::min(255, litB + 50))));
         d7->SetGlassColorCenter(seg::ColorRGB(static_cast<uint8_t>(std::min(255, litR + 70)), static_cast<uint8_t>(std::min(255, litG + 70)), static_cast<uint8_t>(std::min(255, litB + 70))));
         d7->SetOffColor(darkColor);
         d7->SetGlassAlpha(140);
         d7->SetGlassAlphaCenter(255);
         d7->SetThickness(static_cast<float>(reel.m_thickness) / 100.f * 1.2f);
         d7->SetShear(static_cast<float>(reel.m_shear) / 100.f);
         d7->SetGlow(static_cast<float>(std::lround(static_cast<float>(reel.m_glow) / 100.f)));
         // 'Taxi' patch to shear the third LED display (reference FormBackglass)
         if (reel.m_id == 3 && string_to_lower(m_b2s->m_name) == "taxi"s)
         {
            d7->SetAngle(4.f);
            d7->SetShear(d7->GetShear() / 2.f);
         }
         state.display = std::move(d7);
      }
      else
      {
         const int width = static_cast<int>(std::lround((reel.m_width - (reel.m_digits - 1) * reel.m_spacing / 2.f) / reel.m_digits));
         state.boxes.reserve(static_cast<size_t>(reel.m_digits));
         for (int i = 0; i < reel.m_digits; i++)
         {
            auto box = std::make_unique<seg::LEDBox>(m_vpxApi);
            const int x = static_cast<int>(std::lround((reel.m_locX - 1) + i * (width + reel.m_spacing / 2.f)));
            box->SetRect({ x, reel.m_locY, width, reel.m_height });
            box->SetLEDType(reel.m_ledSegments == 10 ? seg::eLEDType_LED10 : reel.m_ledSegments == 14 ? seg::eLEDType_LED14 : seg::eLEDType_LED8);
            box->SetLitLEDSegmentColor(litColor);
            box->SetDarkLEDSegmentColor(darkColor);
            state.boxes.push_back(std::move(box));
         }
      }
      state.built = true;
   }

   // Feed the digits: an explicit script segment mask (B2SSetLED/B2SSetLEDDisplay, untranslated
   // back to the Dream7 bit order these renderers expect) wins, else the digit glyph
   for (int i = 0; i < reel.m_digits; i++)
   {
      const int index = reel.m_resolvedStartDigit + i;
      string text;
      if (reel.m_b2sPlayerNo != 0)
      {
         const auto it = playerScoreText.find(reel.m_b2sPlayerNo);
         const size_t offset = playerScoreOffset[reel.m_b2sPlayerNo] + static_cast<size_t>(i);
         text = string(1, (it != playerScoreText.end() && offset < it->second.length()) ? it->second[offset] : ' ');
      }
      else
      {
         // TODO As the original B2SSetScoreDigit: decimal text, of which only the first character is drawn (10-15 show '1').
         // TODO Unlike the original, a digit the script never set shows '0' (the original left it blank)
         text = std::to_string(server->GetScoreDigit(index));
      }
      const int segMask = server->GetScoreDigitSegments(index);
      // Source segment layout for the mask untranslation: the PinMAME frame element's own layout
      // when the digit is frame-fed (it may differ from the display's declared type, e.g. a Williams
      // 16 segment alphanum source driving a Dream7LED14 display), else the declared segment count.
      const int srcSegs = (index > 0 && index <= static_cast<int>(segTypes.size())) ? SegLayoutSegments(segTypes[static_cast<size_t>(index - 1)]) : reel.m_ledSegments;
      if (dream7)
      {
         if (segMask >= 0)
            state.display->SetValue(i, B2SSegmentUntranslateBitCode(static_cast<uint32_t>(segMask), srcSegs));
         else
            state.display->SetValue(i, text);
      }
      else if (i < static_cast<int>(state.boxes.size()))
      {
         if (segMask >= 0)
            state.boxes[static_cast<size_t>(i)]->SetValue(B2SSegmentUntranslateBitCode(static_cast<uint32_t>(segMask), srcSegs));
         else
            state.boxes[static_cast<size_t>(i)]->SetText(text);
      }
   }
   if (reel.m_b2sPlayerNo != 0)
      playerScoreOffset[reel.m_b2sPlayerNo] += static_cast<size_t>(reel.m_digits);

   if (dream7)
      state.display->Render(ctx);
   else
      for (auto& box : state.boxes)
         box->Render(ctx);
}


bool B2SRenderer::RenderBackglass(VPXRenderContext2D* ctx, B2SServer* server)
{
   // Update to latest settings state
   m_grillCut = showGrillProp_Get() ? 0.f : static_cast<float>(m_b2s->m_grillHeight);

   const VPXTextureInfo* bgTexInfo = nullptr;
   if (m_b2s->m_backglassOffImage.m_image)
      bgTexInfo = GetTextureInfo(m_b2s->m_backglassOffImage.m_image);
   else if (m_b2s->m_backglassImage.m_image)
      bgTexInfo = GetTextureInfo(m_b2s->m_backglassImage.m_image);
   m_b2sWidth = bgTexInfo ? static_cast<float>(bgTexInfo->width) : 1024.f;
   m_b2sHeight = (bgTexInfo ? static_cast<float>(bgTexInfo->height) : 768.f) - m_grillCut;

   ctx->srcWidth = m_b2sWidth;
   ctx->srcHeight = m_b2sHeight;

   // Update animations
   auto now = std::chrono::steady_clock::now();
   float elapsed = std::min(1.f, static_cast<float>(static_cast<double>((now - m_lastBackglassRenderTick).count()) / 1000000000.0));
   m_lastBackglassRenderTick = now;
   const B2SDualMode dualMode = ActiveDualMode();
   DispatchScriptTriggers(server);
   UpdateAnimations(m_b2s->m_backglassAnimations, elapsed, server, dualMode);

   // The backglass artwork texture, needed by the DMD overlays for the 'Detect position' action of the editing page
   const VPXTexture backImage = m_b2s->m_backglassImage.m_image ? m_b2s->m_backglassImage.m_image
      : m_b2s->m_backglassOffImage.m_image                      ? m_b2s->m_backglassOffImage.m_image
                                                                : m_b2s->m_backglassOnImage.m_image;

   // A display whose area of the artwork is transparent (the die cut of a grill, the window of a backbox) belongs
   // *behind* the artwork: drawn before it, the openings of the artwork reveal the dot matrix and its opaque parts
   // (mesh, frame, screws) cover it, which is how a real backbox shows a display behind its grill. The artwork tells
   // us (see ArtworkHasOpening), there is nothing to set. It applies where it can be seen through, i.e. when the
   // window is composited (the host display settings switch, ctx->isLayered) and our transparent parts shine
   // through: opaque, the artwork would simply hide the display, so the shipped order (the display on top) is kept
   const bool dmdBehindArtwork = TransparencyActive(ctx);
   if (dmdBehindArtwork)
      RenderDisplays(ctx, server, 0, backImage, true, true);

   // Draw background
   B2SImage& onImage = m_b2s->m_backglassOnImage;
   {
      const float prev = onImage.m_romProbe;
      onImage.m_romUpdater();
      if (server != nullptr && prev >= 0.f && onImage.m_romProbe != prev)
         onImage.m_romStamp = server->NextStamp();
   }
   // The lit background is also driven by script writes on its lamp channel (reference MyB2SSetData):
   // the most recent write between script and ROM wins, RomInverted is never applied to this channel
   uint64_t onLampStamp = 0;
   float onLampState = 0.f;
   if (server != nullptr && onImage.m_romIdType == B2SRomIDType::Lamp && onImage.m_romId > 0 && server->GetScriptedLampState(onImage.m_romId, onLampState, &onLampStamp)
      && onLampStamp > onImage.m_romStamp)
      onImage.m_brightness = (onLampState != 0.f) ? 1.f : 0.f;
   else if (onImage.m_romProbe >= 0.f)
      onImage.m_brightness = onImage.m_romProbe;

   if (onImage.m_image == nullptr || onImage.m_brightness < 1.f)
   {
      // The unlit variant is the OffImage when the file provides one (the reference's DarkImage)
      const B2SImage& darkImage = m_b2s->m_backglassOffImage.m_image ? m_b2s->m_backglassOffImage : m_b2s->m_backglassImage;
      if (darkImage.m_image)
      {
         const VPXTextureInfo* texInfo = GetTextureInfo(darkImage.m_image);
         ctx->DrawImage(ctx, darkImage.m_image, 1.f, 1.f, 1.f, 1.f, 0.f, m_grillCut, static_cast<float>(texInfo->width), static_cast<float>(texInfo->height) - m_grillCut, 0.f, 0.f,
            0.f, // No rotation
            0.f, 0.f, static_cast<float>(texInfo->width), static_cast<float>(texInfo->height) - m_grillCut);
      }
   }
   if (onImage.m_image)
   {
      const VPXTextureInfo* texInfo = GetTextureInfo(onImage.m_image);
      ctx->DrawImage(ctx, onImage.m_image, 1.f, 1.f, 1.f, onImage.m_brightness, 0.f, m_grillCut, static_cast<float>(texInfo->width), static_cast<float>(texInfo->height) - m_grillCut, 0.f,
         0.f, 0.f, // No rotation
         0.f, 0.f, static_cast<float>(texInfo->width), static_cast<float>(texInfo->height) - m_grillCut);
   }

   // Draw illuminations, scores and DMD overlays
   RenderBulbs(ctx, server, m_b2s->m_backglassIlluminations, elapsed, dualMode);
   RenderScores(ctx, server, m_b2s->m_backglassScores, elapsed);
   RenderDisplays(ctx, server, 0, backImage, false, dmdBehindArtwork); // The displays the artwork does not open over are drawn on top of it

   return true;
}

bool B2SRenderer::RenderScoreView(VPXRenderContext2D* ctx, B2SServer* server)
{
   if (m_b2s->m_dmdImage.m_image == nullptr && m_b2s->m_dmdIlluminations.empty())
      return false;

   // Update to latest settings state
   ctx->srcWidth = m_dmdWidth;
   ctx->srcHeight = m_dmdHeight;

   // Update animations
   auto now = std::chrono::steady_clock::now();
   float elapsed = std::min(1.f, static_cast<float>(static_cast<double>((now - m_lastDmdRenderTick).count()) / 1000000000.0));
   m_lastDmdRenderTick = now;
   DispatchScriptTriggers(server);
   UpdateAnimations(m_b2s->m_dmdAnimations, elapsed, server, ActiveDualMode());
   // Draw background
   if (m_b2s->m_dmdImage.m_image)
      ctx->DrawImage(ctx, m_b2s->m_dmdImage.m_image, 1.f, 1.f, 1.f, 1.f,
         0.f, 0.f, m_dmdWidth, m_dmdHeight,
         0.f, 0.f, 0.f, // No rotation
         0.f, 0.f, m_dmdWidth, m_dmdHeight);

   // Draw illuminations, scores and DMD overlays
   RenderBulbs(ctx, server, m_b2s->m_dmdIlluminations, elapsed, B2SDualMode::Both); // Reference does not dual-filter score view bulbs
   RenderScores(ctx, server, m_b2s->m_dmdScores, elapsed);
   RenderDisplays(ctx, server, 1, m_b2s->m_dmdImage.m_image);

   return true;
}

// Whether the artwork a display is drawn on has an opening over the area of the display, so that the display
// belongs behind it (see RenderBackglass). Sampled from the artwork and cached per (texture, area) pair, the
// artwork of a table not changing while it runs
bool B2SRenderer::ArtworkHasOpening(const VPXTexture artwork, const int x, const int y, const int w, const int h)
{
   for (const ArtworkOpening& cache : m_artworkOpenings)
      if (cache.texture == artwork && cache.x == x && cache.y == y && cache.w == w && cache.h == h)
         return cache.opening;

   bool opening = false;
   const VPXTextureInfo* const info = artwork != nullptr ? GetTextureInfo(artwork) : nullptr;
   if (info != nullptr && info->data != nullptr && info->format == VPXTEXFMT_sRGBA8) // the sole format which carries an alpha channel: an artwork without one has no transparency to open
   {
      const int tx = info->width > 0 ? static_cast<int>(info->width) : 0, ty = info->height > 0 ? static_cast<int>(info->height) : 0;
      const int left = std::clamp(x, 0, tx), top = std::clamp(y, 0, ty);
      const int right = std::clamp(x + w, left, tx), bottom = std::clamp(y + h, top, ty);
      int transparent = 0, samples = 0;
      for (int row = top; row < bottom; row++) {
         const uint8_t* const line = static_cast<const uint8_t*>(info->data) + static_cast<size_t>(row) * info->width * 4;
         for (int col = left; col < right; col++)
            if (line[col * 4 + 3] < 128)
               ++transparent;
         samples += right - left;
      }
      // A few transparent pixels are not an opening (soft edges, a softly matted artwork): the display is behind
      // the artwork where the artwork is essentially absent over the area of the display, a clear majority of it
      opening = samples > 0 && transparent * 4 >= samples;
   }
   if (m_artworkOpenings.size() < 16)
      m_artworkOpenings.push_back(ArtworkOpening { artwork, x, y, w, h, opening });
   return opening;
}

// Renders the <DMD> displays of the document targeted at this view, growing the overlay pool on
// demand (a display presence in the document means enabled). Each display keeps the overlay of its
// document index whatever its target, so that the overlay state (glass texture, uploaded frame,
// bounds search) is not shared between the backglass and score view displays
void B2SRenderer::RenderDisplays(VPXRenderContext2D* ctx, B2SServer* server, int target, VPXTexture backImage, const bool behindArtworkPass, const bool allowBehindArtwork)
{
   vector<B2SDMDDisplay>& displays = server->GetOverlayDoc().displays;
   for (size_t i = 0; i < displays.size(); i++)
   {
      if (displays[i].target != target)
         continue;
      // The displays are drawn in one of the two passes: the ones the artwork of the window opens over are drawn
      // behind it, the others over it (see ArtworkHasOpening, and RenderBackglass for when it applies)
      const bool behind = allowBehindArtwork && ArtworkHasOpening(backImage, displays[i].x, displays[i].y, displays[i].w, displays[i].h);
      if (behind != behindArtworkPass)
         continue;
      while (i >= m_dmdOverlays.size())
         m_dmdOverlays.emplace_back(std::make_unique<DMDOverlay::Renderer>(m_vpxApi, m_resURIResolver));
      m_dmdOverlays[i]->Render(ctx, displays[i], backImage);
   }
}
}
