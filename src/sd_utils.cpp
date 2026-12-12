#include "sd_utils.h"

#include "capture_utils.h"

namespace {

constexpr int kSdClkPin = 39;
constexpr int kSdCmdPin = 38;
constexpr int kSdData0Pin = 40;
constexpr uint32_t kManifestFlushEveryFrames = 5U;
constexpr uint32_t kManifestFlushIntervalMs = 2000U;

File gManifestFile;
String gManifestPath = "";
uint32_t gUnflushedManifestRows = 0U;
uint32_t gLastManifestFlushMs = 0U;

bool ensureManifestOpen(const char *manifestPath) {
  if (gManifestFile && gManifestPath == manifestPath) {
    return true;
  }
  closeManifestFile();
  gManifestFile = SD_MMC.open(manifestPath, FILE_APPEND);
  if (!gManifestFile) {
    gManifestPath = "";
    return false;
  }
  gManifestPath = manifestPath;
  gUnflushedManifestRows = 0U;
  gLastManifestFlushMs = millis();
  return true;
}

}  // namespace

void flushManifestFile() {
  if (gManifestFile) {
    gManifestFile.flush();
    gUnflushedManifestRows = 0U;
    gLastManifestFlushMs = millis();
  }
}

void closeManifestFile() {
  if (gManifestFile) {
    if (gUnflushedManifestRows > 0U) {
      gManifestFile.flush();
    }
    gManifestFile.close();
  }
  gManifestPath = "";
  gUnflushedManifestRows = 0U;
}

void deinitSdCard() {
  closeManifestFile();
  SD_MMC.end();
}

bool isSdCardHealthy() {
  return SD_MMC.cardType() != CARD_NONE && SD_MMC.totalBytes() > 0ULL;
}

bool initSdCard() {
  deinitSdCard();
  if (!SD_MMC.setPins(kSdClkPin, kSdCmdPin, kSdData0Pin)) {
    Serial.println("SD_MMC pin configuration failed");
    return false;
  }
  if (!SD_MMC.begin("/sdcard", true, true, SDMMC_FREQ_DEFAULT, 5)) {
    Serial.println("Card mount failed");
    return false;
  }

  uint8_t cardType = SD_MMC.cardType();
  if (cardType == CARD_NONE || SD_MMC.totalBytes() == 0ULL) {
    Serial.println("No usable SD_MMC card attached");
    SD_MMC.end();
    return false;
  }

  Serial.print("SD_MMC Card Type: ");
  switch (cardType) {
    case CARD_MMC: Serial.println("MMC"); break;
    case CARD_SD: Serial.println("SDSC"); break;
    case CARD_SDHC: Serial.println("SDHC"); break;
    default: Serial.println("UNKNOWN"); break;
  }

  Serial.printf("Card size: %lluMB\n", SD_MMC.cardSize() / (1024ULL * 1024ULL));
  Serial.printf("Total space: %lluMB\n", SD_MMC.totalBytes() / (1024ULL * 1024ULL));
  Serial.printf("Used space: %lluMB\n", SD_MMC.usedBytes() / (1024ULL * 1024ULL));
  return true;
}

bool ensureDir(const char *path) {
  if (path == nullptr || path[0] == '\0') {
    return false;
  }
  if (SD_MMC.exists(path)) {
    File existing = SD_MMC.open(path);
    bool isDir = existing && existing.isDirectory();
    if (existing) {
      existing.close();
    }
    if (!isDir) {
      Serial.printf("Path exists but is not a directory: %s\n", path);
    }
    return isDir;
  }
  bool created = SD_MMC.mkdir(path);
  if (!created) {
    Serial.printf("Failed to create dir: %s\n", path);
  }
  return created;
}

bool initManifestFile(const char *dirPath) {
  if (dirPath == nullptr || dirPath[0] == '\0') {
    return false;
  }
  char manifestPath[112];
  if (!capture_utils::formatManifestPath(manifestPath, sizeof(manifestPath), dirPath)) {
    return false;
  }

  closeManifestFile();

  if (!SD_MMC.exists(manifestPath)) {
    File file = SD_MMC.open(manifestPath, FILE_WRITE);
    if (!file) {
      return false;
    }
    static constexpr char kHeader[] = "frame_index,filename,uptime_ms,bytes,width,height\n";
    size_t written = file.write(reinterpret_cast<const uint8_t *>(kHeader), sizeof(kHeader) - 1U);
    if (written == (sizeof(kHeader) - 1U)) {
      file.flush();
    }
    file.close();
    if (written != (sizeof(kHeader) - 1U)) {
      SD_MMC.remove(manifestPath);
      return false;
    }
  }

  return ensureManifestOpen(manifestPath);
}

