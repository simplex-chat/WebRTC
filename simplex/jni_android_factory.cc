#include <jni.h>

#include <memory>
#include <optional>
#include <string>
#include <utility>

#include "absl/memory/memory.h"
#include "api/audio/audio_device.h"
#include "api/audio/builtin_audio_processing_builder.h"
#include "api/audio_codecs/builtin_audio_decoder_factory.h"
#include "api/audio_codecs/builtin_audio_encoder_factory.h"
#include "api/create_modular_peer_connection_factory.h"
#include "api/enable_media.h"
#include "api/environment/environment.h"
#include "api/environment/environment_factory.h"
#include "api/peer_connection_interface.h"
#include "rtc_base/physical_socket_server.h"
#include "rtc_base/thread.h"
#include "sdk/android/native_api/jni/scoped_java_ref.h"
#include "sdk/android/native_api/peerconnection/peer_connection_factory.h"
#include "sdk/android/src/jni/android_network_monitor.h"
#include "sdk/android/src/jni/pc/video.h"
#include "simplex/json.h"
#include "simplex/packet_socket_factory.h"

extern "C" JNIEXPORT jobject JNICALL
Java_chat_simplex_common_platform_WebRTCNative_createPeerConnectionFactory(
    JNIEnv* jni,
    jclass,
    jstring policy_json,
    jlong native_audio_device_module,
    jobject video_encoder_factory,
    jobject video_decoder_factory) {
  const char* chars = jni->GetStringUTFChars(policy_json, nullptr);
  const std::optional<Json::Value> config = simplex::ParseJson(chars);
  jni->ReleaseStringUTFChars(policy_json, chars);
  const std::optional<simplex::NetworkPolicy> policy =
      config ? simplex::ParseNetworkPolicy(*config) : std::nullopt;
  if (!policy) {
    return nullptr;
  }

  webrtc::ThreadManager::Instance()->WrapCurrentThread();
  auto socket_server = std::make_unique<webrtc::PhysicalSocketServer>();
  auto network_thread = std::make_unique<webrtc::Thread>(socket_server.get());
  network_thread->SetName("sx_network_thread", nullptr);
  std::unique_ptr<webrtc::Thread> signaling_thread = webrtc::Thread::Create();
  signaling_thread->SetName("sx_signaling_thread", nullptr);
  if (!network_thread->Start() || !signaling_thread->Start()) {
    return nullptr;
  }

  const webrtc::Environment env = webrtc::CreateEnvironment();
  webrtc::PeerConnectionFactoryDependencies dependencies;
  dependencies.env = env;
  dependencies.socket_factory = socket_server.get();
  dependencies.network_thread = network_thread.get();
  dependencies.signaling_thread = signaling_thread.get();
  dependencies.packet_socket_factory =
      std::make_unique<simplex::PolicyPacketSocketFactory>(*policy);
  dependencies.network_monitor_factory =
      std::make_unique<webrtc::jni::AndroidNetworkMonitorFactory>();
  dependencies.adm = webrtc::scoped_refptr<webrtc::AudioDeviceModule>(
      reinterpret_cast<webrtc::AudioDeviceModule*>(native_audio_device_module));
  dependencies.audio_encoder_factory =
      webrtc::CreateBuiltinAudioEncoderFactory();
  dependencies.audio_decoder_factory =
      webrtc::CreateBuiltinAudioDecoderFactory();
  dependencies.audio_processing_builder =
      std::make_unique<webrtc::BuiltinAudioProcessingBuilder>();
  dependencies.video_encoder_factory =
      absl::WrapUnique(webrtc::jni::CreateVideoEncoderFactory(
          jni, webrtc::AdoptRef(jni, jni->NewLocalRef(video_encoder_factory))));
  dependencies.video_decoder_factory =
      absl::WrapUnique(webrtc::jni::CreateVideoDecoderFactory(
          jni, webrtc::AdoptRef(jni, jni->NewLocalRef(video_decoder_factory))));
  webrtc::EnableMedia(dependencies);

  webrtc::scoped_refptr<webrtc::PeerConnectionFactoryInterface> factory =
      webrtc::CreateModularPeerConnectionFactory(std::move(dependencies));
  if (!factory) {
    return nullptr;
  }
  return webrtc::NativeToJavaPeerConnectionFactory(
      jni, factory, std::move(socket_server), std::move(network_thread),
      nullptr, std::move(signaling_thread), env);
}
