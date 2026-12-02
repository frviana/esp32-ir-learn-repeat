#define RAW_BUFFER_LENGTH 484
// Select decoders explicitly. DECODE_ONKYO alone would interpret all NEC frames as Onkyo.
#define DECODE_NEC
#define DECODE_SAMSUNG
#define DECODE_SONY
#define DECODE_JVC
#define DECODE_KASEIKYO
#define DECODE_RC5
#define DECODE_RC6
#define DECODE_LG
#define DECODE_DENON
#define DECODE_FAST
#define ENABLE_COMPLETE_REPEAT_CHECK
#define NO_LED_FEEDBACK_CODE

#include <IRremote.hpp>
#include <WebServer.h>

#include "LearnedCommands.h"
#include "NetworkSetup.h"
#include "RemotePage.h"

constexpr uint8_t receivePin = 27;
constexpr uint8_t transmitPin = 25;
constexpr uint8_t rawCarrierKhz = 38;
constexpr uint32_t learnTimeoutMs = 15000;
constexpr uint32_t maxRawDurationUs = 500000;
static_assert(RAW_BUFFER_LENGTH > maxPulses + 2, "Leave room to detect truncated frames");

WebServer server(80);
NetworkSetup network;
LearnedCommands commands;
String requestToken;

enum class LearnState { idle, waiting, captured, timeout, rejected };
LearnState learnState = LearnState::idle;
LearnedCommand capture{};
uint32_t learnStarted = 0;
const char* rejectedReason = "";

String jsonQuote(const String& text) {
  String quoted;
  quoted.reserve(text.length() + 2);
  quoted += '"';
  for (size_t i = 0; i < text.length(); ++i) {
    const unsigned char ch = text[i];
    if (ch == '"' || ch == '\\') {
      quoted += '\\';
    }
    if (ch < 0x20) {
      char escaped[7];
      snprintf(escaped, sizeof(escaped), "\\u%04x", ch);
      quoted += escaped;
    } else {
      quoted += static_cast<char>(ch);
    }
  }
  quoted += '"';
  return quoted;
}

void sendJson(int code, const String& body) {
  server.sendHeader("Cache-Control", "no-store");
  server.send(code, "application/json; charset=utf-8", body);
}

void sendError(int code, const String& message) {
  sendJson(code, "{\"error\":" + jsonQuote(message) + "}");
}

bool validHost() {
  const String localIp = server.client().localIP().toString();
  const String host = server.hostHeader();
  if (host != localIp && host != localIp + ":80") {
    sendError(403, "Open the ESP32 by its IP address.");
    return false;
  }
  return true;
}

bool authorizedPost() {
  if (!validHost()) {
    return false;
  }
  if (server.header("X-IR-Token") != requestToken) {
    sendError(403, "Reload the page before trying again.");
    return false;
  }
  return true;
}

bool onHotspot() {
  return network.hotspot() && server.client().localIP() == network.hotspotIp;
}

const char* stateName() {
  switch (learnState) {
    case LearnState::waiting: return "waiting";
    case LearnState::captured: return "captured";
    case LearnState::timeout: return "timeout";
    case LearnState::rejected: return "rejected";
    default: return "idle";
  }
}

String describeCommand(const LearnedCommand& command) {
  String info = "{\"id\":" + jsonQuote(commandId(command.id));
  info += ",\"name\":" + jsonQuote(command.name);
  info += ",\"label\":" + jsonQuote(command.label);
  info += ",\"pulses\":" + String(command.pulseCount);
  if (command.protocol != UNKNOWN) {
    info += ",\"protocol\":" + jsonQuote(getProtocolString(static_cast<decode_type_t>(command.protocol)));
    info += ",\"address\":\"0x" + String(command.address, HEX) + "\"";
    info += ",\"command\":\"0x" + String(command.command, HEX) + "\"";
    info += ",\"bits\":" + String(command.bits);
  } else {
    uint32_t duration = 0;
    info += ",\"previewUs\":[";
    for (uint16_t i = 0; i < command.pulseCount; ++i) {
      duration += command.timings[i];
      if (i < 8) {
        if (i) info += ',';
        info += String(command.timings[i]);
      }
    }
    info += "],\"durationUs\":" + String(duration);
  }
  return info + "}";
}

