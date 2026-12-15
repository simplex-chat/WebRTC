#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <chrono>
#include <cstdint>
#include <future>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "api/environment/environment.h"
#include "api/environment/environment_factory.h"
#include "api/packet_socket_factory.h"
#include "api/units/time_delta.h"
#include "rtc_base/async_packet_socket.h"
#include "rtc_base/event.h"
#include "rtc_base/network/received_packet.h"
#include "rtc_base/socket_address.h"
#include "rtc_base/thread.h"
#include "simplex/packet_socket_factory.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace simplex {
namespace {

constexpr webrtc::TimeDelta kTimeout = webrtc::TimeDelta::Seconds(10);

bool ReadExact(int fd, uint8_t* data, size_t size) {
  size_t done = 0;
  while (done < size) {
    const ssize_t n = recv(fd, data + done, size - done, 0);
    if (n <= 0) {
      return false;
    }
    done += static_cast<size_t>(n);
  }
  return true;
}

std::string ReadField(int fd) {
  uint8_t size = 0;
  if (!ReadExact(fd, &size, 1)) {
    return std::string();
  }
  std::string field(size, '\0');
  ReadExact(fd, reinterpret_cast<uint8_t*>(field.data()), size);
  return field;
}

struct Handshake {
  std::string credentials;
  std::string destination;
};

class FakeSocksProxy {
 public:
  FakeSocksProxy() {
    listener_ = socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in address = {};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    bind(listener_, reinterpret_cast<sockaddr*>(&address), sizeof(address));
    listen(listener_, 1);
    socklen_t size = sizeof(address);
    getsockname(listener_, reinterpret_cast<sockaddr*>(&address), &size);
    port_ = ntohs(address.sin_port);
    server_ = std::thread([this] { Serve(); });
  }

  ~FakeSocksProxy() {
    shutdown(listener_, SHUT_RDWR);
    close(listener_);
    server_.join();
  }

  uint16_t port() const { return port_; }

  std::future<Handshake> handshake() { return handshake_.get_future(); }

 private:
  void Serve() {
    const int fd = accept(listener_, nullptr, nullptr);
    if (fd < 0) {
      return;
    }
    Handshake handshake;
    uint8_t header[4];
    ReadExact(fd, header, 2);
    std::vector<uint8_t> methods(header[1]);
    ReadExact(fd, methods.data(), methods.size());
    const uint8_t method_reply[] = {5, 2};
    send(fd, method_reply, sizeof(method_reply), 0);
    ReadExact(fd, header, 1);
    handshake.credentials = ReadField(fd);
    handshake.credentials += ":" + ReadField(fd);
    const uint8_t auth_reply[] = {1, 0};
    send(fd, auth_reply, sizeof(auth_reply), 0);
    ReadExact(fd, header, 4);
    if (header[3] == 3) {
      handshake.destination = ReadField(fd);
    } else {
      uint8_t ip[4];
      ReadExact(fd, ip, sizeof(ip));
      char text[INET_ADDRSTRLEN];
      inet_ntop(AF_INET, ip, text, sizeof(text));
      handshake.destination = text;
    }
    uint8_t port[2];
    ReadExact(fd, port, sizeof(port));
    handshake.destination += ":" + std::to_string(port[0] << 8 | port[1]);
    const uint8_t connect_reply[] = {5, 0, 0, 1, 0, 0, 0, 0, 0, 0};
    send(fd, connect_reply, sizeof(connect_reply), 0);
    handshake_.set_value(handshake);
    uint8_t buffer[4096];
    ssize_t n;
    while ((n = recv(fd, buffer, sizeof(buffer), 0)) > 0) {
      send(fd, buffer, static_cast<size_t>(n), 0);
    }
    close(fd);
  }

