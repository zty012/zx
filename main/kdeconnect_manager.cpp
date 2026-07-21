#include "kdeconnect_manager.hpp"

#include "buzzer.hpp"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lwip/inet.h"
#include "lwip/sockets.h"
#include "nvs.h"
#include "sdkconfig.h"
#include "wifi_manager.hpp"
#include "cJSON.h"
#include "mbedtls/net_sockets.h"
#include "mbedtls/oid.h"
#include "mbedtls/pk.h"
#include "mbedtls/ssl.h"
#include "mbedtls/x509.h"
#include "psa/crypto.h"
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <utility>
#include <unistd.h>

namespace {
constexpr char TAG[] = "kdeconnect";
constexpr char NVS_NAMESPACE[] = "kdeconnect";
constexpr char NVS_DEVICE_NAME[] = "device_name";
constexpr char NVS_PAIRED_DEVICES[] = "paired_devices";
constexpr char NVS_CERTIFICATE[] = "certificate";
constexpr char NVS_PRIVATE_KEY[] = "private_key";
constexpr uint16_t DISCOVERY_PORT = 1716;
constexpr uint32_t DEVICE_OFFLINE_AFTER_MS = 15000;
constexpr size_t CERTIFICATE_PEM_SIZE = 1024;
constexpr size_t PRIVATE_KEY_PEM_SIZE = 512;
constexpr size_t TCP_PACKET_SIZE = 4096;
constexpr uint32_t KDECONNECT_TASK_STACK_SIZE = 20 * 1024;
constexpr uint32_t KDECONNECT_TLS_TASK_STACK_SIZE = 24 * 1024;
constexpr BaseType_t KDECONNECT_TASK_CORE = 1;
// Concurrent mbedTLS sessions are expensive on ESP32-S3. Allow one live
// authenticated session per typical peer pair, but never more than two.
constexpr uint8_t MAX_CONCURRENT_CONNECTION_TASKS = 2;

std::string json_string(cJSON* object, const char* name) {
  cJSON* item = cJSON_GetObjectItemCaseSensitive(object, name);
  return cJSON_IsString(item) && item->valuestring ? item->valuestring : "";
}

bool load_nvs_string(nvs_handle_t handle, const char* key, std::string& value) {
  size_t length = 0;
  if (nvs_get_str(handle, key, nullptr, &length) != ESP_OK || length < 2)
    return false;
  value.resize(length);
  if (nvs_get_str(handle, key, value.data(), &length) != ESP_OK)
    return false;
  value.resize(length - 1);
  return true;
}

std::string hex_fingerprint(const unsigned char* bytes, size_t length) {
  static constexpr char hex[] = "0123456789abcdef";
  std::string text;
  text.reserve(length * 2);
  for (size_t index = 0; index < length; ++index) {
    text.push_back(hex[bytes[index] >> 4]);
    text.push_back(hex[bytes[index] & 0x0f]);
  }
  return text;
}

std::string verification_key(const mbedtls_x509_crt& local_certificate, const mbedtls_x509_crt& remote_certificate, int64_t timestamp) {
  // RSA-2048 SubjectPublicKeyInfo is typically around 294 bytes.
  unsigned char local_buffer[512] = {};
  unsigned char remote_buffer[512] = {};
  const int local_length = mbedtls_pk_write_pubkey_der(&local_certificate.pk, local_buffer, sizeof(local_buffer));
  const int remote_length = mbedtls_pk_write_pubkey_der(&remote_certificate.pk, remote_buffer, sizeof(remote_buffer));
  if (local_length <= 0 || remote_length <= 0)
    return {};

  std::string local_key(reinterpret_cast<char*>(local_buffer + sizeof(local_buffer) - local_length), static_cast<size_t>(local_length));
  std::string remote_key(reinterpret_cast<char*>(remote_buffer + sizeof(remote_buffer) - remote_length), static_cast<size_t>(remote_length));
  if (local_key < remote_key)
    std::swap(local_key, remote_key);

  std::string input = local_key + remote_key + std::to_string(timestamp);
  unsigned char digest[32] = {};
  size_t digest_length = 0;
  if (psa_hash_compute(PSA_ALG_SHA_256, reinterpret_cast<const unsigned char*>(input.data()), input.size(), digest, sizeof(digest), &digest_length) !=
      PSA_SUCCESS)
    return {};
  std::string key = hex_fingerprint(digest, digest_length).substr(0, 8);
  std::transform(key.begin(), key.end(), key.begin(), [](unsigned char character) { return static_cast<char>(std::toupper(character)); });
  return key;
}

std::string certificate_common_name(const mbedtls_x509_crt& certificate) {
  const mbedtls_asn1_named_data* attribute = &certificate.subject;
  while (attribute) {
    if (MBEDTLS_OID_CMP(MBEDTLS_OID_AT_CN, &attribute->oid) == 0)
      return std::string(reinterpret_cast<const char*>(attribute->val.p), attribute->val.len);
    attribute = attribute->next;
  }
  return {};
}

bool read_line(int socket_fd, std::string& line) {
  line.clear();
  char character = 0;
  while (line.size() < TCP_PACKET_SIZE) {
    const int received = recv(socket_fd, &character, sizeof(character), 0);
    if (received != 1)
      return false;
    if (character == '\n')
      return true;
    if (character != '\r')
      line.push_back(character);
  }
  return false;
}

bool write_all(int socket_fd, const char* data, size_t length) {
  while (length > 0) {
    const int written = send(socket_fd, data, length, 0);
    if (written <= 0)
      return false;
    data += written;
    length -= static_cast<size_t>(written);
  }
  return true;
}

bool read_tls_line(mbedtls_ssl_context* tls, std::string& line) {
  line.clear();
  const uint32_t deadline = esp_log_timestamp() + 10000;
  while (line.size() < TCP_PACKET_SIZE) {
    unsigned char character = 0;
    const int received = mbedtls_ssl_read(tls, &character, sizeof(character));
    if (received == MBEDTLS_ERR_SSL_WANT_READ || received == MBEDTLS_ERR_SSL_WANT_WRITE) {
      if (esp_log_timestamp() >= deadline)
        return false;
      vTaskDelay(pdMS_TO_TICKS(10));
      continue;
    }
    if (received != 1) {
      if (received != 0 && received != MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY)
        ESP_LOGW(TAG, "TLS read ended: %d", received);
      return false;
    }
    if (character == '\n')
      return true;
    if (character != '\r')
      line.push_back(static_cast<char>(character));
  }
  return false;
}

bool write_tls_all(mbedtls_ssl_context* tls, const std::string& packet) {
  size_t offset = 0;
  const uint32_t deadline = esp_log_timestamp() + 10000;
  while (offset < packet.size()) {
    const int written = mbedtls_ssl_write(tls, reinterpret_cast<const unsigned char*>(packet.data() + offset), packet.size() - offset);
    if (written > 0) {
      offset += static_cast<size_t>(written);
    } else if (written == MBEDTLS_ERR_SSL_WANT_READ || written == MBEDTLS_ERR_SSL_WANT_WRITE) {
      if (esp_log_timestamp() >= deadline) {
        ESP_LOGW(TAG, "TLS write timed out after %u bytes", static_cast<unsigned>(offset));
        return false;
      }
      vTaskDelay(pdMS_TO_TICKS(10));
    } else {
      ESP_LOGW(TAG, "TLS write failed: %d", written);
      return false;
    }
  }
  return true;
}

} // namespace

KdeConnectManager& KdeConnectManager::get() {
  static KdeConnectManager instance;
  return instance;
}

bool KdeConnectManager::acquire_connection_slot() {
  std::lock_guard<std::mutex> lock(mutex_);
  if (active_connection_tasks_ >= MAX_CONCURRENT_CONNECTION_TASKS)
    return false;
  ++active_connection_tasks_;
  return true;
}

void KdeConnectManager::release_connection_slot() {
  std::lock_guard<std::mutex> lock(mutex_);
  if (active_connection_tasks_ > 0)
    --active_connection_tasks_;
}

void KdeConnectManager::init() {
  if (initialized_)
    return;

  uint8_t mac[6] = {};
  ESP_ERROR_CHECK(esp_read_mac(mac, ESP_MAC_WIFI_STA));
  char id[33] = {};
  std::snprintf(id, sizeof(id), "%02x%02x%02x%02x%02x%02x00000000000000000000",
                mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
  device_id_ = id;
  load_settings();
  initialized_ = true;
  const BaseType_t created = xTaskCreatePinnedToCore(
    [](void* arg) { static_cast<KdeConnectManager*>(arg)->task(); }, "kdeconnect", KDECONNECT_TASK_STACK_SIZE, this, 4, nullptr,
    KDECONNECT_TASK_CORE);
  if (created != pdPASS) {
    initialized_ = false;
    ESP_LOGE(TAG, "Unable to create KDE Connect task");
  }
}

std::string KdeConnectManager::device_name() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return device_name_;
}

