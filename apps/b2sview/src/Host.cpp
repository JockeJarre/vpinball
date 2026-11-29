// license:GPLv3+

#include "Host.h"
#include "Blitter.h"
#include "TextureHost.h"
#include "Demo.h"

#include "MsgPluginManager.h"
#include "B2SServer.h" // PSC_IMPLEMENT_REFCOUNT based ref counting of the B2S.Server object
#include "plugins/PluginStrings.h"
#include "plugins/ControllerPlugin.h"
#include "plugins/PagedUIPlugin.h"

#include "tinyxml2/tinyxml2.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h> // MultiByteToWideChar for the UTF-8 path helpers
#endif

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <string>

// Statically linked plugin entry points (plugins/b2s/B2SPlugin.cpp exports them for the dynamic
// build, in the static build they are plain functions of the executable)
extern "C" void B2SPluginLoad(const uint32_t sessionId, const MsgPluginAPI* api);
extern "C" void B2SPluginUnload();

namespace B2SView
{

namespace
{
   // The blitter used for rendering, the render context entry points get it back through
   // ctx->rendererData (see Blitter::SetupContext)
   Blitter s_blitter;

   struct HostApis
   {
      LoggingPluginAPI logging {};
      VPXPluginAPI vpx {};
      ScriptablePluginAPI script {};
   };
   HostApis s_api;

   // Script class registry: the plugin declares its classes at load, the host only needs enough of
   // a type library to instantiate B2S.Server (no script engine is embedded in this viewer)
   struct ScriptRegistry
   {
      std::map<std::string, ScriptClassDef*> classes;
      std::map<std::string, ScriptArrayDef*> arrays;
      bool submitted = false;
   };
   ScriptRegistry s_script;

   // Settings registered by the plugins through MsgPluginAPI::RegisterSetting (the host settings
   // handler applies their declared defaults, which also initializes the plugin side storage)
   std::map<std::string, MsgSettingDef*> s_settings;

   std::string s_tablePath; // native narrow path, reported through VPXPluginAPI::GetTableInfo
   std::string s_appPath;   // native narrow path, reported through VPXPluginAPI::GetVpxInfo

   // ---- LoggingPluginAPI ---------------------------------------------------

   void MSGPIAPI LoggingLog(const char* source, const char* func, int line, unsigned int level, const char* message)
   {
      static const char* const levelNames[] = { "DEBUG", "INFO ", "WARN ", "ERROR" };
      const unsigned int lvl = std::min(level, 3u);
      std::ignore = std::fprintf(stderr, "[%s][%s] %s:%d: %s\n", levelNames[lvl], source != nullptr ? source : "?",
         func != nullptr ? func : "?", line, message != nullptr ? message : "");
   }

   // ---- VPXPluginAPI -------------------------------------------------------

   void MSGPIAPI VpxGetVpxInfo(VPXInfo* info)
   {
      if (info == nullptr)
         return;
      info->path = s_appPath.c_str();
      info->prefPath = s_appPath.c_str();
   }

   void MSGPIAPI VpxGetTableInfo(VPXTableInfo* info)
   {
      if (info == nullptr)
         return;
      memset(info, 0, sizeof(VPXTableInfo));
      info->path = s_tablePath.empty() ? nullptr : s_tablePath.c_str();
      info->tableWidth = 2000.f;
      info->tableHeight = 2000.f;
   }

   unsigned int MSGPIAPI VpxPushNotification(const char* msg, const int lengthMs)
   {
      std::ignore = std::fprintf(stderr, "[NOTIF %d ms] %s\n", lengthMs, msg != nullptr ? msg : "");
      return 0;
   }

   unsigned int MSGPIAPI VpxUpdateNotification(const unsigned int handle, const char* msg, const int lengthMs)
   {
      return VpxPushNotification(msg, lengthMs);
   }

   void MSGPIAPI VpxNoop() { }
   void MSGPIAPI VpxSetViewSetup(VPXViewSetupDef* view) { std::ignore = view; }
   void MSGPIAPI VpxSetInputState(VPXInputState* state) { std::ignore = state; }
   void MSGPIAPI VpxDisableStaticPrerendering(const int disable) { std::ignore = disable; }
   void MSGPIAPI VpxGetViewSetup(VPXViewSetupDef* view) { if (view != nullptr) memset(view, 0, sizeof(VPXViewSetupDef)); }
   void MSGPIAPI VpxGetInputState(VPXInputState* state) { if (state != nullptr) memset(state, 0, sizeof(VPXInputState)); }

