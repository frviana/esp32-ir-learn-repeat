#pragma once

#include <Arduino.h>
#include <Preferences.h>

constexpr size_t commandLimit = 12;
constexpr size_t labelBytes = 48;
constexpr size_t maxPulses = 480;
constexpr uint32_t commandFormat = 0x49520101;  // Bump if the record or protocol numbering changes.

struct LearnedCommand {
  uint32_t format;
  uint32_t id;
  uint32_t rawDataLow;
  uint32_t rawDataHigh;
  uint16_t protocol;
  uint16_t address;
  uint16_t command;
  uint16_t bits;
  uint16_t pulseCount;
  char name[labelBytes + 1];
  char label[labelBytes + 1];
  uint16_t timings[maxPulses];
};

inline size_t recordSize(uint16_t pulseCount) {
  return offsetof(LearnedCommand, timings) + pulseCount * sizeof(uint16_t);
}

inline String commandId(uint32_t id) {
  char value[9];
  snprintf(value, sizeof(value), "%08lx", static_cast<unsigned long>(id));
  return value;
}

inline String storageKey(size_t slot) {
  return "command" + String(slot);
}

class LearnedCommands {
 public:
  void begin(uint16_t maxProtocol) {
    ready_ = storage_.begin("ir-commands");
    if (!ready_) {
      return;
    }
    for (size_t slot = 0; slot < commandLimit; ++slot) {
      const String key = storageKey(slot);
      const size_t bytes = storage_.getBytesLength(key.c_str());
      auto& stored = entries[slot];
      if (bytes < recordSize(5) || bytes > recordSize(maxPulses)) {
        continue;
      }
      if (storage_.getBytes(key.c_str(), &stored, bytes) != bytes ||
          stored.format != commandFormat || !stored.id || stored.protocol > maxProtocol ||
          stored.pulseCount < 5 || stored.pulseCount > maxPulses ||
          bytes != recordSize(stored.pulseCount) ||
          !memchr(stored.name, '\0', sizeof(stored.name)) || !stored.name[0] ||
          !memchr(stored.label, '\0', sizeof(stored.label)) || !stored.label[0]) {
        stored = {};
      }
    }
  }

  const LearnedCommand* find(const String& id) const {
    for (const auto& entry : entries) {
      if (entry.id && commandId(entry.id) == id) {
        return &entry;
      }
    }
    return nullptr;
  }

  const char* save(const LearnedCommand& command) {
    if (!ready_) {
      return "Command storage is unavailable.";
    }
    for (size_t slot = 0; slot < commandLimit; ++slot) {
      if (!entries[slot].id) {
        const String key = storageKey(slot);
        const size_t bytes = recordSize(command.pulseCount);
        if (storage_.putBytes(key.c_str(), &command, bytes) != bytes) {
          return "Could not write the command to flash.";
        }
        entries[slot] = command;
        return nullptr;
      }
    }
    return "Command storage is full. Remove a saved command first.";
  }

  bool remove(const LearnedCommand* command) {
    const String key = storageKey(command - entries);
    if (!storage_.remove(key.c_str())) {
      return false;
    }
    entries[command - entries] = {};
    return true;
  }

  LearnedCommand entries[commandLimit]{};

 private:
  Preferences storage_;
  bool ready_ = false;
};
