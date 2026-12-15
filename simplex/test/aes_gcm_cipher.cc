#include "simplex/test/aes_gcm_cipher.h"

#include <algorithm>
#include <string>
#include <utility>

#include "openssl/aead.h"
#include "openssl/rand.h"

namespace simplex {

std::vector<uint8_t> FromHex(std::string_view hex) {
  std::vector<uint8_t> bytes;
  for (size_t i = 0; i + 1 < hex.size(); i += 2) {
    bytes.push_back(static_cast<uint8_t>(
        std::stoi(std::string(hex.substr(i, 2)), nullptr, 16)));
  }
  return bytes;
}

AesGcmCipher::AesGcmCipher(std::vector<uint8_t> key,
                           std::optional<std::vector<uint8_t>> fixed_iv)
    : key_(std::move(key)), fixed_iv_(std::move(fixed_iv)) {}

bool AesGcmCipher::Encrypt(std::span<uint8_t> message_and_trailer) {
  if (message_and_trailer.size() < kTrailerSize) {
    return false;
  }
  const std::span<uint8_t> iv =
      message_and_trailer.subspan(message_and_trailer.size() - kIvSize);
  if (fixed_iv_) {
    std::ranges::copy(*fixed_iv_, iv.begin());
  } else {
    RAND_bytes(iv.data(), iv.size());
  }
  bssl::ScopedEVP_AEAD_CTX context;
  if (!EVP_AEAD_CTX_init(context.get(), EVP_aead_aes_256_gcm(), key_.data(),
                         key_.size(), kTagSize, nullptr)) {
    return false;
  }
  const size_t message_size = message_and_trailer.size() - kTrailerSize;
  size_t sealed_size = 0;
  return EVP_AEAD_CTX_seal(context.get(), message_and_trailer.data(),
                           &sealed_size, message_size + kTagSize, iv.data(),
                           iv.size(), message_and_trailer.data(), message_size,
                           nullptr, 0) == 1 &&
         sealed_size == message_size + kTagSize;
}

bool AesGcmCipher::Decrypt(std::span<uint8_t> message_and_trailer) {
  if (message_and_trailer.size() < kTrailerSize) {
    return false;
  }
  const std::span<uint8_t> iv =
      message_and_trailer.subspan(message_and_trailer.size() - kIvSize);
  bssl::ScopedEVP_AEAD_CTX context;
  if (!EVP_AEAD_CTX_init(context.get(), EVP_aead_aes_256_gcm(), key_.data(),
                         key_.size(), kTagSize, nullptr)) {
    return false;
  }
  const size_t sealed_size = message_and_trailer.size() - kIvSize;
  size_t opened_size = 0;
  if (EVP_AEAD_CTX_open(context.get(), message_and_trailer.data(),
                        &opened_size, sealed_size, iv.data(), iv.size(),
                        message_and_trailer.data(), sealed_size, nullptr,
                        0) != 1) {
    return false;
  }
  std::ranges::fill(message_and_trailer.subspan(opened_size), 0);
  return true;
}

}