   double MSGPIAPI VpxGetGameTime()
   {
      static const auto start = std::chrono::steady_clock::now();
      return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
   }

   VPXTexture MSGPIAPI VpxCreateTexture(uint8_t* rawData, int size) { return Tex::Decode(rawData, size); }
   void MSGPIAPI VpxUpdateTexture(VPXTexture* texture, int width, int height, VPXTextureFormat format, const void* image)
   {
      Tex::Update(texture, width, height, format, image);
   }
   VPXTextureInfo* MSGPIAPI VpxGetTextureInfo(VPXTexture texture)
   {
      TextureBlock* const block = Tex::AsBlock(texture);
      return block != nullptr ? &block->info : nullptr;
   }
   void MSGPIAPI VpxDeleteTexture(VPXTexture texture) { Tex::Delete(texture); }
   void MSGPIAPI VpxRunScript(const char* script) { std::ignore = script; }

   // ---- ScriptablePluginAPI ------------------------------------------------

   void MSGPIAPI ScriptRegisterClass(ScriptClassDef* classDef)
   {
      if (classDef != nullptr)
         s_script.classes[classDef->name.name] = classDef;
   }
   void MSGPIAPI ScriptRegisterTypeAlias(const char* name, const char* aliasedType)
   {
      std::ignore = name;
      std::ignore = aliasedType;
   }
   void MSGPIAPI ScriptRegisterArrayType(ScriptArrayDef* type)
   {
      if (type != nullptr)
         s_script.arrays[type->name.name] = type;
   }
   void MSGPIAPI ScriptSubmitTypeLibrary(const unsigned int endpointId)
   {
      std::ignore = endpointId;
      s_script.submitted = true;
   }
   void MSGPIAPI ScriptUnregisterClass(ScriptClassDef* classDef)
   {
      if (classDef != nullptr)
         std::ignore = s_script.classes.erase(classDef->name.name);
   }
   void MSGPIAPI ScriptUnregisterTypeAlias(const char* name) { std::ignore = name; }
   void MSGPIAPI ScriptUnregisterArrayType(ScriptArrayDef* type)
   {
      if (type != nullptr)
         std::ignore = s_script.arrays.erase(type->name.name);
   }
   void MSGPIAPI ScriptOnError(unsigned int type, const char* message)
   {
      std::ignore = std::fprintf(stderr, "[SCRIPT ERROR %u] %s\n", type, message != nullptr ? message : "");
   }
   void MSGPIAPI ScriptSetCOMObjectOverride(const char* classname, const ScriptClassDef* classDef)
   {
      std::ignore = classname;
      std::ignore = classDef;
   }
   ScriptClassDef* MSGPIAPI ScriptGetClassDef(const char* typeName)
   {
      if (typeName == nullptr || !s_script.submitted)
         return nullptr;
      const auto it = s_script.classes.find(typeName);
      return it != s_script.classes.end() ? it->second : nullptr;
   }

   // Host API message handlers (the very same handshake VPX performs with its plugins)
   void MSGPIAPI OnGetLoggingApi(const unsigned int, void*, void* msgData) { *static_cast<const LoggingPluginAPI**>(msgData) = &s_api.logging; }
   void MSGPIAPI OnGetVpxApi(const unsigned int, void*, void* msgData) { *static_cast<const VPXPluginAPI**>(msgData) = &s_api.vpx; }
   void MSGPIAPI OnGetScriptApi(const unsigned int, void*, void* msgData) { *static_cast<const ScriptablePluginAPI**>(msgData) = &s_api.script; }
   void MSGPIAPI OnAuxRendererChanged(const unsigned int, void* userData, void*)
   {
      if (userData != nullptr)
         static_cast<Host*>(userData)->InvalidateRenderers();
   }

   void ReleaseScriptString(struct ScriptString*) { }

   ScriptVariant MakeStringArg(const char* value)
   {
      ScriptVariant v {};
      v.vString.Release = &ReleaseScriptString;
      v.vString.string = const_cast<char*>(value != nullptr ? value : "");
      return v;
   }

