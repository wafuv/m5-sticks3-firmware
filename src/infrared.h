#pragma once

#include <Arduino.h>

namespace infrared {
constexpr size_t maxFileSize = 32768;
bool startCapture();
void stopCapture();
String captureResult();
size_t capturePulseCount();
int captureEdgeCount();
int receiverLevel();
String fileAt(size_t index);
bool sendFile(const String& name, size_t button = 0);
bool sendParsed(const String& protocol, uint32_t address, uint32_t command);
String buttonAt(const String& name, size_t index);
size_t buttonCount(const String& name);
String loadFile(const String& name);
bool importFile(const String& name, const String& data);
bool saveNote(const String& text);
String loadNote();
size_t fsTotalBytes();
size_t fsUsedBytes();
constexpr size_t maxFileStemLength = 29;
enum class FileEdit { Ok, InvalidName, Missing, NameInUse, StorageError };
bool fileExists(const String& name, bool& exists);
FileEdit editFile(const String& name, const String& newName);
void serialCommand(const char* command);
}
