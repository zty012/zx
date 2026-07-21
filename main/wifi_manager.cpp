#include "wifi_manager.hpp"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_sntp.h"
#include "lvgl.h"
#include "nvs_flash.h"
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <sys/time.h>

static const char* TAG = "wifi_mgr";

static constexpr const char* WIFI_NVS_NS = "wifi";
static constexpr const char* WIFI_NVS_KEY_SSID = "sta_ssid";
static constexpr const char* WIFI_NVS_KEY_PWD = "sta_pwd";

// ======================== Singleton ========================

WifiManager& WifiManager::get() {
  static WifiManager instance;
  return instance;
}

WifiManager::~WifiManager() {
  if (initialized_) {
    esp_wifi_stop();
    esp_wifi_deinit();
    esp_netif_deinit();
    // nvs_flash_deinit() — not called to avoid affecting other components
  }
}

// ======================== Init ========================

void WifiManager::init() {
  if (initialized_)
    return;

  ESP_LOGI(TAG, "Initialising Wi-Fi...");

  // ---- NVS ----
  esp_err_t ret = nvs_flash_init();
  if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
    ESP_ERROR_CHECK(nvs_flash_erase());
    ret = nvs_flash_init();
  }
  ESP_ERROR_CHECK(ret);

  // ---- Netif ----
  ESP_ERROR_CHECK(esp_netif_init());
  ESP_ERROR_CHECK(esp_event_loop_create_default());
  esp_netif_create_default_wifi_sta();

  // ---- Wi-Fi ----
  wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
  ESP_ERROR_CHECK(esp_wifi_init(&cfg));
  ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
  ESP_ERROR_CHECK(esp_wifi_start());

  // ---- Event handlers ----
  ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, &event_handler, this));
  ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, &event_handler, this));
  ESP_ERROR_CHECK(esp_event_handler_register(WIFI_MGR_EVENT, ESP_EVENT_ANY_ID, &custom_event_handler, this));

  // ---- MAC ----
  update_mac();

  initialized_ = true;
  enabled_ = true;
  ESP_LOGI(TAG, "Wi-Fi initialised (MAC: %s)", connection_info_.mac);

  // ---- Auto-reconnect ----
  std::string saved_ssid, saved_pwd;
  if (load_credentials(saved_ssid, saved_pwd) && !saved_ssid.empty()) {
    ESP_LOGI(TAG, "Found saved credentials for \"%s\", connecting...", saved_ssid.c_str());
    connect_impl(saved_ssid, saved_pwd);
  }
}

// ======================== NVS helpers ========================

bool WifiManager::load_credentials(std::string& out_ssid, std::string& out_password) {
  nvs_handle_t handle;
  if (nvs_open(WIFI_NVS_NS, NVS_READONLY, &handle) != ESP_OK)
    return false;

  size_t ssid_len = 0, pwd_len = 0;
  bool ok = false;

  if (nvs_get_str(handle, WIFI_NVS_KEY_SSID, nullptr, &ssid_len) == ESP_OK && ssid_len > 0) {
    out_ssid.resize(ssid_len);
    nvs_get_str(handle, WIFI_NVS_KEY_SSID, out_ssid.data(), &ssid_len);
    out_ssid.resize(ssid_len - 1); // strip null terminator

    if (nvs_get_str(handle, WIFI_NVS_KEY_PWD, nullptr, &pwd_len) == ESP_OK && pwd_len > 0) {
      out_password.resize(pwd_len);
      nvs_get_str(handle, WIFI_NVS_KEY_PWD, out_password.data(), &pwd_len);
      out_password.resize(pwd_len - 1);
    } else {
      out_password.clear();
    }
    ok = true;
  }

  nvs_close(handle);
  return ok;
}

void WifiManager::save_credentials(const std::string& ssid, const std::string& password) {
  nvs_handle_t handle;
  if (nvs_open(WIFI_NVS_NS, NVS_READWRITE, &handle) != ESP_OK) {
    ESP_LOGE(TAG, "Failed to open NVS for writing");
    return;
  }

  ESP_ERROR_CHECK(nvs_set_str(handle, WIFI_NVS_KEY_SSID, ssid.c_str()));
  ESP_ERROR_CHECK(nvs_set_str(handle, WIFI_NVS_KEY_PWD, password.c_str()));
  ESP_ERROR_CHECK(nvs_commit(handle));
  nvs_close(handle);

  ESP_LOGI(TAG, "Credentials saved to NVS for \"%s\"", ssid.c_str());
}

