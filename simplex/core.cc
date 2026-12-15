#include "simplex/core.h"

#include <atomic>
#include <utility>

#include "simplex/sxrtc.h"

namespace simplex {

namespace {

std::atomic<const sx_core_api*>& CoreSlot() {
  static std::atomic<const sx_core_api*> slot{nullptr};
  return slot;
}

class CoreCipher : public MediaCipher {
 public:
  CoreCipher(const sx_core_api* core, std::string key)
      : core_(core), key_(std::move(key)) {}

  bool Encrypt(std::span<uint8_t> message_and_trailer) override {
    return Succeeded(core_->encrypt_media(
        core_->ctl, key_.data(),
        reinterpret_cast<char*>(message_and_trailer.data()),
        static_cast<int>(message_and_trailer.size())));
  }

  bool Decrypt(std::span<uint8_t> message_and_trailer) override {
    return Succeeded(core_->decrypt_media(
        key_.data(), reinterpret_cast<char*>(message_and_trailer.data()),
        static_cast<int>(message_and_trailer.size())));
  }

 private:
  bool Succeeded(char* error) {
    if (error == nullptr) {
      return true;
    }
    const bool succeeded = error[0] == '\0';
    core_->free(error);
    return succeeded;
  }

  const sx_core_api* const core_;
  std::string key_;
};

}

const sx_core_api* CoreApi() {
  return CoreSlot().load();
}

std::unique_ptr<MediaCipher> CreateCoreCipher(std::string key) {
  const sx_core_api* core = CoreApi();
  if (core == nullptr) {
    return nullptr;
  }
  return std::make_unique<CoreCipher>(core, std::move(key));
}

}

extern "C" int sx_webrtc_init(const sx_core_api* core) {
  if (core == nullptr || core->encrypt_media == nullptr ||
      core->decrypt_media == nullptr || core->free == nullptr) {
    return -1;
  }
  simplex::CoreSlot().store(new sx_core_api(*core));
  if (core->set_webrtc_api != nullptr) {
    core->set_webrtc_api(simplex::SxrtcApi());
  }
  return 0;
}