void KdeConnectManager::set_device_name(const std::string& name) {
  if (name.empty() || name.size() > 32)
    return;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    device_name_ = name;
  }
  save_settings();
  notify_state_changed();
}

std::vector<KdeConnectDevice> KdeConnectManager::devices() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return devices_;
}

bool KdeConnectManager::is_ringing() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return ringing_;
}

void KdeConnectManager::stop_ringing() {
  {
    std::lock_guard<std::mutex> lock(mutex_);
    ringing_ = false;
  }
  buzzer_set(false);
  notify_state_changed();
}

void KdeConnectManager::request_pair(const std::string& device_id) {
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (auto* device = find_device_locked(device_id)) {
      pending_pair_request_ = {device->id, device->name, device->address, {}};
      device->pair_requested = true;
    }
  }
  start_outbound_connection(device_id);
  notify_state_changed();
}

void KdeConnectManager::respond_to_pairing(bool accepted) {
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (pending_pair_request_.device_id.empty())
      return;
    if (auto* device = find_device_locked(pending_pair_request_.device_id)) {
      device->pair_requested = false;
      device->pair_confirmation_pending = false;
    }
    pairing_decision_ = accepted ? 1 : -1;
  }
  notify_state_changed();
}

void KdeConnectManager::unpair(const std::string& device_id) {
  bool had_session = false;
  bool had_address = false;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (auto* found = find_device_locked(device_id)) {
      had_session = found->connected;
      had_address = !found->address.empty();
      found->paired = false;
      found->pair_requested = false;
      found->pair_confirmation_pending = false;
      found->certificate_fingerprint.clear();
      found->player.clear();
      found->title.clear();
      found->artist.clear();
      found->playing = false;
    }
    pending_packets_.erase(std::remove_if(pending_packets_.begin(), pending_packets_.end(),
                                          [&](const auto& packet) { return packet.first == device_id; }),
                           pending_packets_.end());
  }

  cJSON* root = cJSON_CreateObject();
  cJSON_AddNumberToObject(root, "id", esp_log_timestamp());
  cJSON_AddStringToObject(root, "type", "kdeconnect.pair");
  cJSON* body = cJSON_AddObjectToObject(root, "body");
  cJSON_AddBoolToObject(body, "pair", false);
  char* encoded = cJSON_PrintUnformatted(root);
  cJSON_Delete(root);
  if (encoded) {
    std::string packet(encoded);
    cJSON_free(encoded);
    if (had_session) {
      std::lock_guard<std::mutex> lock(mutex_);
      pending_packets_.emplace_back(device_id, packet + "\n");
    } else if (had_address) {
      start_outbound_connection(device_id, packet + "\n");
    }
  }
  save_settings();
  notify_state_changed();
}

void KdeConnectManager::media_action(const std::string& device_id, const std::string& action) {
  KdeConnectDevice device;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    auto* found = find_device_locked(device_id);
    if (!found || !found->paired || !found->connected || found->player.empty())
      return;
    device = *found;
  }
  cJSON* root = cJSON_CreateObject();
  cJSON_AddNumberToObject(root, "id", esp_log_timestamp());
  cJSON_AddStringToObject(root, "type", "kdeconnect.mpris.request");
  cJSON* body = cJSON_AddObjectToObject(root, "body");
  cJSON_AddStringToObject(body, "player", device.player.c_str());
  cJSON_AddStringToObject(body, "action", action.c_str());
  char* encoded = cJSON_PrintUnformatted(root);
  cJSON_Delete(root);
  if (!encoded)
    return;
  std::string packet(encoded);
  cJSON_free(encoded);
  queue_packet(device_id, packet + "\n");
}

void KdeConnectManager::find_device(const std::string& device_id) {
  cJSON* root = cJSON_CreateObject();
  cJSON_AddNumberToObject(root, "id", esp_log_timestamp());
  cJSON_AddStringToObject(root, "type", "kdeconnect.findmyphone.request");
  cJSON_AddObjectToObject(root, "body");
  char* encoded = cJSON_PrintUnformatted(root);
  cJSON_Delete(root);
  if (!encoded)
    return;
  std::string packet(encoded);
  cJSON_free(encoded);
  queue_packet(device_id, packet + "\n");
}

void KdeConnectManager::queue_packet(const std::string& device_id, std::string packet) {
  std::lock_guard<std::mutex> lock(mutex_);
  auto* device = find_device_locked(device_id);
  if (!device || !device->paired || !device->connected)
    return;
  if (pending_packets_.size() >= 32)
    pending_packets_.erase(pending_packets_.begin());
  pending_packets_.emplace_back(device_id, std::move(packet));
}

void KdeConnectManager::load_settings() {
  device_name_ = CONFIG_ZX_KDECONNECT_DEVICE_NAME;
  nvs_handle_t handle;
  if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &handle) != ESP_OK)
    return;

  size_t length = 0;
  if (nvs_get_str(handle, NVS_DEVICE_NAME, nullptr, &length) == ESP_OK && length > 1) {
    std::string value(length, '\0');
    if (nvs_get_str(handle, NVS_DEVICE_NAME, value.data(), &length) == ESP_OK) {
      value.resize(length - 1);
      device_name_ = value;
    }
  }
  length = 0;
  if (nvs_get_str(handle, NVS_PAIRED_DEVICES, nullptr, &length) == ESP_OK && length > 1) {
    std::string json(length, '\0');
    if (nvs_get_str(handle, NVS_PAIRED_DEVICES, json.data(), &length) == ESP_OK) {
      cJSON* saved_devices = cJSON_Parse(json.c_str());
      if (cJSON_IsArray(saved_devices)) {
        cJSON* item = nullptr;
        cJSON_ArrayForEach(item, saved_devices) {
          const std::string id = json_string(item, "id");
          if (!id.empty() && devices_.size() < CONFIG_ZX_KDECONNECT_MAX_DEVICES) {
            KdeConnectDevice device;
            device.id = id;
            device.name = json_string(item, "name");
            device.type = json_string(item, "type");
            cJSON* port = cJSON_GetObjectItemCaseSensitive(item, "port");
            if (cJSON_IsNumber(port) && port->valueint >= 1714 && port->valueint <= 1764)
              device.port = static_cast<uint16_t>(port->valueint);
            device.certificate_fingerprint = json_string(item, "fingerprint");
            device.paired = true;
            devices_.push_back(std::move(device));
          }
        }
      }
      cJSON_Delete(saved_devices);
    }
  }
  nvs_close(handle);
}

void KdeConnectManager::save_settings() {
  const BaseType_t created = xTaskCreatePinnedToCore(
    [](void* argument) {
      static_cast<KdeConnectManager*>(argument)->persist_settings();
      vTaskDelete(nullptr);
    },
    "kdeconnect_nvs", 4096, this, 3, nullptr, 0);
  if (created != pdPASS)
    ESP_LOGE(TAG, "Unable to create KDE Connect persistence task");
}

void KdeConnectManager::persist_settings() {
  // NVS writes disable the flash cache. This function must run on an internal
  // RAM stack, never directly from the LVGL task whose stack is in PSRAM.
  std::lock_guard<std::mutex> persistence_lock(persistence_mutex_);
  std::string device_name;
  std::string paired_devices_json;
  cJSON* saved_devices = cJSON_CreateArray();
  {
    std::lock_guard<std::mutex> lock(mutex_);
    device_name = device_name_;
    for (const auto& device : devices_) {
      if (!device.paired)
        continue;
      cJSON* item = cJSON_CreateObject();
      cJSON_AddStringToObject(item, "id", device.id.c_str());
      cJSON_AddStringToObject(item, "name", device.name.c_str());
      cJSON_AddStringToObject(item, "type", device.type.c_str());
      cJSON_AddNumberToObject(item, "port", device.port);
      cJSON_AddStringToObject(item, "fingerprint", device.certificate_fingerprint.c_str());
      cJSON_AddItemToArray(saved_devices, item);
    }
  }
  char* paired_devices = cJSON_PrintUnformatted(saved_devices);
  cJSON_Delete(saved_devices);
  if (paired_devices) {
    paired_devices_json = paired_devices;
    cJSON_free(paired_devices);
  }

  nvs_handle_t handle;
  if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &handle) != ESP_OK)
    return;
  nvs_set_str(handle, NVS_DEVICE_NAME, device_name.c_str());
  if (!paired_devices_json.empty())
    nvs_set_str(handle, NVS_PAIRED_DEVICES, paired_devices_json.c_str());
  nvs_commit(handle);
  nvs_close(handle);
}

