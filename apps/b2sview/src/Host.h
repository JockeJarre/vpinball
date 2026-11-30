// license:GPLv3+
//
// b2sview: a small standalone host for the B2S plugin (design option A: tiny host, plugin
// statically linked, no VPX engine).
//
// The B2S plugin (plugins/b2s) is driven through the very same plugin APIs it uses inside VPX:
//
//  - MsgPluginAPI     : provided by the stock MsgPluginManager (plugins/plugins). Its settings
//                       handler applies the plugin declared defaults (no persistence).
//  - LoggingPluginAPI : console logging.
//  - VPXPluginAPI     : texture decoding (stb_image) into CPU texture blocks, table info.
//  - ScriptablePluginAPI : a registry of the plugin declared script classes, used to instantiate
//                       the B2S.Server script object (no script engine is embedded).
//  - PagedUIPluginAPI : not provided (the plugin tolerates a null API, its sheets are an
//                       authoring feature of the in game UI).
//  - VPXRenderContext2D: implemented by the CPU blitter (Blitter.h).
//
// All plugin calls (load, render, script API calls) run on the thread which called Start(), the
// MsgPluginAPI being single threaded by contract.

#pragma once

#include <string>
#include <vector>

#include "plugins/MsgPlugin.h"
#include "plugins/VPXPlugin.h"
#include "plugins/ScriptablePlugin.h"
#include "plugins/LoggingPlugin.h"

namespace MsgPI { class MsgPluginManager; }

namespace B2SView
{

class Blitter;

struct Options
{
   std::string b2sPath;       // .directb2s file to display
   int width = 0;             // window width, 0: derived from the backglass aspect ratio
   int height = 0;            // window height, 0: derived from the backglass aspect ratio
   int screenIndex = 0;       // monitor index (0 = primary, Windows only)
   bool demo = true;          // drive lamps/scores/animations from the built in demo
   bool keepAspectRatio = false;
   bool showGrill = true; // the plugin ShowGrill default: the grill band of the artwork is shown
   bool upgradedSegRendering = true;
   bool headless = false;     // no window, write PNG dumps
   int headlessFrames = 60;   // number of dumped frames
   double headlessFps = 60.;  // virtual frame pacing of the dumped frames
   std::string outDir = "b2sview-out";
   int exitAfterS = 0;        // windowed: close after N seconds (0 = run until the window is closed)
};

// Bridge exposing the B2S.Server script object members to the host (the plugin only creates the
// server through its script class factory, the same entry points a table script uses in VPX)
class ServerBridge final
{
public:
   ServerBridge(void* object, ScriptClassDef* classDef) : m_object(object), m_classDef(classDef) { }

   bool HasObject() const { return m_object != nullptr && m_classDef != nullptr; }
   void* GetServerObject() const { return m_object; }
   bool Has(const char* name, unsigned int nArgs) const;
   void Call(const char* name, unsigned int nArgs, ScriptVariant* args, ScriptVariant* ret = nullptr) const;
   void Call(const char* name, int value) const;
   void Call(const char* name, const char* value) const;
   void Call(const char* name, int a, int b) const;
   void Call(const char* name, const char* a, int b) const;
   int CallR(const char* name, const char* arg) const; // int returning, one string argument

   void* GetObject() const { return m_object; }
   const ScriptClassDef* GetClassDef() const { return m_classDef; }

private:
   void* m_object;
   ScriptClassDef* m_classDef;
};

class Host final
{
public:
   explicit Host(const Options& options) : m_options(options) { }
   ~Host();

   Host(const Host&) = delete;
   Host& operator=(const Host&) = delete;

   // Register & load the statically linked B2S plugin, create the B2S.Server object and point it
   // at the requested .directb2s file. Returns false when the plugin or the file cannot be used.
   bool Start();

   // One frame: service the plugin timers, refresh the ancillary renderer list, run the demo, then
   // render into the given framebuffer (RGBA8, top left origin). dt is the frame duration in
   // seconds (the demo consumes it). Returns the number of renderers which drew something.
   int RenderFrame(Blitter& blitter, float dt);
   int GetLastRenderedCount() const { return m_lastRenderedCount; }

   // Release the script object, unload the plugin (stops its document file writer thread)
   void Stop();

   const Options& GetOptions() const { return m_options; }
   ServerBridge& GetServer() { return m_server; }
   void InvalidateRenderers() { m_renderersDirty = true; }
   std::string GetB2sPath() const { return m_b2sPath; } // UTF-8
   const std::vector<std::string>& GetAnimationNames() const { return m_animationNames; }
   const MsgPluginAPI* GetMsgApi() const { return m_msgApi; }

private:
   void RefreshRenderers();
   void ApplyRendererSettings();
   void ScanAnimationNames();

   Options m_options;
   MsgPI::MsgPluginManager* m_pluginManager = nullptr;
   const MsgPluginAPI* m_msgApi = nullptr;
   uint32_t m_endpointId = 0;
   uint32_t m_hostEndpoint = 0;
   unsigned int m_getAuxRendererId = 0, m_auxRendererChgId = 0;
   unsigned int m_getLoggingMsgId = 0, m_getVpxMsgId = 0, m_getScriptMsgId = 0;
   std::string m_b2sPath;      // UTF-8 path of the displayed document
   std::string m_tablePath;    // native narrow path, reported through VPXPluginAPI::GetTableInfo
   std::vector<AncillaryRendererDef> m_renderers;
   bool m_renderersDirty = true;
   ServerBridge m_server { nullptr, nullptr };
   std::vector<std::string> m_animationNames;
   bool m_started = false;
   int m_lastRenderedCount = 0;
};

// The windowing layer (Window.h) renders through this: it is owned by the host translation unit
Blitter& GetBlitter();

// Console logging entry point (LoggingPluginAPI::Log)
void LogToConsole(const char* source, const char* func, int line, unsigned int level, const char* message);

}
