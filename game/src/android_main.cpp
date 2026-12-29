#include <SDL3/SDL_events.h>
#include <jni.h>

#include <string>

#include "game_pause.h"
#include "setting_access.h"
#include "settings.h"

// SDLActivity loads libmain.so and calls SDL_main on its own thread; the program's entry point is main (src/main.cpp).
int main(int argc, char** argv);

extern "C" __attribute__((visibility("default"))) int SDL_main(int argc, char** argv);

extern "C" int SDL_main(int argc, char** argv) { return main(argc, argv); }

namespace {

std::string Text(JNIEnv* env, jstring text) {
  const char* chars = env->GetStringUTFChars(text, nullptr);
  std::string copy = chars ? chars : "";
  env->ReleaseStringUTFChars(text, chars);
  return copy;
}

}  // namespace

// The quick menu (odin.recomp.GameActivity).
#define ACTIVITY(result, name) extern "C" JNIEXPORT result JNICALL Java_odin_recomp_GameActivity_##name

ACTIVITY(jboolean, nativeGameRunning)(JNIEnv*, jclass) {
  return crackdown::GameRunning();
}

ACTIVITY(void, nativeSetPaused)(JNIEnv*, jclass, jboolean paused) {
  crackdown::SetGamePaused(crackdown::PauseReason::kMenu, paused);
}

ACTIVITY(jstring, nativeSetting)(JNIEnv* env, jclass, jstring key) {
  return env->NewStringUTF(crackdown::SettingText(Text(env, key)).c_str());
}

ACTIVITY(void, nativeSetSetting)(JNIEnv* env, jclass, jstring key, jstring value) {
  (void)crackdown::SetSettingText(Text(env, key), Text(env, value));
  crackdown::SyncSavedCheats();
}

ACTIVITY(void, nativeQuitGame)(JNIEnv*, jclass) {
  SDL_Event event{};
  event.type = SDL_EVENT_QUIT;
  SDL_PushEvent(&event);
}