bool KdeConnectManager::load_or_create_credentials() {
  std::lock_guard<std::mutex> crypto_lock(crypto_mutex_);
  ESP_LOGI(TAG, "Loading credentials (internal heap: %zu, stack watermark: %u)",
           heap_caps_get_free_size(MALLOC_CAP_INTERNAL), static_cast<unsigned>(uxTaskGetStackHighWaterMark(nullptr)));
  nvs_handle_t handle;
  if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &handle) != ESP_OK)
    return false;

  if (load_nvs_string(handle, NVS_CERTIFICATE, certificate_pem_) && load_nvs_string(handle, NVS_PRIVATE_KEY, private_key_pem_)) {
    nvs_close(handle);
    ESP_LOGI(TAG, "Loaded KDE Connect credentials from NVS");
    return true;
  }
  certificate_pem_.clear();
  private_key_pem_.clear();
  nvs_erase_key(handle, NVS_CERTIFICATE);
  nvs_erase_key(handle, NVS_PRIVATE_KEY);

  int result = 0;
  psa_key_attributes_t attributes = PSA_KEY_ATTRIBUTES_INIT;
  psa_key_id_t key_id = MBEDTLS_SVC_KEY_ID_INIT;
  mbedtls_pk_context private_key;
  mbedtls_x509write_cert certificate_writer;
  char subject[40] = {};
  mbedtls_pk_init(&private_key);
  mbedtls_x509write_crt_init(&certificate_writer);
  const psa_status_t crypto_status = psa_crypto_init();
  if (crypto_status != PSA_SUCCESS && crypto_status != PSA_ERROR_BAD_STATE) {
    result = -1;
    goto cleanup;
  }
  psa_set_key_type(&attributes, PSA_KEY_TYPE_ECC_KEY_PAIR(PSA_ECC_FAMILY_SECP_R1));
  psa_set_key_bits(&attributes, 256);
  psa_set_key_algorithm(&attributes, PSA_ALG_ECDSA(PSA_ALG_SHA_256));
  psa_set_key_usage_flags(&attributes, PSA_KEY_USAGE_SIGN_HASH | PSA_KEY_USAGE_VERIFY_HASH | PSA_KEY_USAGE_EXPORT);
  if (psa_generate_key(&attributes, &key_id) != PSA_SUCCESS) {
    result = -1;
    goto cleanup;
  }
  result = mbedtls_pk_wrap_psa(&private_key, key_id);
  if (result != 0)
    goto cleanup;

  std::snprintf(subject, sizeof(subject), "CN=%s", device_id_.c_str());
  result = mbedtls_x509write_crt_set_subject_name(&certificate_writer, subject);
  if (result != 0)
    goto cleanup;
  result = mbedtls_x509write_crt_set_issuer_name(&certificate_writer, subject);
  if (result != 0)
    goto cleanup;
  mbedtls_x509write_crt_set_version(&certificate_writer, MBEDTLS_X509_CRT_VERSION_3);
  mbedtls_x509write_crt_set_md_alg(&certificate_writer, MBEDTLS_MD_SHA256);
  static const unsigned char serial[] = {1};
  result = mbedtls_x509write_crt_set_serial_raw(&certificate_writer, serial, sizeof(serial));
  if (result != 0)
    goto cleanup;
  result = mbedtls_x509write_crt_set_validity(&certificate_writer, "20240101000000", "20340101000000");
  if (result != 0)
    goto cleanup;
  mbedtls_x509write_crt_set_subject_key(&certificate_writer, &private_key);
  mbedtls_x509write_crt_set_issuer_key(&certificate_writer, &private_key);

  {
    unsigned char certificate[CERTIFICATE_PEM_SIZE] = {};
    unsigned char private_key_pem[PRIVATE_KEY_PEM_SIZE] = {};
    result = mbedtls_x509write_crt_pem(&certificate_writer, certificate, sizeof(certificate));
    if (result == 0)
      result = mbedtls_pk_write_key_pem(&private_key, private_key_pem, sizeof(private_key_pem));
    if (result == 0) {
      certificate_pem_ = reinterpret_cast<const char*>(certificate);
      private_key_pem_ = reinterpret_cast<const char*>(private_key_pem);
      if (nvs_set_str(handle, NVS_CERTIFICATE, certificate_pem_.c_str()) != ESP_OK ||
          nvs_set_str(handle, NVS_PRIVATE_KEY, private_key_pem_.c_str()) != ESP_OK || nvs_commit(handle) != ESP_OK) {
        result = -1;
      }
    }
  }

cleanup:
  if (key_id != MBEDTLS_SVC_KEY_ID_INIT)
    psa_destroy_key(key_id);
  psa_reset_key_attributes(&attributes);
  mbedtls_x509write_crt_free(&certificate_writer);
  mbedtls_pk_free(&private_key);
  nvs_close(handle);
  if (result != 0)
    ESP_LOGE(TAG, "Credential generation failed: %d", result);
  else
    ESP_LOGI(TAG, "Generated credentials (internal heap: %zu, stack watermark: %u)",
             heap_caps_get_free_size(MALLOC_CAP_INTERNAL), static_cast<unsigned>(uxTaskGetStackHighWaterMark(nullptr)));
  return result == 0;
}

void KdeConnectManager::send_identity(int socket_fd) {
  const std::string packet = identity_packet();
  if (packet.empty())
    return;
  sockaddr_in destination = {};
  destination.sin_family = AF_INET;
  destination.sin_port = htons(DISCOVERY_PORT);
  destination.sin_addr.s_addr = htonl(INADDR_BROADCAST);
  sendto(socket_fd, packet.c_str(), packet.size(), 0, reinterpret_cast<sockaddr*>(&destination), sizeof(destination));
}

std::string KdeConnectManager::identity_packet(const std::string& target_device_id) const {
  cJSON* root = cJSON_CreateObject();
  cJSON_AddNumberToObject(root, "id", esp_log_timestamp());
  cJSON_AddStringToObject(root, "type", "kdeconnect.identity");
  cJSON* body = cJSON_AddObjectToObject(root, "body");
  cJSON_AddStringToObject(body, "deviceId", device_id_.c_str());
  cJSON_AddStringToObject(body, "deviceName", device_name().c_str());
  cJSON_AddStringToObject(body, "deviceType", "tablet");
  cJSON_AddNumberToObject(body, "protocolVersion", 8);
  cJSON_AddNumberToObject(body, "tcpPort", CONFIG_ZX_KDECONNECT_TCP_PORT);
  if (!target_device_id.empty()) {
    cJSON_AddStringToObject(body, "targetDeviceId", target_device_id.c_str());
    cJSON_AddNumberToObject(body, "targetProtocolVersion", 8);
  }
  cJSON* incoming = cJSON_AddArrayToObject(body, "incomingCapabilities");
  cJSON_AddItemToArray(incoming, cJSON_CreateString("kdeconnect.pair"));
  cJSON_AddItemToArray(incoming, cJSON_CreateString("kdeconnect.findmyphone.request"));
  cJSON_AddItemToArray(incoming, cJSON_CreateString("kdeconnect.mpris"));
  cJSON* outgoing = cJSON_AddArrayToObject(body, "outgoingCapabilities");
  cJSON_AddItemToArray(outgoing, cJSON_CreateString("kdeconnect.pair"));
  cJSON_AddItemToArray(outgoing, cJSON_CreateString("kdeconnect.findmyphone.request"));
  cJSON_AddItemToArray(outgoing, cJSON_CreateString("kdeconnect.mpris.request"));
  char* encoded = cJSON_PrintUnformatted(root);
  cJSON_Delete(root);
  if (!encoded)
    return {};
  std::string packet(encoded);
  cJSON_free(encoded);
  return packet + "\n";
}