   int FindMember(const ScriptClassDef* def, const char* name, const unsigned int nArgs)
   {
      if (def == nullptr)
         return -1;
      for (unsigned int i = 0; i < def->nMembers; i++)
         if (strcmp(def->members[i].name.name, name) == 0 && def->members[i].nArgs == nArgs)
            return static_cast<int>(i);
      return -1;
   }
}

void LogToConsole(const char* source, const char* func, int line, unsigned int level, const char* message)
{
   LoggingLog(source, func, line, level, message);
}

Blitter& GetBlitter() { return s_blitter; }

///////////////////////////////////////////////////////////////////////////////
// ServerBridge
//

bool ServerBridge::Has(const char* name, const unsigned int nArgs) const
{
   return m_object != nullptr && m_classDef != nullptr && FindMember(m_classDef, name, nArgs) >= 0;
}

void ServerBridge::Call(const char* name, const unsigned int nArgs, ScriptVariant* args, ScriptVariant* ret) const
{
   if (!Has(name, nArgs))
   {
      std::ignore = std::fprintf(stderr, "b2sview: B2S.Server has no '%s' member with %u argument(s)\n", name, nArgs);
      return;
   }
   const int index = FindMember(m_classDef, name, nArgs);
   m_classDef->members[index].Call(m_object, index, args, ret);
}

void ServerBridge::Call(const char* name, const int value) const
{
   ScriptVariant arg[1];
   arg[0].vInt = value;
   Call(name, 1, arg);
}

void ServerBridge::Call(const char* name, const char* value) const
{
   ScriptVariant arg[1];
   arg[0] = MakeStringArg(value);
   Call(name, 1, arg);
}

void ServerBridge::Call(const char* name, const int a, const int b) const
{
   ScriptVariant arg[2];
   arg[0].vInt = a;
   arg[1].vInt = b;
   Call(name, 2, arg);
}

void ServerBridge::Call(const char* name, const char* a, const int b) const
{
   ScriptVariant arg[2];
   arg[0] = MakeStringArg(a);
   arg[1].vInt = b;
   Call(name, 2, arg);
}

int ServerBridge::CallR(const char* name, const char* argValue) const
{
   if (!Has(name, 1))
      return 0;
   ScriptVariant arg[1], ret {};
   arg[0] = MakeStringArg(argValue);
   Call(name, 1, arg, &ret);
   return ret.vInt;
}

///////////////////////////////////////////////////////////////////////////////
// Host
//

Host::~Host()
{
   Stop();
}

namespace {
   // UTF-8 string to path, without the deprecated std::filesystem::u8path
   std::filesystem::path Utf8Path(const std::string& utf8)
   {
#ifdef _WIN32
      const int n = MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), -1, nullptr, 0);
      std::wstring w(static_cast<size_t>(std::max(0, n - 1)), L'\0');
      MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), -1, w.data(), n);
      return std::filesystem::path(w);
#else
      return std::filesystem::path(utf8);
#endif
   }
}

