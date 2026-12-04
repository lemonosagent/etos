#include "iphone_bridge.h"

// The settings page may query the peer without starting the optional receiver.
void iphone_radio_peer_address(char address[18]) { address[0] = '\0'; }
