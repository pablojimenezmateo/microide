#include <jni.h>

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "mobile/JniText.h"
#include "mobile/MobileBridge.h"

namespace {

constexpr jint kEncryptMode = 1;
constexpr jint kDecryptMode = 2;
constexpr std::size_t kGcmIvBytes = 12;
constexpr jint kGcmTagBits = 128;

using microide::mobile::Utf8;

MiNotes* NotesHandle(jlong handle) { return reinterpret_cast<MiNotes*>(static_cast<std::intptr_t>(handle)); }

MiLink* LinkHandle(jlong handle) { return reinterpret_cast<MiLink*>(static_cast<std::intptr_t>(handle)); }

MiCancel* CancelHandle(jlong handle) { return reinterpret_cast<MiCancel*>(static_cast<std::intptr_t>(handle)); }

jstring Answer(JNIEnv* env, char* json) {
  if (json == nullptr) {
    return env->NewStringUTF("{\"ok\":false,\"error\":\"out of memory\"}");
  }
  return microide::mobile::JavaString(env, json);
}

struct CipherContext {
  JNIEnv* env = nullptr;
  jobject key = nullptr;
};

bool Failed(JNIEnv* env) {
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    return true;
  }
  return false;
}

template <typename T>
T Checked(JNIEnv* env, T value) {
  return Failed(env) ? T{} : value;
}

jbyteArray ToJava(JNIEnv* env, const unsigned char* data, std::size_t size) {
  jbyteArray array = Checked(env, env->NewByteArray(static_cast<jsize>(size)));
  if (array != nullptr) {
    env->SetByteArrayRegion(array, 0, static_cast<jsize>(size), reinterpret_cast<const jbyte*>(data));
  }
  return array;
}

void WipeJava(JNIEnv* env, jbyteArray array) {
  if (array == nullptr) {
    return;
  }
  const jsize size = env->GetArrayLength(array);
  const std::vector<jbyte> zeros(static_cast<std::size_t>(size), 0);
  env->SetByteArrayRegion(array, 0, size, zeros.data());
}

jmethodID Method(JNIEnv* env, jobject object, const char* name, const char* signature) {
  return Checked(env, env->GetMethodID(env->GetObjectClass(object), name, signature));
}

jobject NewCipher(JNIEnv* env) {
  jclass cipher_class = Checked(env, env->FindClass("javax/crypto/Cipher"));
  jmethodID get_instance =
      cipher_class != nullptr
          ? Checked(env, env->GetStaticMethodID(cipher_class, "getInstance", "(Ljava/lang/String;)Ljavax/crypto/Cipher;"))
          : nullptr;
  jstring transformation = get_instance != nullptr ? Checked(env, env->NewStringUTF("AES/GCM/NoPadding")) : nullptr;
  if (transformation == nullptr) {
    return nullptr;
  }
  return Checked(env, env->CallStaticObjectMethod(cipher_class, get_instance, transformation));
}

jbyteArray Final(JNIEnv* env, jobject cipher, jbyteArray input) {
  jmethodID do_final = input != nullptr ? Method(env, cipher, "doFinal", "([B)[B") : nullptr;
  if (do_final == nullptr) {
    return nullptr;
  }
  return Checked(env, static_cast<jbyteArray>(env->CallObjectMethod(cipher, do_final, input)));
}

int Hand(JNIEnv* env, const std::vector<unsigned char>& prefix, jbyteArray body, unsigned char** output,
         std::size_t* output_size) {
  const jsize body_size = env->GetArrayLength(body);
  *output_size = prefix.size() + static_cast<std::size_t>(body_size);
  *output = static_cast<unsigned char*>(std::malloc(*output_size == 0 ? 1 : *output_size));
  if (*output == nullptr) {
    return -1;
  }
  std::memcpy(*output, prefix.data(), prefix.size());
  env->GetByteArrayRegion(body, 0, body_size, reinterpret_cast<jbyte*>(*output + prefix.size()));
  return 0;
}

