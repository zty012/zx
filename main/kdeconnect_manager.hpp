#pragma once

#include "mbedtls/ssl.h"
#include "sdkconfig.h"
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

struct KdeConnectDevice {
  std::string id;
  std::string name;
  std::string type;
  std::string address;
  uint16_t port = 1716;
  bool paired = false;
  bool online = false;
  bool connected = false;
  uint8_t active_connections = 0;
  // Bumped when a newer TLS session for this device becomes authoritative.
  uint32_t session_generation = 0;
  bool playing = false;
  bool pair_requested = false;
  bool pair_confirmation_pending = false;
  std::string player;
  std::string title;
  std::string artist;
  std::string certificate_fingerprint;
};

struct KdeConnectPairRequest {
  std::string device_id;
  std::string device_name;
  std::string address;
  std::string verification_key;
};

class KdeConnectManager {
public:
  static KdeConnectManager& get();

  void init();
  std::string device_name() const;
  void set_device_name(const std::string& name);
  std::vector<KdeConnectDevice> devices() const;
  bool is_ringing() const;
  void stop_ringing();
  void request_pair(const std::string& device_id);
  void respond_to_pairing(bool accepted);
  void unpair(const std::string& device_id);
  void media_action(const std::string& device_id, const std::string& action);
  void find_device(const std::string& device_id);

  std::function<void()> on_state_changed;
  std::function<void(const KdeConnectPairRequest&)> on_pairing_requested;

private:
  KdeConnectManager() = default;
  void task();
  void load_settings();
  void save_settings();
  void persist_settings();
  bool load_or_create_credentials();
  void send_identity(int socket_fd);
  std::string identity_packet(const std::string& target_device_id = {}) const;
  void handle_packet(const char* data, size_t length, const char* address);
  void handle_secure_packet(const std::string& device_id, const char* data, size_t length);
  void handle_pair_request(const KdeConnectPairRequest& request);
  void mark_stale_devices_offline();
  void run_authenticated_session(const std::string& device_id, int socket_fd, mbedtls_ssl_context* tls, uint32_t session_generation);
  void queue_packet(const std::string& device_id, std::string packet);
  void connection_task(int socket_fd, bool outbound, std::string expected_device_id, std::string outbound_packet);
  void outbound_connection_task(KdeConnectDevice device, std::string outbound_packet);
  void start_outbound_connection(const std::string& device_id, const std::string& outbound_packet = {});
  void notify_state_changed();
  KdeConnectDevice* find_device_locked(const std::string& id);
  bool acquire_connection_slot();
  void release_connection_slot();

  mutable std::mutex mutex_;
  std::mutex crypto_mutex_;
  std::mutex persistence_mutex_;
  bool initialized_ = false;
  bool credentials_ready_ = false;
  bool credentials_delay_elapsed_ = false;
  bool ringing_ = false;
  uint8_t active_connection_tasks_ = 0;
  std::string device_id_;
  std::string device_name_;
  std::string certificate_pem_;
  std::string private_key_pem_;
  std::vector<KdeConnectDevice> devices_;
  std::vector<std::pair<std::string, std::string>> pending_packets_;
  KdeConnectPairRequest pending_pair_request_;
  std::string pending_pair_fingerprint_;
  int pairing_decision_ = 0;
  uint32_t last_seen_ms_[CONFIG_ZX_KDECONNECT_MAX_DEVICES] = {};
};
