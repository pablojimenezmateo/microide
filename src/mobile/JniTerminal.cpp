#include <jni.h>

#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "mobile/MobileBridge.h"
#include "mobile/Utf16.h"
#include "util/StringUtil.h"

namespace {

MiTerminal* Handle(jlong handle) { return reinterpret_cast<MiTerminal*>(static_cast<std::intptr_t>(handle)); }

std::string Utf8(JNIEnv* env, jstring text) {
  if (text == nullptr) {
    return {};
  }
  std::vector<jchar> units(static_cast<std::size_t>(env->GetStringLength(text)));
  env->GetStringRegion(text, 0, static_cast<jsize>(units.size()), units.data());
  std::string out;
  out.reserve(units.size());
  for (std::size_t index = 0; index < units.size();) {
    microide::util::AppendUtf8(out, microide::mobile::DecodeUtf16(std::span<const jchar>(units), index));
  }
  return out;
}

jstring JavaString(JNIEnv* env, char* utf8) {
  std::vector<jchar> units;
  if (utf8 != nullptr) {
    microide::mobile::ForEachCodepoint(utf8, [&](char32_t codepoint) {
      jchar encoded[2];
      units.insert(units.end(), encoded, encoded + microide::mobile::EncodeUtf16(codepoint, encoded));
    });
  }
  mi_free(utf8);
  return env->NewString(units.data(), static_cast<jsize>(units.size()));
}

}