void showState() {
  if (!validHost()) return;

  String body;
  body.reserve(3500);
  body = "{\"token\":" + jsonQuote(requestToken);
  body += ",\"lanIp\":" + jsonQuote(network.stationIp());
  body += ",\"networkMessage\":" + jsonQuote(network.status());
  body += network.joining() ? ",\"joining\":true" : ",\"joining\":false";
  body += onHotspot() ? ",\"setup\":true" : ",\"setup\":false";
  body += ",\"learn\":" + jsonQuote(stateName());
  if (learnState == LearnState::rejected) {
    body += ",\"reason\":" + jsonQuote(rejectedReason);
  }
  if (learnState == LearnState::captured) {
    body += ",\"capture\":" + describeCommand(capture);
  }
  body += ",\"commands\":[";
  bool first = true;
  for (const auto& entry : commands.entries) {
    if (!entry.id) continue;
    if (!first) body += ',';
    first = false;
    body += describeCommand(entry);
  }
  body += "]}";
  sendJson(200, body);
}

void beginLearning() {
  if (!authorizedPost()) return;
  if (learnState == LearnState::waiting) {
    sendError(409, "A capture is already in progress.");
    return;
  }

  capture = {};
  learnStarted = millis();
  learnState = LearnState::waiting;
  // Discard any partial frame left when the previous capture stopped.
  IrReceiver.irparams.StateForISR = IR_REC_STATE_IDLE;
  IrReceiver.irparams.TickCounterForISR = 0;
  IrReceiver.start();
  sendJson(202, "{}");
}

void rejectCapture(const char* reason) {
  rejectedReason = reason;
  learnState = LearnState::rejected;
}

void pollIr() {
  if (learnState != LearnState::waiting) return;
  if (millis() - learnStarted >= learnTimeoutMs) {
    IrReceiver.stop();
    learnState = LearnState::timeout;
    return;
  }
  if (!IrReceiver.decode()) return;

  const IRData& data = IrReceiver.decodedIRData;
  if (data.flags & (IRDATA_FLAGS_IS_REPEAT | IRDATA_FLAGS_IS_AUTO_REPEAT)) {
    IrReceiver.resume();
    return;
  }
  IrReceiver.stop();
  if (data.flags & IRDATA_FLAGS_WAS_OVERFLOW || data.rawlen > maxPulses + 1) {
    rejectCapture("This signal has more pulses than the device can store.");
    return;
  }
  if (data.flags & IRDATA_FLAGS_PARITY_FAILED || data.rawlen < 6) {
    rejectCapture("The signal was incomplete. Try again with a single press close to the receiver.");
    return;
  }

  capture.format = commandFormat;
  do {
    capture.id = esp_random();
  } while (!capture.id || commands.find(commandId(capture.id)));
  capture.protocol = data.protocol;
  capture.address = data.address;
  capture.command = data.command;
  capture.bits = data.numberOfBits;
  capture.rawDataLow = static_cast<uint32_t>(data.decodedRawData);
  capture.rawDataHigh = static_cast<uint64_t>(data.decodedRawData) >> 32;
  capture.pulseCount = data.rawlen - 1;

  uint32_t total = 0;
  for (uint16_t i = 1; i < data.rawlen; ++i) {
    const int32_t duration = IrReceiver.irparams.rawbuf[i] * MICROS_PER_TICK +
                             (i % 2 ? -MARK_EXCESS_MICROS : MARK_EXCESS_MICROS);
    if (duration <= 0 || duration > UINT16_MAX) {
      rejectCapture("The signal contained invalid pulse timings. Try again.");
      return;
    }
    capture.timings[i - 1] = duration;
    total += duration;
  }
  if (total > maxRawDurationUs) {
    rejectCapture("This signal is too long to replay.");
    return;
  }
  learnState = LearnState::captured;
}

bool validLabel(const String& text) {
  if (text.isEmpty() || text.length() > labelBytes) return false;
  for (size_t i = 0; i < text.length(); ++i) {
    const unsigned char ch = text[i];
    if (ch < 0x20 || ch == 0x7f) return false;
  }
  return true;
}

void saveCapture() {
  if (!authorizedPost()) return;
  if (learnState != LearnState::captured || server.arg("capture") != commandId(capture.id)) {
    sendError(409, "Learn a command before saving.");
    return;
  }
  String name = server.arg("name");
  String label = server.arg("label");
  name.trim();
  label.trim();
  if (!validLabel(name) || !validLabel(label)) {
    sendError(422, "Enter a name and button label of up to 48 UTF-8 bytes each.");
    return;
  }
  name.toCharArray(capture.name, sizeof(capture.name));
  label.toCharArray(capture.label, sizeof(capture.label));
  const char* error = commands.save(capture);
  if (error) {
    sendError(507, error);
    return;
  }
  capture = {};
  learnState = LearnState::idle;
  sendJson(201, "{}");
}

