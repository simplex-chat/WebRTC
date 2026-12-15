#ifndef SIMPLEX_TEST_AES_GCM_CIPHER_H_
#define SIMPLEX_TEST_AES_GCM_CIPHER_H_

#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

#include "simplex/frame_crypto.h"

namespace simplex {

std::vector<uint8_t> FromHex(std::string_view hex);

class AesGcmCipher : public MediaCipher {
 public:
  explicit AesGcmCipher(std::vector<uint8_t> key,
                        std::optional<std::vector<uint8_t>> fixed_iv =
                            std::nullopt);

  bool Encrypt(std::span<uint8_t> message_and_trailer) override;
  bool Decrypt(std::span<uint8_t> message_and_trailer) override;

 private:
  const std::vector<uint8_t> key_;
  const std::optional<std::vector<uint8_t>> fixed_iv_;
};

}

#endif
