#pragma once
#include "bootstrap.hpp"
#include "esp_websocket_client.h"
#include "mqtt_client.h"
#include "psa/crypto.h"
#include <array>
#include <deque>
#include <mutex>
#include <optional>

namespace watch::xiaozhi {
struct Message {
    bool audio;
    std::string data;
};

class Channel {
public:
    ~Channel();
    bool open(const Connection &device, const std::atomic_bool &cancelled);
    std::string transport() const { return mqtt_ ? "udp" : "websocket"; }
    bool failed() const { return failed_; }
    int version() const { return version_; }
    bool accept_hello(const json::object &hello);
    bool send(const json::object &msg);
    bool send_audio(const uint8_t *data, size_t size, uint32_t timestamp);
    std::optional<Message> receive();

private:
    void queue(bool audio, std::string data);
    bool read_udp();
    bool crypt(const uint8_t *nonce, const uint8_t *in, size_t len, uint8_t *out);
    static void websocket_event(void *, esp_event_base_t, int32_t, void *);
    static void mqtt_event(void *, esp_event_base_t, int32_t, void *);

    esp_mqtt_client_handle_t mqtt_ = nullptr;
    esp_websocket_client_handle_t ws_ = nullptr;
    int socket_ = -1, version_ = 1;
    std::string topic_;
    psa_key_id_t key_ = PSA_KEY_ID_NULL;
    std::array<uint8_t, 16> nonce_{};
    uint32_t sent_ = 0, received_ = 0;
    std::atomic_bool connected_{false}, failed_{false};
    bool mqtt_started_ = false;
    bool binary_ = false;
    std::string partial_;
    std::mutex mutex_;
    std::deque<Message> incoming_;
    size_t queued_bytes_ = 0;
};
}
