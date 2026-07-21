#pragma once

#include <cstdint>
#include <cstring>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

#include "esp_event.h"
#include "esp_netif.h"
#include "esp_wifi.h"

// Custom event base for deferring Wi-Fi operations to CPU0
#define WIFI_MGR_EVENT "WIFI_MGR_EVENT"
enum {
  WIFI_MGR_EVENT_CONNECT,
  WIFI_MGR_EVENT_DISCONNECT,
  WIFI_MGR_EVENT_ENABLE,
  WIFI_MGR_EVENT_DISABLE,
  WIFI_MGR_EVENT_SCAN,
};

/** Data payload for WIFI_MGR_EVENT_CONNECT */
struct WifiMgrConnectData {
  char ssid[33];
  char password[65];
};

/**
 * @brief Holds a single Wi-Fi AP scan result.
 */
struct WiFiAPRecord {
  std::string ssid;
  uint8_t bssid[6];
  int16_t rssi;
  wifi_auth_mode_t auth_mode;
};

/**
 * @brief Info about the current Wi-Fi connection.
 */
struct WiFiConnectionInfo {
  bool connected = false;
  std::string ssid;
  char ip[16] = {0};
  char mac[18] = {0};
};

/**
 * @brief Singleton Wi-Fi manager running on CPU0.
 *
 * Handles scan, connect, disconnect, NVS credential storage and auto-reconnect.
 * All Wi-Fi / event-loop calls happen on CPU0 (where app_main runs).
 * UI updates are dispatched to CPU1 (LVGL) via lv_async().
 */
class WifiManager {
public:
  /** Access the singleton instance. */
  static WifiManager& get();

  /**
   * @brief Initialise NVS, netif, Wi-Fi station, event handlers, and optional
   * auto-reconnect.
   * Call once from app_main() (CPU0).
   */
  void init();

  /** Start a full-channel Wi-Fi scan (async). Safe to call from any task. */
  void start_scan();

  /**
   * @brief Queue a connect request to run on CPU0.
   * Safe to call from any task (including CPU1 LVGL task).
   */
  void connect(const std::string& ssid, const std::string& password);

  /**
   * @brief Queue a disconnect request to run on CPU0.
   * Safe to call from any task.
   */
  void disconnect();

  /**
   * @brief Queue an enable-wifi request to run on CPU0.
   * Safe to call from any task.
   */
  void enable_wifi();
  void disable_wifi();

  /** @return true if Wi-Fi station is enabled and running. */
  bool is_wifi_enabled() const;

  /** @return true if station is connected and has an IP. */
  bool is_connected() const;

  /** @return SSID of the currently connected network (empty if none). */
  std::string get_current_ssid() const;

  /** @return Current connection info (IP, MAC, SSID, connected flag). */
  WiFiConnectionInfo get_connection_info() const;

  /**
   * @brief Get the latest scan results (thread-safe).
   * @return Copy of the internal scan result vector.
   */
  std::vector<WiFiAPRecord> get_scan_results() const;

  // ---- Callbacks (set by SettingsPage, called from event handler via lv_async) ----
  std::function<void(const std::vector<WiFiAPRecord>&)> on_scan_done;
  std::function<void(const WiFiConnectionInfo&)> on_connected;
  std::function<void()> on_disconnected;

private:
  WifiManager() = default;
  ~WifiManager();
  WifiManager(const WifiManager&) = delete;
  WifiManager& operator=(const WifiManager&) = delete;

  // NVS helpers
  bool load_credentials(std::string& out_ssid, std::string& out_password);
  void save_credentials(const std::string& ssid, const std::string& password);
  void erase_credentials();

  // Event handlers (static, dispatches to instance)
  static void event_handler(void* arg, esp_event_base_t base, int32_t id, void* data);
  static void custom_event_handler(void* arg, esp_event_base_t base, int32_t id, void* data);

  void handle_scan_done();
  void handle_sta_connected(wifi_event_sta_connected_t* info);
  void handle_sta_disconnected(wifi_event_sta_disconnected_t* info);
  void handle_got_ip(ip_event_got_ip_t* info);

  // Actual implementations (run on CPU0)
  void connect_impl(const std::string& ssid, const std::string& password);
  void disconnect_impl();
  void enable_wifi_impl();
  void disable_wifi_impl();
  void start_scan_impl();

  /** Start SNTP time sync and wait for it (blocking, CPU0 only). */
  void sync_ntp_time();

  // Internal helpers
  void update_mac();

  // State
  bool initialized_ = false;
  bool enabled_ = false;
  bool connecting_ = false;

  mutable std::mutex mutex_;
  std::vector<WiFiAPRecord> scan_results_;
  WiFiConnectionInfo connection_info_;
};
