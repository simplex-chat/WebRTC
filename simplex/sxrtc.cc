#include "simplex/sxrtc.h"

#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "api/candidate.h"
#include "api/create_modular_peer_connection_factory.h"
#include "api/data_channel_interface.h"
#include "api/jsep.h"
#include "api/make_ref_counted.h"
#include "api/peer_connection_interface.h"
#include "api/rtc_error.h"
#include "api/scoped_refptr.h"
#include "api/set_local_description_observer_interface.h"
#include "api/set_remote_description_observer_interface.h"
#include "api/units/time_delta.h"
#include "json/json.h"
#include "p2p/base/port.h"
#include "rtc_base/copy_on_write_buffer.h"
#include "rtc_base/event.h"
#include "rtc_base/logging.h"
#include "rtc_base/network_constants.h"
#include "rtc_base/thread.h"
#include "simplex/core.h"
#include "simplex/json.h"
#include "simplex/packet_socket_factory.h"

namespace simplex {

namespace {

constexpr uint32_t kAbiVersion = 1;
constexpr uint64_t kMaxBufferedAmount = 1024 * 1024;
constexpr webrtc::TimeDelta kRemoteDescriptionTimeout =
    webrtc::TimeDelta::Seconds(10);
constexpr int kDataChannelId = 0;
constexpr char kDataChannelLabel[] = "sx";

struct Event {
  uint32_t type;
  sxrtc_id pc;
  int64_t value;
  std::string data;
};

class EventQueue {
 public:
  void Push(uint32_t type, sxrtc_id pc, int64_t value, std::string data = "") {
    void (*wake)(int, void*) = nullptr;
    void* wake_arg = nullptr;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      events_.push_back({type, pc, value, std::move(data)});
      std::swap(wake, wake_);
      std::swap(wake_arg, wake_arg_);
    }
    if (wake != nullptr) {
      wake(-1, wake_arg);
    }
  }

  void Arm(void (*wake)(int, void*), void* wake_arg) {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      if (events_.empty()) {
        wake_ = wake;
        wake_arg_ = wake_arg;
        return;
      }
    }
    wake(-1, wake_arg);
  }

  size_t Poll(sxrtc_event* out, size_t max) {
    std::lock_guard<std::mutex> lock(mutex_);
    size_t count = 0;
    while (count < max && !events_.empty()) {
      Event& event = events_.front();
      uint8_t* data = nullptr;
      if (!event.data.empty()) {
        data = static_cast<uint8_t*>(std::malloc(event.data.size()));
        std::memcpy(data, event.data.data(), event.data.size());
      }
      out[count] = {event.type, event.pc, event.value, data, event.data.size()};
      events_.pop_front();
      ++count;
    }
    return count;
  }

 private:
  std::mutex mutex_;
  std::deque<Event> events_;
  void (*wake_)(int, void*) = nullptr;
  void* wake_arg_ = nullptr;
};

EventQueue& Events() {
  static EventQueue* events = new EventQueue();
  return *events;
}

std::optional<Json::Value> ParseCJson(const char* text) {
  if (text == nullptr) {
    return std::nullopt;
  }
  return ParseJson(text);
}

std::optional<webrtc::PeerConnectionInterface::RTCConfiguration>
ParseRtcConfiguration(const Json::Value& config) {
  webrtc::PeerConnectionInterface::RTCConfiguration rtc_config;
  for (const Json::Value& server : config["iceServers"]) {
    webrtc::PeerConnectionInterface::IceServer ice_server;
    const Json::Value& urls = server["urls"];
    if (urls.isString()) {
      ice_server.urls.push_back(urls.asString());
    } else {
      for (const Json::Value& url : urls) {
        if (!url.isString()) {
          return std::nullopt;
        }
        ice_server.urls.push_back(url.asString());
      }
    }
    ice_server.username = server.get("username", "").asString();
    ice_server.password = server.get("credential", "").asString();
    rtc_config.servers.push_back(ice_server);
  }
  const std::string policy = config.get("iceTransportPolicy", "all").asString();
  if (policy == "relay") {
    rtc_config.type = webrtc::PeerConnectionInterface::kRelay;
  } else if (policy == "all") {
    rtc_config.type = webrtc::PeerConnectionInterface::kAll;
  } else {
    return std::nullopt;
  }
  return rtc_config;
}

class SetLocalObserver : public webrtc::SetLocalDescriptionObserverInterface {
 public:
  explicit SetLocalObserver(std::function<void(webrtc::RTCError)> done)
      : done_(std::move(done)) {}

