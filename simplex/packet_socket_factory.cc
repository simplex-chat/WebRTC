#include "simplex/packet_socket_factory.h"

#include <cerrno>
#include <utility>

#include "absl/functional/any_invocable.h"
#include "api/task_queue/pending_task_safety_flag.h"
#include "api/task_queue/task_queue_base.h"
#include "p2p/base/async_stun_tcp_socket.h"
#include "p2p/base/basic_packet_socket_factory.h"
#include "rtc_base/async_socket.h"
#include "rtc_base/async_tcp_socket.h"
#include "rtc_base/async_udp_socket.h"
#include "rtc_base/socket.h"
#include "rtc_base/socket_factory.h"
#include "rtc_base/ssl_adapter.h"
#include "rtc_base/thread.h"

namespace simplex {

namespace {

webrtc::SocketFactory* CurrentSocketFactory() {
  return webrtc::Thread::Current()->socketserver();
}

std::optional<Addresses> ParseAddresses(const Json::Value& value) {
  if (value.isNull()) {
    return Addresses::kAll;
  }
  if (!value.isString()) {
    return std::nullopt;
  }
  const std::string name = value.asString();
  if (name == "all") {
    return Addresses::kAll;
  }
  if (name == "private") {
    return Addresses::kPrivate;
  }
  if (name == "none") {
    return Addresses::kNone;
  }
  return std::nullopt;
}

std::optional<SocksProxy> ParseProxy(const Json::Value& value) {
  const Json::Value& host = value["host"];
  const Json::Value& port = value["port"];
  if (!host.isString() || !port.isInt() || port.asInt() <= 0 ||
      port.asInt() > 65535) {
    return std::nullopt;
  }
  SocksProxy proxy{webrtc::SocketAddress(host.asString(), port.asInt()),
                   value.get("username", "").asString(),
                   value.get("password", "").asString()};
  return proxy;
}

int Bind(webrtc::Socket& socket,
         const webrtc::SocketAddress& local_address,
         uint16_t min_port,
         uint16_t max_port) {
  if (min_port == 0 && max_port == 0) {
    return socket.Bind(local_address);
  }
  int result = -1;
  for (int port = min_port; result < 0 && port <= max_port; ++port) {
    result = socket.Bind(webrtc::SocketAddress(local_address.ipaddr(), port));
  }
  return result;
}

class PrivateDestinationSocket : public webrtc::AsyncSocketAdapter {
 public:
  explicit PrivateDestinationSocket(webrtc::Socket* socket)
      : webrtc::AsyncSocketAdapter(socket) {}

  int SendTo(const void* data,
             size_t size,
             const webrtc::SocketAddress& address) override {
    if (!address.IsPrivateIP()) {
      SetError(EACCES);
      return -1;
    }
    return webrtc::AsyncSocketAdapter::SendTo(data, size, address);
  }
};

class FailedDnsResult : public webrtc::AsyncDnsResolverResult {
 public:
  bool GetResolvedAddress(int family,
                          webrtc::SocketAddress* address) const override {
    return false;
  }
  int GetError() const override { return -1; }
};

class FailingDnsResolver : public webrtc::AsyncDnsResolverInterface {
 public:
  void Start(const webrtc::SocketAddress& address,
             absl::AnyInvocable<void()> callback) override {
    Fail(std::move(callback));
  }

  void Start(const webrtc::SocketAddress& address,
             int family,
             absl::AnyInvocable<void()> callback) override {
    Fail(std::move(callback));
  }

  const webrtc::AsyncDnsResolverResult& result() const override {
    return result_;
  }

 private:
  void Fail(absl::AnyInvocable<void()> callback) {
    webrtc::TaskQueueBase::Current()->PostTask(webrtc::SafeTask(
        safety_.flag(),
        [callback = std::move(callback)]() mutable { callback(); }));
  }