void KdeConnectManager::handle_packet(const char* data, size_t length, const char* address) {
  cJSON* root = cJSON_ParseWithLength(data, length);
  if (!root)
    return;
  const std::string type = json_string(root, "type");
  cJSON* body = cJSON_GetObjectItemCaseSensitive(root, "body");
  if (!cJSON_IsObject(body)) {
    cJSON_Delete(root);
    return;
  }

  if (type == "kdeconnect.identity") {
    const std::string id = json_string(body, "deviceId");
    if (!id.empty() && id != device_id_) {
      bool changed = false;
      {
        std::lock_guard<std::mutex> lock(mutex_);
        auto* device = find_device_locked(id);
        if (!device) {
          if (devices_.size() < CONFIG_ZX_KDECONNECT_MAX_DEVICES) {
            KdeConnectDevice discovered;
            discovered.id = id;
            discovered.name = json_string(body, "deviceName");
            discovered.type = json_string(body, "deviceType");
            discovered.address = address;
            cJSON* port = cJSON_GetObjectItemCaseSensitive(body, "tcpPort");
            if (cJSON_IsNumber(port) && port->valueint >= 1714 && port->valueint <= 1764)
              discovered.port = static_cast<uint16_t>(port->valueint);
            discovered.online = true;
            devices_.push_back(std::move(discovered));
            last_seen_ms_[devices_.size() - 1] = esp_log_timestamp();
            changed = true;
          }
        } else {
          device->name = json_string(body, "deviceName");
          device->type = json_string(body, "deviceType");
          device->address = address;
          cJSON* port = cJSON_GetObjectItemCaseSensitive(body, "tcpPort");
          if (cJSON_IsNumber(port) && port->valueint >= 1714 && port->valueint <= 1764)
            device->port = static_cast<uint16_t>(port->valueint);
          device->online = true;
          const size_t index = static_cast<size_t>(device - devices_.data());
          last_seen_ms_[index] = esp_log_timestamp();
          changed = true;
        }
      }
      if (changed)
        notify_state_changed();
    }
  }
  cJSON_Delete(root);
}

void KdeConnectManager::handle_secure_packet(const std::string& device_id, const char* data, size_t length) {
  cJSON* root = cJSON_ParseWithLength(data, length);
  if (!root)
    return;
  const std::string type = json_string(root, "type");
  cJSON* body = cJSON_GetObjectItemCaseSensitive(root, "body");
  if (!cJSON_IsObject(body)) {
    cJSON_Delete(root);
    return;
  }

  KdeConnectPairRequest pairing_request;
  bool notify_pairing_request = false;
  bool notify_state = false;
  bool save_pairing_state = false;
  bool ring = false;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    auto* device = find_device_locked(device_id);
    if (!device) {
      cJSON_Delete(root);
      return;
    }

    if (type == "kdeconnect.pair") {
      cJSON* pair = cJSON_GetObjectItemCaseSensitive(body, "pair");
      if (cJSON_IsTrue(pair) && !device->paired) {
        device->pair_confirmation_pending = true;
        pending_pair_request_ = {device->id, device->name, device->address, {}};
        pairing_decision_ = 0;
        pairing_request = pending_pair_request_;
        notify_pairing_request = true;
      } else if (cJSON_IsFalse(pair)) {
        device->paired = false;
        device->pair_requested = false;
        device->pair_confirmation_pending = false;
        device->certificate_fingerprint.clear();
        device->player.clear();
        device->title.clear();
        device->artist.clear();
        device->playing = false;
        notify_state = true;
        save_pairing_state = true;
      }
    } else if (!device->paired) {
      cJSON_Delete(root);
      return;
    } else if (type == "kdeconnect.findmyphone.request") {
      ringing_ = !ringing_;
      ring = ringing_;
      notify_state = true;
    } else if (type == "kdeconnect.mpris") {
      const std::string player = json_string(body, "player");
      if (!player.empty()) {
        if (device->player != player) {
          device->title.clear();
          device->artist.clear();
        }
        device->player = player;
        cJSON* title = cJSON_GetObjectItemCaseSensitive(body, "title");
        cJSON* artist = cJSON_GetObjectItemCaseSensitive(body, "artist");
        cJSON* now_playing = cJSON_GetObjectItemCaseSensitive(body, "nowPlaying");
        if (cJSON_IsString(title) && title->valuestring)
          device->title = title->valuestring;
        else if (device->title.empty() && cJSON_IsString(now_playing) && now_playing->valuestring)
          device->title = now_playing->valuestring;
        if (cJSON_IsString(artist) && artist->valuestring)
          device->artist = artist->valuestring;
        cJSON* is_playing = cJSON_GetObjectItemCaseSensitive(body, "isPlaying");
        if (cJSON_IsBool(is_playing))
          device->playing = cJSON_IsTrue(is_playing);
        notify_state = true;
      } else {
        cJSON* players = cJSON_GetObjectItemCaseSensitive(body, "playerList");
        cJSON* first_player = cJSON_IsArray(players) ? cJSON_GetArrayItem(players, 0) : nullptr;
        if (cJSON_IsString(first_player) && first_player->valuestring) {
          if (device->player != first_player->valuestring) {
            device->title.clear();
            device->artist.clear();
            device->playing = false;
          }
          device->player = first_player->valuestring;
          notify_state = true;
        } else if (cJSON_IsArray(players)) {
          device->player.clear();
          device->title.clear();
          device->artist.clear();
          device->playing = false;
          notify_state = true;
        }
      }
    }
  }

  cJSON_Delete(root);
  if (notify_pairing_request && on_pairing_requested)
    on_pairing_requested(pairing_request);
  if (type == "kdeconnect.findmyphone.request")
    buzzer_set(ring);
  if (save_pairing_state)
    save_settings();
  if (notify_state)
    notify_state_changed();
}

void KdeConnectManager::handle_pair_request(const KdeConnectPairRequest& request) {
  {
    std::lock_guard<std::mutex> lock(mutex_);
    auto* device = find_device_locked(request.device_id);
    if (!device)
      return;
    device->pair_confirmation_pending = true;
    pending_pair_request_ = request;
    pairing_decision_ = 0;
  }
  if (on_pairing_requested)
    on_pairing_requested(request);
  notify_state_changed();
}

void KdeConnectManager::run_authenticated_session(const std::string& device_id, int socket_fd, mbedtls_ssl_context* tls,
                                                  uint32_t session_generation) {
  ESP_LOGI(TAG, "Authenticated session with %s is active (gen=%u)", device_id.c_str(), static_cast<unsigned>(session_generation));
  // Delay the first unsolicited MPRIS probe so the peer can finish link setup.
  const uint32_t session_start = esp_log_timestamp();
  uint32_t last_media_request = session_start;
  // Fire the first player-list request as soon as the settle window ends.
  uint32_t last_player_list_request = session_start > 10000 ? session_start - 10000 : 0;
  const char* end_reason = "unknown";

  while (WifiManager::get().is_connected()) {
    std::vector<std::string> outgoing_packets;
    std::string player;
    bool paired = false;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      auto* device = find_device_locked(device_id);
      if (!device) {
        end_reason = "device removed";
        break;
      }
      if (device->session_generation != session_generation) {
        end_reason = "replaced by newer session";
        break;
      }
      device->connected = device->active_connections > 0;
      paired = device->paired;
      player = device->player;
      // Refresh liveness while the authenticated TLS session is still open.
      const size_t index = static_cast<size_t>(device - devices_.data());
      if (index < CONFIG_ZX_KDECONNECT_MAX_DEVICES)
        last_seen_ms_[index] = esp_log_timestamp();
      for (auto it = pending_packets_.begin(); it != pending_packets_.end();) {
        if (it->first == device_id) {
          outgoing_packets.push_back(std::move(it->second));
          it = pending_packets_.erase(it);
        } else {
          ++it;
        }
      }
    }

    bool write_failed = false;
    for (const auto& packet : outgoing_packets) {
      if (!write_tls_all(tls, packet)) {
        write_failed = true;
        break;
      }
    }
    if (write_failed) {
      end_reason = "queued write failed";
      break;
    }
    if (!paired) {
      end_reason = "unpaired";
      ESP_LOGW(TAG, "Leaving session for %s because device is no longer paired", device_id.c_str());
      break;
    }

    const uint32_t now = esp_log_timestamp();
    // Wait a short settle period after connect before probing plugins.
    if (now - session_start >= 1500) {
      if (now - last_player_list_request >= 10000) {
        cJSON* request = cJSON_CreateObject();
        cJSON_AddNumberToObject(request, "id", now);
        cJSON_AddStringToObject(request, "type", "kdeconnect.mpris.request");
        cJSON* body = cJSON_AddObjectToObject(request, "body");
        cJSON_AddBoolToObject(body, "requestPlayerList", true);
        char* encoded = cJSON_PrintUnformatted(request);
        cJSON_Delete(request);
        if (encoded) {
          std::string packet(encoded);
          cJSON_free(encoded);
          if (!write_tls_all(tls, packet + "\n")) {
            end_reason = "mpris player-list write failed";
            break;
          }
        }
        last_player_list_request = now;
      }
      if (!player.empty() && now - last_media_request >= 2000) {
        cJSON* request = cJSON_CreateObject();
        cJSON_AddNumberToObject(request, "id", now);
        cJSON_AddStringToObject(request, "type", "kdeconnect.mpris.request");
        cJSON* body = cJSON_AddObjectToObject(request, "body");
        cJSON_AddStringToObject(body, "player", player.c_str());
        cJSON_AddBoolToObject(body, "requestNowPlaying", true);
        cJSON_AddBoolToObject(body, "requestVolume", true);
        char* encoded = cJSON_PrintUnformatted(request);
        cJSON_Delete(request);
        if (encoded) {
          std::string packet(encoded);
          cJSON_free(encoded);
          if (!write_tls_all(tls, packet + "\n")) {
            end_reason = "mpris now-playing write failed";
            break;
          }
        }
        last_media_request = now;
      }
    }

    if (mbedtls_ssl_get_bytes_avail(tls) == 0) {
      fd_set read_set;
      FD_ZERO(&read_set);
      FD_SET(socket_fd, &read_set);
      timeval timeout = {.tv_sec = 0, .tv_usec = 200000};
      const int ready = select(socket_fd + 1, &read_set, nullptr, nullptr, &timeout);
      if (ready == 0)
        continue;
      if (ready < 0) {
        if (errno == EINTR)
          continue;
        end_reason = "select failed";
        ESP_LOGW(TAG, "Authenticated session select failed for %s: errno=%d", device_id.c_str(), errno);
        break;
      }
    }

    std::string packet;
    if (!read_tls_line(tls, packet)) {
      end_reason = "peer closed or read failed";
      break;
    }
    handle_secure_packet(device_id, packet.data(), packet.size());
  }
  if (!WifiManager::get().is_connected())
    end_reason = "wifi disconnected";
  ESP_LOGI(TAG, "Authenticated session with %s ended (%s, gen=%u)", device_id.c_str(), end_reason,
           static_cast<unsigned>(session_generation));
  {
    std::lock_guard<std::mutex> lock(mutex_);
    // Only the current generation may clear the outbound queue for this device.
    auto* device = find_device_locked(device_id);
    if (!device || device->session_generation == session_generation) {
      pending_packets_.erase(std::remove_if(pending_packets_.begin(), pending_packets_.end(),
                                            [&](const auto& packet) { return packet.first == device_id; }),
                             pending_packets_.end());
    }
  }
}