  void OnSetLocalDescriptionComplete(webrtc::RTCError error) override {
    done_(std::move(error));
  }

 private:
  std::function<void(webrtc::RTCError)> done_;
};

class SetRemoteObserver : public webrtc::SetRemoteDescriptionObserverInterface {
 public:
  explicit SetRemoteObserver(std::function<void(webrtc::RTCError)> done)
      : done_(std::move(done)) {}

  void OnSetRemoteDescriptionComplete(webrtc::RTCError error) override {
    done_(std::move(error));
  }

 private:
  std::function<void(webrtc::RTCError)> done_;
};

class Connection : public webrtc::PeerConnectionObserver,
                   public webrtc::DataChannelObserver,
                   public std::enable_shared_from_this<Connection> {
 public:
  explicit Connection(sxrtc_id id) : id_(id) {}

  bool Open(const Json::Value& config) {
    const std::optional<NetworkPolicy> policy = ParseNetworkPolicy(config);
    const std::optional<webrtc::PeerConnectionInterface::RTCConfiguration>
        rtc_config = ParseRtcConfiguration(config);
    if (!policy || !rtc_config) {
      return false;
    }
    network_thread_ = webrtc::Thread::CreateWithSocketServer();
    signaling_thread_ = webrtc::Thread::Create();
    if (!network_thread_->Start() || !signaling_thread_->Start()) {
      return false;
    }
    webrtc::PeerConnectionFactoryDependencies dependencies;
    dependencies.network_thread = network_thread_.get();
    dependencies.signaling_thread = signaling_thread_.get();
    dependencies.socket_factory = network_thread_->socketserver();
    dependencies.packet_socket_factory =
        std::make_unique<PolicyPacketSocketFactory>(*policy);
    factory_ = webrtc::CreateModularPeerConnectionFactory(std::move(dependencies));
    if (!factory_) {
      return false;
    }
    webrtc::RTCErrorOr<webrtc::scoped_refptr<webrtc::PeerConnectionInterface>>
        pc = factory_->CreatePeerConnectionOrError(
            *rtc_config, webrtc::PeerConnectionDependencies(this));
    if (!pc.ok()) {
      return false;
    }
    pc_ = pc.MoveValue();
    webrtc::DataChannelInit init;
    init.negotiated = true;
    init.id = kDataChannelId;
    webrtc::RTCErrorOr<webrtc::scoped_refptr<webrtc::DataChannelInterface>> dc =
        pc_->CreateDataChannelOrError(kDataChannelLabel, &init);
    if (!dc.ok()) {
      return false;
    }
    dc_ = dc.MoveValue();
    dc_->RegisterObserver(this);
    return true;
  }

  int CreateLocalDescription(bool ice_restart) {
    if (ice_restart) {
      pc_->RestartIce();
    }
    pc_->SetLocalDescription(webrtc::make_ref_counted<SetLocalObserver>(
        [weak = weak_from_this()](webrtc::RTCError error) {
          std::shared_ptr<Connection> connection = weak.lock();
          if (!connection) {
            return;
          }
          if (!error.ok()) {
            RTC_LOG(LS_WARNING) << "sxrtc local description: "
                                << error.message();
            return;
          }
          connection->PushLocalDescription();
        }));
    return 0;
  }

  int SetRemote(const Json::Value& json) {
    const std::optional<webrtc::SdpType> type =
        webrtc::SdpTypeFromString(json.get("type", "").asString());
    if (!type) {
      return -1;
    }
    std::unique_ptr<webrtc::SessionDescriptionInterface> description =
        webrtc::CreateSessionDescription(*type, json.get("sdp", "").asString());
    if (!description) {
      return -1;
    }
    auto done = std::make_shared<webrtc::Event>();
    auto ok = std::make_shared<bool>(false);
    pc_->SetRemoteDescription(std::move(description),
                              webrtc::make_ref_counted<SetRemoteObserver>(
                                  [done, ok](webrtc::RTCError error) {
                                    *ok = error.ok();
                                    done->Set();
                                  }));
    return done->Wait(kRemoteDescriptionTimeout) && *ok ? 0 : -1;
  }

  int AddCandidates(const Json::Value& candidates) {
    if (!candidates.isArray()) {
      return -1;
    }
    int result = 0;
    for (const Json::Value& json : candidates) {
      std::unique_ptr<webrtc::IceCandidate> candidate =
          webrtc::IceCandidate::Create(json.get("sdpMid", "").asString(),
                                       json.get("sdpMLineIndex", 0).asInt(),
                                       json.get("candidate", "").asString());
      if (!candidate) {
        result = -1;
        continue;
      }
      pc_->AddIceCandidate(std::move(candidate), [](webrtc::RTCError error) {
        if (!error.ok()) {
          RTC_LOG(LS_WARNING) << "sxrtc candidate: " << error.message();
        }
      });
    }
    return result;
  }

  int Send(const uint8_t* data, size_t size) {
    if (dc_->state() != webrtc::DataChannelInterface::kOpen ||
        !dc_->Send(webrtc::DataBuffer(
            webrtc::CopyOnWriteBuffer(std::span<const uint8_t>(data, size)),
            true))) {
      return -1;
    }
    while (true) {
      uint64_t generation;
      {
        std::lock_guard<std::mutex> lock(mutex_);
        generation = generation_;
      }
      if (dc_->buffered_amount() <= kMaxBufferedAmount ||
          dc_->state() != webrtc::DataChannelInterface::kOpen) {
        return 0;
      }
      std::unique_lock<std::mutex> lock(mutex_);
      changed_.wait(lock, [&] { return generation_ != generation; });
    }
  }

  void Close() {
    dc_->UnregisterObserver();
    dc_->Close();
    pc_->Close();
    signaling_thread_->BlockingCall([] {});
    {
      std::lock_guard<std::mutex> lock(mutex_);
      ++generation_;
    }
    changed_.notify_all();
    dc_ = nullptr;
    pc_ = nullptr;
    factory_ = nullptr;
    Events().Push(SXRTC_CLOSED, id_, 0);
  }

  void OnSignalingChange(
      webrtc::PeerConnectionInterface::SignalingState state) override {}

  void OnDataChannel(
      webrtc::scoped_refptr<webrtc::DataChannelInterface> channel) override {}

  void OnIceGatheringChange(
      webrtc::PeerConnectionInterface::IceGatheringState state) override {}

  void OnIceCandidate(const webrtc::IceCandidate* candidate) override {
    Json::Value json;
    json["candidate"] = candidate->ToString();
    json["sdpMid"] = candidate->sdp_mid();
    json["sdpMLineIndex"] = candidate->sdp_mline_index();
    Events().Push(SXRTC_LOCAL_CANDIDATE, id_, 0, WriteJson(json));
  }

  void OnIceConnectionChange(
      webrtc::PeerConnectionInterface::IceConnectionState state) override {
    Events().Push(SXRTC_ICE_STATE, id_, static_cast<int64_t>(state));
  }

  void OnIceSelectedCandidatePairChanged(
      const webrtc::CandidatePairChangeEvent& event) override {
    Events().Push(SXRTC_SELECTED_PAIR, id_,
                  SelectedPairPath(event.selected_candidate_pair));
  }

  void OnStateChange() override {
    if (dc_ != nullptr &&
        dc_->state() == webrtc::DataChannelInterface::kOpen) {
      Events().Push(SXRTC_DC_OPEN, id_, 0);
    }
    Notify();
  }

  void OnMessage(const webrtc::DataBuffer& buffer) override {
    Events().Push(SXRTC_DC_MESSAGE, id_, 0,
                  std::string(buffer.data.cdata<char>(), buffer.size()));
  }

  void OnBufferedAmountChange(uint64_t sent_data_size) override { Notify(); }

 private:
  void PushLocalDescription() {
    const webrtc::SessionDescriptionInterface* description =
        pc_ ? pc_->local_description() : nullptr;
    if (description == nullptr) {
      return;
    }
    Json::Value json;
    json["type"] = description->type();
    json["sdp"] = description->ToString();
    Events().Push(SXRTC_LOCAL_SDP, id_, 0, WriteJson(json));
  }

  void Notify() {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      ++generation_;
    }
    changed_.notify_all();
  }

  const sxrtc_id id_;
  std::unique_ptr<webrtc::Thread> network_thread_;
  std::unique_ptr<webrtc::Thread> signaling_thread_;
  webrtc::scoped_refptr<webrtc::PeerConnectionFactoryInterface> factory_;
  webrtc::scoped_refptr<webrtc::PeerConnectionInterface> pc_;
  webrtc::scoped_refptr<webrtc::DataChannelInterface> dc_;
  std::mutex mutex_;
  std::condition_variable changed_;
  uint64_t generation_ = 0;
};