void replayCommand() {
  if (!authorizedPost()) return;
  if (learnState == LearnState::waiting) {
    sendError(409, "Cancel learning or wait for it to finish before replaying.");
    return;
  }
  const LearnedCommand* command = commands.find(server.arg("id"));
  if (!command) {
    sendError(404, "Saved command not found.");
    return;
  }

  // The receiver is stopped outside a learn session. WebServer handles one request at a time.
  IRData data{};
  data.protocol = static_cast<decode_type_t>(command->protocol);
  data.address = command->address;
  data.command = command->command;
  data.numberOfBits = command->bits;
  data.decodedRawData = (static_cast<uint64_t>(command->rawDataHigh) << 32) | command->rawDataLow;
  if (!IrSender.write(&data, data.protocol == SONY ? 2 : 0)) {
    IrSender.sendRaw(command->timings, command->pulseCount, rawCarrierKhz);
  }

  sendJson(200, "{}");
}

void configureRoutes() {
  const char* requestHeaders[] = {"X-IR-Token"};
  server.collectHeaders(requestHeaders, 1);
  server.on("/", HTTP_GET, [] {
    if (!validHost()) return;
    server.sendHeader("Cache-Control", "no-store");
    server.send_P(200, PSTR("text/html; charset=utf-8"), remotePage);
  });
  server.on("/api/state", HTTP_GET, showState);
  server.on("/api/wifi", HTTP_POST, [] {
    if (!authorizedPost()) return;
    if (!onHotspot()) {
      sendError(403, "Join the setup hotspot to change Wi-Fi.");
      return;
    }
    const char* error = network.join(server.arg("ssid"), server.arg("password"));
    if (error) {
      sendError(422, error);
      return;
    }
    sendJson(202, "{}");
  });
  server.on("/api/learn", HTTP_POST, beginLearning);
  server.on("/api/cancel", HTTP_POST, [] {
    if (!authorizedPost()) return;
    if (learnState != LearnState::idle) {
      if (server.arg("capture") != commandId(capture.id)) {
        sendError(409, "The capture has changed. Try again.");
        return;
      }
      if (learnState == LearnState::waiting) IrReceiver.stop();
      capture = {};
      learnState = LearnState::idle;
    }
    sendJson(200, "{}");
  });
  server.on("/api/save", HTTP_POST, saveCapture);
  server.on("/api/replay", HTTP_POST, replayCommand);
  server.on("/api/delete", HTTP_POST, [] {
    if (!authorizedPost()) return;
    const LearnedCommand* command = commands.find(server.arg("id"));
    if (!command) {
      sendError(404, "Saved command not found.");
      return;
    }
    if (!commands.remove(command)) {
      sendError(500, "Could not remove the command from flash.");
      return;
    }
    sendJson(200, "{}");
  });
  server.onNotFound([] { sendError(404, "Page not found."); });
}

void pollSerial() {
  static String input;
  while (Serial.available()) {
    const char ch = Serial.read();
    if (ch == '\n') {
      input.trim();
      if (input == "setup-key") {
        if (network.hotspot()) {
          Serial.printf("Setup network: %s\nSetup key: %s\n",
                        network.ssid().c_str(), NetworkSetup::defaultSetupPassword);
        } else {
          Serial.println("Setup hotspot is off. Hold BOOT for three seconds while running.");
        }
      } else if (input == "status") {
        Serial.printf("Hotspot: %s; station: %s; LAN IP: %s\n",
                      network.hotspot() ? network.ssid().c_str() : "off",
                      network.status(), network.stationIp().c_str());
      }
      input = "";
    } else if (input.length() < 32) {
      input += ch;
    }
  }
}

void setup() {
  digitalWrite(transmitPin, LOW);
  pinMode(transmitPin, OUTPUT);
  Serial.begin(115200);
  Serial.println("ESP32 IR Learn & Repeat");
  IrSender.begin(transmitPin);
  IrReceiver.begin(receivePin);
  IrReceiver.stop();
  pinMode(receivePin, INPUT_PULLUP);
  commands.begin(OTHER);

  network.begin();
  requestToken = randomToken();
  configureRoutes();
  server.begin();
  Serial.println("IR web server ready. Serial commands: status, setup-key");
}

void loop() {
  network.tick();
  pollIr();
  server.handleClient();
  pollSerial();
  delay(1);
}
