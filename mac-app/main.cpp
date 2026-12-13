// Windowed macOS host for the same translated code, for testing without a phone.

#include <objc/message.h>
#include <objc/runtime.h>

#include <cstdint>

#include <rex/app/title_app.h>

#include "generated/default/spiderman3_init.h"
#include "renderer_options.h"

void StartInputScript();  // input_script.cpp

// macOS slows the timers of an app whose window is covered (App Nap): the game's sound mixer, which
// sleeps 1 ms between looks at the play position, then woke every 11 ms and fell behind. Tests run
// with the window behind others, so this asks for NSActivityUserInitiated | LatencyCritical.
static void PreventAppNap() {
  const auto cls = [](const char* name) { return reinterpret_cast<id>(objc_getClass(name)); };
  const id info = reinterpret_cast<id (*)(id, SEL)>(objc_msgSend)(
      cls("NSProcessInfo"), sel_registerName("processInfo"));
  const id reason = reinterpret_cast<id (*)(id, SEL, const char*)>(objc_msgSend)(
      cls("NSString"), sel_registerName("stringWithUTF8String:"), "game running");
  const id activity = reinterpret_cast<id (*)(id, SEL, uint64_t, id)>(objc_msgSend)(
      info, sel_registerName("beginActivityWithOptions:reason:"), 0xFF00FFFFFFULL, reason);
  reinterpret_cast<id (*)(id, SEL)>(objc_msgSend)(activity, sel_registerName("retain"));
}

class Spiderman3App : public rex::app::TitleApp {
 public:
  Spiderman3App() : TitleApp("spiderman3", kPPCImageConfig) {
    // SPIDERMAN3_BACKGROUND_SHADERS=1 or 0 stands for the switch in the iOS app's settings.
    const char* background = std::getenv("SPIDERMAN3_BACKGROUND_SHADERS");
    spiderman3::ConfigureShaders(background ? *background == '1' : spiderman3::kBackgroundByDefault);
  }

 protected:
  rex::Result<void> OnTitleLaunch(rex::kernel::TitleRuntime& title) override {
    PreventAppNap();
    StartInputScript();
    return TitleApp::OnTitleLaunch(title);
  }
};

REX_TITLE_APP(Spiderman3App)
