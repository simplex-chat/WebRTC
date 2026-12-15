#include "simplex/sxrtc.h"

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "api/candidate.h"
#include "api/units/time_delta.h"
#include "api/units/timestamp.h"
#include "json/json.h"
#include "p2p/base/candidate_pair_interface.h"
#include "rtc_base/event.h"
#include "rtc_base/network_constants.h"
#include "rtc_base/socket_address.h"
#include "rtc_base/time_utils.h"
#include "simplex/json.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace simplex {
namespace {

constexpr char kDirectConfig[] =
    R"({"iceServers":[],"iceTransportPolicy":"all","hostCandidates":"all","udp":"all","proxy":null})";
constexpr char kProxyConfig[] =
    R"({"iceServers":[],"iceTransportPolicy":"all","hostCandidates":"private","udp":"private","proxy":{"host":"127.0.0.1","port":9,"username":"u","password":"p"}})";
constexpr int64_t kTimeoutMs = 30000;

void Wake(int capability, void* event) {
  static_cast<webrtc::Event*>(event)->Set();
}

webrtc::Event& WakeEvent() {
  static webrtc::Event* event = new webrtc::Event();
  return *event;
}

struct Peer {
  sxrtc_id id = 0;
  bool remote_set = false;
  std::vector<std::string> pending_candidates;
  bool open = false;
  std::optional<int64_t> path;
  std::vector<std::string> messages;
  bool closed = false;
};

class Loopback {
 public:
  Loopback(const char* config_a, const char* config_b) : api_(SxrtcApi()) {
    a_.id = api_->pc_create(config_a);
    b_.id = api_->pc_create(config_b);
  }

  bool Created() const { return a_.id != 0 && b_.id != 0; }

  Peer& a() { return a_; }
  Peer& b() { return b_; }
  const sxrtc_api& api() const { return *api_; }

  bool RunUntil(const std::function<bool()>& done) {
    const int64_t deadline = webrtc::TimeMillis() + kTimeoutMs;
    while (true) {
      Drain();
      if (done()) {
        return true;
      }
      const int64_t remaining = deadline - webrtc::TimeMillis();
      if (remaining <= 0) {
        return false;
      }
      WakeEvent().Reset();
      api_->events_arm(Wake, &WakeEvent());
      WakeEvent().Wait(webrtc::TimeDelta::Millis(remaining));
    }
  }

 private:
  Peer& PeerOf(sxrtc_id id) { return id == a_.id ? a_ : b_; }
  Peer& OtherOf(sxrtc_id id) { return id == a_.id ? b_ : a_; }

  void Drain() {
    sxrtc_event events[16];
    size_t count;
    while ((count = api_->events_poll(events, 16)) > 0) {
      for (size_t i = 0; i < count; ++i) {
        const std::string data(reinterpret_cast<const char*>(events[i].data),
                               events[i].len);
        api_->free(events[i].data);
        Handle(events[i], data);
      }
    }
  }

  void Handle(const sxrtc_event& event, const std::string& data) {
    Peer& peer = PeerOf(event.pc);
    Peer& other = OtherOf(event.pc);
    switch (event.type) {
      case SXRTC_LOCAL_SDP: {
        ASSERT_EQ(api_->pc_set_remote(other.id, data.c_str()), 0);
        other.remote_set = true;
        for (const std::string& candidate : other.pending_candidates) {
          AddCandidate(other, candidate);
        }
        other.pending_candidates.clear();
        const std::optional<Json::Value> json = ParseJson(data);
        ASSERT_TRUE(json);
        if ((*json)["type"].asString() == "offer") {
          ASSERT_EQ(api_->pc_create_answer(other.id), 0);
        }
        break;
      }
      case SXRTC_LOCAL_CANDIDATE:
        if (other.remote_set) {
          AddCandidate(other, data);
        } else {
          other.pending_candidates.push_back(data);
        }
        break;
      case SXRTC_SELECTED_PAIR:
        peer.path = event.value;
        break;
      case SXRTC_DC_OPEN:
        peer.open = true;
        break;
      case SXRTC_DC_MESSAGE:
        peer.messages.push_back(data);
        break;
      case SXRTC_CLOSED:
        peer.closed = true;
        break;
      default:
        break;
    }
  }

  void AddCandidate(const Peer& peer, const std::string& candidate) {
    EXPECT_EQ(api_->pc_add_candidates(peer.id, ("[" + candidate + "]").c_str()),
              0);
  }