bool Host::Start()
{
   const std::filesystem::path b2sPath = Utf8Path(m_options.b2sPath);
   std::error_code ec;
   if (!std::filesystem::exists(b2sPath, ec))
   {
      std::cerr << "b2sview: backglass file not found: " << m_options.b2sPath << '\n';
      return false;
   }
   m_b2sPath = PluginStrings::PathToUTF8(b2sPath);
   s_tablePath = b2sPath.string(); // native narrow, as documented by VPXPluginAPI::GetTableInfo
   s_appPath = std::filesystem::current_path(ec).string();

   m_pluginManager = new MsgPI::MsgPluginManager();
   m_pluginManager->UpdateAPIThread();
   const MsgPluginAPI& msgApi = m_pluginManager->GetMsgAPI();
   m_msgApi = &msgApi;

   // Settings: no persistence in this viewer, the handler applies the plugin declared defaults
   // (which also initializes the plugin side setting storage, see the MSGPI_*_VAL_SETTING helpers)
   m_pluginManager->SetSettingsHandler(
      [](const std::string& pluginId, MsgPI::MsgPluginManager::SettingAction action, MsgSettingDef* settingDef)
      {
         if (action != MsgPI::MsgPluginManager::SettingAction::Load || settingDef == nullptr)
            return;
         s_settings[pluginId + '/' + (settingDef->propId != nullptr ? settingDef->propId : "?")] = settingDef;
         switch (settingDef->type)
         {
         case MSGPI_SETTING_TYPE_FLOAT:  if (settingDef->floatDef.Set != nullptr) settingDef->floatDef.Set(settingDef->floatDef.defVal); break;
         case MSGPI_SETTING_TYPE_INT:    if (settingDef->intDef.Set != nullptr) settingDef->intDef.Set(settingDef->intDef.defVal); break;
         case MSGPI_SETTING_TYPE_BOOL:   if (settingDef->boolDef.Set != nullptr) settingDef->boolDef.Set(settingDef->boolDef.defVal); break;
         case MSGPI_SETTING_TYPE_STRING:
         case MSGPI_SETTING_TYPE_FOLDER:
         case MSGPI_SETTING_TYPE_FILE:   if (settingDef->stringDef.Set != nullptr) settingDef->stringDef.Set(settingDef->stringDef.defVal != nullptr ? settingDef->stringDef.defVal : ""); break;
         default: break;
         }
      });

   // The host registers itself as a plugin endpoint to provide its APIs (as the VPX core does)
   auto hostPlugin = m_pluginManager->RegisterPlugin("b2sview", "b2sview", "Standalone B2S backglass viewer", "vpinball", "1.0", "",
      [](const uint32_t, const MsgPluginAPI*) { }, []() { });
   hostPlugin->Load(&msgApi);
   m_hostEndpoint = hostPlugin->m_endpointId;

   // Host API dispatch tables
   s_api.logging.version = 1;
   s_api.logging.Log = &LoggingLog;

   s_api.vpx = VPXPluginAPI { };
   s_api.vpx.version = 1;
   s_api.vpx.GetVpxInfo = &VpxGetVpxInfo;
   s_api.vpx.GetTableInfo = &VpxGetTableInfo;
   s_api.vpx.PushNotification = &VpxPushNotification;
   s_api.vpx.UpdateNotification = &VpxUpdateNotification;
   s_api.vpx.DisableStaticPrerendering = &VpxDisableStaticPrerendering;
   s_api.vpx.GetActiveViewSetup = &VpxGetViewSetup;
   s_api.vpx.SetActiveViewSetup = &VpxSetViewSetup;
   s_api.vpx.GetInputState = &VpxGetInputState;
   s_api.vpx.SetInputState = &VpxSetInputState;
   s_api.vpx.GetGameTime = &VpxGetGameTime;
   s_api.vpx.CreateTexture = &VpxCreateTexture;
   s_api.vpx.UpdateTexture = &VpxUpdateTexture;
   s_api.vpx.GetTextureInfo = &VpxGetTextureInfo;
   s_api.vpx.DeleteTexture = &VpxDeleteTexture;
   s_api.vpx.RunScript = &VpxRunScript;

   s_api.script = ScriptablePluginAPI { };
   s_api.script.version = 1;
   s_api.script.RegisterScriptClass = &ScriptRegisterClass;
   s_api.script.RegisterScriptTypeAlias = &ScriptRegisterTypeAlias;
   s_api.script.RegisterScriptArrayType = &ScriptRegisterArrayType;
   s_api.script.SubmitTypeLibrary = &ScriptSubmitTypeLibrary;
   s_api.script.UnregisterScriptClass = &ScriptUnregisterClass;
   s_api.script.UnregisterScriptTypeAlias = &ScriptUnregisterTypeAlias;
   s_api.script.UnregisterScriptArrayType = &ScriptUnregisterArrayType;
   s_api.script.OnError = &ScriptOnError;
   s_api.script.SetCOMObjectOverride = &ScriptSetCOMObjectOverride;
   s_api.script.GetClassDef = &ScriptGetClassDef;

   const unsigned int getLoggingId = msgApi.GetMsgID(LOGPI_NAMESPACE, LOGPI_MSG_GET_API);
   const unsigned int getVpxId = msgApi.GetMsgID(VPXPI_NAMESPACE, VPXPI_MSG_GET_API);
   const unsigned int getScriptId = msgApi.GetMsgID(SCRIPTPI_NAMESPACE, SCRIPTPI_MSG_GET_API);
   msgApi.SubscribeMsg(m_hostEndpoint, getLoggingId, &OnGetLoggingApi, nullptr);
   msgApi.SubscribeMsg(m_hostEndpoint, getVpxId, &OnGetVpxApi, nullptr);
   msgApi.SubscribeMsg(m_hostEndpoint, getScriptId, &OnGetScriptApi, nullptr);
   // The PagedUI API is deliberately not provided: the plugin tolerates a null API pointer and its
   // editing sheets are an authoring feature of the in game UI

   // Load the statically linked B2S plugin
   auto b2sPlugin = m_pluginManager->RegisterPlugin("B2S", "B2S", "B2S renderer (Backglass Second Screen)", "Adapted from B2S COM component", "1.0", "",
      &B2SPluginLoad, &B2SPluginUnload);
   b2sPlugin->Load(&msgApi);
   m_endpointId = b2sPlugin->m_endpointId;

   // Instantiate the B2S.Server script object: the plugin only creates it through its script class
   // factory (the COM 'B2S.Server' override used by table scripts in VPX)
   ScriptClassDef* serverDef = ScriptGetClassDef("B2S_Server");
   if (serverDef == nullptr || serverDef->CreateObject == nullptr)
   {
      std::cerr << "b2sview: the B2S plugin did not register its B2S.Server class\n";
      return false;
   }
   void* object = serverDef->CreateObject();
   if (object == nullptr)
   {
      std::cerr << "b2sview: failed to create the B2S.Server object\n";
      return false;
   }
   m_server = ServerBridge(object, serverDef);

   // Point the server at the requested document: the plugin looks up '<TableName>.directb2s' in
   // the working directory, then '<folder name>.directb2s' (file layout folders)
   const std::filesystem::path dir = b2sPath.parent_path();
   const std::string stem = PluginStrings::PathToUTF8(b2sPath.stem());
   const std::string dirUtf8 = PluginStrings::PathToUTF8(dir.empty() ? std::filesystem::path(".") : dir);
   m_server.Call("SetPath", dirUtf8.c_str());
   m_server.Call("TableName", stem.c_str());
   m_server.Call("LaunchBackglass", 1);
   m_server.Call("B2SName", stem.c_str());

   ApplyRendererSettings();
   ScanAnimationNames();

   // Discover the ancillary renderers implemented by the plugin
   m_getAuxRendererId = msgApi.GetMsgID(VPXPI_NAMESPACE, VPXPI_MSG_GET_AUX_RENDERER);
   m_auxRendererChgId = msgApi.GetMsgID(VPXPI_NAMESPACE, VPXPI_EVT_AUX_RENDERER_CHG);
   msgApi.SubscribeMsg(m_hostEndpoint, m_auxRendererChgId, &OnAuxRendererChanged, this);
   m_getLoggingMsgId = getLoggingId;
   m_getVpxMsgId = getVpxId;
   m_getScriptMsgId = getScriptId;

   m_started = true;
   std::cout << "b2sview: loaded '" << stem << "' from " << dirUtf8 << " (" << m_animationNames.size() << " animations found)\n";
   return true;
}

