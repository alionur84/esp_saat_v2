// secrets.h — gizli bilgiler. Bu dosyayı git'e eklemeyin.
#pragma once

#define WIFI_SSID      "WIFI_SSID"
#define WIFI_PASSWORD  "WIFI_PASSWORD"

// OpenWeatherMap (ücretsiz plan yeterli, /data/2.5/weather kullanılıyor)
#define OWM_API_KEY    "OWM_API_KEY"
#define OWM_LAT        39.9760f   // Etimesgut
#define OWM_LON        32.6550f

// Kablosuz (OTA) yükleme şifresi. Arduino IDE ağ portundan yüklerken sorar.
#define OTA_PASSWORD   "OTA_PASSWORD"
