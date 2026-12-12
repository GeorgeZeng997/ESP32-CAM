#include <Arduino.h>
#include <inttypes.h>
#include "esp_camera.h"
#include "esp_heap_caps.h"
#include "esp_system.h"
#include "esp_timer.h"

#define CAMERA_MODEL_ESP32S3_EYE
#include "camera_pins.h"
#include "capture_utils.h"
#include "sd_utils.h"

namespace {

constexpr const char *kBaseVideoDir = "/video";
constexpr uint32_t kDefaultCaptureIntervalMs = 200U;            // ~5 fps
constexpr uint64_t kMinimumFreeSpace = 2ULL * 1024ULL * 1024ULL; // Keep 2 MB reserve
constexpr uint32_t kRecoveryRetryIntervalMs = 5000U;            // Retry failed hardware every 5 s
constexpr uint32_t kMaxConsecutiveWriteErrors = 5U;
constexpr uint32_t kMaxConsecutiveCameraErrors = 10U;
constexpr size_t kMaxSerialBytesPerPoll = 128U;

class CameraFrameGuard {
 public:
  explicit CameraFrameGuard(camera_fb_t *fb) : fb_(fb) {}
  ~CameraFrameGuard() { release(); }

  CameraFrameGuard(const CameraFrameGuard &) = delete;
  CameraFrameGuard &operator=(const CameraFrameGuard &) = delete;

  camera_fb_t *get() const { return fb_; }
  explicit operator bool() const { return fb_ != nullptr; }

  void release() {
    if (fb_ != nullptr) {
      esp_camera_fb_return(fb_);
      fb_ = nullptr;
    }
  }