  FailedDnsResult result_;
  webrtc::ScopedTaskSafety safety_;
};

}

std::optional<NetworkPolicy> ParseNetworkPolicy(const Json::Value& config) {
  if (!config.isObject()) {
    return std::nullopt;
  }
  NetworkPolicy policy;
  const Json::Value& proxy = config["proxy"];
  if (!proxy.isNull()) {
    policy.proxy = ParseProxy(proxy);
    if (!policy.proxy) {
      return std::nullopt;
    }
  }
  const std::optional<Addresses> host_candidates =
      ParseAddresses(config["hostCandidates"]);
  const std::optional<Addresses> udp = ParseAddresses(config["udp"]);
  if (!host_candidates || !udp) {
    return std::nullopt;
  }
  policy.host_candidates = *host_candidates;
  policy.udp = *udp;
  return policy;
}

PolicyPacketSocketFactory::PolicyPacketSocketFactory(NetworkPolicy policy)
    : policy_(std::move(policy)) {}

std::unique_ptr<webrtc::AsyncPacketSocket>
PolicyPacketSocketFactory::CreateUdpSocket(
    const webrtc::Environment& env,
    const webrtc::SocketAddress& local_address,
    uint16_t min_port,
    uint16_t max_port) {
  if (policy_.udp == Addresses::kNone || !AllowsLocalAddress(local_address)) {
    return nullptr;
  }
  if (policy_.udp == Addresses::kAll) {
    return webrtc::BasicPacketSocketFactory(CurrentSocketFactory())
        .CreateUdpSocket(env, local_address, min_port, max_port);
  }
  std::unique_ptr<webrtc::Socket> socket(
      CurrentSocketFactory()->Create(local_address.family(), SOCK_DGRAM));
  if (!socket || Bind(*socket, local_address, min_port, max_port) < 0) {
    return nullptr;
  }
  return std::make_unique<webrtc::AsyncUDPSocket>(
      env, std::make_unique<PrivateDestinationSocket>(socket.release()));
}

std::unique_ptr<webrtc::AsyncListenSocket>
PolicyPacketSocketFactory::CreateServerTcpSocket(
    const webrtc::Environment& env,
    const webrtc::SocketAddress& local_address,
    uint16_t min_port,
    uint16_t max_port,
    int opts) {
  if (!AllowsLocalAddress(local_address)) {
    return nullptr;
  }
  return webrtc::BasicPacketSocketFactory(CurrentSocketFactory())
      .CreateServerTcpSocket(env, local_address, min_port, max_port, opts);
}

std::unique_ptr<webrtc::AsyncPacketSocket>
PolicyPacketSocketFactory::CreateClientTcpSocket(
    const webrtc::Environment& env,
    const webrtc::SocketAddress& local_address,
    const webrtc::SocketAddress& remote_address,
    const webrtc::PacketSocketTcpOptions& tcp_options) {
  if (!policy_.proxy) {
    return webrtc::BasicPacketSocketFactory(CurrentSocketFactory())
        .CreateClientTcpSocket(env, local_address, remote_address, tcp_options);
  }
  std::unique_ptr<webrtc::Socket> tcp(CurrentSocketFactory()->Create(
      policy_.proxy->address.family(), SOCK_STREAM));
  if (!tcp) {
    return nullptr;
  }
  tcp->SetOption(webrtc::Socket::OPT_NODELAY, 1);
  std::unique_ptr<webrtc::Socket> socket =
      std::make_unique<Socks5Socket>(tcp.release(), *policy_.proxy);

  const int tls = tcp_options.opts & (webrtc::PacketSocketFactory::OPT_TLS |
                                      webrtc::PacketSocketFactory::OPT_TLS_INSECURE);
  if (tls != 0) {
    std::unique_ptr<webrtc::SSLAdapter> ssl(
        webrtc::SSLAdapter::Create(socket.release()));
    if (!ssl) {
      return nullptr;
    }
    ssl->SetIgnoreBadCert(
        (tls & webrtc::PacketSocketFactory::OPT_TLS_INSECURE) != 0);
    ssl->SetAlpnProtocols(tcp_options.tls_alpn_protocols);
    ssl->SetEllipticCurves(tcp_options.tls_elliptic_curves);
    ssl->SetCertVerifier(tcp_options.tls_cert_verifier);
    if (ssl->StartSSL(remote_address.hostname()) != 0) {
      return nullptr;
    }
    socket = std::move(ssl);
  }

  if (socket->Connect(remote_address) < 0) {
    return nullptr;
  }
  if (tcp_options.opts & webrtc::PacketSocketFactory::OPT_STUN) {
    return std::make_unique<webrtc::AsyncStunTCPSocket>(env, std::move(socket));
  }
  return std::make_unique<webrtc::AsyncTCPSocket>(env, std::move(socket));
}

std::unique_ptr<webrtc::AsyncDnsResolverInterface>
PolicyPacketSocketFactory::CreateAsyncDnsResolver() {
  if (policy_.proxy) {
    return std::make_unique<FailingDnsResolver>();
  }
  return webrtc::BasicPacketSocketFactory(CurrentSocketFactory())
      .CreateAsyncDnsResolver();
}

std::unique_ptr<webrtc::AsyncPacketSocket>
PolicyPacketSocketFactory::CreateClientUdpSocket(
    const webrtc::Environment& env,
    const webrtc::SocketAddress& local_address,
    const webrtc::SocketAddress& remote_address,
    uint16_t min_port,
    uint16_t max_port,
    const webrtc::PacketSocketTcpOptions& options) {
  if (policy_.udp != Addresses::kAll || !AllowsLocalAddress(local_address)) {
    return nullptr;
  }
  return webrtc::BasicPacketSocketFactory(CurrentSocketFactory())
      .CreateClientUdpSocket(env, local_address, remote_address, min_port,
                             max_port, options);
}

bool PolicyPacketSocketFactory::AllowsLocalAddress(
    const webrtc::SocketAddress& address) const {
  switch (policy_.host_candidates) {
    case Addresses::kAll:
      return true;
    case Addresses::kPrivate:
      return address.IsAnyIP() || address.IsPrivateIP();
    case Addresses::kNone:
      return false;
  }
  return false;
}

}