void KdeConnectManager::task() {
  int socket_fd = -1;
  int tcp_listener = -1;
  uint32_t last_identity = 0;
  while (true) {
    if (!WifiManager::get().is_connected()) {
      credentials_delay_elapsed_ = false;
      if (socket_fd >= 0) {
        close(socket_fd);
        socket_fd = -1;
      }
      if (tcp_listener >= 0) {
        close(tcp_listener);
        tcp_listener = -1;
      }
      vTaskDelay(pdMS_TO_TICKS(1000));
      continue;
    }
    if (!credentials_ready_) {
      if (!credentials_delay_elapsed_) {
        vTaskDelay(pdMS_TO_TICKS(2000));
        if (!WifiManager::get().is_connected())
          continue;
        credentials_delay_elapsed_ = true;
      }
      if (!load_or_create_credentials()) {
        ESP_LOGE(TAG, "Unable to create KDE Connect credentials");
        vTaskDelay(pdMS_TO_TICKS(5000));
        continue;
      }
      credentials_ready_ = true;
    }
    if (socket_fd < 0) {
      socket_fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_IP);
      if (socket_fd < 0) {
        vTaskDelay(pdMS_TO_TICKS(1000));
        continue;
      }
      int broadcast = 1;
      setsockopt(socket_fd, SOL_SOCKET, SO_BROADCAST, &broadcast, sizeof(broadcast));
      sockaddr_in address = {};
      address.sin_family = AF_INET;
      address.sin_port = htons(DISCOVERY_PORT);
      address.sin_addr.s_addr = htonl(INADDR_ANY);
      if (bind(socket_fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0) {
        ESP_LOGE(TAG, "UDP bind failed");
        close(socket_fd);
        socket_fd = -1;
        vTaskDelay(pdMS_TO_TICKS(2000));
        continue;
      }
    }
    if (tcp_listener < 0) {
      tcp_listener = socket(AF_INET, SOCK_STREAM, IPPROTO_IP);
      int reuse_address = 1;
      if (tcp_listener >= 0)
        setsockopt(tcp_listener, SOL_SOCKET, SO_REUSEADDR, &reuse_address, sizeof(reuse_address));
      sockaddr_in address = {};
      address.sin_family = AF_INET;
      address.sin_port = htons(CONFIG_ZX_KDECONNECT_TCP_PORT);
      address.sin_addr.s_addr = htonl(INADDR_ANY);
      if (tcp_listener < 0 || bind(tcp_listener, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0 || listen(tcp_listener, 2) != 0) {
        ESP_LOGE(TAG, "TCP listener startup failed");
        if (tcp_listener >= 0)
          close(tcp_listener);
        tcp_listener = -1;
      }
    }
    if (esp_log_timestamp() - last_identity > 5000) {
      send_identity(socket_fd);
      last_identity = esp_log_timestamp();
    }
    mark_stale_devices_offline();
    fd_set read_set;
    FD_ZERO(&read_set);
    FD_SET(socket_fd, &read_set);
    if (tcp_listener >= 0)
      FD_SET(tcp_listener, &read_set);
    timeval timeout = {.tv_sec = 1, .tv_usec = 0};
    const int max_fd = tcp_listener > socket_fd ? tcp_listener : socket_fd;
    if (select(max_fd + 1, &read_set, nullptr, nullptr, &timeout) > 0) {
      if (tcp_listener >= 0 && FD_ISSET(tcp_listener, &read_set)) {
        const int client = accept(tcp_listener, nullptr, nullptr);
        if (client >= 0) {
          // Concurrent TLS sessions blow through internal RAM on ESP32-S3
          // (each mbedTLS context keeps multi-KB buffers). Cap at one live
          // connection task so established sessions stay stable.
          if (!acquire_connection_slot()) {
            ESP_LOGW(TAG, "Rejecting inbound TLS connection: slot busy");
            close(client);
          } else {
            auto* context = new std::pair<KdeConnectManager*, int>{this, client};
            const BaseType_t created = xTaskCreatePinnedToCore(
              [](void* arg) {
                auto* connection = static_cast<std::pair<KdeConnectManager*, int>*>(arg);
                connection->first->connection_task(connection->second, false, {}, {});
                connection->first->release_connection_slot();
                delete connection;
                vTaskDelete(nullptr);
              },
              "kdeconnect_rx", KDECONNECT_TLS_TASK_STACK_SIZE, context, 4, nullptr, KDECONNECT_TASK_CORE);
            if (created != pdPASS) {
              delete context;
              release_connection_slot();
              close(client);
            }
          }
        }
      }
      if (!FD_ISSET(socket_fd, &read_set))
        continue;
      char packet[2048];
      sockaddr_in sender = {};
      socklen_t sender_length = sizeof(sender);
      const int received = recvfrom(socket_fd, packet, sizeof(packet), 0, reinterpret_cast<sockaddr*>(&sender), &sender_length);
      if (received > 0) {
        char sender_address[INET_ADDRSTRLEN] = {};
        inet_ntoa_r(sender.sin_addr, sender_address, sizeof(sender_address));
        handle_packet(packet, received, sender_address);
      }
    }
  }
}

void KdeConnectManager::start_outbound_connection(const std::string& device_id, const std::string& outbound_packet) {
  KdeConnectDevice device;
  bool unavailable = false;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    auto* found = find_device_locked(device_id);
    if (!found || found->address.empty()) {
      if (found)
        found->pair_requested = false;
      unavailable = true;
    } else {
      device = *found;
    }
  }
  if (unavailable) {
    ESP_LOGE(TAG, "No address available for %s", device_id.c_str());
    notify_state_changed();
    return;
  }
  if (!acquire_connection_slot()) {
    ESP_LOGW(TAG, "Deferring outbound connection to %s: slot busy", device_id.c_str());
    {
      std::lock_guard<std::mutex> lock(mutex_);
      if (auto* current = find_device_locked(device_id))
        current->pair_requested = false;
    }
    notify_state_changed();
    return;
  }
  auto* context = new std::pair<KdeConnectManager*, std::pair<KdeConnectDevice, std::string>>{this, {device, outbound_packet}};
  const BaseType_t created = xTaskCreatePinnedToCore(
    [](void* arg) {
      auto* connection = static_cast<std::pair<KdeConnectManager*, std::pair<KdeConnectDevice, std::string>>*>(arg);
      connection->first->outbound_connection_task(std::move(connection->second.first), std::move(connection->second.second));
      connection->first->release_connection_slot();
      delete connection;
      vTaskDelete(nullptr);
    },
    "kdeconnect_tx", KDECONNECT_TLS_TASK_STACK_SIZE, context, 4, nullptr, KDECONNECT_TASK_CORE);
  if (created != pdPASS) {
    delete context;
    release_connection_slot();
    {
      std::lock_guard<std::mutex> lock(mutex_);
      if (auto* current = find_device_locked(device_id))
        current->pair_requested = false;
    }
    notify_state_changed();
  }
}

