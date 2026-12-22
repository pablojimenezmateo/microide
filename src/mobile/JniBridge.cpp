#include <jni.h>

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "mobile/MobileBridge.h"

namespace {

constexpr jint kEncryptMode = 1;
constexpr jint kDecryptMode = 2;
constexpr std::size_t kGcmIvBytes = 12;
constexpr jint kGcmTagBits = 128;

class Utf {
 public:
  Utf(JNIEnv* env, jstring text) : env_(env), text_(text), chars_(text != nullptr ? env->GetStringUTFChars(text, nullptr) : nullptr) {}
  ~Utf() {
    if (chars_ != nullptr) {
      env_->ReleaseStringUTFChars(text_, chars_);
    }
  }
  Utf(const Utf&) = delete;
  Utf& operator=(const Utf&) = delete;
  const char* get() const { return chars_ != nullptr ? chars_ : ""; }

 private:
  JNIEnv* env_;
  jstring text_;
  const char* chars_;
};

MiLink* LinkHandle(jlong handle) { return reinterpret_cast<MiLink*>(static_cast<std::intptr_t>(handle)); }

jstring Answer(JNIEnv* env, char* json) {
  jstring result = env->NewStringUTF(json != nullptr ? json : "{\"ok\":false,\"error\":\"out of memory\"}");
  mi_free(json);
  return result;
}

struct CipherContext {
  JNIEnv* env = nullptr;
  jobject key = nullptr;
};

jbyteArray ToJava(JNIEnv* env, const unsigned char* data, std::size_t size) {
  jbyteArray array = env->NewByteArray(static_cast<jsize>(size));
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

bool Failed(JNIEnv* env) {
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    return true;
  }
  return false;
}

jobject NewCipher(JNIEnv* env) {
  jclass cipher_class = env->FindClass("javax/crypto/Cipher");
  jmethodID get_instance =
      env->GetStaticMethodID(cipher_class, "getInstance", "(Ljava/lang/String;)Ljavax/crypto/Cipher;");
  jstring transformation = env->NewStringUTF("AES/GCM/NoPadding");
  jobject cipher = env->CallStaticObjectMethod(cipher_class, get_instance, transformation);
  return Failed(env) ? nullptr : cipher;
}

jbyteArray Final(JNIEnv* env, jobject cipher, jbyteArray input) {
  jmethodID do_final = env->GetMethodID(env->GetObjectClass(cipher), "doFinal", "([B)[B");
  auto output = static_cast<jbyteArray>(env->CallObjectMethod(cipher, do_final, input));
  return Failed(env) ? nullptr : output;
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
  if (cipher == nullptr) {
    return -1;
  }
  jmethodID init = env->GetMethodID(env->GetObjectClass(cipher), "init", "(ILjava/security/Key;)V");
  env->CallVoidMethod(cipher, init, kEncryptMode, cipher_context->key);
  if (Failed(env)) {
    return -1;
  }
  jbyteArray plain = ToJava(env, input, input_size);
  jbyteArray sealed = Final(env, cipher, plain);
  WipeJava(env, plain);
  if (sealed == nullptr) {
    return -1;
  }
  jmethodID get_iv = env->GetMethodID(env->GetObjectClass(cipher), "getIV", "()[B");
  auto iv = static_cast<jbyteArray>(env->CallObjectMethod(cipher, get_iv));
  if (Failed(env) || iv == nullptr || env->GetArrayLength(iv) != static_cast<jsize>(kGcmIvBytes)) {
    return -1;
  }
  std::vector<unsigned char> iv_bytes(kGcmIvBytes);
  env->GetByteArrayRegion(iv, 0, static_cast<jsize>(kGcmIvBytes), reinterpret_cast<jbyte*>(iv_bytes.data()));
  return Hand(env, iv_bytes, sealed, output, output_size);
}

int Unwrap(void* context, const unsigned char* input, std::size_t input_size, unsigned char** output,
           std::size_t* output_size) {
  auto* cipher_context = static_cast<CipherContext*>(context);
  JNIEnv* env = cipher_context->env;
  if (input_size <= kGcmIvBytes) {
    return -1;
  }
  jobject cipher = NewCipher(env);
  if (cipher == nullptr) {
    return -1;
  }
  jclass spec_class = env->FindClass("javax/crypto/spec/GCMParameterSpec");
  jmethodID spec_init = env->GetMethodID(spec_class, "<init>", "(I[B)V");
  jobject spec = env->NewObject(spec_class, spec_init, kGcmTagBits, ToJava(env, input, kGcmIvBytes));
  if (Failed(env) || spec == nullptr) {
    return -1;
  }
  jmethodID init = env->GetMethodID(env->GetObjectClass(cipher), "init",
                                    "(ILjava/security/Key;Ljava/security/spec/AlgorithmParameterSpec;)V");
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
  return Answer(env, mi_hosts_list(Utf(env, hosts_path).get()));
}

JNIEXPORT jstring JNICALL Java_dev_pjimenez_microide_bridge_NativeBridge_hostsPut(JNIEnv* env, jclass,
                                                                                   jstring hosts_path, jstring host) {
  return Answer(env, mi_hosts_put(Utf(env, hosts_path).get(), Utf(env, host).get()));
}

JNIEXPORT jstring JNICALL Java_dev_pjimenez_microide_bridge_NativeBridge_hostsRemove(JNIEnv* env, jclass,
                                                                                      jstring hosts_path, jstring id) {
  return Answer(env, mi_hosts_remove(Utf(env, hosts_path).get(), Utf(env, id).get()));
}

JNIEXPORT jstring JNICALL Java_dev_pjimenez_microide_bridge_NativeBridge_hostsPin(JNIEnv* env, jclass,
                                                                                   jstring hosts_path, jstring id,
                                                                                   jstring hop, jstring fingerprint) {
  return Answer(env, mi_hosts_pin(Utf(env, hosts_path).get(), Utf(env, id).get(), Utf(env, hop).get(),
                                  Utf(env, fingerprint).get()));
}

JNIEXPORT jstring JNICALL Java_dev_pjimenez_microide_bridge_NativeBridge_hostsForgetKey(JNIEnv* env, jclass,
                                                                                         jstring hosts_path,
                                                                                         jstring id, jstring hop) {
  return Answer(env, mi_hosts_forget_key(Utf(env, hosts_path).get(), Utf(env, id).get(), Utf(env, hop).get()));
}

JNIEXPORT jstring JNICALL Java_dev_pjimenez_microide_bridge_NativeBridge_keysCreate(JNIEnv* env, jclass,
                                                                                     jstring keys_dir, jstring kind,
                                                                                     jstring keystore_name,
                                                                                     jobject keystore_key) {
  CipherContext context{.env = env, .key = keystore_key};
  return Answer(env, mi_keys_create(Utf(env, keys_dir).get(), Utf(env, kind).get(), Utf(env, keystore_name).get(),
                                    Wrap, &context));
}

JNIEXPORT jstring JNICALL Java_dev_pjimenez_microide_bridge_NativeBridge_keysRewrap(
    JNIEnv* env, jclass, jstring keys_dir, jstring kind, jobject old_key, jstring new_keystore_name, jobject new_key) {
  CipherContext unwrap_context{.env = env, .key = old_key};
  CipherContext wrap_context{.env = env, .key = new_key};
  return Answer(env, mi_keys_rewrap(Utf(env, keys_dir).get(), Utf(env, kind).get(), Unwrap, &unwrap_context,
                                    Utf(env, new_keystore_name).get(), Wrap, &wrap_context));
}

JNIEXPORT jstring JNICALL Java_dev_pjimenez_microide_bridge_NativeBridge_keysList(JNIEnv* env, jclass,
                                                                                   jstring keys_dir) {
  return Answer(env, mi_keys_list(Utf(env, keys_dir).get()));
}

JNIEXPORT jstring JNICALL Java_dev_pjimenez_microide_bridge_NativeBridge_authorizedKeys(JNIEnv* env, jclass,
                                                                                         jstring keys_dir,
                                                                                         jstring device_name) {
  return Answer(env, mi_authorized_keys(Utf(env, keys_dir).get(), Utf(env, device_name).get()));
}

JNIEXPORT jstring JNICALL Java_dev_pjimenez_microide_bridge_NativeBridge_jumpAuthorizedKeys(
    JNIEnv* env, jclass, jstring hosts_path, jstring keys_dir, jstring id, jstring device_name) {
  return Answer(env, mi_jump_authorized_keys(Utf(env, hosts_path).get(), Utf(env, keys_dir).get(), Utf(env, id).get(),
                                             Utf(env, device_name).get()));
}

JNIEXPORT jstring JNICALL Java_dev_pjimenez_microide_bridge_NativeBridge_linkOpen(JNIEnv* env, jclass,
                                                                                   jstring hosts_path, jstring keys_dir,
                                                                                   jstring id, jobject keystore_key,
                                                                                   jlongArray handle) {
  CipherContext context{.env = env, .key = keystore_key};
  MiLink* link = nullptr;
  jstring answer = Answer(env, mi_link_open(Utf(env, hosts_path).get(), Utf(env, keys_dir).get(), Utf(env, id).get(),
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
                                                                                        jlong handle) {
  return Answer(env, mi_link_terminals(LinkHandle(handle)));
}

JNIEXPORT jstring JNICALL Java_dev_pjimenez_microide_bridge_NativeBridge_linkFolders(JNIEnv* env, jclass,
                                                                                      jlong handle) {
  return Answer(env, mi_link_folders(LinkHandle(handle)));
}

JNIEXPORT jstring JNICALL Java_dev_pjimenez_microide_bridge_NativeBridge_keyCheck(JNIEnv* env, jclass,
                                                                                   jstring hosts_path, jstring keys_dir,
                                                                                   jstring id, jstring kind,
                                                                                   jobject keystore_key) {
  CipherContext context{.env = env, .key = keystore_key};
  return Answer(env, mi_key_check(Utf(env, hosts_path).get(), Utf(env, keys_dir).get(), Utf(env, id).get(),
                                  Utf(env, kind).get(), Unwrap, &context));
}

}
