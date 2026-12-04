// Configuration helpers are independent of the optional radio/video receiver.
#include "iphone_bridge.h"
#include "lwip/inet.h"
#include "lwip/sockets.h"
#include <stdio.h>
#include <string.h>

static const char *const provisioning_path = "/littlefs/system/espmirror.bin";

bool iphone_parse_relay_endpoint(const char *text, iphone_relay_endpoint_t *endpoint) {
    const char *colon = strchr(text, ':');
    size_t len = colon ? (size_t)(colon - text) : strlen(text);
    char host[16], canonical[16];
    if (!len || len >= sizeof host) return false;
    memcpy(host, text, len);
    host[len] = '\0';
    struct in_addr ip;
    if (inet_pton(AF_INET, host, &ip) != 1 ||
        !inet_ntop(AF_INET, &ip, canonical, sizeof canonical) || strcmp(host, canonical)) return false;
    uint32_t first = ntohl(ip.s_addr) >> 24;
    if (!first || first == 127 || first >= 224) return false;
    unsigned port = 18764;
    if (colon) {
        port = 0;
        for (const char *p = colon + 1; *p; ++p) {
            if (*p < '0' || *p > '9') return false;
            port = port * 10 + (*p - '0');
            if (port > 65535) return false;
        }
        if (!port) return false;
    }
    *endpoint = (iphone_relay_endpoint_t){.host = ip.s_addr, .port = port};
    return true;
}

void iphone_legacy_relay_address(char address[16]) {
    address[0] = '\0';
    FILE *file = fopen(provisioning_path, "rb");
    if (!file) return;
    struct in_addr ip;
    if (fread(&ip, 1, sizeof ip, file) == sizeof ip && ip.s_addr)
        inet_ntop(AF_INET, &ip, address, 16);
    fclose(file);
}