  int listener_;
  uint16_t port_;
  std::promise<Handshake> handshake_;
  std::thread server_;
};

NetworkPolicy ProxyPolicy(uint16_t port) {
  NetworkPolicy policy;
  policy.proxy =
      SocksProxy{webrtc::SocketAddress("127.0.0.1", port), "user", "secret"};
  return policy;
}

std::string EchoThroughProxy(const webrtc::SocketAddress& destination,
                             FakeSocksProxy& proxy) {
  std::unique_ptr<webrtc::Thread> thread =
      webrtc::Thread::CreateWithSocketServer();
  thread->Start();
  const webrtc::Environment env = webrtc::CreateEnvironment();
  webrtc::Event connected;
  webrtc::Event received;
  std::string payload;
  std::unique_ptr<webrtc::AsyncPacketSocket> socket;
  thread->BlockingCall([&] {
    PolicyPacketSocketFactory factory(ProxyPolicy(proxy.port()));
    socket = factory.CreateClientTcpSocket(env, webrtc::SocketAddress(),
                                           destination,
                                           webrtc::PacketSocketTcpOptions());
    if (!socket) {
      return;
    }
    socket->SubscribeConnect(&connected, [&](webrtc::AsyncPacketSocket*) {
      connected.Set();
    });
    socket->RegisterReceivedPacketCallback(
        [&](webrtc::AsyncPacketSocket*, const webrtc::ReceivedIpPacket& packet) {
          payload.assign(packet.payload().begin(), packet.payload().end());
          received.Set();
        });
  });
  if (!socket || !connected.Wait(kTimeout)) {
    return "not connected";
  }
  thread->BlockingCall([&] {
    const std::string ping = "ping";
    socket->Send(ping.data(), ping.size(), webrtc::AsyncSocketPacketOptions());
  });
  const bool echoed = received.Wait(kTimeout);
  thread->BlockingCall([&] { socket.reset(); });
  return echoed ? payload : "not echoed";
}

TEST(SocksTest, ConnectsByHostNameThroughTheProxy) {
  FakeSocksProxy proxy;
  std::future<Handshake> handshake = proxy.handshake();
  EXPECT_EQ(EchoThroughProxy(webrtc::SocketAddress("turn.example", 443), proxy),
            "ping");
  ASSERT_EQ(handshake.wait_for(std::chrono::seconds(10)),
            std::future_status::ready);
  const Handshake result = handshake.get();
  EXPECT_EQ(result.credentials, "user:secret");
  EXPECT_EQ(result.destination, "turn.example:443");
}

TEST(SocksTest, ConnectsByAddressThroughTheProxy) {
  FakeSocksProxy proxy;
  std::future<Handshake> handshake = proxy.handshake();
  EXPECT_EQ(EchoThroughProxy(webrtc::SocketAddress("192.0.2.1", 3478), proxy),
            "ping");
  ASSERT_EQ(handshake.wait_for(std::chrono::seconds(10)),
            std::future_status::ready);
  EXPECT_EQ(handshake.get().destination, "192.0.2.1:3478");
}

TEST(SocksTest, PolicyLimitsUdp) {
  std::unique_ptr<webrtc::Thread> thread =
      webrtc::Thread::CreateWithSocketServer();
  thread->Start();
  const webrtc::Environment env = webrtc::CreateEnvironment();
  thread->BlockingCall([&] {
    NetworkPolicy none = ProxyPolicy(9);
    none.host_candidates = Addresses::kNone;
    none.udp = Addresses::kNone;
    EXPECT_EQ(PolicyPacketSocketFactory(none).CreateUdpSocket(
                  env, webrtc::SocketAddress("127.0.0.1", 0), 0, 0),
              nullptr);

    NetworkPolicy private_only = ProxyPolicy(9);
    private_only.host_candidates = Addresses::kPrivate;
    private_only.udp = Addresses::kPrivate;
    PolicyPacketSocketFactory factory(private_only);
    EXPECT_EQ(factory.CreateUdpSocket(
                  env, webrtc::SocketAddress("203.0.113.1", 0), 0, 0),
              nullptr);
    std::unique_ptr<webrtc::AsyncPacketSocket> udp = factory.CreateUdpSocket(
        env, webrtc::SocketAddress("127.0.0.1", 0), 0, 0);
    ASSERT_NE(udp, nullptr);
    const uint8_t data[] = {1, 2, 3};
    EXPECT_LT(udp->SendTo(data, sizeof(data),
                          webrtc::SocketAddress("8.8.8.8", 53),
                          webrtc::AsyncSocketPacketOptions()),
              0);
    EXPECT_EQ(udp->SendTo(data, sizeof(data), udp->GetLocalAddress(),
                          webrtc::AsyncSocketPacketOptions()),
              static_cast<int>(sizeof(data)));
  });
}

TEST(SocksTest, NamesAreNotResolvedLocallyWithAProxy) {
  std::unique_ptr<webrtc::Thread> thread =
      webrtc::Thread::CreateWithSocketServer();
  thread->Start();
  webrtc::Event done;
  std::unique_ptr<webrtc::AsyncDnsResolverInterface> resolver;
  thread->BlockingCall([&] {
    resolver = PolicyPacketSocketFactory(ProxyPolicy(9)).CreateAsyncDnsResolver();
    resolver->Start(webrtc::SocketAddress("turn.example", 443),
                    [&] { done.Set(); });
  });
  ASSERT_TRUE(done.Wait(kTimeout));
  thread->BlockingCall([&] {
    webrtc::SocketAddress address;
    EXPECT_NE(resolver->result().GetError(), 0);
    EXPECT_FALSE(resolver->result().GetResolvedAddress(AF_INET, &address));
    resolver.reset();
  });
}

}
}
