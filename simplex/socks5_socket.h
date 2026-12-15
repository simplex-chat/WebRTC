#ifndef SIMPLEX_SOCKS5_SOCKET_H_
#define SIMPLEX_SOCKS5_SOCKET_H_

#include <cstddef>
#include <string>

#include "rtc_base/socket.h"
#include "rtc_base/socket_adapters.h"
#include "rtc_base/socket_address.h"

namespace simplex {

struct SocksProxy {
  webrtc::SocketAddress address;
  std::string username;
  std::string password;
};

class Socks5Socket : public webrtc::BufferedReadAdapter {
 public:
  Socks5Socket(webrtc::Socket* socket, SocksProxy proxy);

  int Connect(const webrtc::SocketAddress& destination) override;
  webrtc::SocketAddress GetRemoteAddress() const override;
  ConnState GetState() const override;
  int Close() override;

 protected:
  void OnConnectEvent(webrtc::Socket* socket) override;
  void ProcessInput(char* data, size_t* len) override;

 private:
  enum class State { kIdle, kMethod, kAuth, kReply, kOpen, kFailed };

  bool SendBytes(const std::string& bytes);
  void SendAuth();
  void SendConnectRequest();
  void Fail();
  void Open(char* data, size_t* len, size_t consumed);

  const SocksProxy proxy_;
  webrtc::SocketAddress destination_;
  State state_ = State::kIdle;
};

}

#endif