void Host::ApplyRendererSettings()
{
   // The renderer settings are plugin MsgPlugin settings (ShowGrill, DualMode,
   // UpgradedSegmentRendering, KeepAspectRatio) registered at load: write the command line values
   // through their storage, exactly like the VPX in game UI settings page does.
   const std::string plugin = "B2S/";
   const auto apply = [&plugin](const char* propId, const int value)
   {
      const auto it = s_settings.find(plugin + propId);
      if (it != s_settings.end() && it->second->boolDef.Set != nullptr)
         it->second->boolDef.Set(value);
      else
         std::ignore = std::fprintf(stderr, "b2sview: setting '%s' not found\n", propId);
   };
   apply("ShowGrill", m_options.showGrill ? 1 : 0);
   apply("UpgradedSegmentRendering", m_options.upgradedSegRendering ? 1 : 0);
   apply("KeepAspectRatio", m_options.keepAspectRatio ? 1 : 0);
}

void Host::ScanAnimationNames()
{
   // The demo plays the animations declared by the document (same XML the plugin data model reads)
   std::ifstream file(Utf8Path(m_b2sPath), std::ios::binary);
   if (!file)
      return;
   const std::string buffer((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
   tinyxml2::XMLDocument doc;
   if (doc.Parse(buffer.c_str(), buffer.size()) != tinyxml2::XML_SUCCESS)
      return;
   std::vector<std::string> names;
   for (const tinyxml2::XMLElement* animations = doc.FirstChildElement("DirectB2SData"); animations != nullptr; animations = animations->NextSiblingElement("DirectB2SData"))
   {
      for (const tinyxml2::XMLElement* node = animations->FirstChildElement("Animations"); node != nullptr; node = node->NextSiblingElement("Animations"))
         for (const tinyxml2::XMLElement* animation = node->FirstChildElement("Animation"); animation != nullptr; animation = animation->NextSiblingElement("Animation"))
            if (const char* name = animation->Attribute("Name"); name != nullptr && *name != '\0')
               names.emplace_back(name);
   }
   std::sort(names.begin(), names.end());
   names.erase(std::unique(names.begin(), names.end()), names.end());
   m_animationNames = std::move(names);
}

void Host::RefreshRenderers()
{
   if (!m_renderersDirty)
      return;
   m_renderersDirty = false;
   m_renderers.clear();
   std::vector<AncillaryRendererDef> entries(8);
   GetAncillaryRendererMsg msg { };
   msg.window = VPXWindowId::VPXWINDOW_Backglass;
   msg.maxEntryCount = static_cast<unsigned int>(entries.size());
   msg.count = 0;
   msg.entries = entries.data();
   m_msgApi->BroadcastMsg(m_endpointId, m_getAuxRendererId, &msg);
   for (unsigned int i = 0; i < msg.count && i < msg.maxEntryCount; i++)
      m_renderers.push_back(entries[i]);
}

int Host::RenderFrame(Blitter& blitter, const float dt)
{
   if (!m_started)
      return 0;

   m_pluginManager->ProcessAsyncCallbacks();
   RefreshRenderers();

   if (m_options.demo)
      DemoUpdate(*this, dt);

   blitter.Clear(0.f, 0.f, 0.f);

   VPXRenderContext2D ctx;
   blitter.SetupContext(ctx, VPXWindowId::VPXWINDOW_Backglass, static_cast<float>(blitter.GetWidth()), static_cast<float>(blitter.GetHeight()));

   m_lastRenderedCount = 0;
   for (const AncillaryRendererDef& renderer : m_renderers)
   {
      if (renderer.Render == nullptr)
         continue;
      VPXRenderContext2D rendererCtx = ctx;
      const int rc = renderer.Render(&rendererCtx, renderer.context);
      if (getenv("B2SVIEW_DEBUG_RENDER") != nullptr)
         std::ignore = std::fprintf(stderr, "b2sview: render %s -> rc=%d src=%.0fx%.0f out=%.0fx%.0f\n", renderer.name, rc, rendererCtx.srcWidth, rendererCtx.srcHeight, rendererCtx.outWidth, rendererCtx.outHeight);
      if (rc != 0) // the ancillary renderer returns true when it drew something
      {
         m_lastRenderedCount++;
         // The renderer reports the artwork extent through the context, the window layer uses it
         // to derive the window size when the caller requested an automatic size
         if (rendererCtx.srcWidth > 0.f && rendererCtx.srcHeight > 0.f)
         {
            blitter.m_lastSrcWidth = rendererCtx.srcWidth;
            blitter.m_lastSrcHeight = rendererCtx.srcHeight;
         }
      }
   }

   m_pluginManager->ProcessAsyncCallbacks();
   return m_lastRenderedCount;
}

void Host::Stop()
{
   if (!m_started)
      return;
   m_started = false;

   const MsgPluginAPI& msgApi = m_pluginManager->GetMsgAPI();
   if (m_server.GetServerObject() != nullptr)
   {
      // Release the reference given by the class factory (plain non virtual ref counting, the
      // object deletes itself on the last release, see PSC_IMPLEMENT_REFCOUNT)
      static_cast<B2S::B2SServer*>(m_server.GetServerObject())->Release();
      m_pluginManager->ProcessAsyncCallbacks();
      m_server = ServerBridge(nullptr, nullptr);
   }

   msgApi.UnsubscribeMsg(m_auxRendererChgId, &OnAuxRendererChanged, this);
   m_pluginManager->UnloadPlugins(); // B2SPluginUnload: asserts the server was released, stops its file writer thread
   msgApi.UnsubscribeMsg(m_getLoggingMsgId, &OnGetLoggingApi, nullptr);
   msgApi.UnsubscribeMsg(m_getVpxMsgId, &OnGetVpxApi, nullptr);
   msgApi.UnsubscribeMsg(m_getScriptMsgId, &OnGetScriptApi, nullptr);
   msgApi.ReleaseMsgID(m_getAuxRendererId);
   msgApi.ReleaseMsgID(m_auxRendererChgId);
   msgApi.ReleaseMsgID(m_getLoggingMsgId);
   msgApi.ReleaseMsgID(m_getVpxMsgId);
   msgApi.ReleaseMsgID(m_getScriptMsgId);

   delete m_pluginManager;
   m_pluginManager = nullptr;
   s_settings.clear();
}

}