class Connections {
 public:
  sxrtc_id Add(std::shared_ptr<Connection> connection, sxrtc_id id) {
    std::lock_guard<std::mutex> lock(mutex_);
    connections_[id] = std::move(connection);
    return id;
  }

  sxrtc_id NextId() {
    std::lock_guard<std::mutex> lock(mutex_);
    return ++last_id_;
  }

  std::shared_ptr<Connection> Find(sxrtc_id id) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = connections_.find(id);
    return it == connections_.end() ? nullptr : it->second;
  }

  std::shared_ptr<Connection> Remove(sxrtc_id id) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = connections_.find(id);
    if (it == connections_.end()) {
      return nullptr;
    }
    std::shared_ptr<Connection> connection = std::move(it->second);
    connections_.erase(it);
    return connection;
  }

 private:
  std::mutex mutex_;
  std::map<sxrtc_id, std::shared_ptr<Connection>> connections_;
  sxrtc_id last_id_ = 0;
};

Connections& AllConnections() {
  static Connections* connections = new Connections();
  return *connections;
}

sxrtc_id PcCreate(const char* config_json) {
  const std::optional<Json::Value> config = ParseCJson(config_json);
  if (!config) {
    return 0;
  }
  const sxrtc_id id = AllConnections().NextId();
  auto connection = std::make_shared<Connection>(id);
  if (!connection->Open(*config)) {
    return 0;
  }
  return AllConnections().Add(std::move(connection), id);
}

