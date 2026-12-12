#include <assert.h>
#include <stdint.h>
#include <string.h>

#define CAMERA_MODEL_ESP32S3_EYE
#include "../src/camera_pins.h"
#include "../src/camera_pins.h"
#include "../include/capture_utils.h"

int main() {
  using namespace capture_utils;

  // 1. Interval & JPEG quality clamping (including unsigned > INT_MAX regression)
  assert(clampCaptureIntervalMs(0U) == kMinCaptureIntervalMs);
  assert(clampCaptureIntervalMs(200U) == 200U);
  assert(clampCaptureIntervalMs(9999999U) == kMaxCaptureIntervalMs);
  assert(clampCaptureIntervalMs(0xFFFFFFFFU) == kMaxCaptureIntervalMs);

  assert(clampJpegQuality(0) == kMinJpegQuality);
  assert(clampJpegQuality(-50) == kMinJpegQuality);
  assert(clampJpegQuality(12) == 12);
  assert(clampJpegQuality(99) == kMaxJpegQuality);

  assert(clampJpegQualityUnsigned(0U) == kMinJpegQuality);
  assert(clampJpegQualityUnsigned(3000000000U) == kMaxJpegQuality);
  assert(clampJpegQualityUnsigned(0xFFFFFFFFU) == kMaxJpegQuality);

  // 2. 32-bit millis() wrap-around safety
  assert(elapsedMs(100U, 40U) == 60U);
  assert(elapsedMs(0x00000010U, 0xFFFFFFF0U) == 0x20U);
  assert(elapsedMs(0x00000000U, 0xFFFFFFFFU) == 1U);
  assert(!isIntervalElapsed(0x0000000FU, 0xFFFFFFF0U, 0x20U));
  assert(isIntervalElapsed(0x00000010U, 0xFFFFFFF0U, 0x20U));
  assert(isIntervalElapsed(0x00000100U, 0xFFFFFFF0U, 0x20U));

  // 3. Overflow-safe free space check
  const uint64_t reserve = 2ULL * 1024ULL * 1024ULL;
  assert(!hasEnoughSpaceForFrame(0ULL, 1024U, reserve));
  assert(!hasEnoughSpaceForFrame(reserve, 0U, reserve));
  assert(hasEnoughSpaceForFrame(reserve + 4096ULL, 4096U, reserve));
  assert(!hasEnoughSpaceForFrame(reserve + 4095ULL, 4096U, reserve));
  assert(hasEnoughSpaceForFrame(UINT64_MAX, 65536U, reserve));

  // 4. JPEG buffer validation
  const uint8_t validJpeg[] = {0xFF, 0xD8, 0xFF, 0xE0, 0x00, 0x10};
  const uint8_t minimalJpeg[] = {0xFF, 0xD8, 0xFF, 0xD9};
  const uint8_t badThirdByte[] = {0xFF, 0xD8, 0x00, 0x00};
  const uint8_t badMagic[] = {0x89, 0x50, 0x4E, 0x47};
  assert(isValidJpegFrame(validJpeg, sizeof(validJpeg)));
  assert(isValidJpegFrame(minimalJpeg, sizeof(minimalJpeg)));
  assert(!isValidJpegFrame(badThirdByte, sizeof(badThirdByte)));
  assert(!isValidJpegFrame(validJpeg, 2U));
  assert(!isValidJpegFrame(badMagic, sizeof(badMagic)));
  assert(!isValidJpegFrame(nullptr, 16U));

  // 5. Run directory parsing, overflow-safe next index, and path formatting
  uint32_t idx = 0U;
  assert(parseRunDirIndex("run_0001", &idx) && idx == 1U);
  assert(parseRunDirIndex("/video/run_0042", &idx) && idx == 42U);
  assert(parseRunDirIndex("/video/run_0042/", &idx) && idx == 42U);
  assert(parseRunDirIndex("run_123456", &idx) && idx == 123456U);
  assert(parseRunDirIndex("run_99999999", &idx) && idx == kMaxRunDirIndex);
  assert(!parseRunDirIndex("run_100000000", &idx));
  assert(!parseRunDirIndex("run_abcd", &idx));
  assert(!parseRunDirIndex("run_-1", &idx));
  assert(!parseRunDirIndex("run_", &idx));
  assert(!parseRunDirIndex("video_0001", &idx));
  assert(!parseRunDirIndex("/", &idx));
  assert(!parseRunDirIndex(nullptr, &idx));

  uint32_t nextIdx = 0U;
  assert(computeNextRunIndex(0U, 1U, &nextIdx) && nextIdx == 1U);
  assert(computeNextRunIndex(41U, 1U, &nextIdx) && nextIdx == 42U);
  assert(computeNextRunIndex(kMaxRunDirIndex - 1U, 1U, &nextIdx) && nextIdx == kMaxRunDirIndex);
  assert(!computeNextRunIndex(kMaxRunDirIndex, 1U, &nextIdx));
  assert(!computeNextRunIndex(UINT32_MAX, 1U, &nextIdx));
  assert(!computeNextRunIndex(10U, 0U, &nextIdx));
  assert(!computeNextRunIndex(10U, 1U, nullptr));

  char pathBuf[64];
  assert(formatRunDirPath(pathBuf, sizeof(pathBuf), "/video", 7U));
  assert(strcmp(pathBuf, "/video/run_0007") == 0);
  assert(formatRunDirPath(pathBuf, sizeof(pathBuf), "/video/", 7U));
  assert(strcmp(pathBuf, "/video/run_0007") == 0);
  assert(formatRunDirPath(pathBuf, sizeof(pathBuf), "/", 1U));
  assert(strcmp(pathBuf, "/run_0001") == 0);
  assert(!formatRunDirPath(pathBuf, 8U, "/video", 7U));
  assert(pathBuf[0] == '\0');
  assert(!formatRunDirPath(pathBuf, sizeof(pathBuf), "/video", kMaxRunDirIndex + 1U));

  assert(formatFramePath(pathBuf, sizeof(pathBuf), "/video/run_0007", 15U));
  assert(strcmp(pathBuf, "/video/run_0007/frame_000015.jpg") == 0);
  assert(formatFramePath(pathBuf, sizeof(pathBuf), "/video/run_0007/", 15U));
  assert(strcmp(pathBuf, "/video/run_0007/frame_000015.jpg") == 0);
  assert(!formatFramePath(pathBuf, 12U, "/video/run_0007", 15U));
  assert(pathBuf[0] == '\0');

  assert(formatManifestPath(pathBuf, sizeof(pathBuf), "/video/run_0007"));
  assert(strcmp(pathBuf, "/video/run_0007/manifest.csv") == 0);
  assert(formatManifestPath(pathBuf, sizeof(pathBuf), "/video/run_0007/"));
  assert(strcmp(pathBuf, "/video/run_0007/manifest.csv") == 0);
  assert(!formatManifestPath(pathBuf, 10U, "/video/run_0007"));

  // 6. RFC-4180 CSV escaping & manifest row formatting (including >49.7d 64-bit uptime)
  char csvBuf[128];
  assert(escapeCsvField(csvBuf, sizeof(csvBuf), "frame_000000.jpg"));
  assert(strcmp(csvBuf, "frame_000000.jpg") == 0);
  assert(escapeCsvField(csvBuf, sizeof(csvBuf), "frame,01.jpg"));
  assert(strcmp(csvBuf, "\"frame,01.jpg\"") == 0);
  assert(escapeCsvField(csvBuf, sizeof(csvBuf), "a\"b,c\n"));
  assert(strcmp(csvBuf, "\"a\"\"b,c\n\"") == 0);
  assert(!escapeCsvField(csvBuf, 6U, "a\"b,c"));
  assert(csvBuf[0] == '\0');

  size_t rowLen = 0U;
  const uint64_t longUptimeMs = 5000000000ULL;  // > 2^32 ms (~57.8 days)
  assert(formatManifestRow(csvBuf, sizeof(csvBuf), 42U, "frame_000042.jpg", longUptimeMs, 12345U, 800U, 600U, &rowLen));
  assert(strcmp(csvBuf, "42,frame_000042.jpg,5000000000,12345,800,600\n") == 0);
  assert(rowLen == strlen(csvBuf));
  assert(formatManifestRow(csvBuf, sizeof(csvBuf), 1U, "bad,name\"x.jpg", 100ULL, 4U, 640U, 480U));
  assert(strcmp(csvBuf, "1,\"bad,name\"\"x.jpg\",100,4,640,480\n") == 0);
  assert(!formatManifestRow(csvBuf, 16U, 42U, "frame_000042.jpg", 1000ULL, 100U, 800U, 600U));

  // 7. SerialLineBuffer boundary, truncation, overflow recovery & NUL rejection
  SerialLineBuffer<16U> lineBuf;
  const char *readyLine = nullptr;

  // Empty delimiters ignored
  assert(lineBuf.pushByte('\r', &readyLine) == SerialLineStatus::kPending);
  assert(lineBuf.pushByte('\n', &readyLine) == SerialLineStatus::kPending);

  // Exact fit (15 chars + NUL = 16)
  const char *exact15 = "INTERVAL 123456";
  for (size_t i = 0U; exact15[i] != '\0'; ++i) {
    assert(lineBuf.pushByte(exact15[i], &readyLine) == SerialLineStatus::kPending);
  }
  assert(lineBuf.pushByte('\n', &readyLine) == SerialLineStatus::kLineReady);
  assert(readyLine != nullptr && strcmp(readyLine, exact15) == 0);

  // Overflow (16 chars -> exceeds 15 usable bytes), then CRLF recovery
  for (int i = 0; i < 20; ++i) {
    assert(lineBuf.pushByte('A', &readyLine) == SerialLineStatus::kPending);
  }
  assert(lineBuf.pushByte('\r', &readyLine) == SerialLineStatus::kOverflow);
  assert(lineBuf.pushByte('\n', &readyLine) == SerialLineStatus::kPending);

  // Next valid command after overflow succeeds cleanly
  const char *okCmd = "STATUS";
  for (size_t i = 0U; okCmd[i] != '\0'; ++i) {
    assert(lineBuf.pushByte(okCmd[i], &readyLine) == SerialLineStatus::kPending);
  }
  assert(lineBuf.pushByte('\r', &readyLine) == SerialLineStatus::kLineReady);
  assert(readyLine != nullptr && strcmp(readyLine, "STATUS") == 0);

  // Embedded NUL byte rejected instead of silently truncating to valid command
  assert(lineBuf.pushByte('S', &readyLine) == SerialLineStatus::kPending);
  assert(lineBuf.pushByte('T', &readyLine) == SerialLineStatus::kPending);
  assert(lineBuf.pushByte('\0', &readyLine) == SerialLineStatus::kPending);
  assert(lineBuf.pushByte('X', &readyLine) == SerialLineStatus::kPending);
  assert(lineBuf.pushByte('\n', &readyLine) == SerialLineStatus::kInvalidByte);

  // 8. Serial CLI parser
  assert(parseSerialCommand(nullptr).type == SerialCmdType::kNone);
  assert(parseSerialCommand("  \t \r\n").type == SerialCmdType::kNone);
  assert(parseSerialCommand("status").type == SerialCmdType::kStatus);
  assert(parseSerialCommand("  STATUS  \r\n").type == SerialCmdType::kStatus);
  assert(parseSerialCommand("STATUS extra").type == SerialCmdType::kInvalid);
  assert(parseSerialCommand("pause").type == SerialCmdType::kPause);
  assert(parseSerialCommand("RESUME\r\n").type == SerialCmdType::kResume);
  assert(parseSerialCommand("snap").type == SerialCmdType::kSnap);
  assert(parseSerialCommand("NEW").type == SerialCmdType::kNewSession);
  assert(parseSerialCommand("reinit").type == SerialCmdType::kReinit);
  assert(parseSerialCommand("?").type == SerialCmdType::kHelp);
  assert(parseSerialCommand("HELP").type == SerialCmdType::kHelp);

  SerialCommand iv = parseSerialCommand("INTERVAL 500");
  assert(iv.type == SerialCmdType::kInterval && iv.value == 500U);

  SerialCommand ivClamp = parseSerialCommand("interval 10");
  assert(ivClamp.type == SerialCmdType::kInterval && ivClamp.value == kMinCaptureIntervalMs);
  assert(parseSerialCommand("INTERVAL 4294967296").type == SerialCmdType::kInvalid);
  assert(parseSerialCommand("INTERVAL -100").type == SerialCmdType::kInvalid);
  assert(parseSerialCommand("INTERVAL 100 200").type == SerialCmdType::kInvalid);
  assert(parseSerialCommand("INTERVAL abc").type == SerialCmdType::kInvalid);
  assert(parseSerialCommand("INTERVAL").type == SerialCmdType::kInvalid);

  SerialCommand q = parseSerialCommand("quality 14");
  assert(q.type == SerialCmdType::kQuality && q.value == 14U);
  SerialCommand qClampLow = parseSerialCommand("QUALITY 1");
  assert(qClampLow.type == SerialCmdType::kQuality && qClampLow.value == static_cast<uint32_t>(kMinJpegQuality));
  SerialCommand qClampHigh = parseSerialCommand("QUALITY 3000000000");
  assert(qClampHigh.type == SerialCmdType::kQuality && qClampHigh.value == static_cast<uint32_t>(kMaxJpegQuality));
  assert(parseSerialCommand("QUALITY -5").type == SerialCmdType::kInvalid);

  return 0;
}