int Wrap(void* context, const unsigned char* input, std::size_t input_size, unsigned char** output,
         std::size_t* output_size) {
  auto* cipher_context = static_cast<CipherContext*>(context);
  JNIEnv* env = cipher_context->env;
  jobject cipher = NewCipher(env);
  jmethodID init = cipher != nullptr ? Method(env, cipher, "init", "(ILjava/security/Key;)V") : nullptr;
  if (init == nullptr) {
    return -1;
  }
  env->CallVoidMethod(cipher, init, kEncryptMode, cipher_context->key);
  if (Failed(env)) {
    return -1;
  }
  jbyteArray plain = ToJava(env, input, input_size);
  jbyteArray sealed = Final(env, cipher, plain);
  WipeJava(env, plain);
  jmethodID get_iv = sealed != nullptr ? Method(env, cipher, "getIV", "()[B") : nullptr;
  if (get_iv == nullptr) {
    return -1;
  }
  auto iv = Checked(env, static_cast<jbyteArray>(env->CallObjectMethod(cipher, get_iv)));
  if (iv == nullptr || env->GetArrayLength(iv) != static_cast<jsize>(kGcmIvBytes)) {
    return -1;
  }
  std::vector<unsigned char> iv_bytes(kGcmIvBytes);
  env->GetByteArrayRegion(iv, 0, static_cast<jsize>(kGcmIvBytes), reinterpret_cast<jbyte*>(iv_bytes.data()));
  return Hand(env, iv_bytes, sealed, output, output_size);
}

jobject GcmSpec(JNIEnv* env, const unsigned char* iv_bytes) {
  jclass spec_class = Checked(env, env->FindClass("javax/crypto/spec/GCMParameterSpec"));
  jmethodID spec_init = spec_class != nullptr ? Checked(env, env->GetMethodID(spec_class, "<init>", "(I[B)V")) : nullptr;
  jbyteArray iv = spec_init != nullptr ? ToJava(env, iv_bytes, kGcmIvBytes) : nullptr;
  if (iv == nullptr) {
    return nullptr;
  }
  return Checked(env, env->NewObject(spec_class, spec_init, kGcmTagBits, iv));
}

int Unwrap(void* context, const unsigned char* input, std::size_t input_size, unsigned char** output,
           std::size_t* output_size) {
  auto* cipher_context = static_cast<CipherContext*>(context);
  JNIEnv* env = cipher_context->env;
  if (input_size <= kGcmIvBytes) {
    return -1;
  }
  jobject cipher = NewCipher(env);
  jobject spec = cipher != nullptr ? GcmSpec(env, input) : nullptr;
  jmethodID init =
      spec != nullptr
          ? Method(env, cipher, "init", "(ILjava/security/Key;Ljava/security/spec/AlgorithmParameterSpec;)V")
          : nullptr;
  if (init == nullptr) {
    return -1;
  }
  env->CallVoidMethod(cipher, init, kDecryptMode, cipher_context->key, spec);
  if (Failed(env)) {
    return -1;
  }
  jbyteArray plain = Final(env, cipher, ToJava(env, input + kGcmIvBytes, input_size - kGcmIvBytes));
  if (plain == nullptr) {
    return -1;
  }
  const int handed = Hand(env, {}, plain, output, output_size);
  WipeJava(env, plain);
  return handed;
}

}

