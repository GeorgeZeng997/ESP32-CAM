#pragma once

#include <Arduino.h>
#include <FS.h>
#include <SD_MMC.h>

// Initializes SD_MMC in 1-bit mode using the ESP32-S3 EYE pinout. Returns true on success.
bool initSdCard();

// Safely flushes/closes any open manifest handle and unmounts SD_MMC.
void deinitSdCard();

// Returns true when an SD card is attached and reports non-zero capacity.
bool isSdCardHealthy();

// Ensures the directory exists and is a directory (creates it if missing).
bool ensureDir(const char *path);

// Allocates a collision-free monotonic session directory (e.g. "/video/run_0001") and initializes manifest.csv.
bool allocateNextRunDir(const char *baseDir, String &outRunDir);

// Initializes manifest.csv header inside `dirPath` if not already present and opens it for appending.
bool initManifestFile(const char *dirPath);

// Appends frame timing & geometry metadata to `<dirPath>/manifest.csv` with periodic fsync/flush.
bool appendManifestRow(
    const char *dirPath,
    uint32_t frameIndex,
    uint64_t uptimeMs,
    size_t len,
    size_t width,
    size_t height,
    uint32_t nowMs,
    bool forceFlush = false);

// Explicitly flushes buffered manifest rows to SD storage (fflush + fsync).
void flushManifestFile();

// Flushes and closes the active manifest file handle.
void closeManifestFile();

// Remaining usable space on the card in bytes.
uint64_t sdFreeBytes();

// Saves a validated JPEG frame into `dirPath` using an incremental filename (`frame_%06lu.jpg`).
// Flushes on complete write and unlinks any partial file if writing fails.
bool saveJpegFrame(const char *dirPath, uint32_t frameIndex, const uint8_t *data, size_t len, String &savedPath);