int PcCreateOffer(sxrtc_id pc, int ice_restart) {
  std::shared_ptr<Connection> connection = AllConnections().Find(pc);
  return connection ? connection->CreateLocalDescription(ice_restart != 0)
                    : -1;
}

int PcCreateAnswer(sxrtc_id pc) {
  std::shared_ptr<Connection> connection = AllConnections().Find(pc);
  return connection ? connection->CreateLocalDescription(false) : -1;
}

int PcSetRemote(sxrtc_id pc, const char* sdp_json) {
  std::shared_ptr<Connection> connection = AllConnections().Find(pc);
  const std::optional<Json::Value> json = ParseCJson(sdp_json);
  return connection && json ? connection->SetRemote(*json) : -1;
}

int PcAddCandidates(sxrtc_id pc, const char* candidates_json) {
  std::shared_ptr<Connection> connection = AllConnections().Find(pc);
  const std::optional<Json::Value> json = ParseCJson(candidates_json);
  return connection && json ? connection->AddCandidates(*json) : -1;
}

int DcSend(sxrtc_id pc, const uint8_t* buf, size_t len) {
  std::shared_ptr<Connection> connection = AllConnections().Find(pc);
  return connection ? connection->Send(buf, len) : -1;
}

void PcClose(sxrtc_id pc) {
  std::shared_ptr<Connection> connection = AllConnections().Remove(pc);
  if (connection) {
    connection->Close();
  }
}

void EventsArm(void (*wake)(int, void*), void* stable_ptr) {
  Events().Arm(wake, stable_ptr);
}

size_t EventsPoll(sxrtc_event* out, size_t max) {
  return Events().Poll(out, max);
}

void Free(void* p) {
  std::free(p);
}

constexpr sxrtc_api kSxrtcApi = {
    kAbiVersion,    PcCreate, PcCreateOffer, PcCreateAnswer,
    PcSetRemote,    PcAddCandidates, DcSend, PcClose,
    EventsArm,      EventsPoll,      Free,
};

}

const sxrtc_api* SxrtcApi() {
  return &kSxrtcApi;
}

int64_t SelectedPairPath(const webrtc::CandidatePairInterface& pair) {
  const webrtc::Candidate& local = pair.local_candidate();
  const webrtc::Candidate& remote = pair.remote_candidate();
  if (local.is_relay() || remote.is_relay()) {
    return SXRTC_PATH_RELAY;
  }
  const bool host_pair = (local.is_local() || local.is_prflx()) &&
                         (remote.is_local() || remote.is_prflx());
  const bool local_network =
      local.network_type() == webrtc::ADAPTER_TYPE_ETHERNET ||
      local.network_type() == webrtc::ADAPTER_TYPE_WIFI;
  if (host_pair && local_network && local.address().IsPrivateIP() &&
      remote.address().IsPrivateIP()) {
    return SXRTC_PATH_LOCAL;
  }
  return SXRTC_PATH_DIRECT;
}

}
