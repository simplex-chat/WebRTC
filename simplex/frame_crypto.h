#ifndef SIMPLEX_FRAME_CRYPTO_H_
#define SIMPLEX_FRAME_CRYPTO_H_

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <vector>

#include "api/crypto/frame_decryptor_interface.h"
#include "api/crypto/frame_encryptor_interface.h"
#include "api/media_types.h"

namespace simplex {

inline constexpr size_t kTagSize = 16;
inline constexpr size_t kIvSize = 12;
inline constexpr size_t kTrailerSize = kTagSize + kIvSize;
inline constexpr int kMaxH264Attempts = 8;

class MediaCipher {
 public:
  virtual ~MediaCipher() = default;
  virtual bool Encrypt(std::span<uint8_t> message_and_trailer) = 0;
  virtual bool Decrypt(std::span<uint8_t> message_and_trailer) = 0;
};

struct FramePart {
  size_t offset;
  size_t size;
};

bool IsH264Frame(std::span<const uint8_t> frame);

std::optional<std::vector<FramePart>> EncryptedParts(
    webrtc::MediaType media_type,
    std::span<const uint8_t> frame);

std::optional<size_t> EncryptFrame(webrtc::MediaType media_type,
                                   std::span<const uint8_t> frame,
                                   std::span<uint8_t> out,
                                   MediaCipher& cipher);

std::optional<size_t> DecryptFrame(webrtc::MediaType media_type,
                                   std::span<const uint8_t> encrypted,
                                   std::span<uint8_t> out,
                                   MediaCipher& cipher);

class FrameEncryptor : public webrtc::FrameEncryptorInterface {
 public:
  explicit FrameEncryptor(std::unique_ptr<MediaCipher> cipher);

  int Encrypt(webrtc::MediaType media_type,
              uint32_t ssrc,
              std::span<const uint8_t> additional_data,
              std::span<const uint8_t> frame,
              std::span<uint8_t> encrypted_frame,
              size_t* bytes_written) override;

  size_t GetMaxCiphertextByteSize(webrtc::MediaType media_type,
                                  size_t frame_size) override;

 private:
  const std::unique_ptr<MediaCipher> cipher_;
};

class FrameDecryptor : public webrtc::FrameDecryptorInterface {
 public:
  explicit FrameDecryptor(std::unique_ptr<MediaCipher> cipher);

  Result Decrypt(webrtc::MediaType media_type,
                 const std::vector<uint32_t>& csrcs,
                 std::span<const uint8_t> additional_data,
                 std::span<const uint8_t> encrypted_frame,
                 std::span<uint8_t> frame) override;

  size_t GetMaxPlaintextByteSize(webrtc::MediaType media_type,
                                 size_t encrypted_frame_size) override;

 private:
  const std::unique_ptr<MediaCipher> cipher_;
};

}

#endif
