// The menu's installer (odin.recomp.Installer), a library of its own: it runs before the game's library is built.
#include <android/log.h>
#include <jni.h>

#include <filesystem>
#include <string>

#include "content_state.h"
#include "dlc.h"
#include "game_files.h"
#include "install_ownership.h"
#include "shader_package.h"

namespace {

std::string Text(JNIEnv* env, jstring text) {
  const char* chars = env->GetStringUTFChars(text, nullptr);
  std::string copy = chars ? chars : "";
  env->ReleaseStringUTFChars(text, chars);
  return copy;
}

// Installer.OK and the rest: the few outcomes the menu tells apart.
enum Outcome : jint { kDone, kCancelled, kWrongFile, kWrongVersion, kDamaged, kNoSpace, kFailed };

Outcome OutcomeOf(crackdown::InstallStatus status) {
  using Status = crackdown::InstallStatus;
  switch (status) {
    case Status::kOk: return kDone;
    case Status::kCancelled: return kCancelled;
    case Status::kNotAnInstallSource: return kWrongFile;
    case Status::kWrongVersion: return kWrongVersion;
    case Status::kIncomplete: return kDamaged;
    case Status::kNoSpace: return kNoSpace;
    default: return kFailed;
  }
}

Outcome OutcomeOf(crackdown::ContentStatus status) {
  using Status = crackdown::ContentStatus;
  switch (status) {
    case Status::kOk: return kDone;
    case Status::kCancelled: return kCancelled;
    case Status::kNotPackage:
    case Status::kWrongTitle:
    case Status::kWrongMedia:
    case Status::kNotDlcPackage:
    case Status::kUnsupportedDlc:
    case Status::kUnsupportedPackage:
    case Status::kTitleUpdateRequired:
    case Status::kWrongPackage: return kWrongFile;
    case Status::kDamagedPackage: return kDamaged;
    case Status::kNoSpace: return kNoSpace;
    default: return kFailed;
  }
}

void LogOutcome(const char* what, Outcome outcome, const std::string& detail) {
  __android_log_print(outcome == kDone ? ANDROID_LOG_INFO : ANDROID_LOG_WARN, "Crackdown", "%s: %d %s", what, outcome,
                      detail.c_str());
}

// Installer.Progress.at(done, total) answers whether to go on.
crackdown::InstallHooks HooksFor(JNIEnv* env, jobject progress) {
  jmethodID at = env->GetMethodID(env->GetObjectClass(progress), "at", "(JJ)Z");
  return {[=](const crackdown::InstallProgress& now) {
    return env->CallBooleanMethod(progress, at, jlong(now.done_bytes), jlong(now.total_bytes)) == JNI_TRUE;
  }};
}

}  // namespace

#define INSTALLER(result, name) extern "C" JNIEXPORT result JNICALL Java_odin_recomp_Installer_##name

INSTALLER(jint, nativeInstallGame)(JNIEnv* env, jclass, jstring source, jstring game_dir, jobject progress) {
  const std::filesystem::path target = Text(env, game_dir);
  const crackdown::InstallResult result = crackdown::InstallGame(Text(env, source), target, HooksFor(env, progress));
  if (result.ok()) {
    crackdown::WriteOwnershipMarker(target, crackdown::content::kTitleId);
  }
  const Outcome outcome = OutcomeOf(result.status);
  LogOutcome("Game install", outcome, result.detail);
  return outcome;
}

INSTALLER(jint, nativeBuildShaders)(JNIEnv* env, jclass, jstring game_dir, jstring output, jobject progress) {
  std::string error;
  const jmethodID at = env->GetMethodID(env->GetObjectClass(progress), "at", "(JJ)Z");
  const bool done = crackdown::BuildShaderPackage(Text(env, game_dir), Text(env, output), [&](size_t now, size_t total) {
    return env->CallBooleanMethod(progress, at, jlong(now), jlong(total)) == JNI_TRUE;
  }, error);
  const Outcome outcome = done ? kDone : error.empty() ? kCancelled : kFailed;
  LogOutcome("Shader package", outcome, error);
  return outcome;
}

INSTALLER(jint, nativeInstallPack)(JNIEnv* env, jclass, jstring source, jstring user_dir, jobject progress) {
  const crackdown::ContentResult result =
      crackdown::InstallDlc(Text(env, source), Text(env, user_dir), false, HooksFor(env, progress), nullptr, {},
                            crackdown::content::DlcPack::kFourPlay);
  const Outcome outcome = OutcomeOf(result.status);
  LogOutcome("Pack install", outcome, result.detail);
  return outcome;
}

INSTALLER(jint, nativeRemovePack)(JNIEnv* env, jclass, jstring user_dir, jstring game_dir) {
  const crackdown::ContentResult result =
      crackdown::RemoveDlc(Text(env, user_dir), Text(env, game_dir),
                           crackdown::content::IdentityOf(crackdown::content::DlcPack::kFourPlay)->content_id);
  const Outcome outcome = OutcomeOf(result.status);
  LogOutcome("Pack removal", outcome, result.detail);
  return outcome;
}
