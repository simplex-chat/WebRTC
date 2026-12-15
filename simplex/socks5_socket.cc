#include "simplex/socks5_socket.h"

#include <cerrno>
#include <cstdint>
#include <cstring>
#include <utility>

#include "rtc_base/ip_address.h"
#include "rtc_base/logging.h"

namespace simplex {

namespace {

constexpr char kVersion = 5;
constexpr char kNoAuth = 0;
constexpr char kUserPass = 2;
constexpr char kUserPassVersion = 1;
constexpr char kConnect = 1;
constexpr char kIpv4 = 1;
constexpr char kDomain = 3;
constexpr char kIpv6 = 4;
constexpr size_t kMaxField = 255;

void Consume(char* data, size_t* len, size_t consumed) {
  *len -= consumed;
  if (*len > 0) {
    std::memmove(data, data + consumed, *len);
  }
}

void AppendField(std::string& bytes, const std::string& field) {
  bytes.push_back(static_cast<char>(field.size()));
  bytes.append(field);
}

}

Socks5Socket::Socks5Socket(webrtc::Socket* socket, SocksProxy proxy)
    : webrtc::BufferedReadAdapter(socket, 1024), proxy_(std::move(proxy)) {}

int Socks5Socket::Connect(const webrtc::SocketAddress& destination) {
  if (proxy_.username.size() > kMaxField || proxy_.password.size() > kMaxField ||
      destination.hostname().size() > kMaxField) {
    SetError(EINVAL);
    return -1;
  }
  destination_ = destination;
  state_ = State::kMethod;
  BufferInput(true);
  return BufferedReadAdapter::Connect(proxy_.address);
}

webrtc::SocketAddress Socks5Socket::GetRemoteAddress() const {
  return destination_;
}

webrtc::Socket::ConnState Socks5Socket::GetState() const {
  switch (state_) {
    case State::kOpen:
      return BufferedReadAdapter::GetState();
    case State::kIdle:
    case State::kFailed:
      return CS_CLOSED;
    default:
      return CS_CONNECTING;
  }
}

int Socks5Socket::Close() {
  state_ = State::kIdle;
  return BufferedReadAdapter::Close();
}

void Socks5Socket::OnConnectEvent(webrtc::Socket* socket) {
  const char method = proxy_.username.empty() ? kNoAuth : kUserPass;
  SendBytes(std::string{kVersion, 1, method});
}

void Socks5Socket::ProcessInput(char* data, size_t* len) {
  switch (state_) {
    case State::kMethod: {
      if (*len < 2) {
        return;
      }
      const char method = data[1];
      if (data[0] != kVersion) {
        Fail();
      } else if (method == kNoAuth && proxy_.username.empty()) {
        Consume(data, len, 2);
        SendConnectRequest();
      } else if (method == kUserPass && !proxy_.username.empty()) {
        Consume(data, len, 2);
        SendAuth();
      } else {
        Fail();
      }
      return;
    }
    case State::kAuth: {
      if (*len < 2) {
        return;
      }
      if (data[1] != 0) {
        Fail();
        return;
      }
      Consume(data, len, 2);
      SendConnectRequest();
      return;
    }
    case State::kReply: {
      if (*len < 5) {
        return;
      }
      if (data[0] != kVersion || data[1] != 0) {
        Fail();
        return;
      }
      size_t size;
      switch (data[3]) {
        case kIpv4:
          size = 10;
          break;
        case kIpv6:
          size = 22;
          break;
        case kDomain:
          size = 7 + static_cast<uint8_t>(data[4]);
          break;
        default:
          Fail();
          return;
      }
      if (*len < size) {
        return;
      }
      Open(data, len, size);
      return;
    }
    default:
      return;
  }
}

bool Socks5Socket::SendBytes(const std::string& bytes) {
  if (DirectSend(bytes.data(), bytes.size()) != static_cast<int>(bytes.size())) {
    Fail();
    return false;
  }
  return true;
}

void Socks5Socket::SendAuth() {
  std::string request{kUserPassVersion};
  AppendField(request, proxy_.username);
  AppendField(request, proxy_.password);
  state_ = State::kAuth;
  SendBytes(request);
}

void Socks5Socket::SendConnectRequest() {
  std::string request{kVersion, kConnect, 0};
  if (destination_.IsUnresolvedIP()) {
    request.push_back(kDomain);
    AppendField(request, destination_.hostname());
  } else {
    const webrtc::IPAddress ip = destination_.ipaddr();
    if (ip.family() == AF_INET) {
      const in_addr address = ip.ipv4_address();
      request.push_back(kIpv4);
      request.append(reinterpret_cast<const char*>(&address), sizeof(address));
    } else {
      const in6_addr address = ip.ipv6_address();
      request.push_back(kIpv6);
      request.append(reinterpret_cast<const char*>(&address), sizeof(address));
    }
  }
  const uint16_t port = destination_.port();
  request.push_back(static_cast<char>(port >> 8));
  request.push_back(static_cast<char>(port & 0xff));
  state_ = State::kReply;
  SendBytes(request);
}

void Socks5Socket::Fail() {
  RTC_LOG(LS_WARNING) << "SOCKS5 connection to "
                      << destination_.ToSensitiveString() << " failed";
  state_ = State::kFailed;
  BufferInput(false);
  BufferedReadAdapter::Close();
  SetError(ECONNREFUSED);
  NotifyCloseEvent(this, ECONNREFUSED);
}

void Socks5Socket::Open(char* data, size_t* len, size_t consumed) {
  Consume(data, len, consumed);
  state_ = State::kOpen;
  BufferInput(false);
  const bool remainder = *len > 0;
  NotifyConnectEvent(this);
  if (remainder) {
    NotifyReadEvent(this);
  }
}

}
