#include <fcntl.h>
#include <jni.h>
#include <unistd.h>

#include <cerrno>
#include <string>

#include "platform/FsOps.h"

namespace {

std::string PathOf(JNIEnv* env, jstring text) {
  const char* chars = env->GetStringUTFChars(text, nullptr);
  std::string path(chars != nullptr ? chars : "");
  env->ReleaseStringUTFChars(text, chars);
  return path;
}

jint ErrnoOf(bool succeeded) { return succeeded ? 0 : errno; }

}

extern "C" {

JNIEXPORT jint JNICALL Java_dev_pjimenez_microide_probe_FileCalls_link(JNIEnv* env, jclass, jstring from,
                                                                       jstring to) {
  return ErrnoOf(::linkat(AT_FDCWD, PathOf(env, from).c_str(), AT_FDCWD, PathOf(env, to).c_str(), 0) == 0);
}

JNIEXPORT jint JNICALL Java_dev_pjimenez_microide_probe_FileCalls_exchange(JNIEnv* env, jclass, jstring a,
                                                                           jstring b) {
  errno = 0;
  return ErrnoOf(microide::platform::ExchangePaths(PathOf(env, a), PathOf(env, b)));
}

JNIEXPORT jint JNICALL Java_dev_pjimenez_microide_probe_FileCalls_moveNoOverwrite(JNIEnv* env, jclass,
                                                                                  jstring from, jstring to) {
  errno = 0;
  return ErrnoOf(microide::platform::MovePathNoOverwrite(PathOf(env, from), PathOf(env, to)));
}

}