bool appendManifestRow(
    const char *dirPath,
    uint32_t frameIndex,
    uint64_t uptimeMs,
    size_t len,
    size_t width,
    size_t height,
    uint32_t nowMs,
    bool forceFlush) {
  if (dirPath == nullptr || dirPath[0] == '\0') {
    return false;
  }
  char manifestPath[112];
  if (!capture_utils::formatManifestPath(manifestPath, sizeof(manifestPath), dirPath)) {
    return false;
  }
  char filename[32];
  if (!capture_utils::formatFrameFilename(filename, sizeof(filename), frameIndex)) {
    return false;
  }
  char row[160];
  size_t rowLen = 0U;
  if (!capture_utils::formatManifestRow(
          row, sizeof(row), frameIndex, filename, uptimeMs, len, width, height, &rowLen)) {
    return false;
  }

  if (!ensureManifestOpen(manifestPath)) {
    return false;
  }

  size_t written = gManifestFile.write(reinterpret_cast<const uint8_t *>(row), rowLen);
  if (written != rowLen) {
    closeManifestFile();
    return false;
  }

  ++gUnflushedManifestRows;
  bool shouldFlush = forceFlush ||
                     frameIndex == 0U ||
                     gUnflushedManifestRows >= kManifestFlushEveryFrames ||
                     capture_utils::isIntervalElapsed(nowMs, gLastManifestFlushMs, kManifestFlushIntervalMs);
  if (shouldFlush) {
    gManifestFile.flush();
    gUnflushedManifestRows = 0U;
    gLastManifestFlushMs = nowMs;
  }
  return true;
}

bool allocateNextRunDir(const char *baseDir, String &outRunDir) {
  if (!ensureDir(baseDir)) {
    return false;
  }

  File root = SD_MMC.open(baseDir);
  if (!root || !root.isDirectory()) {
    if (root) {
      root.close();
    }
    Serial.printf("Failed to open directory for scan: %s\n", baseDir);
    return false;
  }

  uint32_t maxIndex = 0U;
  File entry = root.openNextFile();
  while (entry) {
    if (entry.isDirectory()) {
      uint32_t parsed = 0U;
      if (capture_utils::parseRunDirIndex(entry.name(), &parsed) && parsed > maxIndex) {
        maxIndex = parsed;
      }
    }
    entry.close();
    entry = root.openNextFile();
  }
  root.close();

  for (uint32_t offset = 1U; offset <= 1024U; ++offset) {
    uint32_t candidateIdx = 0U;
    if (!capture_utils::computeNextRunIndex(maxIndex, offset, &candidateIdx)) {
      Serial.println("Session directory index ceiling reached");
      return false;
    }
    char candidate[96];
    if (!capture_utils::formatRunDirPath(candidate, sizeof(candidate), baseDir, candidateIdx)) {
      return false;
    }
    if (!SD_MMC.exists(candidate) && SD_MMC.mkdir(candidate)) {
      if (!initManifestFile(candidate)) {
        Serial.printf("Failed to initialize manifest in %s\n", candidate);
        SD_MMC.rmdir(candidate);
        return false;
      }
      outRunDir = candidate;
      return true;
    }
  }

  return false;
}

uint64_t sdFreeBytes() {
  uint64_t total = SD_MMC.totalBytes();
  uint64_t used = SD_MMC.usedBytes();
  return (total > used) ? (total - used) : 0ULL;
}

bool saveJpegFrame(const char *dirPath, uint32_t frameIndex, const uint8_t *data, size_t len, String &savedPath) {
  if (!capture_utils::isValidJpegFrame(data, len)) {
    Serial.printf("Rejected invalid JPEG buffer (%u bytes)\n", static_cast<unsigned>(len));
    return false;
  }

  char path[96];
  if (!capture_utils::formatFramePath(path, sizeof(path), dirPath, frameIndex)) {
    Serial.println("Frame path buffer overflow");
    return false;
  }

  File file = SD_MMC.open(path, FILE_WRITE);
  if (!file) {
    Serial.printf("Failed to open %s for write\n", path);
    return false;
  }

  size_t written = file.write(data, len);
  if (written == len) {
    file.flush();
  }
  file.close();

  if (written != len) {
    Serial.printf("Write incomplete (%u/%u), removing partial file\n",
                  static_cast<unsigned>(written),
                  static_cast<unsigned>(len));
    SD_MMC.remove(path);
    return false;
  }

  savedPath = path;
  return true;
}
