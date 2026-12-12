#pragma once

#include <ctype.h>
#include <inttypes.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

namespace capture_utils {

constexpr uint32_t kMinCaptureIntervalMs = 40U;       // Max ~25 fps
constexpr uint32_t kMaxCaptureIntervalMs = 3600000U;  // Max 1 frame/hour
constexpr int kMinJpegQuality = 4;                    // Highest JPEG quality
constexpr int kMaxJpegQuality = 63;                   // Lowest JPEG quality
constexpr uint32_t kMaxRunDirIndex = 99999999U;       // 8-digit decimal ceiling
constexpr uint32_t kMaxFrameIndex = 999999U;          // 6-digit sortable frame ceiling

inline uint32_t clampCaptureIntervalMs(uint32_t intervalMs) {
  if (intervalMs < kMinCaptureIntervalMs) {
    return kMinCaptureIntervalMs;
  }
  if (intervalMs > kMaxCaptureIntervalMs) {
    return kMaxCaptureIntervalMs;
  }
  return intervalMs;
}

inline int clampJpegQuality(int quality) {
  if (quality < kMinJpegQuality) {
    return kMinJpegQuality;
  }
  if (quality > kMaxJpegQuality) {
    return kMaxJpegQuality;
  }
  return quality;
}

inline int clampJpegQualityUnsigned(uint32_t quality) {
  if (quality < static_cast<uint32_t>(kMinJpegQuality)) {
    return kMinJpegQuality;
  }
  if (quality > static_cast<uint32_t>(kMaxJpegQuality)) {
    return kMaxJpegQuality;
  }
  return static_cast<int>(quality);
}

// Wrap-around safe elapsed milliseconds for 32-bit millis() counters.
inline uint32_t elapsedMs(uint32_t nowMs, uint32_t sinceMs) {
  return static_cast<uint32_t>(nowMs - sinceMs);
}

inline bool isIntervalElapsed(uint32_t nowMs, uint32_t sinceMs, uint32_t intervalMs) {
  return elapsedMs(nowMs, sinceMs) >= intervalMs;
}

// Overflow-safe check ensuring `minReserveBytes` remains free after writing `frameBytes`.
inline bool hasEnoughSpaceForFrame(uint64_t freeBytes, size_t frameBytes, uint64_t minReserveBytes) {
  if (freeBytes <= minReserveBytes) {
    return false;
  }
  return (freeBytes - minReserveBytes) >= static_cast<uint64_t>(frameBytes);
}

// Sanity check for non-empty JPEG buffer starting with SOI marker (0xFF 0xD8) followed by a marker prefix (0xFF).
inline bool isValidJpegFrame(const uint8_t *data, size_t len) {
  if (data == nullptr || len < 4U) {
    return false;
  }
  return data[0] == 0xFFU && data[1] == 0xD8U && data[2] == 0xFFU;
}

// Parses a directory entry name like "run_0007" or "/video/run_0042" into `outIndex`.
// Only accepts pure decimal digits after "run_" (1..8 digits) to ignore legacy hex folders if non-decimal.
inline bool parseRunDirIndex(const char *pathOrName, uint32_t *outIndex) {
  if (pathOrName == nullptr || outIndex == nullptr) {
    return false;
  }
  size_t totalLen = strlen(pathOrName);
  while (totalLen > 0U && (pathOrName[totalLen - 1U] == '/' || pathOrName[totalLen - 1U] == '\\')) {
    --totalLen;
  }
  if (totalLen == 0U) {
    return false;
  }

  size_t baseOffset = 0U;
  for (size_t i = 0U; i < totalLen; ++i) {
    if (pathOrName[i] == '/' || pathOrName[i] == '\\') {
      baseOffset = i + 1U;
    }
  }
  size_t baseLen = totalLen - baseOffset;
  const char *base = pathOrName + baseOffset;
  if (baseLen < 5U || strncmp(base, "run_", 4U) != 0) {
    return false;
  }

  const char *digits = base + 4U;
  size_t digitLen = baseLen - 4U;
  if (digitLen == 0U || digitLen > 8U) {
    return false;
  }

  uint64_t acc = 0ULL;
  for (size_t i = 0U; i < digitLen; ++i) {
    char ch = digits[i];
    if (ch < '0' || ch > '9') {
      return false;
    }
    acc = acc * 10ULL + static_cast<uint64_t>(ch - '0');
    if (acc > static_cast<uint64_t>(kMaxRunDirIndex)) {
      return false;
    }
  }
  *outIndex = static_cast<uint32_t>(acc);
  return true;
}

// Overflow-safe computation of candidate run index (`maxExisting + offset <= kMaxRunDirIndex`).
inline bool computeNextRunIndex(uint32_t maxExisting, uint32_t offset, uint32_t *outNext) {
  if (outNext == nullptr || offset == 0U || maxExisting > kMaxRunDirIndex) {
    return false;
  }
  if (offset > (kMaxRunDirIndex - maxExisting)) {
    return false;
  }
  *outNext = maxExisting + offset;
  return true;
}

namespace detail {

inline size_t trimmedBaseLength(const char *path) {
  size_t len = strlen(path);
  while (len > 0U && (path[len - 1U] == '/' || path[len - 1U] == '\\')) {
    --len;
  }
  return len;
}

inline bool writeCheckedFormat(char *buf, size_t bufSize, const char *src, size_t srcLen) {
  if (buf == nullptr || bufSize == 0U || srcLen >= bufSize) {
    if (buf != nullptr && bufSize > 0U) {
      buf[0] = '\0';
    }
    return false;
  }
  memcpy(buf, src, srcLen);
  buf[srcLen] = '\0';
  return true;
}

}  // namespace detail

inline bool formatRunDirPath(char *buf, size_t bufSize, const char *baseDir, uint32_t runIndex) {
  if (buf == nullptr || bufSize == 0U || baseDir == nullptr || baseDir[0] == '\0' || runIndex > kMaxRunDirIndex) {
    if (buf != nullptr && bufSize > 0U) {
      buf[0] = '\0';
    }
    return false;
  }
  size_t baseLen = detail::trimmedBaseLength(baseDir);
  char suffix[24];
  int suffixLen = snprintf(suffix, sizeof(suffix), "/run_%04lu", static_cast<unsigned long>(runIndex));
  if (suffixLen <= 0 || static_cast<size_t>(suffixLen) >= sizeof(suffix)) {
    buf[0] = '\0';
    return false;
  }
  size_t totalLen = baseLen + static_cast<size_t>(suffixLen);
  if (totalLen >= bufSize) {
    buf[0] = '\0';
    return false;
  }
  if (baseLen > 0U) {
    memcpy(buf, baseDir, baseLen);
  }
  memcpy(buf + baseLen, suffix, static_cast<size_t>(suffixLen));
  buf[totalLen] = '\0';
  return true;
}

inline bool formatFrameFilename(char *buf, size_t bufSize, uint32_t frameIndex) {
  if (buf == nullptr || bufSize == 0U) {
    return false;
  }
  char tmp[32];
  int len = snprintf(tmp, sizeof(tmp), "frame_%06lu.jpg", static_cast<unsigned long>(frameIndex));
  if (len <= 0 || static_cast<size_t>(len) >= sizeof(tmp)) {
    buf[0] = '\0';
    return false;
  }
  return detail::writeCheckedFormat(buf, bufSize, tmp, static_cast<size_t>(len));
}

inline bool formatFramePath(char *buf, size_t bufSize, const char *dirPath, uint32_t frameIndex) {
  if (buf == nullptr || bufSize == 0U || dirPath == nullptr || dirPath[0] == '\0') {
    if (buf != nullptr && bufSize > 0U) {
      buf[0] = '\0';
    }
    return false;
  }
  size_t dirLen = detail::trimmedBaseLength(dirPath);
  char filename[32];
  if (!formatFrameFilename(filename, sizeof(filename), frameIndex)) {
    buf[0] = '\0';
    return false;
  }
  size_t fnameLen = strlen(filename);
  size_t totalLen = dirLen + 1U + fnameLen;
  if (totalLen >= bufSize) {
    buf[0] = '\0';
    return false;
  }
  if (dirLen > 0U) {
    memcpy(buf, dirPath, dirLen);
  }
  buf[dirLen] = '/';
  memcpy(buf + dirLen + 1U, filename, fnameLen);
  buf[totalLen] = '\0';
  return true;
}

inline bool formatManifestPath(char *buf, size_t bufSize, const char *dirPath) {
  if (buf == nullptr || bufSize == 0U || dirPath == nullptr || dirPath[0] == '\0') {
    if (buf != nullptr && bufSize > 0U) {
      buf[0] = '\0';
    }
    return false;
  }
  static constexpr char kSuffix[] = "/manifest.csv";
  constexpr size_t kSuffixLen = sizeof(kSuffix) - 1U;
  size_t dirLen = detail::trimmedBaseLength(dirPath);
  size_t totalLen = dirLen + kSuffixLen;
  if (totalLen >= bufSize) {
    buf[0] = '\0';
    return false;
  }
  if (dirLen > 0U) {
    memcpy(buf, dirPath, dirLen);
  }
  memcpy(buf + dirLen, kSuffix, kSuffixLen);
  buf[totalLen] = '\0';
  return true;
}

// RFC-4180 CSV field escaper. Quotes fields containing comma, quote, CR, or LF and doubles quotes.
inline bool escapeCsvField(char *outBuf, size_t outBufSize, const char *field) {
  if (outBuf == nullptr || outBufSize == 0U || field == nullptr) {
    if (outBuf != nullptr && outBufSize > 0U) {
      outBuf[0] = '\0';
    }
    return false;
  }
  bool needsQuotes = false;
  size_t extraQuotes = 0U;
  size_t len = 0U;
  for (const char *p = field; *p != '\0'; ++p) {
    ++len;
    if (*p == ',' || *p == '"' || *p == '\r' || *p == '\n') {
      needsQuotes = true;
      if (*p == '"') {
        ++extraQuotes;
      }
    }
  }
  size_t required = len + (needsQuotes ? (2U + extraQuotes) : 0U);
  if (required >= outBufSize) {
    outBuf[0] = '\0';
    return false;
  }
  size_t pos = 0U;
  if (needsQuotes) {
    outBuf[pos++] = '"';
  }
  for (size_t i = 0U; i < len; ++i) {
    char c = field[i];
    if (needsQuotes && c == '"') {
      outBuf[pos++] = '"';
    }
    outBuf[pos++] = c;
  }
  if (needsQuotes) {
    outBuf[pos++] = '"';
  }
  outBuf[pos] = '\0';
  return true;
}

inline bool formatManifestRow(
    char *buf,
    size_t bufSize,
    uint32_t frameIndex,
    const char *filename,
    uint64_t uptimeMs,
    size_t bytes,
    size_t width,
    size_t height,
    size_t *outLen = nullptr) {
  if (buf == nullptr || bufSize == 0U || filename == nullptr || filename[0] == '\0') {
    if (buf != nullptr && bufSize > 0U) {
      buf[0] = '\0';
    }
    return false;
  }
  char escapedName[96];
  if (!escapeCsvField(escapedName, sizeof(escapedName), filename)) {
    buf[0] = '\0';
    return false;
  }
  char prefix[24];
  int prefixLen = snprintf(prefix, sizeof(prefix), "%lu,", static_cast<unsigned long>(frameIndex));
  char tail[80];
  int tailLen = snprintf(
      tail,
      sizeof(tail),
      ",%" PRIu64 ",%u,%u,%u\n",
      uptimeMs,
      static_cast<unsigned>(bytes),
      static_cast<unsigned>(width),
      static_cast<unsigned>(height));
  if (prefixLen <= 0 || static_cast<size_t>(prefixLen) >= sizeof(prefix) ||
      tailLen <= 0 || static_cast<size_t>(tailLen) >= sizeof(tail)) {
    buf[0] = '\0';
    return false;
  }

  size_t nameLen = strlen(escapedName);
  size_t totalLen = static_cast<size_t>(prefixLen) + nameLen + static_cast<size_t>(tailLen);
  if (totalLen >= bufSize) {
    buf[0] = '\0';
    return false;
  }
  memcpy(buf, prefix, static_cast<size_t>(prefixLen));
  memcpy(buf + prefixLen, escapedName, nameLen);
  memcpy(buf + prefixLen + nameLen, tail, static_cast<size_t>(tailLen));
  buf[totalLen] = '\0';
  if (outLen != nullptr) {
    *outLen = totalLen;
  }
  return true;
}

enum class SerialLineStatus : uint8_t {
  kPending = 0,
  kLineReady,
  kOverflow,
  kInvalidByte
};

// Bounded zero-allocation line accumulator for serial CLI input.
// Discards overly long lines or lines containing NUL bytes until the next CR/LF delimiter.
template <size_t Capacity>
class SerialLineBuffer {
  static_assert(Capacity >= 2U, "SerialLineBuffer capacity must be at least 2");