void WifiManager::erase_credentials() {
  nvs_handle_t handle;
  if (nvs_open(WIFI_NVS_NS, NVS_READWRITE, &handle) != ESP_OK)
    return;

  nvs_erase_key(handle, WIFI_NVS_KEY_SSID);
  nvs_erase_key(handle, WIFI_NVS_KEY_PWD);
  nvs_commit(handle);
  nvs_close(handle);

  ESP_LOGI(TAG, "Credentials erased from NVS");
}

// ======================== Scan ========================

void WifiManager::start_scan() {
  if (!initialized_)
    return;
  esp_event_post(WIFI_MGR_EVENT, WIFI_MGR_EVENT_SCAN, nullptr, 0, portMAX_DELAY);
}

void WifiManager::start_scan_impl() {
  std::lock_guard<std::mutex> lock(mutex_);
  scan_results_.clear();

  wifi_scan_config_t scan_cfg = {};
  scan_cfg.scan_type = WIFI_SCAN_TYPE_ACTIVE;
  scan_cfg.scan_time.active.min = 120;
  scan_cfg.scan_time.active.max = 300;

  esp_err_t ret = esp_wifi_scan_start(&scan_cfg, false);
  if (ret != ESP_OK) {
    ESP_LOGE(TAG, "Scan start failed: %s", esp_err_to_name(ret));
  }
}

// ======================== Connect / Disconnect ========================

void WifiManager::connect(const std::string& ssid, const std::string& password) {
  if (!initialized_)
    return;

  WifiMgrConnectData data = {};
  std::strncpy(data.ssid, ssid.c_str(), sizeof(data.ssid) - 1);
  std::strncpy(data.password, password.c_str(), sizeof(data.password) - 1);

  esp_event_post(WIFI_MGR_EVENT, WIFI_MGR_EVENT_CONNECT, &data, sizeof(data), portMAX_DELAY);
}

void WifiManager::connect_impl(const std::string& ssid, const std::string& password) {
  // Disconnect first if already connected
  if (connection_info_.connected) {
    esp_wifi_disconnect();
  }

  connecting_ = true;

  wifi_config_t wifi_cfg = {};
  std::strncpy((char*)wifi_cfg.sta.ssid, ssid.c_str(), sizeof(wifi_cfg.sta.ssid) - 1);
  if (!password.empty()) {
    std::strncpy((char*)wifi_cfg.sta.password, password.c_str(), sizeof(wifi_cfg.sta.password) - 1);
  }
  wifi_cfg.sta.threshold.authmode = WIFI_AUTH_WPA2_PSK;
  wifi_cfg.sta.pmf_cfg = {
    .capable = true,
    .required = false,
  };

  ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wifi_cfg));
  ESP_ERROR_CHECK(esp_wifi_connect());

  save_credentials(ssid, password);

  ESP_LOGI(TAG, "Connecting to \"%s\"...", ssid.c_str());
}

void WifiManager::disconnect() {
  if (!initialized_)
    return;
  esp_event_post(WIFI_MGR_EVENT, WIFI_MGR_EVENT_DISCONNECT, nullptr, 0, portMAX_DELAY);
}

void WifiManager::disconnect_impl() {
  connecting_ = false;
  esp_wifi_disconnect();
  erase_credentials();

  std::lock_guard<std::mutex> lock(mutex_);
  connection_info_ = WiFiConnectionInfo{};
  update_mac(); // keep MAC
}

// ======================== Enable / Disable ========================

void WifiManager::enable_wifi() {
  if (!initialized_ || enabled_)
    return;
  esp_event_post(WIFI_MGR_EVENT, WIFI_MGR_EVENT_ENABLE, nullptr, 0, portMAX_DELAY);
}

void WifiManager::enable_wifi_impl() {
  enabled_ = true;
  ESP_ERROR_CHECK(esp_wifi_start());

  // Auto-reconnect from saved credentials
  std::string saved_ssid, saved_pwd;
  if (load_credentials(saved_ssid, saved_pwd) && !saved_ssid.empty()) {
    connect_impl(saved_ssid, saved_pwd);
  } else {
    start_scan_impl();
  }
}

void WifiManager::disable_wifi() {
  if (!initialized_ || !enabled_)
    return;
  esp_event_post(WIFI_MGR_EVENT, WIFI_MGR_EVENT_DISABLE, nullptr, 0, portMAX_DELAY);
}