void KdeConnectManager::outbound_connection_task(KdeConnectDevice device, std::string outbound_packet) {
  sockaddr_in address = {};
  address.sin_family = AF_INET;
  address.sin_port = htons(device.port);
  if (inet_aton(device.address.c_str(), &address.sin_addr) == 0) {
    ESP_LOGE(TAG, "Invalid address for %s: %s", device.id.c_str(), device.address.c_str());
    {
      std::lock_guard<std::mutex> lock(mutex_);
      if (auto* current = find_device_locked(device.id))
        current->pair_requested = false;
      if (pending_pair_request_.device_id == device.id)
        pending_pair_request_ = {};
    }
    notify_state_changed();
    return;
  }
  const int socket_fd = socket(AF_INET, SOCK_STREAM, IPPROTO_IP);
  if (socket_fd < 0 || connect(socket_fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0) {
    ESP_LOGE(TAG, "TCP connect to %s:%u failed: errno=%d", device.address.c_str(), static_cast<unsigned>(device.port), errno);
    if (socket_fd >= 0)
      close(socket_fd);
    {
      std::lock_guard<std::mutex> lock(mutex_);
      if (auto* current = find_device_locked(device.id))
        current->pair_requested = false;
      if (pending_pair_request_.device_id == device.id)
        pending_pair_request_ = {};
    }
    notify_state_changed();
    return;
  }
  connection_task(socket_fd, true, std::move(device.id), std::move(outbound_packet));
}

void KdeConnectManager::connection_task(int socket_fd, bool outbound, std::string expected_device_id, std::string outbound_packet) {
  // Use short timeouts only for bootstrap/handshake. Long-lived authenticated
  // sessions clear these so idle links are not torn down by SO_RCVTIMEO.
  timeval socket_timeout = {.tv_sec = 10, .tv_usec = 0};
  setsockopt(socket_fd, SOL_SOCKET, SO_RCVTIMEO, &socket_timeout, sizeof(socket_timeout));
  setsockopt(socket_fd, SOL_SOCKET, SO_SNDTIMEO, &socket_timeout, sizeof(socket_timeout));
  int keep_alive = 1;
  setsockopt(socket_fd, SOL_SOCKET, SO_KEEPALIVE, &keep_alive, sizeof(keep_alive));
  std::string identity;
  std::string remote_id = expected_device_id;
  std::string remote_name;
  std::string remote_type;
  if (outbound) {
    // The TCP initiator sends one plaintext identity and immediately becomes
    // the TLS server. There is no plaintext response from the acceptor.
    const std::string local_identity = identity_packet(expected_device_id);
    if (!write_all(socket_fd, local_identity.c_str(), local_identity.size())) {
      ESP_LOGE(TAG, "Failed to send plaintext identity to %s", expected_device_id.c_str());
      {
        std::lock_guard<std::mutex> lock(mutex_);
        if (auto* device = find_device_locked(expected_device_id))
          device->pair_requested = false;
      }
      notify_state_changed();
      close(socket_fd);
      return;
    }
  } else {
    // The TCP acceptor reads the initiator identity and immediately becomes
    // the TLS client. Sending a plaintext response here breaks KDE Connect.
    if (!read_line(socket_fd, identity)) {
      ESP_LOGE(TAG, "Timed out reading plaintext identity");
      close(socket_fd);
      return;
    }
    cJSON* root = cJSON_Parse(identity.c_str());
    cJSON* body = root ? cJSON_GetObjectItemCaseSensitive(root, "body") : nullptr;
    remote_id = cJSON_IsObject(body) ? json_string(body, "deviceId") : "";
    remote_name = cJSON_IsObject(body) ? json_string(body, "deviceName") : "";
    remote_type = cJSON_IsObject(body) ? json_string(body, "deviceType") : "";
    cJSON_Delete(root);
  }
  if (remote_id.empty() || (!expected_device_id.empty() && remote_id != expected_device_id)) {
    ESP_LOGE(TAG, "Invalid plaintext identity (expected=%s, received=%s)", expected_device_id.c_str(), remote_id.c_str());
    close(socket_fd);
    return;
  }
  ESP_LOGI(TAG, "%s connection bootstrap with %s", outbound ? "Outbound" : "Inbound", remote_id.c_str());
  bool superseded_existing = false;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!find_device_locked(remote_id) && devices_.size() < CONFIG_ZX_KDECONNECT_MAX_DEVICES) {
      KdeConnectDevice device;
      device.id = remote_id;
      device.name = remote_name;
      device.type = remote_type;
      devices_.push_back(std::move(device));
    } else if (auto* device = find_device_locked(remote_id)) {
      if (!remote_name.empty())
        device->name = remote_name;
      if (!remote_type.empty())
        device->type = remote_type;
      // Invalidate any older authenticated session for this device before we
      // allocate another full TLS context. Otherwise two concurrent sessions
      // race and both usually die within milliseconds.
      if (device->paired && device->active_connections > 0) {
        ++device->session_generation;
        superseded_existing = true;
        ESP_LOGI(TAG, "Superseding previous session for %s (gen=%u)", remote_id.c_str(),
                 static_cast<unsigned>(device->session_generation));
      }
    }
  }
  // Give the superseded task a chance to notice generation change (select
  // timeout is 200ms) and free its TLS buffers before we allocate another.
  if (superseded_existing)
    vTaskDelay(pdMS_TO_TICKS(250));
  // KDE Connect deliberately reverses conventional TLS roles: the TCP dialer
  // is the TLS server and the accepting peer is the TLS client.
  mbedtls_x509_crt certificate;
  mbedtls_pk_context private_key;
  mbedtls_ssl_config config;
  mbedtls_ssl_context tls;
  mbedtls_net_context network;
  mbedtls_net_init(&network);
  network.fd = socket_fd;
  mbedtls_x509_crt_init(&certificate);
  mbedtls_pk_init(&private_key);
  mbedtls_ssl_config_init(&config);
  mbedtls_ssl_init(&tls);
  int result = mbedtls_x509_crt_parse(&certificate, reinterpret_cast<const unsigned char*>(certificate_pem_.c_str()), certificate_pem_.size() + 1);
  if (result == 0)
    result = mbedtls_pk_parse_key(&private_key, reinterpret_cast<const unsigned char*>(private_key_pem_.c_str()), private_key_pem_.size() + 1, nullptr, 0);
  if (result == 0)
    result = mbedtls_ssl_config_defaults(&config, outbound ? MBEDTLS_SSL_IS_SERVER : MBEDTLS_SSL_IS_CLIENT, MBEDTLS_SSL_TRANSPORT_STREAM, MBEDTLS_SSL_PRESET_DEFAULT);
  if (result == 0)
    result = mbedtls_ssl_conf_own_cert(&config, &certificate, &private_key);
  if (result == 0) {
    // Request the peer certificate on both reversed KDE Connect TLS roles.
    mbedtls_ssl_conf_ca_chain(&config, &certificate, nullptr);
    mbedtls_ssl_conf_authmode(&config, MBEDTLS_SSL_VERIFY_OPTIONAL);
    result = mbedtls_ssl_setup(&tls, &config);
  }
  if (result == 0) {
    mbedtls_ssl_set_bio(&tls, &network, mbedtls_net_send, mbedtls_net_recv, nullptr);
    while ((result = mbedtls_ssl_handshake(&tls)) == MBEDTLS_ERR_SSL_WANT_READ || result == MBEDTLS_ERR_SSL_WANT_WRITE) {}
  }
  if (result != 0)
    ESP_LOGE(TAG, "TLS handshake with %s failed: -0x%04x", remote_id.c_str(), -result);
  else
    ESP_LOGI(TAG, "TLS handshake with %s completed", remote_id.c_str());

  // Protocol v8 repeats identity inside TLS. This binds the unencrypted
  // discovery/bootstrap identity to the authenticated connection.
  if (result == 0) {
    const std::string secure_identity = identity_packet();
    if (!write_tls_all(&tls, secure_identity)) {
      ESP_LOGE(TAG, "Failed to send secure identity to %s", remote_id.c_str());
      result = -1;
    }
  }
  if (result == 0) {
    std::string secure_identity;
    if (!read_tls_line(&tls, secure_identity)) {
      ESP_LOGE(TAG, "Timed out reading secure identity from %s", remote_id.c_str());
      result = -1;
    } else {
      cJSON* secure_root = cJSON_ParseWithLength(secure_identity.data(), secure_identity.size());
      cJSON* secure_body = secure_root ? cJSON_GetObjectItemCaseSensitive(secure_root, "body") : nullptr;
      const std::string secure_type = secure_root ? json_string(secure_root, "type") : "";
      const std::string secure_id = cJSON_IsObject(secure_body) ? json_string(secure_body, "deviceId") : "";
      cJSON* protocol = cJSON_IsObject(secure_body) ? cJSON_GetObjectItemCaseSensitive(secure_body, "protocolVersion") : nullptr;
      if (secure_type != "kdeconnect.identity" || secure_id != remote_id || !cJSON_IsNumber(protocol) || protocol->valueint != 8) {
        ESP_LOGE(TAG, "Secure identity mismatch for %s", remote_id.c_str());
        result = -1;
      }
      if (remote_name.empty() && cJSON_IsObject(secure_body))
        remote_name = json_string(secure_body, "deviceName");
      if (remote_type.empty() && cJSON_IsObject(secure_body))
        remote_type = json_string(secure_body, "deviceType");
      cJSON* tcp_port = cJSON_IsObject(secure_body) ? cJSON_GetObjectItemCaseSensitive(secure_body, "tcpPort") : nullptr;
      uint16_t remote_port = 1716;
      if (cJSON_IsNumber(tcp_port) && tcp_port->valueint >= 1714 && tcp_port->valueint <= 1764)
        remote_port = static_cast<uint16_t>(tcp_port->valueint);
      sockaddr_in peer_address = {};
      socklen_t peer_address_length = sizeof(peer_address);
      char peer_ip[INET_ADDRSTRLEN] = {};
      if (getpeername(socket_fd, reinterpret_cast<sockaddr*>(&peer_address), &peer_address_length) == 0)
        inet_ntoa_r(peer_address.sin_addr, peer_ip, sizeof(peer_ip));
      {
        std::lock_guard<std::mutex> lock(mutex_);
        if (auto* device = find_device_locked(remote_id)) {
          if (peer_ip[0] != '\0')
            device->address = peer_ip;
          device->port = remote_port;
          device->online = true;
          const size_t index = static_cast<size_t>(device - devices_.data());
          last_seen_ms_[index] = esp_log_timestamp();
        }
      }
      cJSON_Delete(secure_root);
      if (result == 0)
        ESP_LOGI(TAG, "Secure identity from %s verified", remote_id.c_str());
    }
  }
  std::string fingerprint;
  bool already_paired = false;
  bool connection_registered = false;
  if (result == 0) {
    const mbedtls_x509_crt* peer = mbedtls_ssl_get_peer_cert(&tls);
    unsigned char digest[32] = {};
    size_t digest_length = 0;
    const std::string common_name = peer ? certificate_common_name(*peer) : "";
    if (peer && common_name == remote_id &&
        psa_hash_compute(PSA_ALG_SHA_256, peer->raw.p, peer->raw.len, digest, sizeof(digest), &digest_length) == PSA_SUCCESS) {
      fingerprint = hex_fingerprint(digest, digest_length);
      std::lock_guard<std::mutex> lock(mutex_);
      if (auto* device = find_device_locked(remote_id)) {
        if (!device->certificate_fingerprint.empty() && device->certificate_fingerprint != fingerprint) {
          result = -1;
        } else if (device->paired) {
          if (device->active_connections < UINT8_MAX)
            ++device->active_connections;
          device->connected = true;
          already_paired = true;
          connection_registered = true;
        }
      }
    } else {
      ESP_LOGE(TAG, "Peer certificate identity mismatch for %s (CN=%s)", remote_id.c_str(), common_name.c_str());
      result = -1;
    }
  }
  bool send_pair_request = false;
  int64_t pairing_timestamp = -1;
  if (result == 0 && outbound) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (auto* device = find_device_locked(remote_id))
      send_pair_request = outbound_packet.empty() && (device->pair_requested || device->pair_confirmation_pending);
  }
  if (result == 0 && send_pair_request) {
    pairing_timestamp = static_cast<int64_t>(std::time(nullptr));
    cJSON* root = cJSON_CreateObject();
    cJSON_AddNumberToObject(root, "id", esp_log_timestamp());
    cJSON_AddStringToObject(root, "type", "kdeconnect.pair");
    cJSON* body = cJSON_AddObjectToObject(root, "body");
    cJSON_AddBoolToObject(body, "pair", true);
    cJSON_AddNumberToObject(body, "timestamp", static_cast<double>(pairing_timestamp));
    char* encoded = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!encoded) {
      result = -1;
    } else {
      std::string packet(encoded);
      cJSON_free(encoded);
      packet += '\n';
      if (!write_tls_all(&tls, packet))
        result = -1;
      else
        ESP_LOGI(TAG, "Pair request sent to %s", remote_id.c_str());
    }
  }
  if (result == 0 && outbound && !outbound_packet.empty()) {
    if (!write_tls_all(&tls, outbound_packet))
      result = -1;
  }
  if (result == 0 && send_pair_request) {
    std::string packet;
    if (!read_tls_line(&tls, packet)) {
      result = -1;
    } else {
      cJSON* root = cJSON_ParseWithLength(packet.data(), packet.size());
      const std::string type = root ? json_string(root, "type") : "";
      cJSON* body = root ? cJSON_GetObjectItemCaseSensitive(root, "body") : nullptr;
      cJSON* pair = cJSON_IsObject(body) ? cJSON_GetObjectItemCaseSensitive(body, "pair") : nullptr;
      if (type != "kdeconnect.pair" || !cJSON_IsTrue(pair)) {
        ESP_LOGE(TAG, "Pair request rejected or invalid response from %s", remote_id.c_str());
        result = -1;
      } else {
        KdeConnectPairRequest request;
        const mbedtls_x509_crt* peer = mbedtls_ssl_get_peer_cert(&tls);
        const std::string key = peer ? verification_key(certificate, *peer, pairing_timestamp) : "";
        {
          std::lock_guard<std::mutex> lock(mutex_);
          if (auto* device = find_device_locked(remote_id)) {
            device->pair_confirmation_pending = true;
            pending_pair_request_ = {device->id, device->name, device->address, key};
            pending_pair_fingerprint_ = fingerprint;
            pairing_decision_ = 0;
            request = pending_pair_request_;
          }
        }
        if (!request.device_id.empty() && on_pairing_requested)
          on_pairing_requested(request);

        const uint32_t deadline = esp_log_timestamp() + 30000;
        int decision = 0;
        while (esp_log_timestamp() < deadline && decision == 0) {
          {
            std::lock_guard<std::mutex> lock(mutex_);
            if (pending_pair_request_.device_id == remote_id)
              decision = pairing_decision_;
          }
          if (decision == 0)
            vTaskDelay(pdMS_TO_TICKS(100));
        }
        if (decision != 1) {
          ESP_LOGW(TAG, "Local confirmation for %s rejected or timed out", remote_id.c_str());
          cJSON* rejection = cJSON_CreateObject();
          cJSON_AddNumberToObject(rejection, "id", esp_log_timestamp());
          cJSON_AddStringToObject(rejection, "type", "kdeconnect.pair");
          cJSON* rejection_body = cJSON_AddObjectToObject(rejection, "body");
          cJSON_AddBoolToObject(rejection_body, "pair", false);
          char* encoded = cJSON_PrintUnformatted(rejection);
          cJSON_Delete(rejection);
          if (encoded) {
            std::string packet(encoded);
            cJSON_free(encoded);
            write_tls_all(&tls, packet + "\n");
          }
          result = -1;
        } else {
          std::lock_guard<std::mutex> lock(mutex_);
          if (auto* device = find_device_locked(remote_id)) {
            device->certificate_fingerprint = fingerprint;
            device->paired = true;
            device->pair_requested = false;
            device->pair_confirmation_pending = false;
            if (!connection_registered && device->active_connections < UINT8_MAX) {
              ++device->active_connections;
              connection_registered = true;
            }
            device->connected = true;
          }
          pending_pair_request_ = {};
          pending_pair_fingerprint_.clear();
          pairing_decision_ = 0;
          ESP_LOGI(TAG, "Paired with %s", remote_id.c_str());
        }
      }
      cJSON_Delete(root);
    }
  }
  if (result == 0 && send_pair_request) {
    cJSON* request = cJSON_CreateObject();
    cJSON_AddNumberToObject(request, "id", esp_log_timestamp());
    cJSON_AddStringToObject(request, "type", "kdeconnect.mpris.request");
    cJSON* request_body = cJSON_AddObjectToObject(request, "body");
    cJSON_AddBoolToObject(request_body, "requestPlayerList", true);
    char* encoded = cJSON_PrintUnformatted(request);
    cJSON_Delete(request);
    if (encoded) {
      std::string player_request(encoded);
      cJSON_free(encoded);
      if (write_tls_all(&tls, player_request + "\n")) {
        std::string player_list;
        if (read_tls_line(&tls, player_list))
          handle_secure_packet(remote_id, player_list.data(), player_list.size());
      }
    }
  }
  if (result == 0 && !outbound && !already_paired) {
    std::string packet;
    if (read_tls_line(&tls, packet)) {
      cJSON* root = cJSON_ParseWithLength(packet.data(), packet.size());
      const std::string type = root ? json_string(root, "type") : "";
      cJSON* body = root ? cJSON_GetObjectItemCaseSensitive(root, "body") : nullptr;
      cJSON* pair = cJSON_IsObject(body) ? cJSON_GetObjectItemCaseSensitive(body, "pair") : nullptr;
      if (type == "kdeconnect.pair" && cJSON_IsTrue(pair)) {
        KdeConnectPairRequest request;
        cJSON* timestamp_item = cJSON_GetObjectItemCaseSensitive(body, "timestamp");
        const int64_t pairing_timestamp = cJSON_IsNumber(timestamp_item) ? static_cast<int64_t>(timestamp_item->valuedouble) : -1;
        const int64_t now = static_cast<int64_t>(std::time(nullptr));
        const mbedtls_x509_crt* peer = mbedtls_ssl_get_peer_cert(&tls);
        const std::string key = pairing_timestamp > 0 && std::llabs(pairing_timestamp - now) <= 1800 && peer
          ? verification_key(certificate, *peer, pairing_timestamp)
          : "";
        if (key.empty()) {
          ESP_LOGE(TAG, "Invalid pairing timestamp or verification key from %s", remote_id.c_str());
          result = -1;
        }
        {
          std::lock_guard<std::mutex> lock(mutex_);
          if (result == 0) {
            auto* device = find_device_locked(remote_id);
            if (device) {
              device->pair_confirmation_pending = true;
              pending_pair_request_ = {device->id, device->name, device->address, key};
              pending_pair_fingerprint_ = fingerprint;
              pairing_decision_ = 0;
              request = pending_pair_request_;
            }
          }
        }
        if (!request.device_id.empty() && on_pairing_requested)
          on_pairing_requested(request);

        const uint32_t deadline = esp_log_timestamp() + 30000;
        int decision = 0;
        while (esp_log_timestamp() < deadline && decision == 0) {
          {
            std::lock_guard<std::mutex> lock(mutex_);
            if (pending_pair_request_.device_id == remote_id)
              decision = pairing_decision_;
          }
          if (decision == 0)
            vTaskDelay(pdMS_TO_TICKS(100));
        }
        cJSON* response = cJSON_CreateObject();
        cJSON_AddNumberToObject(response, "id", esp_log_timestamp());
        cJSON_AddStringToObject(response, "type", "kdeconnect.pair");
        cJSON* response_body = cJSON_AddObjectToObject(response, "body");
        cJSON_AddBoolToObject(response_body, "pair", decision == 1);
        char* encoded = cJSON_PrintUnformatted(response);
        cJSON_Delete(response);
        if (!encoded) {
          result = -1;
        } else {
          std::string reply(encoded);
          cJSON_free(encoded);
          reply += '\n';
          if (!write_tls_all(&tls, reply))
            result = -1;
        }
        if (result == 0) {
          {
            std::lock_guard<std::mutex> lock(mutex_);
            if (decision == 1) {
              auto* device = find_device_locked(remote_id);
              if (device) {
                device->certificate_fingerprint = fingerprint;
                device->paired = true;
                if (!connection_registered && device->active_connections < UINT8_MAX) {
                  ++device->active_connections;
                  connection_registered = true;
                }
                device->connected = true;
                device->pair_confirmation_pending = false;
              }
            } else if (auto* device = find_device_locked(remote_id)) {
              device->pair_confirmation_pending = false;
            }
            if (decision == 1) {
              if (auto* device = find_device_locked(remote_id)) {
                device->pair_requested = false;
              }
            }
            pending_pair_request_ = {};
            pending_pair_fingerprint_.clear();
            pairing_decision_ = 0;
          }
          if (decision == 1)
            save_settings();
        }
      } else {
        handle_secure_packet(remote_id, packet.data(), packet.size());
      }
      cJSON_Delete(root);
    } else {
      ESP_LOGI(TAG, "Authenticated idle connection from %s closed", remote_id.c_str());
    }
  }
  if (result == 0 && outbound && !outbound_packet.empty()) {
    std::string packet;
    if (read_tls_line(&tls, packet))
      handle_secure_packet(remote_id, packet.data(), packet.size());
  }
  if (result == 0 && send_pair_request)
    save_settings();
  if (result == 0)
    notify_state_changed();
  else {
    ESP_LOGE(TAG, "KDE Connect session with %s failed: %d", remote_id.c_str(), result);
    {
      std::lock_guard<std::mutex> lock(mutex_);
      if (auto* device = find_device_locked(remote_id)) {
        device->connected = false;
        device->pair_requested = false;
        device->pair_confirmation_pending = false;
      }
      if (pending_pair_request_.device_id == remote_id) {
        pending_pair_request_ = {};
        pending_pair_fingerprint_.clear();
        pairing_decision_ = 0;
      }
    }
    notify_state_changed();
  }
  bool keep_session = false;
  uint32_t session_generation = 0;
  if (result == 0 && (send_pair_request || !outbound || already_paired)) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (auto* device = find_device_locked(remote_id)) {
      keep_session = device->paired;
      if (keep_session) {
        // If we did not already supersede an older session at bootstrap, claim
        // ownership now. If we did supersede, this task already owns that gen.
        if (!superseded_existing)
          ++device->session_generation;
        session_generation = device->session_generation;
        device->connected = true;
      }
    }
  }
  if (keep_session) {
    // Authenticated KDE Connect links stay open indefinitely. Rely on select()
    // for idle waits instead of socket receive timeouts.
    timeval no_timeout = {.tv_sec = 0, .tv_usec = 0};
    setsockopt(socket_fd, SOL_SOCKET, SO_RCVTIMEO, &no_timeout, sizeof(no_timeout));
    setsockopt(socket_fd, SOL_SOCKET, SO_SNDTIMEO, &no_timeout, sizeof(no_timeout));
    run_authenticated_session(remote_id, socket_fd, &tls, session_generation);
  }
  mbedtls_ssl_close_notify(&tls);
  mbedtls_ssl_free(&tls);
  mbedtls_ssl_config_free(&config);
  mbedtls_pk_free(&private_key);
  mbedtls_x509_crt_free(&certificate);
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (auto* device = find_device_locked(remote_id)) {
      if (connection_registered && device->active_connections > 0)
        --device->active_connections;
      device->connected = device->active_connections > 0;
      if (!device->connected)
        device->online = false;
    }
  }
  notify_state_changed();
  close(socket_fd);
}

void KdeConnectManager::mark_stale_devices_offline() {
  bool changed = false;
  const uint32_t now = esp_log_timestamp();
  {
    std::lock_guard<std::mutex> lock(mutex_);
    for (size_t index = 0; index < devices_.size(); ++index) {
      if (devices_[index].online && now - last_seen_ms_[index] > DEVICE_OFFLINE_AFTER_MS) {
        devices_[index].online = false;
        changed = true;
      }
    }
  }
  if (changed)
    notify_state_changed();
}

void KdeConnectManager::notify_state_changed() {
  if (on_state_changed)
    on_state_changed();
}

KdeConnectDevice* KdeConnectManager::find_device_locked(const std::string& id) {
  auto it = std::find_if(devices_.begin(), devices_.end(), [&](const KdeConnectDevice& device) { return device.id == id; });
  return it == devices_.end() ? nullptr : &*it;
}
