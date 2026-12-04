#pragma once
#include <stdbool.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef struct {
    bool running, stopping, phone, video, wireless, pointer, keyboard;
    bool hotspot, relay, relay_tcp, mirror_connected;
    unsigned relay_tcp_resets, relay_fps;
    int mirror;
    unsigned airplay_packets, airplay_memory_drops, airplay_codec_drops, airplay_configs, airplay_keyframes;
    bool companion_streaming;
    // AirPlay input and complete config/frame payloads written to the companion socket.
    unsigned companion_frames, companion_configs_sent, companion_frames_sent, companion_frames_dropped;
    unsigned companion_keyframes_dropped;
    unsigned relay_memory, relay_pressure, relay_sync, relay_transport, relay_waits;
    unsigned relay_received, relay_sent, relay_dropped;
    unsigned homes,moves,clicks;
    unsigned startup_dma, startup_largest;
    const char *error;
    char ip[16];
} iphone_bridge_status_t;
typedef struct {
    uint32_t host; // IPv4 in network byte order
    uint16_t port; // host byte order
} iphone_relay_endpoint_t;
typedef struct {
    bool wireless, relay_tcp;
    unsigned relay_fps;
} iphone_bridge_options_t;
bool iphone_parse_relay_endpoint(const char *text, iphone_relay_endpoint_t *endpoint);
void iphone_legacy_relay_address(char address[16]);
// A null relay selects the ESPAgent companion transport.
iphone_bridge_options_t iphone_bridge_default_options(void);
const char *iphone_bridge_start(const iphone_relay_endpoint_t *relay, const iphone_bridge_options_t *options);
// Accept a background shutdown or retry of a previous failed shutdown.
bool iphone_bridge_stop(void);
bool iphone_bridge_idle(void);
iphone_bridge_status_t iphone_bridge_status(void);
// Empty when no BLE peer is connected. Reading this does not start the radio.
void iphone_radio_peer_address(char address[18]);
bool iphone_bridge_set_relay_fps(unsigned fps);
bool iphone_bridge_set_relay_tcp(bool tcp);
bool iphone_bridge_set_wireless(bool wireless);
bool iphone_hotspot(void);
// The system owns Wi-Fi. The bridge advertises the network supplied here.
void iphone_publish_hotspot(const char *ip, const char *ssid, const char *password);
#ifdef __cplusplus
}
#endif