 public:
  void reset() {
    len_ = 0U;
    overflow_ = false;
    invalidByte_ = false;
    buf_[0] = '\0';
  }

  SerialLineStatus pushByte(char c, const char **outLine = nullptr) {
    if (outLine != nullptr) {
      *outLine = nullptr;
    }
    if (c == '\r' || c == '\n') {
      if (overflow_) {
        reset();
        return SerialLineStatus::kOverflow;
      }
      if (invalidByte_) {
        reset();
        return SerialLineStatus::kInvalidByte;
      }
      if (len_ == 0U) {
        return SerialLineStatus::kPending;
      }
      buf_[len_] = '\0';
      len_ = 0U;
      if (outLine != nullptr) {
        *outLine = buf_;
      }
      return SerialLineStatus::kLineReady;
    }

    if (overflow_ || invalidByte_) {
      return SerialLineStatus::kPending;
    }

    unsigned char uc = static_cast<unsigned char>(c);
    if (uc == 0U || (uc < 0x20U && c != '\t') || uc == 0x7FU) {
      invalidByte_ = true;
      len_ = 0U;
      return SerialLineStatus::kPending;
    }

    if (len_ + 1U < Capacity) {
      buf_[len_++] = c;
    } else {
      overflow_ = true;
      len_ = 0U;
    }
    return SerialLineStatus::kPending;
  }

