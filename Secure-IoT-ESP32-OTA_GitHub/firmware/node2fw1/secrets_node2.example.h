#pragma once
// Copy this file to the corresponding .h (remove .example), then configure locally.
// Never commit the filled-in header.
const char* WIFI_SSID = "YOUR_WIFI_SSID";
const char* WIFI_PASS = "YOUR_WIFI_PASSWORD";

const char* CA_CERT = R"EOF(
REPLACE_WITH_CA_CERT_PEM
)EOF";

const char* CLIENT_CERT = R"EOF(
REPLACE_WITH_CLIENT_CERT_PEM
)EOF";

const char* CLIENT_KEY = R"EOF(
REPLACE_WITH_CLIENT_KEY_PEM
)EOF";

const char* OTA_PUBKEY = R"EOF(
REPLACE_WITH_OTA_PUBKEY_PEM
)EOF";

const char* FAN_PUBKEY = R"EOF(
REPLACE_WITH_FAN_PUBKEY_PEM
)EOF";

