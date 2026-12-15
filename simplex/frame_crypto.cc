#include "simplex/frame_crypto.h"

#include <algorithm>
#include <utility>

#include "common_video/h264/h264_common.h"

namespace simplex {

namespace {

constexpr size_t kAudioClearBytes = 1;
constexpr size_t kVp8KeyFrameClearBytes = 10;
constexpr size_t kVp8DeltaFrameClearBytes = 3;
constexpr size_t kH264SliceClearBytes = 9;

bool IsVp8KeyFrame(std::span<const uint8_t> frame) {
  return (frame[0] & 1) == 0;
}

std::optional<std::vector<FramePart>> TailPart(std::span<const uint8_t> frame,
                                               size_t clear_bytes) {
  if (frame.size() < clear_bytes) {
    return std::nullopt;
  }
  return std::vector<FramePart>{{clear_bytes, frame.size() - clear_bytes}};
}

size_t H264ClearBytes(uint8_t nal_type, size_t payload_size) {
  switch (nal_type) {
    case webrtc::H264::kSps:
    case webrtc::H264::kPps:
      return payload_size;
    case 1:
    case 2:
    case 3:
    case 4:
    case webrtc::H264::kIdr:
      return std::min(payload_size, kH264SliceClearBytes);
    default:
      return std::min(payload_size, webrtc::H264::kNaluTypeSize);
  }
}

std::vector<FramePart> H264Parts(std::span<const uint8_t> frame) {
  std::vector<FramePart> parts;
  for (const webrtc::H264::NaluIndex& nalu :
       webrtc::H264::FindNaluIndices(frame)) {
    if (nalu.payload_size == 0) {
      continue;
    }
    const uint8_t nal_type =
        webrtc::H264::ParseNaluType(frame[nalu.payload_start_offset]);
    const size_t clear = H264ClearBytes(nal_type, nalu.payload_size);
    if (nalu.payload_size > clear) {
      parts.push_back(
          {nalu.payload_start_offset + clear, nalu.payload_size - clear});
    }
  }
  return parts;
}

bool SameNalus(std::span<const uint8_t> frame,
               std::span<const uint8_t> encrypted) {
  const std::vector<webrtc::H264::NaluIndex> before =
      webrtc::H264::FindNaluIndices(frame);
  const std::vector<webrtc::H264::NaluIndex> after =
      webrtc::H264::FindNaluIndices(encrypted);
  if (before.size() != after.size()) {
    return false;
  }
  for (size_t i = 0; i < before.size(); ++i) {
    const size_t growth = i + 1 == before.size() ? kTrailerSize : 0;
    if (before[i].start_offset != after[i].start_offset ||
        before[i].payload_start_offset != after[i].payload_start_offset ||
        before[i].payload_size + growth != after[i].payload_size) {
      return false;
    }
  }
  return true;
}

size_t TotalSize(const std::vector<FramePart>& parts) {
  size_t total = 0;
  for (const FramePart& part : parts) {
    total += part.size;
  }
  return total;
}

void Gather(std::span<const uint8_t> frame,
            const std::vector<FramePart>& parts,
            std::span<uint8_t> message) {
  size_t position = 0;
  for (const FramePart& part : parts) {
    std::ranges::copy(frame.subspan(part.offset, part.size),
                      message.subspan(position).begin());
    position += part.size;
  }
}

void Scatter(std::span<const uint8_t> message,
             const std::vector<FramePart>& parts,
             std::span<uint8_t> frame) {
  size_t position = 0;
  for (const FramePart& part : parts) {
    std::ranges::copy(message.subspan(position, part.size),
                      frame.subspan(part.offset).begin());
    position += part.size;
  }
}

}

bool IsH264Frame(std::span<const uint8_t> frame) {
  if (frame.size() >= 4 && frame[0] == 0 && frame[1] == 0 && frame[2] == 1) {
    return frame[3] < 0x80;
  }
  if (frame.size() >= 5 && frame[0] == 0 && frame[1] == 0 && frame[2] == 0 &&
      frame[3] == 1) {
    return frame[4] < 0x80;
  }
  return false;
}

std::optional<std::vector<FramePart>> EncryptedParts(
    webrtc::MediaType media_type,
    std::span<const uint8_t> frame) {
  switch (media_type) {
    case webrtc::MediaType::AUDIO:
      return TailPart(frame, kAudioClearBytes);
    case webrtc::MediaType::VIDEO:
      if (frame.empty()) {
        return std::nullopt;
      }
      if (IsH264Frame(frame)) {
        return H264Parts(frame);
      }
      return TailPart(frame, IsVp8KeyFrame(frame) ? kVp8KeyFrameClearBytes
                                                  : kVp8DeltaFrameClearBytes);
    default:
      return std::nullopt;
  }
}

std::optional<size_t> EncryptFrame(webrtc::MediaType media_type,
                                   std::span<const uint8_t> frame,
                                   std::span<uint8_t> out,
                                   MediaCipher& cipher) {
  const std::optional<std::vector<FramePart>> parts =
      EncryptedParts(media_type, frame);
  const size_t size = frame.size() + kTrailerSize;
  if (!parts || out.size() < size) {
    return std::nullopt;
  }
  const size_t total = TotalSize(*parts);
  std::vector<uint8_t> message(total + kTrailerSize);
  const bool h264 =
      media_type == webrtc::MediaType::VIDEO && IsH264Frame(frame);
  for (int attempt = 0; attempt < (h264 ? kMaxH264Attempts : 1); ++attempt) {
    Gather(frame, *parts, message);
    if (!cipher.Encrypt(message)) {
      return std::nullopt;
    }
    std::ranges::copy(frame, out.begin());
    Scatter(message, *parts, out);
    std::ranges::copy(std::span<const uint8_t>(message).subspan(total),
                      out.subspan(frame.size()).begin());
    if (!h264 || SameNalus(frame, out.first(size))) {
      return size;
    }
  }
  return std::nullopt;
}

std::optional<size_t> DecryptFrame(webrtc::MediaType media_type,
                                   std::span<const uint8_t> encrypted,
                                   std::span<uint8_t> out,
                                   MediaCipher& cipher) {
  if (encrypted.size() < kTrailerSize) {
    return std::nullopt;
  }
  const std::span<const uint8_t> body =
      encrypted.first(encrypted.size() - kTrailerSize);
  const std::optional<std::vector<FramePart>> parts =
      EncryptedParts(media_type, body);
  if (!parts || out.size() < body.size()) {
    return std::nullopt;
  }
  const size_t total = TotalSize(*parts);
  std::vector<uint8_t> message(total + kTrailerSize);
  Gather(body, *parts, message);
  std::ranges::copy(encrypted.subspan(body.size()),
                    std::span<uint8_t>(message).subspan(total).begin());
  if (!cipher.Decrypt(message)) {
    return std::nullopt;
  }
  std::ranges::copy(body, out.begin());
  Scatter(message, *parts, out);
  return body.size();
}

FrameEncryptor::FrameEncryptor(std::unique_ptr<MediaCipher> cipher)
    : cipher_(std::move(cipher)) {}

int FrameEncryptor::Encrypt(webrtc::MediaType media_type,
                            uint32_t ssrc,
                            std::span<const uint8_t> additional_data,
                            std::span<const uint8_t> frame,
                            std::span<uint8_t> encrypted_frame,
                            size_t* bytes_written) {
  const std::optional<size_t> size =
      EncryptFrame(media_type, frame, encrypted_frame, *cipher_);
  if (!size) {
    return -1;
  }
  *bytes_written = *size;
  return 0;
}

size_t FrameEncryptor::GetMaxCiphertextByteSize(webrtc::MediaType media_type,
                                                size_t frame_size) {
  return frame_size + kTrailerSize;
}

FrameDecryptor::FrameDecryptor(std::unique_ptr<MediaCipher> cipher)
    : cipher_(std::move(cipher)) {}

webrtc::FrameDecryptorInterface::Result FrameDecryptor::Decrypt(
    webrtc::MediaType media_type,
    const std::vector<uint32_t>& csrcs,
    std::span<const uint8_t> additional_data,
    std::span<const uint8_t> encrypted_frame,
    std::span<uint8_t> frame) {
  const std::optional<size_t> size =
      DecryptFrame(media_type, encrypted_frame, frame, *cipher_);
  if (!size) {
    return Result(Status::kFailedToDecrypt, 0);
  }
  return Result(Status::kOk, *size);
}

size_t FrameDecryptor::GetMaxPlaintextByteSize(webrtc::MediaType media_type,
                                               size_t encrypted_frame_size) {
  return encrypted_frame_size;
}

}