void WifiManager::disable_wifi_impl() {
  enabled_ = false;
  connecting_ = false;
  esp_wifi_disconnect();
  esp_wifi_stop();

  std::lock_guard<std::mutex> lock(mutex_);
  connection_info_ = WiFiConnectionInfo{};
  scan_results_.clear();
  update_mac();
}

bool WifiManager::is_wifi_enabled() const { return initialized_ && enabled_; }

// ======================== State queries ========================

bool WifiManager::is_connected() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return connection_info_.connected;
}

std::string WifiManager::get_current_ssid() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return connection_info_.ssid;
}

WiFiConnectionInfo WifiManager::get_connection_info() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return connection_info_;
}

std::vector<WiFiAPRecord> WifiManager::get_scan_results() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return scan_results_;
}

// ======================== MAC helper ========================

void WifiManager::update_mac() {
  uint8_t mac[6] = {0};
  if (esp_wifi_get_mac(WIFI_IF_STA, mac) == ESP_OK) {
    std::snprintf(connection_info_.mac, sizeof(connection_info_.mac), "%02X:%02X:%02X:%02X:%02X:%02X", mac[0], mac[1], mac[2], mac[3],
                  mac[4], mac[5]);
  }
}

// ======================== NTP time sync ========================

static void sntp_sync_time_cb(struct timeval* tv) {
  time_t now = tv ? tv->tv_sec : 0;
  ESP_LOGI(TAG, "NTP time synced: %s", ctime(&now));
}

void WifiManager::sync_ntp_time() {
  ESP_LOGI(TAG, "Starting NTP time sync...");

  // Set timezone to UTC+8 (China Standard Time)
  setenv("TZ", "CST-8", 1);
  tzset();

  esp_sntp_setoperatingmode(SNTP_OPMODE_POLL);
  esp_sntp_setservername(0, "ntp.aliyun.com");
  esp_sntp_set_time_sync_notification_cb(sntp_sync_time_cb);
  esp_sntp_init();

  // Wait for sync (max ~10 seconds)
  time_t now = 0;
  struct tm timeinfo = {};
  int retry = 0;
  const int max_retry = 20;
  while (!sntp_get_sync_status() && retry < max_retry) {
    vTaskDelay(pdMS_TO_TICKS(500));
    retry++;
  }

  if (sntp_get_sync_status()) {
    time(&now);
    localtime_r(&now, &timeinfo);
    ESP_LOGI(TAG, "NTP sync completed: %04d-%02d-%02d %02d:%02d:%02d", timeinfo.tm_year + 1900, timeinfo.tm_mon + 1, timeinfo.tm_mday,
             timeinfo.tm_hour, timeinfo.tm_min, timeinfo.tm_sec);
  } else {
    ESP_LOGW(TAG, "NTP sync timed out after %d seconds", max_retry / 2);
  }
}

// ======================== Event handler ========================

void WifiManager::event_handler(void* arg, esp_event_base_t base, int32_t id, void* data) {
  auto* self = static_cast<WifiManager*>(arg);

  if (base == WIFI_EVENT) {
    switch (id) {
    case WIFI_EVENT_SCAN_DONE:
      self->handle_scan_done();
      break;
    case WIFI_EVENT_STA_CONNECTED:
      self->handle_sta_connected(static_cast<wifi_event_sta_connected_t*>(data));
      break;
    case WIFI_EVENT_STA_DISCONNECTED:
      self->handle_sta_disconnected(static_cast<wifi_event_sta_disconnected_t*>(data));
      break;
    default:
      break;
    }
  } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
    self->handle_got_ip(static_cast<ip_event_got_ip_t*>(data));
  }
}

void WifiManager::custom_event_handler(void* arg, esp_event_base_t base, int32_t id, void* data) {
  auto* self = static_cast<WifiManager*>(arg);

  switch (id) {
  case WIFI_MGR_EVENT_CONNECT: {
    auto* d = static_cast<WifiMgrConnectData*>(data);
    self->connect_impl(d->ssid, d->password);
    break;
  }
  case WIFI_MGR_EVENT_DISCONNECT:
    self->disconnect_impl();
    break;
  case WIFI_MGR_EVENT_ENABLE:
    self->enable_wifi_impl();
    break;
  case WIFI_MGR_EVENT_DISABLE:
    self->disable_wifi_impl();
    break;
  case WIFI_MGR_EVENT_SCAN:
    self->start_scan_impl();
    break;
  default:
    break;
  }
}