extern "C" {

JNIEXPORT jstring JNICALL Java_dev_pjimenez_microide_bridge_NativeBridge_hostsList(JNIEnv* env, jclass,
                                                                                    jstring hosts_path) {
  return Answer(env, mi_hosts_list(Utf8(env, hosts_path)));
}

JNIEXPORT jstring JNICALL Java_dev_pjimenez_microide_bridge_NativeBridge_hostsPut(JNIEnv* env, jclass,
                                                                                   jstring hosts_path, jstring host) {
  return Answer(env, mi_hosts_put(Utf8(env, hosts_path), Utf8(env, host)));
}

JNIEXPORT jstring JNICALL Java_dev_pjimenez_microide_bridge_NativeBridge_hostsRemove(JNIEnv* env, jclass,
                                                                                      jstring hosts_path, jstring id) {
  return Answer(env, mi_hosts_remove(Utf8(env, hosts_path), Utf8(env, id)));
}

JNIEXPORT jstring JNICALL Java_dev_pjimenez_microide_bridge_NativeBridge_hostsPin(JNIEnv* env, jclass,
                                                                                   jstring hosts_path, jstring id,
                                                                                   jstring hop, jstring fingerprint) {
  return Answer(env, mi_hosts_pin(Utf8(env, hosts_path), Utf8(env, id), Utf8(env, hop),
                                  Utf8(env, fingerprint)));
}

JNIEXPORT jstring JNICALL Java_dev_pjimenez_microide_bridge_NativeBridge_hostsForgetKey(JNIEnv* env, jclass,
                                                                                         jstring hosts_path,
                                                                                         jstring id, jstring hop) {
  return Answer(env, mi_hosts_forget_key(Utf8(env, hosts_path), Utf8(env, id), Utf8(env, hop)));
}

JNIEXPORT jstring JNICALL Java_dev_pjimenez_microide_bridge_NativeBridge_keysCreate(JNIEnv* env, jclass,
                                                                                     jstring keys_dir, jstring kind,
                                                                                     jstring keystore_name,
                                                                                     jobject keystore_key) {
  CipherContext context{.env = env, .key = keystore_key};
  return Answer(env, mi_keys_create(Utf8(env, keys_dir), Utf8(env, kind), Utf8(env, keystore_name),
                                    Wrap, &context));
}

JNIEXPORT jstring JNICALL Java_dev_pjimenez_microide_bridge_NativeBridge_keysRewrap(
    JNIEnv* env, jclass, jstring keys_dir, jstring kind, jobject old_key, jstring new_keystore_name, jobject new_key) {
  CipherContext unwrap_context{.env = env, .key = old_key};
  CipherContext wrap_context{.env = env, .key = new_key};
  return Answer(env, mi_keys_rewrap(Utf8(env, keys_dir), Utf8(env, kind), Unwrap, &unwrap_context,
                                    Utf8(env, new_keystore_name), Wrap, &wrap_context));
}

JNIEXPORT jstring JNICALL Java_dev_pjimenez_microide_bridge_NativeBridge_keysForget(JNIEnv* env, jclass,
                                                                                     jstring keys_dir, jstring kind) {
  return Answer(env, mi_keys_forget(Utf8(env, keys_dir), Utf8(env, kind)));
}

JNIEXPORT jstring JNICALL Java_dev_pjimenez_microide_bridge_NativeBridge_keysList(JNIEnv* env, jclass,
                                                                                   jstring keys_dir) {
  return Answer(env, mi_keys_list(Utf8(env, keys_dir)));
}

JNIEXPORT jstring JNICALL Java_dev_pjimenez_microide_bridge_NativeBridge_authorizedKeys(JNIEnv* env, jclass,
                                                                                         jstring keys_dir,
                                                                                         jstring device_name) {
  return Answer(env, mi_authorized_keys(Utf8(env, keys_dir), Utf8(env, device_name)));
}

JNIEXPORT jstring JNICALL Java_dev_pjimenez_microide_bridge_NativeBridge_jumpAuthorizedKeys(
    JNIEnv* env, jclass, jstring hosts_path, jstring keys_dir, jstring id, jstring device_name) {
  return Answer(env, mi_jump_authorized_keys(Utf8(env, hosts_path), Utf8(env, keys_dir), Utf8(env, id),
                                             Utf8(env, device_name)));
}

JNIEXPORT jstring JNICALL Java_dev_pjimenez_microide_bridge_NativeBridge_linkOpen(JNIEnv* env, jclass,
                                                                                   jstring hosts_path, jstring keys_dir,
                                                                                   jstring id, jobject keystore_key,
                                                                                   jlongArray handle) {
  CipherContext context{.env = env, .key = keystore_key};
  MiLink* link = nullptr;
  jstring answer = Answer(env, mi_link_open(Utf8(env, hosts_path), Utf8(env, keys_dir), Utf8(env, id),
                                            Unwrap, &context, &link));
  const jlong opened = static_cast<jlong>(reinterpret_cast<std::intptr_t>(link));
  env->SetLongArrayRegion(handle, 0, 1, &opened);
  return answer;
}

JNIEXPORT void JNICALL Java_dev_pjimenez_microide_bridge_NativeBridge_linkConnect(JNIEnv*, jclass, jlong handle) {
  mi_link_connect(LinkHandle(handle));
}

JNIEXPORT void JNICALL Java_dev_pjimenez_microide_bridge_NativeBridge_linkStop(JNIEnv*, jclass, jlong handle) {
  mi_link_stop(LinkHandle(handle));
}

JNIEXPORT void JNICALL Java_dev_pjimenez_microide_bridge_NativeBridge_linkClose(JNIEnv*, jclass, jlong handle) {
  mi_link_close(LinkHandle(handle));
}

JNIEXPORT jint JNICALL Java_dev_pjimenez_microide_bridge_NativeBridge_linkWakeFd(JNIEnv*, jclass, jlong handle) {
  return mi_link_wake_fd(LinkHandle(handle));
}

JNIEXPORT jstring JNICALL Java_dev_pjimenez_microide_bridge_NativeBridge_linkStatus(JNIEnv* env, jclass,
                                                                                     jlong handle) {
  return Answer(env, mi_link_status(LinkHandle(handle)));
}

JNIEXPORT jstring JNICALL Java_dev_pjimenez_microide_bridge_NativeBridge_linkTerminals(JNIEnv* env, jclass,
                                                                                        jlong handle, jlong cancel) {
  return Answer(env, mi_link_terminals(LinkHandle(handle), CancelHandle(cancel)));
}

JNIEXPORT jstring JNICALL Java_dev_pjimenez_microide_bridge_NativeBridge_linkFolders(JNIEnv* env, jclass,
                                                                                      jlong handle, jlong cancel) {
  return Answer(env, mi_link_folders(LinkHandle(handle), CancelHandle(cancel)));
}

JNIEXPORT jstring JNICALL Java_dev_pjimenez_microide_bridge_NativeBridge_keyCheck(JNIEnv* env, jclass,
                                                                                   jstring hosts_path, jstring keys_dir,
                                                                                   jstring id, jstring kind,
                                                                                   jobject keystore_key, jlong cancel) {
  CipherContext context{.env = env, .key = keystore_key};
  return Answer(env, mi_key_check(Utf8(env, hosts_path), Utf8(env, keys_dir), Utf8(env, id),
                                  Utf8(env, kind), Unwrap, &context, CancelHandle(cancel)));
}

JNIEXPORT jlong JNICALL Java_dev_pjimenez_microide_bridge_NativeBridge_cancelNew(JNIEnv*, jclass) {
  return static_cast<jlong>(reinterpret_cast<std::intptr_t>(mi_cancel_new()));
}

JNIEXPORT void JNICALL Java_dev_pjimenez_microide_bridge_NativeBridge_cancel(JNIEnv*, jclass, jlong handle) {
  mi_cancel(CancelHandle(handle));
}

JNIEXPORT void JNICALL Java_dev_pjimenez_microide_bridge_NativeBridge_cancelFree(JNIEnv*, jclass, jlong handle) {
  mi_cancel_free(CancelHandle(handle));
}

JNIEXPORT jstring JNICALL Java_dev_pjimenez_microide_bridge_NativeBridge_notesOpen(JNIEnv* env, jclass,
                                                                                    jstring files_dir, jstring device_name,
                                                                                    jlongArray handle) {
  MiNotes* notes = nullptr;
  jstring answer = Answer(env, mi_notes_open(Utf8(env, files_dir), Utf8(env, device_name), &notes));
  const jlong opened = static_cast<jlong>(reinterpret_cast<std::intptr_t>(notes));
  env->SetLongArrayRegion(handle, 0, 1, &opened);
  return answer;
}

JNIEXPORT jstring JNICALL Java_dev_pjimenez_microide_bridge_NativeBridge_notesLink(JNIEnv* env, jclass, jlong handle,
                                                                                    jstring hosts_path, jstring keys_dir,
                                                                                    jobject keystore_key) {
  CipherContext context{.env = env, .key = keystore_key};
  return Answer(env, mi_notes_link(NotesHandle(handle), Utf8(env, hosts_path), Utf8(env, keys_dir),
                                   Unwrap, &context));
}

JNIEXPORT jint JNICALL Java_dev_pjimenez_microide_bridge_NativeBridge_notesWakeFd(JNIEnv*, jclass, jlong handle) {
  return mi_notes_wake_fd(NotesHandle(handle));
}

JNIEXPORT jstring JNICALL Java_dev_pjimenez_microide_bridge_NativeBridge_notesStatus(JNIEnv* env, jclass, jlong handle) {
  return Answer(env, mi_notes_status(NotesHandle(handle)));
}

JNIEXPORT void JNICALL Java_dev_pjimenez_microide_bridge_NativeBridge_notesClose(JNIEnv*, jclass, jlong handle) {
  mi_notes_close(NotesHandle(handle));
}

JNIEXPORT void JNICALL Java_dev_pjimenez_microide_bridge_NativeBridge_notesSync(JNIEnv*, jclass, jlong handle) {
  mi_notes_sync(NotesHandle(handle));
}

JNIEXPORT void JNICALL Java_dev_pjimenez_microide_bridge_NativeBridge_notesUnlink(JNIEnv*, jclass, jlong handle) {
  mi_notes_unlink(NotesHandle(handle));
}

JNIEXPORT void JNICALL Java_dev_pjimenez_microide_bridge_NativeBridge_notesSyncUnder(JNIEnv*, jclass, jlong handle,
                                                                                     jboolean in_background,
                                                                                     jboolean on_wifi) {
  mi_notes_sync_under(NotesHandle(handle), in_background == JNI_TRUE ? 1 : 0, on_wifi == JNI_TRUE ? 1 : 0);
}

JNIEXPORT void JNICALL Java_dev_pjimenez_microide_bridge_NativeBridge_notesKeepHeldDeletes(JNIEnv*, jclass, jlong handle) {
  mi_notes_keep_held_deletes(NotesHandle(handle));
}

JNIEXPORT void JNICALL Java_dev_pjimenez_microide_bridge_NativeBridge_notesApproveHeldDeletes(JNIEnv*, jclass, jlong handle) {
  mi_notes_approve_held_deletes(NotesHandle(handle));
}

JNIEXPORT jstring JNICALL Java_dev_pjimenez_microide_bridge_NativeBridge_notesFolders(JNIEnv* env, jclass, jlong handle) {
  return Answer(env, mi_notes_folders(NotesHandle(handle)));
}

JNIEXPORT jstring JNICALL Java_dev_pjimenez_microide_bridge_NativeBridge_notesList(JNIEnv* env, jclass, jlong handle,
                                                                                    jstring folder) {
  return Answer(env, mi_notes_list(NotesHandle(handle), Utf8(env, folder)));
}

JNIEXPORT jstring JNICALL Java_dev_pjimenez_microide_bridge_NativeBridge_notesFind(JNIEnv* env, jclass, jlong handle,
                                                                                    jstring query) {
  return Answer(env, mi_notes_find(NotesHandle(handle), Utf8(env, query)));
}

JNIEXPORT jstring JNICALL Java_dev_pjimenez_microide_bridge_NativeBridge_notesCreate(JNIEnv* env, jclass, jlong handle,
                                                                                    jstring folder, jstring name) {
  return Answer(env, mi_notes_create(NotesHandle(handle), Utf8(env, folder), Utf8(env, name)));
}

JNIEXPORT jstring JNICALL Java_dev_pjimenez_microide_bridge_NativeBridge_notesCreateFolder(JNIEnv* env, jclass, jlong handle,
                                                                                    jstring parent, jstring name) {
  return Answer(env, mi_notes_create_folder(NotesHandle(handle), Utf8(env, parent), Utf8(env, name)));
}

JNIEXPORT jstring JNICALL Java_dev_pjimenez_microide_bridge_NativeBridge_notesRename(JNIEnv* env, jclass, jlong handle,
                                                                                    jstring path, jstring new_name) {
  return Answer(env, mi_notes_rename(NotesHandle(handle), Utf8(env, path), Utf8(env, new_name)));
}

JNIEXPORT jstring JNICALL Java_dev_pjimenez_microide_bridge_NativeBridge_notesMove(JNIEnv* env, jclass, jlong handle,
                                                                                    jstring path, jstring destination) {
  return Answer(env, mi_notes_move(NotesHandle(handle), Utf8(env, path), Utf8(env, destination)));
}

JNIEXPORT jstring JNICALL Java_dev_pjimenez_microide_bridge_NativeBridge_notesDelete(JNIEnv* env, jclass, jlong handle,
                                                                                    jstring path) {
  return Answer(env, mi_notes_delete(NotesHandle(handle), Utf8(env, path)));
}

JNIEXPORT jstring JNICALL Java_dev_pjimenez_microide_bridge_NativeBridge_notesRead(JNIEnv* env, jclass, jlong handle,
                                                                                    jstring path) {
  return Answer(env, mi_notes_read(NotesHandle(handle), Utf8(env, path)));
}

JNIEXPORT jstring JNICALL Java_dev_pjimenez_microide_bridge_NativeBridge_notesToggleTask(JNIEnv* env, jclass, jlong handle,
                                                                                    jstring path, jint line, jstring shown) {
  const std::string shown_line = Utf8(env, shown);
  return Answer(env, mi_notes_toggle_task(NotesHandle(handle), Utf8(env, path), line, shown_line));
}

JNIEXPORT jstring JNICALL Java_dev_pjimenez_microide_bridge_NativeBridge_notesSave(JNIEnv* env, jclass, jlong handle,
                                                                                    jstring path, jstring base, jstring text) {
  const std::string base_text = Utf8(env, base);
  const std::string edited_text = Utf8(env, text);
  return Answer(env, mi_notes_save(NotesHandle(handle), Utf8(env, path), base_text,
                                   edited_text));
}

JNIEXPORT jboolean JNICALL Java_dev_pjimenez_microide_bridge_NativeBridge_notesWasSaved(
    JNIEnv* env, jclass, jlong handle, jstring path, jstring base, jstring text) {
  const std::string base_text = Utf8(env, base);
  const std::string kept_text = Utf8(env, text);
  return mi_notes_was_saved(NotesHandle(handle), Utf8(env, path), base_text, kept_text) != 0 ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jstring JNICALL Java_dev_pjimenez_microide_bridge_NativeBridge_notesDeleted(JNIEnv* env, jclass, jlong handle) {
  return Answer(env, mi_notes_deleted(NotesHandle(handle)));
}

JNIEXPORT jstring JNICALL Java_dev_pjimenez_microide_bridge_NativeBridge_notesRestore(JNIEnv* env, jclass, jlong handle,
                                                                                    jstring id) {
  return Answer(env, mi_notes_restore(NotesHandle(handle), Utf8(env, id)));
}

JNIEXPORT jstring JNICALL Java_dev_pjimenez_microide_bridge_NativeBridge_notesAttach(JNIEnv* env, jclass, jlong handle,
                                                                                    jstring note, jstring source, jstring name) {
  return Answer(env, mi_notes_attach(NotesHandle(handle), Utf8(env, note), Utf8(env, source),
                                     Utf8(env, name)));
}

JNIEXPORT jstring JNICALL Java_dev_pjimenez_microide_bridge_NativeBridge_notesAppend(JNIEnv* env, jclass, jlong handle,
                                                                                    jstring path, jstring text) {
  const std::string added_text = Utf8(env, text);
  return Answer(env, mi_notes_append(NotesHandle(handle), Utf8(env, path), added_text));
}

JNIEXPORT jstring JNICALL Java_dev_pjimenez_microide_bridge_NativeBridge_reminderChoices(JNIEnv* env, jclass) {
  return Answer(env, mi_reminder_choices());
}

JNIEXPORT jstring JNICALL Java_dev_pjimenez_microide_bridge_NativeBridge_reminderPreview(JNIEnv* env, jclass, jstring note,
                                                                                          jstring when, jlong now) {
  return Answer(env, mi_reminder_preview(Utf8(env, note), Utf8(env, when), now));
}

JNIEXPORT jstring JNICALL Java_dev_pjimenez_microide_bridge_NativeBridge_notesReminders(JNIEnv* env, jclass, jlong handle,
                                                                                         jlong now) {
  return Answer(env, mi_notes_reminders(NotesHandle(handle), now));
}

JNIEXPORT jstring JNICALL Java_dev_pjimenez_microide_bridge_NativeBridge_notesRemind(JNIEnv* env, jclass, jlong handle,
                                                                                      jstring path, jstring when, jlong now) {
  return Answer(env, mi_notes_remind(NotesHandle(handle), Utf8(env, path), Utf8(env, when), now));
}

JNIEXPORT jstring JNICALL Java_dev_pjimenez_microide_bridge_NativeBridge_notesRemoveReminder(JNIEnv* env, jclass, jlong handle,
                                                                                              jstring path, jlong now) {
  return Answer(env, mi_notes_remove_reminder(NotesHandle(handle), Utf8(env, path), now));
}

JNIEXPORT jstring JNICALL Java_dev_pjimenez_microide_bridge_NativeBridge_notesSnoozeReminder(JNIEnv* env, jclass, jlong handle,
                                                                                              jstring path, jlong now) {
  return Answer(env, mi_notes_snooze_reminder(NotesHandle(handle), Utf8(env, path), now));
}

JNIEXPORT jstring JNICALL Java_dev_pjimenez_microide_bridge_NativeBridge_notesSeeReminder(JNIEnv* env, jclass, jlong handle,
                                                                                           jstring path, jlong now) {
  return Answer(env, mi_notes_see_reminder(NotesHandle(handle), Utf8(env, path), now));
}

JNIEXPORT jstring JNICALL Java_dev_pjimenez_microide_bridge_NativeBridge_notesRingDue(JNIEnv* env, jclass, jlong handle,
                                                                                       jlong now) {
  return Answer(env, mi_notes_ring_due(NotesHandle(handle), now));
}

}