extern "C" {

JNIEXPORT jlong JNICALL Java_dev_pjimenez_microide_bridge_TerminalNative_openRecording(JNIEnv* env, jclass,
                                                                                    jstring recording, jstring shell,
                                                                                    jstring after, jint rows,
                                                                                    jint columns,
                                                                                    jint prefetch_lines) {
  const std::string recording_path = Utf8(env, recording);
  const std::string shell_path = Utf8(env, shell);
  const std::string after_command = Utf8(env, after);
  return static_cast<jlong>(reinterpret_cast<std::intptr_t>(mi_terminal_open_recording(
      recording_path.c_str(), shell_path.c_str(), after_command.c_str(), rows, columns, prefetch_lines)));
}

JNIEXPORT jlong JNICALL Java_dev_pjimenez_microide_bridge_TerminalNative_attach(JNIEnv*, jclass, jlong link,
                                                                              jlong terminal, jint rows,
                                                                              jint columns) {
  return static_cast<jlong>(reinterpret_cast<std::intptr_t>(
      mi_terminal_attach(reinterpret_cast<MiLink*>(static_cast<std::intptr_t>(link)), terminal, rows, columns)));
}

JNIEXPORT jlong JNICALL Java_dev_pjimenez_microide_bridge_TerminalNative_start(JNIEnv* env, jclass, jlong link,
                                                                             jstring folder, jstring command,
                                                                             jint rows, jint columns) {
  const std::string folder_text = Utf8(env, folder);
  const std::string command_text = Utf8(env, command);
  return static_cast<jlong>(reinterpret_cast<std::intptr_t>(mi_terminal_start(
      reinterpret_cast<MiLink*>(static_cast<std::intptr_t>(link)), folder_text.c_str(), command_text.c_str(), rows,
      columns)));
}

JNIEXPORT jboolean JNICALL Java_dev_pjimenez_microide_bridge_TerminalNative_end(JNIEnv*, jclass, jlong handle) {
  return mi_terminal_end(Handle(handle)) != 0 ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT void JNICALL Java_dev_pjimenez_microide_bridge_TerminalNative_close(JNIEnv*, jclass, jlong handle) {
  mi_terminal_close(Handle(handle));
}

JNIEXPORT jint JNICALL Java_dev_pjimenez_microide_bridge_TerminalNative_wakeFd(JNIEnv*, jclass, jlong handle) {
  return mi_terminal_wake_fd(Handle(handle));
}

JNIEXPORT void JNICALL Java_dev_pjimenez_microide_bridge_TerminalNative_setPalette(JNIEnv* env, jclass, jlong handle,
                                                                                jintArray argb) {
  const jsize count = env->GetArrayLength(argb);
  std::vector<jint> colors(static_cast<std::size_t>(count));
  env->GetIntArrayRegion(argb, 0, count, colors.data());
  mi_terminal_set_palette(Handle(handle), reinterpret_cast<const unsigned int*>(colors.data()), colors.size());
}

JNIEXPORT void JNICALL Java_dev_pjimenez_microide_bridge_TerminalNative_resize(JNIEnv*, jclass, jlong handle, jint rows,
                                                                            jint columns) {
  mi_terminal_resize(Handle(handle), rows, columns);
}

JNIEXPORT void JNICALL Java_dev_pjimenez_microide_bridge_TerminalNative_repaint(JNIEnv*, jclass, jlong handle) {
  mi_terminal_repaint(Handle(handle));
}

JNIEXPORT void JNICALL Java_dev_pjimenez_microide_bridge_TerminalNative_scroll(JNIEnv*, jclass, jlong handle,
                                                                            jint rows) {
  mi_terminal_scroll(Handle(handle), rows);
}

JNIEXPORT jboolean JNICALL Java_dev_pjimenez_microide_bridge_TerminalNative_frame(JNIEnv*, jclass, jlong handle) {
  return mi_terminal_frame(Handle(handle)) != 0 ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jobject JNICALL Java_dev_pjimenez_microide_bridge_TerminalNative_ops(JNIEnv* env, jclass, jlong handle) {
  std::size_t count = 0;
  int* ops = mi_terminal_ops(Handle(handle), &count);
  return env->NewDirectByteBuffer(ops, static_cast<jlong>(count * sizeof(int)));
}

JNIEXPORT jobject JNICALL Java_dev_pjimenez_microide_bridge_TerminalNative_text(JNIEnv* env, jclass, jlong handle) {
  std::size_t count = 0;
  unsigned short* text = mi_terminal_text(Handle(handle), &count);
  return env->NewDirectByteBuffer(text, static_cast<jlong>(count * sizeof(unsigned short)));
}

JNIEXPORT jboolean JNICALL Java_dev_pjimenez_microide_bridge_TerminalNative_key(JNIEnv*, jclass, jlong handle,
                                                                             jint keycode, jint meta_state,
                                                                             jint unicode, jint base) {
  return mi_terminal_key(Handle(handle), keycode, meta_state, unicode, base) != 0 ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT void JNICALL Java_dev_pjimenez_microide_bridge_TerminalNative_commitText(JNIEnv* env, jclass, jlong handle,
                                                                                jstring text) {
  mi_terminal_commit_text(Handle(handle), Utf8(env, text).c_str());
}

JNIEXPORT void JNICALL Java_dev_pjimenez_microide_bridge_TerminalNative_paste(JNIEnv* env, jclass, jlong handle,
                                                                           jstring text) {
  mi_terminal_paste(Handle(handle), Utf8(env, text).c_str());
}

JNIEXPORT void JNICALL Java_dev_pjimenez_microide_bridge_TerminalNative_tapModifier(JNIEnv*, jclass, jlong handle,
                                                                                 jint modifier) {
  mi_terminal_tap_modifier(Handle(handle), modifier);
}

JNIEXPORT void JNICALL Java_dev_pjimenez_microide_bridge_TerminalNative_repeatKey(JNIEnv*, jclass, jlong handle) {
  mi_terminal_repeat_key(Handle(handle));
}

JNIEXPORT jboolean JNICALL Java_dev_pjimenez_microide_bridge_TerminalNative_selectWord(JNIEnv*, jclass, jlong handle,
                                                                                    jint row, jint column) {
  return mi_terminal_select_word(Handle(handle), row, column) != 0 ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT void JNICALL Java_dev_pjimenez_microide_bridge_TerminalNative_extendSelection(JNIEnv*, jclass, jlong handle,
                                                                                     jint row, jint column) {
  mi_terminal_extend_selection(Handle(handle), row, column);
}

JNIEXPORT void JNICALL Java_dev_pjimenez_microide_bridge_TerminalNative_clearSelection(JNIEnv*, jclass,
                                                                                    jlong handle) {
  mi_terminal_clear_selection(Handle(handle));
}

JNIEXPORT jstring JNICALL Java_dev_pjimenez_microide_bridge_TerminalNative_selectionText(JNIEnv* env, jclass,
                                                                                      jlong handle) {
  return JavaString(env, mi_terminal_selection_text(Handle(handle)));
}

JNIEXPORT jstring JNICALL Java_dev_pjimenez_microide_bridge_TerminalNative_linkAt(JNIEnv* env, jclass, jlong handle,
                                                                               jint row, jint column) {
  return JavaString(env, mi_terminal_link_at(Handle(handle), row, column));
}

}