void WifiManager::handle_scan_done() {
  uint16_t num = 0;
  esp_wifi_scan_get_ap_num(&num);

  std::vector<wifi_ap_record_t> records(num);
  esp_wifi_scan_get_ap_records(&num, records.data());

  {
    std::lock_guard<std::mutex> lock(mutex_);
    scan_results_.clear();
    scan_results_.reserve(num);

    for (uint16_t i = 0; i < num; i++) {
      WiFiAPRecord rec;
      rec.ssid = reinterpret_cast<const char*>(records[i].ssid);
      std::memcpy(rec.bssid, records[i].bssid, 6);
      rec.rssi = records[i].rssi;
      rec.auth_mode = records[i].authmode;
      scan_results_.push_back(std::move(rec));
    }
  }

  ESP_LOGI(TAG, "Scan done: %d APs found", num);

  // Notify UI via lv_async on CPU1
  if (on_scan_done) {
    // Copy results for the callback
    auto results_copy = std::make_shared<std::vector<WiFiAPRecord>>(get_scan_results());
    // We need to pass the callback and data through lv_async which only takes void*
    // Use a static + heap allocation approach
    struct ScanCbData {
      std::function<void(const std::vector<WiFiAPRecord>&)> cb;
      std::vector<WiFiAPRecord> results;
    };
    auto* cb_data = new ScanCbData{on_scan_done, std::move(*results_copy)};
    lv_async_call(
      [](void* data) {
        auto* d = static_cast<ScanCbData*>(data);
        if (d->cb)
          d->cb(d->results);
        delete d;
      },
      cb_data);
  }
}

void WifiManager::handle_sta_connected(wifi_event_sta_connected_t* info) {
  connecting_ = false;

  {
    std::lock_guard<std::mutex> lock(mutex_);
    connection_info_.connected = true;
    connection_info_.ssid = reinterpret_cast<const char*>(info->ssid);
  }

  ESP_LOGI(TAG, "Connected to \"%s\"", connection_info_.ssid.c_str());

  // Notify UI
  if (on_connected) {
    auto info_copy = std::make_shared<WiFiConnectionInfo>(get_connection_info());
    struct ConnCbData {
      std::function<void(const WiFiConnectionInfo&)> cb;
      WiFiConnectionInfo info;
    };
    auto* cb_data = new ConnCbData{on_connected, std::move(*info_copy)};
    lv_async_call(
      [](void* data) {
        auto* d = static_cast<ConnCbData*>(data);
        if (d->cb)
          d->cb(d->info);
        delete d;
      },
      cb_data);
  }
}

void WifiManager::handle_sta_disconnected(wifi_event_sta_disconnected_t* info) {
  connecting_ = false;

  bool was_connected = connection_info_.connected;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    connection_info_.connected = false;
    connection_info_.ssid.clear();
    connection_info_.ip[0] = '\0';
  }

  ESP_LOGI(TAG, "Disconnected (reason: %d)", info->reason);

  // Notify UI
  if (was_connected && on_disconnected) {
    lv_async_call(
      [](void* data) {
        auto* cb = static_cast<std::function<void()>*>(data);
        if (*cb)
          (*cb)();
        delete cb;
      },
      new std::function<void()>(on_disconnected));
  }
}

void WifiManager::handle_got_ip(ip_event_got_ip_t* info) {
  {
    std::lock_guard<std::mutex> lock(mutex_);
    esp_ip4addr_ntoa(&info->ip_info.ip, connection_info_.ip, sizeof(connection_info_.ip));
  }

  ESP_LOGI(TAG, "Got IP: %s", connection_info_.ip);

  // Sync time via NTP
  sync_ntp_time();

  // Notify UI (reuse on_connected since connection is now fully established)
  if (on_connected) {
    auto info_copy = std::make_shared<WiFiConnectionInfo>(get_connection_info());
    struct ConnCbData {
      std::function<void(const WiFiConnectionInfo&)> cb;
      WiFiConnectionInfo info;
    };
    auto* cb_data = new ConnCbData{on_connected, std::move(*info_copy)};
    lv_async_call(
      [](void* data) {
        auto* d = static_cast<ConnCbData*>(data);
        if (d->cb)
          d->cb(d->info);
        delete d;
      },
      cb_data);
  }
}