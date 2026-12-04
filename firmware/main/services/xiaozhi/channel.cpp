#include "channel.hpp"
#include "audio_packet.hpp"
#include "esp_crt_bundle.h"
#include "esp_timer.h"
#include "lwip/netdb.h"
#include "lwip/sockets.h"
#include <algorithm>
#include <charconv>
#include <cstring>
#include <stdexcept>

namespace watch::xiaozhi {
namespace {
constexpr int max_message = 16384;
bool hex16(const std::string &s, std::array<uint8_t,16> &bytes)
{
    if (s.size() != 32) return false;
    for (size_t i = 0; i < bytes.size(); i++) {
        auto start = s.data() + 2*i;
        auto [end, ec] = std::from_chars(start, start + 2, bytes[i], 16);
        if (ec != std::errc{} || end != start + 2) return false;
    }
    return true;
}
}

Channel::~Channel()
{
    if (ws_) esp_websocket_client_destroy(ws_);
    if (mqtt_) {
        if (mqtt_started_) {
            // Wait briefly so esp_mqtt_task sets client->run = true before destroy/stop.
            vTaskDelay(pdMS_TO_TICKS(50));
            (void)esp_mqtt_client_stop(mqtt_);
        }
        esp_mqtt_client_destroy(mqtt_);
    }
    if (socket_ >= 0) close(socket_);
    if (key_ != PSA_KEY_ID_NULL) psa_destroy_key(key_);
}

void Channel::queue(bool audio, std::string data)
{
    std::lock_guard lock(mutex_);
    // Under TTS burst backpressure, drop oldest queued audio frames instead of killing the session.
    while (audio && !incoming_.empty() &&
            (incoming_.size() >= 512 || queued_bytes_ + data.size() > 192 * 1024)) {
        auto it = std::find_if(incoming_.begin(), incoming_.end(),
                               [](const Message &m) { return m.audio; });
        if (it == incoming_.end()) break;
        queued_bytes_ -= it->data.size();
        incoming_.erase(it);
    }
    if (incoming_.size() >= 512 || queued_bytes_ + data.size() > 192 * 1024) {
        if (audio) return;
        failed_ = true;
        return;
    }
    queued_bytes_ += data.size();
    incoming_.push_back({audio, std::move(data)});
}

void Channel::mqtt_event(void *arg, esp_event_base_t, int32_t id, void *ptr)
{
    auto &c = *static_cast<Channel *>(arg);
    auto &e = *static_cast<esp_mqtt_event_t *>(ptr);
    if (id == MQTT_EVENT_CONNECTED) c.connected_ = true;
    if (id == MQTT_EVENT_DISCONNECTED || id == MQTT_EVENT_ERROR) c.failed_ = true;
    if (id != MQTT_EVENT_DATA) return;
    try {
        if (e.total_data_len <= 0 || e.total_data_len > max_message || e.data_len < 0) { c.failed_ = true; return; }
        if (!e.current_data_offset) c.partial_.clear();
        if (e.current_data_offset != static_cast<int>(c.partial_.size()) ||
            e.data_len > e.total_data_len - e.current_data_offset) { c.failed_ = true; return; }
        if (e.data_len > 0) {
            if (!e.data) { c.failed_ = true; return; }
            c.partial_.append(e.data, e.data_len);
        }
        if (c.partial_.size() == static_cast<size_t>(e.total_data_len)) c.queue(false, std::move(c.partial_));
    } catch (...) { c.failed_ = true; }
}

void Channel::websocket_event(void *arg, esp_event_base_t, int32_t id, void *ptr)
{
    auto &c = *static_cast<Channel *>(arg);
    if (id == WEBSOCKET_EVENT_CONNECTED) c.connected_ = true;
    if (id == WEBSOCKET_EVENT_DISCONNECTED || id == WEBSOCKET_EVENT_ERROR ||
            id == WEBSOCKET_EVENT_CLOSED || id == WEBSOCKET_EVENT_FINISH) {
        c.failed_ = true;
    }
    if (id != WEBSOCKET_EVENT_DATA) return;
    auto &e = *static_cast<esp_websocket_event_data_t *>(ptr);
    if (e.op_code == 8) { c.failed_ = true; return; }
    if (e.op_code > 2) return;
    try {
        if (e.payload_offset == 0 && e.op_code != 0) {
            c.binary_ = e.op_code == 2;
            c.partial_.clear();
        }
        if (e.data_len < 0 || c.partial_.size() + e.data_len > max_message) { c.failed_ = true; return; }
        if (e.data_len) c.partial_.append(e.data_ptr, e.data_len);
        if (e.fin && e.payload_offset + e.data_len == e.payload_len)
            c.queue(c.binary_, std::move(c.partial_));
    } catch (...) { c.failed_ = true; }
}

bool Channel::open(const Connection &device, const std::atomic_bool &cancelled)
{
    if (cancelled) return false;
    const auto &mqtt = object(device.config, "mqtt");
    if (!field(mqtt, "endpoint").empty()) {
        const auto endpoint = field(mqtt, "endpoint");
        const auto uri = "mqtts://" + endpoint + (endpoint.find(':') == endpoint.npos ? ":8883" : "");
        const auto client = field(mqtt, "client_id"), user = field(mqtt, "username"), pass = field(mqtt, "password");
        topic_ = field(mqtt, "publish_topic");
        if (topic_.empty() || client.empty()) return false;
        version_ = 3;
        esp_mqtt_client_config_t cfg{};
        cfg.broker.address.uri = uri.c_str();
        cfg.broker.verification.crt_bundle_attach = esp_crt_bundle_attach;
        cfg.credentials.client_id = client.c_str();
        cfg.credentials.username = user.c_str();
        cfg.credentials.authentication.password = pass.c_str();
        const int keepalive = integer(mqtt, "keepalive", 240);
        cfg.session.keepalive = (keepalive > 0 && keepalive <= 65535) ? keepalive : 240;
        cfg.network.disable_auto_reconnect = true;
        cfg.network.timeout_ms = 5000;
        mqtt_ = esp_mqtt_client_init(&cfg);
        if (!mqtt_ || esp_mqtt_client_register_event(mqtt_, MQTT_EVENT_ANY, mqtt_event, this) != ESP_OK ||
            esp_mqtt_client_start(mqtt_) != ESP_OK) return false;
        mqtt_started_ = true;
    } else {
        auto &ws = object(device.config, "websocket");
        const auto url = field(ws, "url");
        auto token = field(ws, "token");
        version_ = integer(ws, "version", 1);
        if (!url.starts_with("wss://") || version_ < 1 || version_ > 3 ||
            token.find_first_of("\r\n") != token.npos) return false;
        auto headers = "Protocol-Version: " + std::to_string(version_) + "\r\nDevice-Id: " + device.mac +
                       "\r\nClient-Id: " + device.uuid + "\r\n";
        if (!token.empty()) {
            if (token.find(' ') == token.npos) token = "Bearer " + token;
            headers += "Authorization: " + token + "\r\n";
        }
        esp_websocket_client_config_t cfg{};
        cfg.uri = url.c_str();
        cfg.headers = headers.c_str();
        cfg.crt_bundle_attach = esp_crt_bundle_attach;
        cfg.disable_auto_reconnect = true;
        cfg.network_timeout_ms = 5000;
        ws_ = esp_websocket_client_init(&cfg);
        if (!ws_ || esp_websocket_register_events(ws_, WEBSOCKET_EVENT_ANY, websocket_event, this) != ESP_OK ||
            esp_websocket_client_start(ws_) != ESP_OK) return false;
    }
    const auto deadline = esp_timer_get_time() + 12000000;
    while (!connected_ && !failed_ && !cancelled && esp_timer_get_time() < deadline) vTaskDelay(pdMS_TO_TICKS(20));
    return connected_ && !failed_ && !cancelled;
}

bool Channel::accept_hello(const json::object &hello)
{
    if (field(hello, "transport") != transport()) return false;
    const auto &audio = object(hello, "audio_params");
    const auto format = field(audio, "format");
    if ((!format.empty() && format != "opus") || integer(audio, "channels", 1) != 1) return false;
    if (!mqtt_) return true;
    const auto *probe = object(hello, "features").if_contains("udp_probe");
    if (probe && (!probe->is_bool() || probe->as_bool())) return false;
    auto &params = object(hello, "udp");
    auto server = field(params, "server");
    int port = integer(params, "port", 0);
    if (server.empty() || port <= 0 || port >= 65536) return false;
    std::array<uint8_t,16> key{};
    if (!hex16(field(params, "key"), key) || !hex16(field(params, "nonce"), nonce_)) return false;
    psa_key_attributes_t attr = PSA_KEY_ATTRIBUTES_INIT;
    psa_set_key_type(&attr, PSA_KEY_TYPE_AES);
    psa_set_key_bits(&attr, 128);
    psa_set_key_algorithm(&attr, PSA_ALG_CTR);
    psa_set_key_usage_flags(&attr, PSA_KEY_USAGE_ENCRYPT);
    if (psa_crypto_init() != PSA_SUCCESS || psa_import_key(&attr, key.data(), key.size(), &key_) != PSA_SUCCESS) return false;
    addrinfo hints{}, *address = nullptr;
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;
    if (getaddrinfo(server.c_str(), std::to_string(port).c_str(), &hints, &address) != 0) return false;
    socket_ = socket(AF_INET, SOCK_DGRAM, 0);
    bool ok = socket_ >= 0 && connect(socket_, address->ai_addr, address->ai_addrlen) == 0;
    freeaddrinfo(address);
    return ok;
}

bool Channel::crypt(const uint8_t *nonce, const uint8_t *in, size_t len, uint8_t *out)
{
    psa_cipher_operation_t op = PSA_CIPHER_OPERATION_INIT;
    size_t written = 0, tail = 0;
    uint8_t final_block[16]{};
    bool ok = psa_cipher_encrypt_setup(&op, key_, PSA_ALG_CTR) == PSA_SUCCESS &&
              psa_cipher_set_iv(&op, nonce, 16) == PSA_SUCCESS &&
              psa_cipher_update(&op, in, len, out, len, &written) == PSA_SUCCESS &&
              psa_cipher_finish(&op, final_block, sizeof(final_block), &tail) == PSA_SUCCESS &&
              written + tail == len;
    psa_cipher_abort(&op);
    if (!ok) return false;
    memcpy(out + written, final_block, tail);
    return true;
}

bool Channel::send(const json::object &msg)
{
    auto text = json::serialize(msg);
    if (mqtt_) return esp_mqtt_client_publish(mqtt_, topic_.c_str(), text.data(), text.size(), 0, 0) >= 0;
    return esp_websocket_client_send_text(ws_, text.data(), text.size(), pdMS_TO_TICKS(3000)) ==
                 static_cast<int>(text.size());
}

bool Channel::send_audio(const uint8_t *data, size_t size, uint32_t timestamp)
{
    size_t header = mqtt_ ? 16 : ws_header_size(version_);
    std::string packet(header + size, '\0');
    auto p = packet.data();
    if (mqtt_) {
        write_udp_header(p, nonce_, size, timestamp, ++sent_);
        if (!crypt(reinterpret_cast<uint8_t *>(p), data, size, reinterpret_cast<uint8_t *>(p + 16))) return false;
        const int sent = ::send(socket_, p, packet.size(), 0);
        if (sent == static_cast<int>(packet.size())) return true;
        // Tolerate transient lwIP TX buffer exhaustion on UDP audio frames.
        return sent < 0 && (errno == ENOMEM || errno == EAGAIN || errno == EWOULDBLOCK);
    }
    write_ws_header(p, version_, size, timestamp);
    memcpy(p + header, data, size);
    return esp_websocket_client_send_bin(ws_, p, packet.size(), pdMS_TO_TICKS(3000)) == static_cast<int>(packet.size());
}

bool Channel::read_udp()
{
    char packet[1536];
    for (int i = 0; i < 24; ++i) {
        int n = recv(socket_, packet, sizeof(packet), MSG_DONTWAIT);
        if (n < 0) return errno == EWOULDBLOCK || errno == EAGAIN;
        const auto sequence = udp_audio_sequence({packet, static_cast<size_t>(n)}, received_);
        if (!sequence) continue;
        std::string data(n - 16, '\0');
        if (!crypt(reinterpret_cast<uint8_t *>(packet), reinterpret_cast<uint8_t *>(packet + 16), n - 16,
              reinterpret_cast<uint8_t *>(data.data()))) return false;
        received_ = *sequence;
        queue(true, std::move(data));
    }
    return true;
}

std::optional<Message> Channel::receive()
{
    if (failed_) return {};
    if (socket_ >= 0 && !read_udp()) { failed_ = true; return {}; }
    std::lock_guard lock(mutex_);
    if (incoming_.empty()) return {};
    Message msg = std::move(incoming_.front());
    incoming_.pop_front();
    queued_bytes_ -= msg.data.size();
    if (msg.audio && ws_) {
        if (!valid_ws_audio(msg.data, version_)) { failed_ = true; return {}; }
        msg.data.erase(0, ws_header_size(version_));
    }
    return msg;
}
}
