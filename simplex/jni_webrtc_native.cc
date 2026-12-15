#include <jni.h>

#include <memory>
#include <optional>
#include <string>
#include <utility>

#if defined(_WIN32)
#include <windows.h>
#else
#include <dlfcn.h>
#endif

#include "api/make_ref_counted.h"
#include "api/scoped_refptr.h"
#include "simplex/core.h"
#include "simplex/frame_crypto.h"
#include "simplex/json.h"
#include "simplex/packet_socket_factory.h"
#include "simplex/sx_webrtc.h"

namespace {

using EncryptMedia = char* (*)(void*, char*, char*, int);
using DecryptMedia = char* (*)(char*, char*, int);
using FreeMemory = void (*)(void*);
using SetWebrtcApi = void (*)(const sxrtc_api*);

std::string JavaToString(JNIEnv* env, jstring string) {
  if (string == nullptr) {
    return std::string();
  }
  const char* chars = env->GetStringUTFChars(string, nullptr);
  std::string result(chars);
  env->ReleaseStringUTFChars(string, chars);
  return result;
}

#if defined(_WIN32)
void* OpenLoadedLibrary(const std::string& name) {
  return reinterpret_cast<void*>(GetModuleHandleA(name.c_str()));
}

void* FindSymbol(void* library, const char* name) {
  return reinterpret_cast<void*>(
      GetProcAddress(reinterpret_cast<HMODULE>(library), name));
}
#else
void* OpenLoadedLibrary(const std::string& name) {
  return dlopen(name.c_str(), RTLD_NOW | RTLD_NOLOAD);
}

void* FindSymbol(void* library, const char* name) {
  return dlsym(library, name);
}
#endif

template <typename Function>
Function Symbol(void* library, const char* name) {
  return reinterpret_cast<Function>(FindSymbol(library, name));
}

std::unique_ptr<simplex::MediaCipher> CipherFromJava(JNIEnv* env,
                                                     jstring key) {
  return simplex::CreateCoreCipher(JavaToString(env, key));
}

}

extern "C" JNIEXPORT jint JNICALL
Java_chat_simplex_common_platform_WebRTCNative_init(JNIEnv* env,
                                                     jclass,
                                                     jlong ctrl,
                                                     jstring library_name) {
  void* library = OpenLoadedLibrary(JavaToString(env, library_name));
  if (library == nullptr) {
    return -2;
  }
  const sx_core_api core = {
      reinterpret_cast<void*>(ctrl),
      Symbol<EncryptMedia>(library, "chat_encrypt_media"),
      Symbol<DecryptMedia>(library, "chat_decrypt_media"),
      Symbol<FreeMemory>(library, "chat_free"),
      Symbol<SetWebrtcApi>(library, "chat_set_webrtc_api"),
  };
  if (core.set_webrtc_api == nullptr) {
    return -3;
  }
  return sx_webrtc_init(&core);
}

extern "C" JNIEXPORT jlong JNICALL
Java_chat_simplex_common_platform_WebRTCNative_createFrameEncryptor(
    JNIEnv* env,
    jclass,
    jstring key) {
  std::unique_ptr<simplex::MediaCipher> cipher = CipherFromJava(env, key);
  if (!cipher) {
    return 0;
  }
  webrtc::scoped_refptr<webrtc::FrameEncryptorInterface> encryptor =
      webrtc::make_ref_counted<simplex::FrameEncryptor>(std::move(cipher));
  return reinterpret_cast<jlong>(encryptor.release());
}

extern "C" JNIEXPORT jlong JNICALL
Java_chat_simplex_common_platform_WebRTCNative_createFrameDecryptor(
    JNIEnv* env,
    jclass,
    jstring key) {
  std::unique_ptr<simplex::MediaCipher> cipher = CipherFromJava(env, key);
  if (!cipher) {
    return 0;
  }
  webrtc::scoped_refptr<webrtc::FrameDecryptorInterface> decryptor =
      webrtc::make_ref_counted<simplex::FrameDecryptor>(std::move(cipher));
  return reinterpret_cast<jlong>(decryptor.release());
}

extern "C" JNIEXPORT void JNICALL
Java_chat_simplex_common_platform_WebRTCNative_releaseFrameEncryptor(
    JNIEnv*,
    jclass,
    jlong encryptor) {
  reinterpret_cast<webrtc::FrameEncryptorInterface*>(encryptor)->Release();
}

extern "C" JNIEXPORT void JNICALL
Java_chat_simplex_common_platform_WebRTCNative_releaseFrameDecryptor(
    JNIEnv*,
    jclass,
    jlong decryptor) {
  reinterpret_cast<webrtc::FrameDecryptorInterface*>(decryptor)->Release();
}

extern "C" JNIEXPORT jlong JNICALL
Java_chat_simplex_common_platform_WebRTCNative_createPacketSocketFactory(
    JNIEnv* env,
    jclass,
    jstring policy_json) {
  const std::optional<Json::Value> config =
      simplex::ParseJson(JavaToString(env, policy_json));
  const std::optional<simplex::NetworkPolicy> policy =
      config ? simplex::ParseNetworkPolicy(*config) : std::nullopt;
  if (!policy) {
    return 0;
  }
  return reinterpret_cast<jlong>(
      new simplex::PolicyPacketSocketFactory(*policy));
}