 private:
  camera_fb_t *fb_;
};

bool gSdReady = false;
bool gCameraReady = false;
bool gPaused = false;
bool gSnapRequested = false;
bool gResetCaptureTimer = false;

uint32_t gCaptureIntervalMs = kDefaultCaptureIntervalMs;
int gJpegQuality = 10;
uint32_t gFrameId = 0U;
uint32_t gSavedFrames = 0U;
uint32_t gDroppedFrames = 0U;
uint32_t gManifestErrors = 0U;
uint32_t gConsecutiveWriteErrors = 0U;
uint32_t gConsecutiveCameraErrors = 0U;
String gSessionDir = "";

capture_utils::SerialLineBuffer<64U> gSerialLineBuf;

uint64_t monotonicUptimeMs() {
  int64_t us = esp_timer_get_time();
  return (us > 0) ? static_cast<uint64_t>(us / 1000LL) : 0ULL;
}

void markSdUnready(const char *reason) {
  if (reason != nullptr) {
    Serial.println(reason);
  }
  deinitSdCard();
  gSdReady = false;
  gSessionDir = "";
  gConsecutiveWriteErrors = 0U;
}

bool initCamera(int jpegQuality) {
  camera_config_t config = {};
  config.ledc_channel = LEDC_CHANNEL_0;
  config.ledc_timer = LEDC_TIMER_0;
  config.pin_d0 = Y2_GPIO_NUM;
  config.pin_d1 = Y3_GPIO_NUM;
  config.pin_d2 = Y4_GPIO_NUM;
  config.pin_d3 = Y5_GPIO_NUM;
  config.pin_d4 = Y6_GPIO_NUM;
  config.pin_d5 = Y7_GPIO_NUM;
  config.pin_d6 = Y8_GPIO_NUM;
  config.pin_d7 = Y9_GPIO_NUM;
  config.pin_xclk = XCLK_GPIO_NUM;
  config.pin_pclk = PCLK_GPIO_NUM;
  config.pin_vsync = VSYNC_GPIO_NUM;
  config.pin_href = HREF_GPIO_NUM;
  config.pin_sccb_sda = SIOD_GPIO_NUM;
  config.pin_sccb_scl = SIOC_GPIO_NUM;
  config.pin_pwdn = PWDN_GPIO_NUM;
  config.pin_reset = RESET_GPIO_NUM;
  config.xclk_freq_hz = 20000000;
  config.pixel_format = PIXFORMAT_JPEG;

  if (psramFound()) {
    config.frame_size = FRAMESIZE_SVGA;
    config.jpeg_quality = capture_utils::clampJpegQuality(jpegQuality);
    config.fb_count = 3;
    config.fb_location = CAMERA_FB_IN_PSRAM;
    config.grab_mode = CAMERA_GRAB_LATEST;
    Serial.println("PSRAM found and used");
  } else {
    config.frame_size = FRAMESIZE_VGA;
    config.jpeg_quality = capture_utils::clampJpegQuality(jpegQuality < 12 ? 12 : jpegQuality);
    config.fb_count = 1;
    config.fb_location = CAMERA_FB_IN_DRAM;
    config.grab_mode = CAMERA_GRAB_WHEN_EMPTY;
    Serial.println("PSRAM not found; using DRAM frame buffer");
  }

  esp_err_t err = esp_camera_init(&config);
  if (err != ESP_OK) {
    Serial.printf("Camera init failed with error 0x%x\n", err);
    return false;
  }

  gJpegQuality = config.jpeg_quality;
  gConsecutiveCameraErrors = 0U;
  sensor_t *s = esp_camera_sensor_get();
  if (s != nullptr) {
    s->set_vflip(s, 1);
    s->set_brightness(s, 1);
    s->set_saturation(s, 0);
    s->set_gain_ctrl(s, 1);
    s->set_exposure_ctrl(s, 1);
    Serial.println("Camera sensor configured");
  }

  return true;
}

bool reinitCamera() {
  if (gCameraReady) {
    esp_camera_deinit();
    gCameraReady = false;
  }
  gCameraReady = initCamera(gJpegQuality);
  return gCameraReady;
}

bool startNewSession() {
  if (!gSdReady) {
    return false;
  }
  flushManifestFile();
  String allocated;
  if (!allocateNextRunDir(kBaseVideoDir, allocated)) {
    Serial.println("Failed to allocate session directory under /video");
    return false;
  }
  gSessionDir = allocated;
  gFrameId = 0U;
  gConsecutiveWriteErrors = 0U;
  Serial.printf("Recording session ready: %s\n", gSessionDir.c_str());
  return true;
}

bool recoverSdAndSession() {
  if (!initSdCard()) {
    gSdReady = false;
    gSessionDir = "";
    return false;
  }
  gSdReady = true;
  if (!startNewSession()) {
    markSdUnready("SD mounted but session initialization failed; unmounting for retry");
    return false;
  }
  return true;
}

void printStatusJson() {
  uint64_t freeBytes = gSdReady ? sdFreeBytes() : 0ULL;
  uint32_t freePsram = static_cast<uint32_t>(heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
  Serial.printf(
      "{\"sd_ready\":%s,\"camera_ready\":%s,\"paused\":%s,\"session_dir\":\"%s\","
      "\"next_frame_id\":%lu,\"frames_saved\":%lu,\"frames_dropped\":%lu,"
      "\"manifest_errors\":%lu,\"interval_ms\":%lu,\"jpeg_quality\":%d,\"free_mb\":%llu,"
      "\"free_heap\":%lu,\"free_psram\":%lu,\"uptime_ms\":%" PRIu64 "}\n",
      gSdReady ? "true" : "false",
      gCameraReady ? "true" : "false",
      gPaused ? "true" : "false",
      gSessionDir.c_str(),
      static_cast<unsigned long>(gFrameId),
      static_cast<unsigned long>(gSavedFrames),
      static_cast<unsigned long>(gDroppedFrames),
      static_cast<unsigned long>(gManifestErrors),
      static_cast<unsigned long>(gCaptureIntervalMs),
      gJpegQuality,
      freeBytes / (1024ULL * 1024ULL),
      static_cast<unsigned long>(ESP.getFreeHeap()),
      static_cast<unsigned long>(freePsram),
      monotonicUptimeMs());
}

void printHelp() {
  Serial.println("Commands:");
  Serial.println("  STATUS          - Print JSON recorder telemetry");
  Serial.println("  PAUSE           - Pause continuous frame recording");
  Serial.println("  RESUME          - Resume continuous frame recording");
  Serial.println("  SNAP            - Capture a single JPEG frame immediately");
  Serial.println("  INTERVAL <ms>   - Set capture interval (40..3600000 ms)");
  Serial.println("  QUALITY <4..63> - Set JPEG quality (lower = higher quality)");
  Serial.println("  NEW             - Allocate a fresh /video/run_XXXX folder");
  Serial.println("  REINIT          - Re-initialize SD card and camera");
  Serial.println("  HELP            - Show this command reference");
}

void handleSerialLine(const char *line) {
  capture_utils::SerialCommand cmd = capture_utils::parseSerialCommand(line);
  switch (cmd.type) {
    case capture_utils::SerialCmdType::kNone:
      break;
    case capture_utils::SerialCmdType::kStatus:
      printStatusJson();
      break;
    case capture_utils::SerialCmdType::kPause:
      gPaused = true;
      flushManifestFile();
      Serial.println("Recording paused");
      break;
    case capture_utils::SerialCmdType::kResume:
      gPaused = false;
      gResetCaptureTimer = true;
      Serial.println("Recording resumed");
      break;
    case capture_utils::SerialCmdType::kSnap:
      gSnapRequested = true;
      Serial.println("Single-frame snapshot queued");
      break;
    case capture_utils::SerialCmdType::kInterval:
      gCaptureIntervalMs = cmd.value;
      Serial.printf("Capture interval updated to %lu ms\n", static_cast<unsigned long>(gCaptureIntervalMs));
      break;
    case capture_utils::SerialCmdType::kQuality: {
      gJpegQuality = static_cast<int>(cmd.value);
      sensor_t *s = gCameraReady ? esp_camera_sensor_get() : nullptr;
      if (s != nullptr) {
        s->set_quality(s, gJpegQuality);
      }
      Serial.printf("JPEG quality updated to %d\n", gJpegQuality);
      break;
    }
    case capture_utils::SerialCmdType::kNewSession:
      if (!startNewSession()) {
        Serial.println("ERROR: Could not create new session directory");
      }
      break;
    case capture_utils::SerialCmdType::kReinit:
      Serial.println("Re-initializing storage and camera...");
      recoverSdAndSession();
      reinitCamera();
      printStatusJson();
      break;
    case capture_utils::SerialCmdType::kHelp:
      printHelp();
      break;
    case capture_utils::SerialCmdType::kInvalid:
      Serial.println("Unknown or invalid command. Type HELP for usage.");
      break;
  }
}

void pollSerialCli() {
  size_t processed = 0U;
  while (Serial.available() > 0 && processed < kMaxSerialBytesPerPoll) {
    int raw = Serial.read();
    if (raw < 0) {
      break;
    }
    ++processed;
    const char *line = nullptr;
    capture_utils::SerialLineStatus status = gSerialLineBuf.pushByte(static_cast<char>(raw), &line);
    if (status == capture_utils::SerialLineStatus::kLineReady && line != nullptr) {
      handleSerialLine(line);
    } else if (status == capture_utils::SerialLineStatus::kOverflow) {
      Serial.println("Command too long (discarded)");
    } else if (status == capture_utils::SerialLineStatus::kInvalidByte) {
      Serial.println("Invalid control byte in command (discarded)");
    }
  }
}

void captureSingleFrame(uint32_t nowMs, bool forceManifestFlush) {
  if (!isSdCardHealthy()) {
    ++gDroppedFrames;
    markSdUnready("SD card detached or unreadable; marking SD unready for auto-recovery");
    return;
  }

  if (gFrameId > capture_utils::kMaxFrameIndex) {
    Serial.println("Session reached max frame index; rolling over to new session");
    if (!startNewSession()) {
      ++gDroppedFrames;
      markSdUnready("Failed to roll over session; marking SD unready for auto-recovery");
      return;
    }
  }

  uint64_t freeBytes = sdFreeBytes();
  if (!capture_utils::hasEnoughSpaceForFrame(freeBytes, 0U, kMinimumFreeSpace)) {
    ++gDroppedFrames;
    Serial.println("SD free space below 2 MB reserve, skipping capture");
    return;
  }

  CameraFrameGuard fb(esp_camera_fb_get());
  if (!fb) {
    ++gDroppedFrames;
    ++gConsecutiveCameraErrors;
    Serial.println("Camera capture failed");
    if (gConsecutiveCameraErrors >= kMaxConsecutiveCameraErrors) {
      Serial.println("Multiple consecutive camera failures; de-initializing camera for auto-recovery");
      esp_camera_deinit();
      gCameraReady = false;
      gConsecutiveCameraErrors = 0U;
    }
    return;
  }
  gConsecutiveCameraErrors = 0U;

  if (!capture_utils::isValidJpegFrame(fb.get()->buf, fb.get()->len)) {
    ++gDroppedFrames;
    Serial.printf("Dropped malformed JPEG buffer (%u bytes)\n", static_cast<unsigned>(fb.get()->len));
    return;
  }

  freeBytes = sdFreeBytes();
  if (!capture_utils::hasEnoughSpaceForFrame(freeBytes, fb.get()->len, kMinimumFreeSpace)) {
    ++gDroppedFrames;
    Serial.println("Not enough SD space for captured frame");
    return;
  }

  String savedPath;
  uint32_t currentIndex = gFrameId;
  size_t frameLen = fb.get()->len;
  size_t frameWidth = fb.get()->width;
  size_t frameHeight = fb.get()->height;
  bool ok = saveJpegFrame(gSessionDir.c_str(), currentIndex, fb.get()->buf, frameLen, savedPath);
  fb.release();

  if (ok) {
    ++gFrameId;
    ++gSavedFrames;
    bool manifestOk = appendManifestRow(
        gSessionDir.c_str(),
        currentIndex,
        monotonicUptimeMs(),
        frameLen,
        frameWidth,
        frameHeight,
        nowMs,
        forceManifestFlush);
    if (manifestOk) {
      gConsecutiveWriteErrors = 0U;
      Serial.printf("Saved %s (%u bytes)\n", savedPath.c_str(), static_cast<unsigned>(frameLen));
    } else {
      ++gManifestErrors;
      ++gConsecutiveWriteErrors;
      Serial.printf("Saved %s (%u bytes) but manifest append failed\n",
                    savedPath.c_str(),
                    static_cast<unsigned>(frameLen));
      if (gConsecutiveWriteErrors >= kMaxConsecutiveWriteErrors) {
        markSdUnready("Multiple consecutive SD/manifest write failures; marking SD unready for auto-recovery");
      }
    }
  } else {
    ++gDroppedFrames;
    ++gConsecutiveWriteErrors;
    Serial.println("Failed to write frame");
    if (gConsecutiveWriteErrors >= kMaxConsecutiveWriteErrors) {
      markSdUnready("Multiple consecutive SD write failures; marking SD unready for auto-recovery");
    }
  }
}

}  // namespace

void setup() {
  Serial.begin(115200);
  delay(200);
  Serial.println("\nESP32-S3 camera to SD recorder (type HELP for serial commands)");

  if (!recoverSdAndSession()) {
    Serial.println("SD init failed; will retry periodically in background");
  }

  gCameraReady = initCamera(gJpegQuality);
  if (!gCameraReady) {
    Serial.println("Camera init failed; will retry periodically in background");
  }
}

void loop() {
  static uint32_t lastCaptureMs = 0U;
  static uint32_t lastRecoveryMs = 0U;
  static bool hasCapturedOnce = false;

  pollSerialCli();

  uint32_t now = millis();
  if (!gSdReady || !gCameraReady) {
    if (capture_utils::isIntervalElapsed(now, lastRecoveryMs, kRecoveryRetryIntervalMs)) {
      lastRecoveryMs = now;
      if (!gSdReady) {
        recoverSdAndSession();
      }
      if (!gCameraReady) {
        gCameraReady = initCamera(gJpegQuality);
      }
    }
    delay(10);
    return;
  }

  if (gSnapRequested) {
    gSnapRequested = false;
    lastCaptureMs = now;
    hasCapturedOnce = true;
    captureSingleFrame(now, true);
    return;
  }

  if (gPaused) {
    delay(10);
    return;
  }

  if (gResetCaptureTimer) {
    gResetCaptureTimer = false;
    hasCapturedOnce = false;
  }

  if (hasCapturedOnce && !capture_utils::isIntervalElapsed(now, lastCaptureMs, gCaptureIntervalMs)) {
    delay(2);
    return;
  }
  lastCaptureMs = now;
  hasCapturedOnce = true;

  captureSingleFrame(now, false);
}