  const sxrtc_api* const api_;
  Peer a_;
  Peer b_;
};

void ConnectAndExchange(const char* config) {
  Loopback loopback(config, config);
  ASSERT_TRUE(loopback.Created());
  ASSERT_EQ(loopback.api().pc_create_offer(loopback.a().id, 0), 0);
  ASSERT_TRUE(loopback.RunUntil([&] {
    return loopback.a().open && loopback.b().open && loopback.a().path &&
           loopback.b().path;
  }));
  EXPECT_NE(*loopback.a().path, SXRTC_PATH_RELAY);
  EXPECT_NE(*loopback.b().path, SXRTC_PATH_RELAY);

  const std::string hello = "hello";
  const std::string large(200000, 'x');
  ASSERT_EQ(loopback.api().dc_send(
                loopback.a().id, reinterpret_cast<const uint8_t*>(hello.data()),
                hello.size()),
            0);
  ASSERT_EQ(loopback.api().dc_send(
                loopback.b().id, reinterpret_cast<const uint8_t*>(large.data()),
                large.size()),
            0);
  ASSERT_TRUE(loopback.RunUntil([&] {
    return !loopback.a().messages.empty() && !loopback.b().messages.empty();
  }));
  EXPECT_EQ(loopback.b().messages[0], hello);
  EXPECT_EQ(loopback.a().messages[0], large);

  loopback.api().pc_close(loopback.a().id);
  loopback.api().pc_close(loopback.b().id);
  EXPECT_TRUE(loopback.RunUntil(
      [&] { return loopback.a().closed && loopback.b().closed; }));
}

TEST(SxrtcTest, DataChannelOverLoopback) {
  ConnectAndExchange(kDirectConfig);
}

TEST(SxrtcTest, ProxyPolicyKeepsThePrivatePath) {
  ConnectAndExchange(kProxyConfig);
}

TEST(SxrtcTest, RejectsInvalidConfiguration) {
  EXPECT_EQ(SxrtcApi()->pc_create("{"), 0u);
  EXPECT_EQ(SxrtcApi()->pc_create(R"({"udp":"some"})"), 0u);
  EXPECT_EQ(SxrtcApi()->pc_create(R"({"proxy":{"host":"127.0.0.1"}})"), 0u);
}

webrtc::Candidate MakeCandidate(const char* ip,
                                webrtc::IceCandidateType type,
                                webrtc::AdapterType network_type) {
  webrtc::Candidate candidate;
  candidate.set_address(webrtc::SocketAddress(ip, 5000));
  candidate.set_type(type);
  candidate.set_network_type(network_type);
  return candidate;
}

int64_t Path(const webrtc::Candidate& local, const webrtc::Candidate& remote) {
  webrtc::CandidatePair pair;
  pair.local = local;
  pair.remote = remote;
  return SelectedPairPath(pair);
}

TEST(SxrtcTest, SelectedPairPath) {
  const webrtc::Candidate lan_host =
      MakeCandidate("192.168.1.2", webrtc::IceCandidateType::kHost,
                    webrtc::ADAPTER_TYPE_WIFI);
  const webrtc::Candidate lan_peer =
      MakeCandidate("192.168.1.3", webrtc::IceCandidateType::kPrflx,
                    webrtc::ADAPTER_TYPE_UNKNOWN);
  const webrtc::Candidate vpn_host =
      MakeCandidate("10.8.0.2", webrtc::IceCandidateType::kHost,
                    webrtc::ADAPTER_TYPE_VPN);
  const webrtc::Candidate public_peer =
      MakeCandidate("203.0.113.5", webrtc::IceCandidateType::kSrflx,
                    webrtc::ADAPTER_TYPE_UNKNOWN);
  const webrtc::Candidate relay =
      MakeCandidate("198.51.100.7", webrtc::IceCandidateType::kRelay,
                    webrtc::ADAPTER_TYPE_ETHERNET);
  EXPECT_EQ(Path(lan_host, lan_peer), SXRTC_PATH_LOCAL);
  EXPECT_EQ(Path(vpn_host, lan_peer), SXRTC_PATH_DIRECT);
  EXPECT_EQ(Path(lan_host, public_peer), SXRTC_PATH_DIRECT);
  EXPECT_EQ(Path(relay, lan_peer), SXRTC_PATH_RELAY);
  EXPECT_EQ(Path(lan_host, relay), SXRTC_PATH_RELAY);
}

}
}