 private:
  char buf_[Capacity]{};
  size_t len_ = 0U;
  bool overflow_ = false;
  bool invalidByte_ = false;
};

enum class SerialCmdType : uint8_t {
  kNone = 0,
  kStatus,
  kPause,
  kResume,
  kSnap,
  kInterval,
  kQuality,
  kNewSession,
  kReinit,
  kHelp,
  kInvalid
};

struct SerialCommand {
  SerialCmdType type;
  uint32_t value;
};

inline bool parseUnsignedArg(const char *str, uint32_t *outVal) {
  if (str == nullptr || outVal == nullptr) {
    return false;
  }
  while (*str == ' ' || *str == '\t') {
    ++str;
  }
  if (*str == '\0') {
    return false;
  }
  uint64_t acc = 0ULL;
  size_t digits = 0U;
  while (*str >= '0' && *str <= '9') {
    acc = acc * 10ULL + static_cast<uint64_t>(*str - '0');
    if (acc > 0xFFFFFFFFULL) {
      return false;
    }
    ++digits;
    ++str;
  }
  while (*str == ' ' || *str == '\t' || *str == '\r' || *str == '\n') {
    ++str;
  }
  if (digits == 0U || *str != '\0') {
    return false;
  }
  *outVal = static_cast<uint32_t>(acc);
  return true;
}

inline bool tokenEqualsIgnoreCase(const char *start, size_t len, const char *upperLiteral) {
  size_t litLen = strlen(upperLiteral);
  if (len != litLen) {
    return false;
  }
  for (size_t i = 0U; i < len; ++i) {
    unsigned char c = static_cast<unsigned char>(start[i]);
    if (toupper(c) != static_cast<unsigned char>(upperLiteral[i])) {
      return false;
    }
  }
  return true;
}

inline SerialCommand parseSerialCommand(const char *line) {
  SerialCommand result{SerialCmdType::kNone, 0U};
  if (line == nullptr) {
    return result;
  }
  while (*line == ' ' || *line == '\t' || *line == '\r' || *line == '\n') {
    ++line;
  }
  if (*line == '\0') {
    return result;
  }

  const char *cmdStart = line;
  while (*line != '\0' && *line != ' ' && *line != '\t' && *line != '\r' && *line != '\n') {
    ++line;
  }
  size_t cmdLen = static_cast<size_t>(line - cmdStart);

  const char *rest = line;
  while (*rest == ' ' || *rest == '\t' || *rest == '\r' || *rest == '\n') {
    ++rest;
  }

  if (tokenEqualsIgnoreCase(cmdStart, cmdLen, "STATUS")) {
    result.type = (*rest == '\0') ? SerialCmdType::kStatus : SerialCmdType::kInvalid;
  } else if (tokenEqualsIgnoreCase(cmdStart, cmdLen, "PAUSE")) {
    result.type = (*rest == '\0') ? SerialCmdType::kPause : SerialCmdType::kInvalid;
  } else if (tokenEqualsIgnoreCase(cmdStart, cmdLen, "RESUME")) {
    result.type = (*rest == '\0') ? SerialCmdType::kResume : SerialCmdType::kInvalid;
  } else if (tokenEqualsIgnoreCase(cmdStart, cmdLen, "SNAP")) {
    result.type = (*rest == '\0') ? SerialCmdType::kSnap : SerialCmdType::kInvalid;
  } else if (tokenEqualsIgnoreCase(cmdStart, cmdLen, "NEW")) {
    result.type = (*rest == '\0') ? SerialCmdType::kNewSession : SerialCmdType::kInvalid;
  } else if (tokenEqualsIgnoreCase(cmdStart, cmdLen, "REINIT")) {
    result.type = (*rest == '\0') ? SerialCmdType::kReinit : SerialCmdType::kInvalid;
  } else if (tokenEqualsIgnoreCase(cmdStart, cmdLen, "HELP") || tokenEqualsIgnoreCase(cmdStart, cmdLen, "?")) {
    result.type = (*rest == '\0') ? SerialCmdType::kHelp : SerialCmdType::kInvalid;
  } else if (tokenEqualsIgnoreCase(cmdStart, cmdLen, "INTERVAL")) {
    uint32_t val = 0U;
    if (parseUnsignedArg(line, &val)) {
      result.type = SerialCmdType::kInterval;
      result.value = clampCaptureIntervalMs(val);
    } else {
      result.type = SerialCmdType::kInvalid;
    }
  } else if (tokenEqualsIgnoreCase(cmdStart, cmdLen, "QUALITY")) {
    uint32_t val = 0U;
    if (parseUnsignedArg(line, &val)) {
      result.type = SerialCmdType::kQuality;
      result.value = static_cast<uint32_t>(clampJpegQualityUnsigned(val));
    } else {
      result.type = SerialCmdType::kInvalid;
    }
  } else {
    result.type = SerialCmdType::kInvalid;
  }

  return result;
}

}  // namespace capture_utils
