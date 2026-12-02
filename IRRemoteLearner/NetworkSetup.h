#pragma once

#include <Arduino.h>
#include <Preferences.h>
#include <WiFi.h>
#include <esp_mac.h>
#include <esp_random.h>

inline String randomToken() {
  char token[17];
  snprintf(token, sizeof(token), "%08lx%08lx",
           static_cast<unsigned long>(esp_random()), static_cast<unsigned long>(esp_random()));
  return token;
}

class NetworkSetup {
 public:
  static constexpr uint8_t setupButton = 0;  // BOOT button on a running ESP32.
  const IPAddress hotspotIp{192, 168, 4, 1};

  bool begin() {
    pinMode(setupButton, INPUT_PULLUP);
    WiFi.persistent(false);
    WiFi.setAutoReconnect(false);
    if (!WiFi.mode(WIFI_STA)) {
      status_ = "Radio initialization failed. Restart the device.";
      return false;
    }
    storageReady_ = storage_.begin("ir-network");
    if (storageReady_ && storage_.getBytesLength("wifi") == sizeof(saved_)) {
      storage_.getBytes("wifi", &saved_, sizeof(saved_));
    }
    if (!memchr(saved_.ssid, '\0', sizeof(saved_.ssid)) ||
        !memchr(saved_.password, '\0', sizeof(saved_.password))) {
      saved_ = {};
    }
    if (saved_.ssid[0]) {
      startConnection(saved_, false);
    } else {
      openHotspot();
    }
    return true;
  }

  bool openHotspot() {
    closeScheduled_ = false;
    if (hotspot_) {
      return true;
    }
    if (!WiFi.mode(WIFI_AP_STA)) {
      status_ = "Could not enable the setup hotspot.";
      return false;
    }

    if (key_.isEmpty() && storageReady_) {
      key_ = storage_.getString("setup-key", "");
    }
    if (key_.length() != 16) {
      key_ = randomToken();
      if (storageReady_) {
        storage_.putString("setup-key", key_);
      }
    }
    if (ssid_.isEmpty()) {
      uint8_t mac[6];
      if (esp_read_mac(mac, ESP_MAC_WIFI_SOFTAP) == ESP_OK) {
        char suffix[7];
        snprintf(suffix, sizeof(suffix), "%02X%02X%02X", mac[3], mac[4], mac[5]);
        ssid_ = "IR-Remote-" + String(suffix);
      } else {
        ssid_ = "IR-Remote-" + key_.substring(10);
      }
    }

    hotspot_ = WiFi.softAPConfig(hotspotIp, hotspotIp, IPAddress(255, 255, 255, 0)) &&
               WiFi.softAP(ssid_.c_str(), key_.c_str());
    if (hotspot_) {
      Serial.printf("Setup hotspot: %s at http://%s/\n",
                    ssid_.c_str(), hotspotIp.toString().c_str());
    } else {
      status_ = "Could not start the setup hotspot.";
    }
    return hotspot_;
  }

  const char* join(const String& ssid, const String& password) {
    if (!hotspot_) {
      return "Open the setup hotspot before changing Wi-Fi.";
    }
    if (joining_) {
      return "A Wi-Fi connection is already in progress.";
    }
    if (!ssid.length() || ssid.length() > 32 || strlen(ssid.c_str()) != ssid.length()) {
      return "Enter a Wi-Fi name between 1 and 32 bytes.";
    }
    if ((password.length() && (password.length() < 8 || password.length() > 64)) ||
        strlen(password.c_str()) != password.length()) {
      return "Enter a valid Wi-Fi password or leave it blank for an open network.";
    }
    if (password.length() == 64) {
      for (size_t i = 0; i < password.length(); ++i) {
        if (!isxdigit(static_cast<unsigned char>(password[i]))) {
          return "A 64-character Wi-Fi key must be hexadecimal.";
        }
      }
    }

    Credentials requested{};
    ssid.toCharArray(requested.ssid, sizeof(requested.ssid));
    password.toCharArray(requested.password, sizeof(requested.password));
    startConnection(requested, true);
    return nullptr;
  }

  void tick() {
    const uint32_t now = millis();
    const bool buttonDown = digitalRead(setupButton) == LOW;
    if (buttonDown && !buttonWasDown_) {
      buttonPressedAt_ = now;
    }
    if (buttonDown && !buttonHandled_ && now - buttonPressedAt_ >= 3000) {
      buttonHandled_ = true;
      openHotspot();
    }
    if (!buttonDown) {
      buttonHandled_ = false;
    }
    buttonWasDown_ = buttonDown;

    if (joining_) {
      const String ip = stationIp();
      if (!ip.isEmpty() && WiFi.SSID() == target_.ssid) {
        joining_ = false;
        hadConnection_ = true;
        status_ = "Connected to Wi-Fi.";
        Serial.printf("Wi-Fi connected. LAN URL: http://%s/\n", ip.c_str());
        if (saveOnConnect_) {
          if (storageReady_ && storage_.putBytes("wifi", &target_, sizeof(target_)) == sizeof(target_)) {
            saved_ = target_;
            closeScheduled_ = true;
            connectedAt_ = now;
          } else {
            status_ = "Connected, but the Wi-Fi settings could not be saved.";
          }
        }
        target_ = {};
      } else if (now - joinStartedAt_ >= 20000) {
        joining_ = false;
        target_ = {};
        WiFi.disconnect(false, false);
        status_ = "Could not join Wi-Fi. Check the network name, password, and 2.4 GHz coverage.";
        Serial.println("Wi-Fi connection timed out.");
        openHotspot();
      }
    } else if (hadConnection_ && stationIp().isEmpty()) {
      hadConnection_ = false;
      if (saved_.ssid[0]) {
        startConnection(saved_, false);
      } else {
        status_ = "Wi-Fi disconnected.";
        openHotspot();
      }
    }

    if (closeScheduled_ && now - connectedAt_ >= 5UL * 60 * 1000 &&
        !stationIp().isEmpty() && WiFi.mode(WIFI_STA)) {
      closeScheduled_ = false;
      hotspot_ = false;
    }
  }

  String stationIp() const {
    if (WiFi.status() != WL_CONNECTED) {
      return "";
    }
    const IPAddress ip = WiFi.localIP();
    return ip == IPAddress(0, 0, 0, 0) ? String() : ip.toString();
  }

  bool hotspot() const { return hotspot_; }
  bool joining() const { return joining_; }
  const String& ssid() const { return ssid_; }
  const String& setupKey() const { return key_; }
  const char* status() const { return status_; }

 private:
  struct Credentials {
    char ssid[33];
    char password[65];
  };

  void startConnection(const Credentials& credentials, bool save) {
    hadConnection_ = false;
    closeScheduled_ = false;
    target_ = credentials;
    saveOnConnect_ = save;
    joining_ = true;
    joinStartedAt_ = millis();
    status_ = "Joining Wi-Fi and waiting for an IP address…";
    WiFi.disconnect(false, false);
    WiFi.begin(target_.ssid, target_.password);
  }

  Preferences storage_;
  Credentials saved_{};
  Credentials target_{};
  String key_;
  String ssid_;
  const char* status_ = "Ready for Wi-Fi setup.";
  uint32_t joinStartedAt_ = 0;
  uint32_t connectedAt_ = 0;
  uint32_t buttonPressedAt_ = 0;
  bool storageReady_ = false;
  bool hotspot_ = false;
  bool joining_ = false;
  bool saveOnConnect_ = false;
  bool hadConnection_ = false;
  bool closeScheduled_ = false;
  bool buttonWasDown_ = false;
  bool buttonHandled_ = false;
};
