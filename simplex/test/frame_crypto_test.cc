#include "simplex/frame_crypto.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <random>
#include <string_view>
#include <vector>

#include "api/make_ref_counted.h"
#include "api/media_types.h"
#include "api/scoped_refptr.h"
#include "common_video/h264/h264_common.h"
#include "simplex/test/aes_gcm_cipher.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace simplex {
namespace {

constexpr std::string_view kKey =
    "000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f";
constexpr std::string_view kIv = "a0a1a2a3a4a5a6a7a8a9aaab";

struct Vector {
  webrtc::MediaType media_type;
  std::string_view frame;
  std::string_view encrypted;
};

constexpr Vector kAudio = {
    webrtc::MediaType::AUDIO, "78030a11181f262d343b424950575e656c",
    "78e5126d355aed2f8b5927ce835024a5b23b2da295f46f83f9810553d2cc7a81f4a0a1a2"
    "a3a4a5a6a7a8a9aaab"};

constexpr Vector kVp8KeyFrame = {
    webrtc::MediaType::VIDEO,
    "5001009d012a8002e001050c131a21282f363d444b525960676e757c838a",
    "5001009d012a8002e001e3146f3764e32d895f21cc815e1aa7b005d0da9a40ab8964a671"
    "6562a37a2b39d49c4939a0a1a2a3a4a5a6a7a8a9aaab"};

constexpr Vector kVp8DeltaFrame = {
    webrtc::MediaType::VIDEO, "310200070e151c232a31383f464d545b62697077",
    "310200e116693166e133875d23ca875c18a9ae0765f50a9f15bab5a7176ac492af937d5d"
    "a0a1a2a3a4a5a6a7a8a9aaab"};

constexpr Vector kH264Frame = {
    webrtc::MediaType::VIDEO,
    "000000016742c01f8c8d40501e900f08846a0000000168ce3c80000001060502aabb8000"
    "00016588841033ff1112130b121920272e353c434a51585f666d747b828990979ea5acb3"
    "bac1c8cfd6",
    "000000016742c01f8c8d40501e900f08846a0000000168ce3c8000000106e31ad696c500"
    "00016588841033ff111213c010a64242a9e63b398a8f28f33f7de6ccc0e50c99b823d318"
    "cfc01ab991ff1e98891aaeafa8e512a72f9028f45aa0a1a2a3a4a5a6a7a8a9aaab"};

AesGcmCipher FixedIvCipher() {
  return AesGcmCipher(FromHex(kKey), FromHex(kIv));
}

AesGcmCipher RandomIvCipher() {
  return AesGcmCipher(FromHex(kKey));
}

std::optional<std::vector<uint8_t>> Encrypt(webrtc::MediaType media_type,
                                            const std::vector<uint8_t>& frame,
                                            MediaCipher& cipher) {
  std::vector<uint8_t> out(frame.size() + kTrailerSize);
  const std::optional<size_t> size =
      EncryptFrame(media_type, frame, out, cipher);
  if (!size) {
    return std::nullopt;
  }
  out.resize(*size);
  return out;
}

std::optional<std::vector<uint8_t>> Decrypt(
    webrtc::MediaType media_type,
    const std::vector<uint8_t>& encrypted,
    MediaCipher& cipher) {
  std::vector<uint8_t> out(encrypted.size());
  const std::optional<size_t> size =
      DecryptFrame(media_type, encrypted, out, cipher);
  if (!size) {
    return std::nullopt;
  }
  out.resize(*size);
  return out;
}

void CheckVector(const Vector& vector) {
  AesGcmCipher cipher = FixedIvCipher();
  const std::vector<uint8_t> frame = FromHex(vector.frame);
  const std::vector<uint8_t> encrypted = FromHex(vector.encrypted);
  EXPECT_EQ(Encrypt(vector.media_type, frame, cipher), encrypted);
  EXPECT_EQ(Decrypt(vector.media_type, encrypted, cipher), frame);
}

TEST(FrameCryptoTest, AudioMatchesTodaysFormat) {
  CheckVector(kAudio);
}

TEST(FrameCryptoTest, Vp8KeyFrameMatchesTodaysFormat) {
  CheckVector(kVp8KeyFrame);
}

TEST(FrameCryptoTest, Vp8DeltaFrameMatchesTodaysFormat) {
  CheckVector(kVp8DeltaFrame);
}

TEST(FrameCryptoTest, H264FrameKeepsSpsPpsAndSliceHeaders) {
  CheckVector(kH264Frame);
}

TEST(FrameCryptoTest, Vp8KeyFrameIsNeverReadAsH264) {
  const std::vector<uint8_t> frame =
      FromHex("0000019d012a8002e00111223344556677");
  EXPECT_FALSE(IsH264Frame(frame));
  const std::optional<std::vector<FramePart>> parts =
      EncryptedParts(webrtc::MediaType::VIDEO, frame);
  ASSERT_TRUE(parts);
  ASSERT_EQ(parts->size(), 1u);
  EXPECT_EQ((*parts)[0].offset, 10u);
}

TEST(FrameCryptoTest, FrameShorterThanItsClearBytesIsNotSent) {
  AesGcmCipher cipher = RandomIvCipher();
  EXPECT_FALSE(
      Encrypt(webrtc::MediaType::VIDEO, FromHex("3102"), cipher).has_value());
  EXPECT_FALSE(Encrypt(webrtc::MediaType::AUDIO, {}, cipher).has_value());
}

TEST(FrameCryptoTest, ChangedFrameIsDropped) {
  AesGcmCipher cipher = RandomIvCipher();
  for (const Vector* vector :
       {&kAudio, &kVp8KeyFrame, &kVp8DeltaFrame, &kH264Frame}) {
    std::vector<uint8_t> encrypted = FromHex(vector->encrypted);
    encrypted[encrypted.size() - kTrailerSize - 1] ^= 1;
    EXPECT_FALSE(Decrypt(vector->media_type, encrypted, cipher).has_value());
  }
}

TEST(FrameCryptoTest, RandomH264FramesRoundTrip) {
  std::mt19937 random(7);
  AesGcmCipher cipher = RandomIvCipher();
  const std::vector<uint8_t> headers = {0x67, 0x68, 0x06, 0x65, 0x41, 0x09};
  for (int i = 0; i < 300; ++i) {
    std::vector<uint8_t> frame;
    const int units = 1 + static_cast<int>(random() % 4);
    for (int unit = 0; unit < units; ++unit) {
      frame.insert(frame.end(), {0, 0, 0, 1});
      frame.push_back(headers[random() % headers.size()]);
      const size_t size = random() % 600;
      for (size_t byte = 0; byte < size; ++byte) {
        frame.push_back(static_cast<uint8_t>(random()));
      }
    }
    const std::optional<std::vector<uint8_t>> encrypted =
        Encrypt(webrtc::MediaType::VIDEO, frame, cipher);
    ASSERT_TRUE(encrypted);
    EXPECT_EQ(
        webrtc::H264::FindNaluIndices(*encrypted).size(),
        webrtc::H264::FindNaluIndices(frame).size());
    EXPECT_EQ(Decrypt(webrtc::MediaType::VIDEO, *encrypted, cipher), frame);
  }
}

TEST(FrameCryptoTest, WebRtcInterfacesUseTheFormat) {
  const std::vector<uint8_t> frame = FromHex(kH264Frame.frame);
  auto encryptor = webrtc::make_ref_counted<FrameEncryptor>(
      std::make_unique<AesGcmCipher>(FixedIvCipher()));
  auto decryptor = webrtc::make_ref_counted<FrameDecryptor>(
      std::make_unique<AesGcmCipher>(FixedIvCipher()));
  std::vector<uint8_t> encrypted(
      encryptor->GetMaxCiphertextByteSize(webrtc::MediaType::VIDEO,
                                          frame.size()));
  size_t written = 0;
  ASSERT_EQ(encryptor->Encrypt(webrtc::MediaType::VIDEO, 0, {}, frame,
                               encrypted, &written),
            0);
  encrypted.resize(written);
  EXPECT_EQ(encrypted, FromHex(kH264Frame.encrypted));
  std::vector<uint8_t> decrypted(decryptor->GetMaxPlaintextByteSize(
      webrtc::MediaType::VIDEO, encrypted.size()));
  const webrtc::FrameDecryptorInterface::Result result = decryptor->Decrypt(
      webrtc::MediaType::VIDEO, {}, {}, encrypted, decrypted);
  ASSERT_TRUE(result.IsOk());
  decrypted.resize(result.bytes_written);
  EXPECT_EQ(decrypted, frame);
}

}
}
