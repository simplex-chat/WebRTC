#ifndef SIMPLEX_PACKET_SOCKET_FACTORY_H_
#define SIMPLEX_PACKET_SOCKET_FACTORY_H_

#include <cstdint>
#include <memory>
#include <optional>
#include <string>

#include "api/async_dns_resolver.h"
#include "api/environment/environment.h"
#include "api/packet_socket_factory.h"
#include "json/json.h"
#include "rtc_base/async_packet_socket.h"
#include "rtc_base/socket_address.h"
#include "simplex/socks5_socket.h"

namespace simplex {

enum class Addresses { kAll, kPrivate, kNone };

struct NetworkPolicy {
  std::optional<SocksProxy> proxy;
  Addresses host_candidates = Addresses::kAll;
  Addresses udp = Addresses::kAll;
};

std::optional<NetworkPolicy> ParseNetworkPolicy(const Json::Value& config);

class PolicyPacketSocketFactory : public webrtc::PacketSocketFactory {
 public:
  explicit PolicyPacketSocketFactory(NetworkPolicy policy);

  std::unique_ptr<webrtc::AsyncPacketSocket> CreateUdpSocket(
      const webrtc::Environment& env,
      const webrtc::SocketAddress& local_address,
      uint16_t min_port,
      uint16_t max_port) override;

  std::unique_ptr<webrtc::AsyncListenSocket> CreateServerTcpSocket(
      const webrtc::Environment& env,
      const webrtc::SocketAddress& local_address,
      uint16_t min_port,
      uint16_t max_port,
      int opts) override;

  std::unique_ptr<webrtc::AsyncPacketSocket> CreateClientTcpSocket(
      const webrtc::Environment& env,
      const webrtc::SocketAddress& local_address,
      const webrtc::SocketAddress& remote_address,
      const webrtc::PacketSocketTcpOptions& tcp_options) override;

  std::unique_ptr<webrtc::AsyncDnsResolverInterface> CreateAsyncDnsResolver()
      override;

  std::unique_ptr<webrtc::AsyncPacketSocket> CreateClientUdpSocket(
      const webrtc::Environment& env,
      const webrtc::SocketAddress& local_address,
      const webrtc::SocketAddress& remote_address,
      uint16_t min_port,
      uint16_t max_port,
      const webrtc::PacketSocketTcpOptions& options) override;

 private:
  bool AllowsLocalAddress(const webrtc::SocketAddress& address) const;

  const NetworkPolicy policy_;
};

}

#endif
