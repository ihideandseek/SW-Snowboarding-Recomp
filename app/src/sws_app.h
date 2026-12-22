// sws - ReXGlue Recompiled Project
//
// Customize your app by overriding virtual hooks from rex::ReXApp.

#pragma once

#include <rex/rex_app.h>

void BsInstallCrashTrace();   // crash_trace.cpp: symbolized host stack -> logs\crash_*.txt
void SwsCreateMenu(rex::ui::ImGuiDrawer* drawer);   // sws_cheats.cpp: F9 / L3+R3 cheat menu
void SwsConfigureFonts(ImFontAtlas* atlas);         // sws_cheats.cpp: Impact + Segoe UI for the recomp menu
void SwsInstallMenuInputGate();                       // sws_cheats.cpp: after the runtime exists
void SwsGuestExited();                                // sws_cheats.cpp: the game ended itself (its own Quit)
void SwsAutoInit();    // sws_auto.cpp: SWS_AUTOPAD / SWS_AUDIO_DIAG (after logging exists)
void SwsAutoStart();   // sws_auto.cpp: SWS_XMA_DIAG sampler (after the runtime exists)

class SwsApp : public rex::ReXApp {
 public:
  using rex::ReXApp::ReXApp;

  static std::unique_ptr<rex::ui::WindowedApp> Create(
      rex::ui::WindowedAppContext& ctx) {
    return std::unique_ptr<SwsApp>(new SwsApp(ctx, "sws",
        PPCImageConfig));
  }

  // Override virtual hooks for customization:
  void OnPostInitLogging() override { BsInstallCrashTrace(); SwsAutoInit(); }
  // void OnPreSetup(rex::RuntimeConfig& config) override {}
  // void OnLoadXexImage(std::string& xex_image) override {}
  // void OnPostLoadXexImage() override {}
  void OnPostSetup() override { SwsInstallMenuInputGate(); SwsAutoStart(); }
  void OnCreateDialogs(rex::ui::ImGuiDrawer* drawer) override { SwsCreateMenu(drawer); }
  void OnGuestThreadExit(rex::system::XThread* thread) override { (void)thread; SwsGuestExited(); }
  void OnConfigureFonts(ImFontAtlas* atlas) override { SwsConfigureFonts(atlas); }
  // std::unique_ptr<rex::ui::ImGuiDialog> CreateAchievementsOverlay() override;
  // std::unique_ptr<rex::ui::AchievementNotificationDialog>
  // CreateAchievementNotificationDialog() override;
  // void OnShutdown() override {}
  // void OnConfigurePaths(rex::PathConfig& paths) override {}
};

