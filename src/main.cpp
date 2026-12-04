#include <FS.h>
#include <HTTPClient.h>
#include <WiFi.h>
#include <cstdint>
#define DEST_FS_USES_SPIFFS
#include <Arduino.h>
#include <ArduinoJson.h>
#include <NimBLEDevice.h>
#include <Preferences.h>
#include <nvs.h>
// #include <SD_MMC.h>
#include "Adafruit_GFX.h"
#include "EEPROM.h"
#include "SPIFFS.h"
#if !defined(EPD_TYPE_13INCH) || !defined(PANEL_TRUST_CONFIG)
#include "SdFat.h"
#endif
#include "Ticker.h"
#include "driver/rtc_io.h"
#include "kxtj3-1057.h"
#include <JPEGDEC.h>
#include <SPI.h>
#include <SerialFlash.h>
#include "stored_picture.h"
#include <Update.h>
#include <WiFiClientSecure.h>
#include <Wire.h>
#include <esp_ota_ops.h>
#include <mbedtls/base64.h>
#include <mbedtls/sha256.h>
#include <rom/crc.h>
#include <rom/rtc.h>
#include <soc/lp_aon_reg.h>

#include "chunked_decoder.h"
#include "image_digest.h"
#ifdef PANEL_TRUST_CONFIG
#include "panel_https.h"
#include "managed_profile.h"
#endif
#include "render_journal.h"
#include "reset_diagnostics.h"
#include "epaper_display.h"
#ifdef EPD_TYPE_13INCH
#include "epaper_partial_13.h"
#endif
#include "usb_power_status.h"
#ifdef EPD_TYPE_13INCH
#include "usb_power_wake.h"
#endif
#include "types.h"
#include "serial_line.h"
#include "serial_config.h"
#include <esp_heap_caps.h>

#if DEBUG
#define PRINTS(s)         \
   do {                   \
      Serial.print(F(s)); \
   }                      \
   while (false)
#define PRINT(s, v)       \
   do {                   \
      Serial.print(F(s)); \
      Serial.print(v);    \
   }                      \
   while (false)
#else
#define PRINTS(s)
#define PRINT(s, v)
#endif

#ifdef ARDUHAL_LOG_LEVEL
#undef ARDUHAL_LOG_LEVEL
#define ARDUHAL_LOG_LEVEL ARDUHAL_LOG_LEVEL_NONE
#endif
#define BUTTON_PIN_BITMASK(GPIO) (1ULL << GPIO) // 2 ^ GPIO_NUMBER in hex

// Pins
#define CS_SD_PIN 13
#define DISP_POWER 12

// flash
#define CS_FLASH_PIN 21

// SPI Pins
#define SCK_PIN 15
#define MOSI_PIN 4 // DIN
#define MISO_PIN 5 // DIN

// I2C
#define I2C_SDA_PIN 6
#define I2C_SCL_PIN 7
#define INT_PIN 0
#define ACC_ADDR 0x0E

// Pins Periphery
#define LED_PIN 14
#define BAT_VOLT_SENSE_PIN 2
#define BAT_VOLT_EN_PIN 3
#define BUTTON_PIN 9
#define CHG_EN_PIN 22
#define CHG_STAT_PIN 23

#ifdef EPD_TYPE_13INCH
#define EPD_TYPE_IDENTIFIER "epd13-" // Type of device (screen type)
#define VDD_CORRECTION_FACTOR 6.68
#else
#define EPD_TYPE_IDENTIFIER "epd7-" // Type of device (screen type)
#define VDD_CORRECTION_FACTOR 2.28
#endif

#define uS_TO_S_FACTOR 1000000ULL /* Conversion factor for micro seconds to seconds */
#define LENGTH(x) (strlen(x) + 1) // length of char string
#define EEPROM_SIZE 2048          // EEPROM size
#define EEPROM_SETTINGS_ADR 500   // start address to store settings
#define BLE_BUFFER_SIZE 32768
#define MAX_SETTING_STRING_LEN 128 // max characters of a string setting (EEPROM slot is 130 bytes)
#define MAX_WIFI_SSID_LEN 32       // EEPROM 0-39
#define MAX_WIFI_PASS_LEN 64       // EEPROM 40-105
#define MIN_SLEEP_TIMEOUT 60       // seconds
#define MAX_SLEEP_TIMEOUT 2592000  // seconds (30 days)

#define DEFAULT_SLEEP 3600 // Default time how long to sleep after update
#define FAILSAVE_TIMER 180 // Time to shutdown the device if no reaction or hangup
#define SLEEP_RECALCULATION_PERIOD_SECONDS 30
#define SETUP_MODE_TIMEOUT 30  // seconds to wait in setup mode for BLE connection before switching to fetch/refresh mode
#define SETUP_IDLE_TIMEOUT 600 // seconds a connected BLE client may stay idle on battery power before the setup mode ends
#define LED_DIM_VALUE 5        // brightness of led in percent (0-100)

#define MAX_DOWNLOAD_SIZE 0x600000UL // largest picture file that is downloaded (6 MB), less if the flash is smaller
#define WIFI_CONNECT_TIMEOUT 20      // seconds to wait for the WiFi connection
#define MAX_SETTINGS_JSON_SIZE 4096  // largest settings JSON that is read

// Results of downloadAndSaveFile() and loadImageFromWeb()
#define DL_OK 0
#define DL_NOT_MODIFIED 1
#define DL_NO_MEMORY -1
#define DL_REQUEST_FAILED -2 // no answer from the server (connection, DNS, TLS, timeout)
#define DL_HTTP_STATUS -3    // the server answered, but not with a picture (404, 401, 500, ...)
#define DL_INCOMPLETE -4     // the connection was lost during the download
#define DL_TOO_LARGE -5      // the file does not fit into the flash
#define DL_FLASH_ERROR -8
#define DL_DIGEST_ERROR -9
#define DL_FORMAT_ERROR -10

#define EEPROM_DISPLAY_CONTENT_ADR 230
#define DISPLAY_PICTURE 0    // a picture, or unknown
#define DISPLAY_SETUP_HINT 1 // "not set up yet"
#define DISPLAY_ERROR_TEXT 2 // "picture download failed"
#define DISPLAY_BATTERY_EMPTY 3
#define DISPLAY_ERROR_OVERLAY 4
#define DISPLAY_USB_NOTICE 5

#define BAT_OFF_VALUE 4000 // mV (4 cells): below this the frame only sleeps when it runs on batteries

#if DEBUG
const bool DEBUG_FLAG = true;
#else
const bool DEBUG_FLAG = false;
#endif

WifiSettings wifiSettings = {
    .ssid = "",
    .pss = "",
    .wifiQuality = 0,
    .wifiRetries = 0,
    .wifiIsConnected = false,
    .wifiOnboardingFailed = false,
    .bleInitOk = false,
    .isDeployWifi = false,
    .clientId = "",
};

Settings settings = {
    .timeout = DEFAULT_SLEEP,
    .lut = "default",
    .clearscreen = false,
    .showBatteryWarning = true,
    .showWifiWarning = true,
    .sleepDisabled = false,
    .downloadUrl = "",
    .httpAuthUser = "",
    .httpAuthPassword = "",
    .lastModified = "",
    .imageMode = 1,
    .motionWakeup = false,
    .chargerMode = false,
    .settingsUrl = "",
    .settingsLastModified = "",
    .autoRotation = true,
    .forceDownload = false,
    .skipSetupMode = false,
    .requireImageDigest = false,
    .activeSlot = 0};

SystemData systemData = {
    .wakeupCause = SYSTEM_RESET,
    .vddValue = 5000,
    .ledDimValue = 100,
    .sleepPrediction = DEFAULT_SLEEP,
    .newSleepTimeSet = false,
    .usbConnected = true,
    .deviceOrientation = 0,
    .displayPowerOn = false,
    .sdReady = false,
};

esp_sleep_wakeup_cause_t wakeup_reason;

KXTJ3 myIMU(ACC_ADDR); // Address can be 0x0E or 0x0F
WiFiClientSecure net = WiFiClientSecure();
Preferences preferences;
Ticker tickerFailsave;
Ticker perdiodicLed;
Ticker perdiodicLedOff;
Ticker periodicAccCheck;
Ticker tickerStatupCounter;
Ticker onceDisplay;
SerialFlashFile saveFile;
SerialFlashFile rawOutFile;
SerialFlashFile jpgInFile;
SerialFlashFile bleFile;
#if !defined(EPD_TYPE_13INCH) || !defined(PANEL_TRUST_CONFIG)
SdFs sd;
bool sdInit();
#endif
RTC_DATA_ATTR timeval previousWakeup = timeval{.tv_sec = 0, .tv_usec = 0};
RTC_DATA_ATTR uint8_t failedUpdates = 0;
JPEGDEC jpeg;

NimBLECharacteristic *wifiConnectedCharacteristic;
NimBLECharacteristic *wifiInfoCharacteristic;
#ifndef PANEL_TRUST_CONFIG
NimBLECharacteristic *wifiScanCharacteristic;
volatile bool wifiScanRequested = false;
#endif
NimBLECharacteristic *systemInfoCharacteristic;

NimBLEAdvertising *pAdvertising;
static NimBLEServer *pServer;

int periodicLedTimeout = 0;
int httpFileSize = 0;
String tempLastModified = "";
String downloadedDigest;
String activeImageDigest;
constexpr int IMAGE_DIGEST_ADDRESS = 1400;
constexpr int PENDING_IMAGE_ADDRESS = 1332;
constexpr uint8_t PENDING_IMAGE_MARKER = 0x53;
static_assert(PENDING_IMAGE_ADDRESS < RENDER_JOURNAL_ADDRESS);
static bool newImageNeedsRender() {
   return EEPROM.read(PENDING_IMAGE_ADDRESS) == PENDING_IMAGE_MARKER;
}
static_assert(RENDER_JOURNAL_ADDRESS + sizeof(RenderJournal) <= IMAGE_DIGEST_ADDRESS);
static_assert(IMAGE_DIGEST_ADDRESS + 45 <= EEPROM_SIZE);
#ifdef PANEL_TRUST_CONFIG
constexpr int PROFILE_REVISION_ADDRESS = 1452;
static_assert(IMAGE_DIGEST_ADDRESS + 45 <= PROFILE_REVISION_ADDRESS);
static_assert(PROFILE_REVISION_ADDRESS + sizeof(uint32_t) <= EEPROM_SIZE);
static uint32_t activeProfileRevision = 0;
#endif
// The staged slot, validator, orientation and next window are committed together.
constexpr int QUARTER_PROGRESS_ADDRESS = 1460;
constexpr int QUARTER_ROTATION_ADDRESS = 1461;
constexpr uint8_t QUARTER_START = 0xB8;
constexpr uint8_t QUARTER_CLEANUP_DUE = 0xB1;
static_assert(1452 + sizeof(uint32_t) <= QUARTER_PROGRESS_ADDRESS && QUARTER_ROTATION_ADDRESS < 1500);
#ifdef EPD_TYPE_13INCH
constexpr int WEAK_USB_ADDRESS = QUARTER_ROTATION_ADDRESS + 1;
static_assert(WEAK_USB_ADDRESS < 1500);

static int nextBatteryImageStep() {
   const uint8_t progress = EEPROM.read(QUARTER_PROGRESS_ADDRESS);
   // Replay interrupted legacy renders from the first conditioned, edge-to-edge quarter.
   // In particular, 0xAC had completed four inset windows but still lacked the center strip.
   if ((progress >= 0xA0 && progress <= 0xA4) || (progress >= 0xA8 && progress <= 0xAD)) return 0;
   if (progress >= QUARTER_START && progress <= QUARTER_START + BATTERY_IMAGE_STEPS)
      return progress - QUARTER_START;
   return -1;
}
#endif
static bool quartersPending() {
#ifdef EPD_TYPE_13INCH
   return newImageNeedsRender() && nextBatteryImageStep() >= 0;
#else
   return false;
#endif
}
static bool quarterCleanupDue() {
#ifdef EPD_TYPE_13INCH
   return EEPROM.read(QUARTER_PROGRESS_ADDRESS) == QUARTER_CLEANUP_DUE;
#else
   return false;
#endif
}
#ifdef PANEL_EMERGENCY_CONFIG
constexpr int EMERGENCY_ACTIVE_ADDRESS = 1578;
constexpr uint8_t EMERGENCY_ACTIVE_MARKER = 0xEC;
static bool emergencyImageActive() {
   return EEPROM.read(EMERGENCY_ACTIVE_ADDRESS) == EMERGENCY_ACTIVE_MARKER ||
          settings.lastModified.startsWith("emergency:");
}
#endif
int StartCounter = 0;
uint16_t bleWriteBufferPos = 0;
uint32_t bleBytesReceived = 0;
uint32_t bleRunningCrc = 0;
uint32_t bleFinalFlashCrc = 0;
uint8_t bleExpectedSeq = 0;
bool bleSeqError = false;
bool bleUploadError = false;
bool bleProtocolV2 = false;
uint16_t blePeerMtu = 247;
unsigned long lastDisconnectTime = 0;
volatile unsigned long bleLastActivity = 0;
bool periodicLedIsOn = false;
bool downloadStart = true;
volatile bool applyPending = false;
volatile bool applyInProgress = false; // the display is being refreshed from the picture slot
bool bleDisplayBusy = false;           // an upload START was refused for that reason
bool batteryEmpty = false;
#ifdef EPD_TYPE_13INCH
static bool observedUsbLoss = false;
#endif
bool bleImageApplied = false;
volatile bool forceExitSetup = false;
volatile bool forceStoredImageRefresh = false;
static bool buttonServerRefresh = false;
#ifdef PANEL_TRUST_CONFIG
RTC_DATA_ATTR static bool refreshAfterPowerDelay = false;

#endif
volatile bool isBleClientConnected = false;
bool buttonWake = false; // true if wakeup via reset button
volatile bool fwUpdateInProgress = false;
volatile bool fwRebootPending = false;
unsigned long fwRebootScheduledAt = 0;
uint32_t bleExpectedFwBytes = 0;
bool stopAccRecheck = false;
bool isOrientUpdate = false;
uint32_t lastDownloadedBytes = 0;
int serverSleepSeconds = 0;
uint32_t serverSleepReceivedMs = 0;
bool secondaryImageSlotAvailable = false;
static bool serialConsoleReady = false;
static volatile bool serialConsoleActive = false;
static unsigned long serialConsoleActivity = 0;
static JsonDocument serialStorageSnapshot;
static bool eepromReady = false;
static bool spiffsReady = false;
static bool serialFlashReady = false;
struct UpdateDiagnostics {
   bool valid;
   int downloadResult;
   int renderResult;
   int httpStatus;
   uint32_t downloadedBytes;
   uint32_t downloadMs;
   uint32_t renderMs;
};
RTC_DATA_ATTR UpdateDiagnostics lastUpdateDiagnostics = {};
static int diagnosticHttpStatus = 0;
static void handleSerialCommand(const char *line);
static void serialError(const char *command, const char *message);
static void captureSerialStorage();
static uint8_t desiredPresentation = DISPLAY_PICTURE;
static uint8_t renderedPresentation = DISPLAY_PICTURE;
static bool renderPending = true;
static bool presentationStateInitialized = false;
static RenderJournal renderJournal;
static RenderJournal renderJournalAtBoot;
static bool renderJournalStorageOk = true;
static bool renderMonitoring = false;
static bool vbusEventArmed = false;
static uint32_t lastRenderHeartbeat = 0;
static uint32_t lastRenderStatusLog = 0;
static int lastRenderLoggedVoltage = 0;
static int lastRenderBusyLevel = -1;
constexpr uint32_t IMAGE_SLOT_SIZE = (EPD_WIDTH * EPD_HEIGHT / 2) + 4096;
constexpr char IMAGE_SLOT_A_NAME[] = "tmp.bmp";
constexpr char IMAGE_SLOT_B_NAME[] = "tmp_b.bmp";
constexpr char DOWNLOAD_SLOT_NAME[] = "tmp_raw.bin";
static const char *imageSlotName(uint8_t slot) {
   return slot == 1 ? IMAGE_SLOT_B_NAME : IMAGE_SLOT_A_NAME;
}

static const char *activeImageSlotName() {
   return imageSlotName(settings.activeSlot);
}

static uint8_t candidateImageSlot() {
   return secondaryImageSlotAvailable ? (settings.activeSlot == 0 ? 1 : 0) : settings.activeSlot;
}

int16_t err_curr[IMG_WIDTH * 3];
int16_t err_next[IMG_WIDTH * 3];
char CLIENT_ID[20];
uint8_t *bleWriteBuffer = nullptr;

static uint32_t alignFlashAddress(uint32_t address, uint32_t blockSize);
void ledBlink(int timeout, bool on, int dimValue = 100);
void debugFS(void);
bool BleInit(String deviceId, bool enable);
#ifdef PANEL_EMERGENCY_CONFIG
namespace emergency {
   static bool enable(const String &, bool);
   static void poll();
   static void rememberGeneration(const String &);
}
#endif
void writeIntToFlash(int value, int startAddr, bool commit = true);
void writeStringToFlash(const char *toStore, int startAddr, int maxLen = MAX_SETTING_STRING_LEN, bool commit = true);
int storeSleepTimeMem(int updateTime = 0);
void gotToDeepSleep(int seconds, bool showScreen = true, bool motionWake = true);
int accInit(bool skipInit = false);
bool accIntSet(int sensity);
void checkOrientationInBackground(int setOrientValue = -1, bool isRunning = true);
bool chargeMode(bool enable);
bool usbInit();
bool usbCheckConnect();
int calculateSleepDuration(int defaultTimeout, bool forceReset, bool getDataOnly = false);
bool resetAll(bool resetWifi);
wakeup_reason_t getWakeupReason();
void runSetupMode();
int processHttpDownload();
void accUpdateOrient();

uint32_t calcCRC32(const uint8_t *data, size_t len) {
   return crc32_le(0, data, len);
}

const uint32_t acep_palette[7] = {
    0x000000, // 0: Black
    0x0000FF, // 1: Blue
    0x00FF00, // 2: Green
    0xFF0000, // 3: Red
    0xFFFFFF, // 4: Unused (skipped)
    0xFFFF00, // 5: Yellow
    0xFFFFFF  // 6: White
};

void snapColor(int &r, int &g, int &b) {
   int t = 25; // Aggressive threshold for snapping to pure colors
   if (r < t && g < t && b < t) {
      r = 0;
      g = 0;
      b = 0;
      return;
   } // Black
   if (r > 255 - t && g > 255 - t && b > 255 - t) {
      r = 255;
      g = 255;
      b = 255;
      return;
   } // White
   if (r > 255 - t && g < t && b < t) {
      r = 255;
      g = 0;
      b = 0;
      return;
   } // Red
   if (r < (t + 10) && g > 255 - (t + 10) && b < (t + 10)) {
      r = 0;
      g = 255;
      b = 0;
      return;
   } // Green
   if (r < t && g < t && b > 255 - t) {
      r = 0;
      g = 0;
      b = 255;
      return;
   } // Blue
   if (r > 255 - (t + 25) && g > 255 - (t + 25) && b < (t + 25)) {
      r = 255;
      g = 255;
      b = 0;
      return;
   } // Yellow
}

uint8_t findClosestColor(int r, int g, int b) {
   uint8_t best = 6; // Default to white
   long min_dist = 2000000000;
   uint8_t valid_indices[] = {0, 1, 2, 3, 5, 6};

   for (int i = 0; i < 6; i++) {
      uint8_t idx = valid_indices[i];
      int pr = (acep_palette[idx] >> 16) & 0xFF;
      int pg = (acep_palette[idx] >> 8) & 0xFF;
      int pb = acep_palette[idx] & 0xFF;
      long dist = (long)(r - pr) * (r - pr) + (long)(g - pg) * (g - pg) + (long)(b - pb) * (b - pb);
      if (dist < min_dist) {
         min_dist = dist;
         best = idx;
      }
   }
   return best;
}

void *myOpen(const char *filename, int32_t *size) {
   jpgInFile = SerialFlash.open(filename);
   if (jpgInFile) {
      *size = (lastDownloadedBytes > 0 && lastDownloadedBytes <= jpgInFile.size())
                  ? (int32_t)lastDownloadedBytes
                  : (int32_t)jpgInFile.size();
      return (void *)1;
   }
   return NULL;
}
void myClose(void *handle) { jpgInFile.close(); }
int32_t myRead(JPEGFILE *pFile, uint8_t *pBuf, int32_t iLen) { return jpgInFile.read(pBuf, iLen); }
int32_t mySeek(JPEGFILE *pFile, int32_t iPosition) {
   jpgInFile.seek(iPosition);
   return iPosition;
}

void prepareSpiBusForFlash() {
#ifdef EPD_TYPE_13INCH
   if (!systemData.displayPowerOn) {
      pinMode(DISP_POWER, OUTPUT);
      digitalWrite(DISP_POWER, HIGH);
      systemData.displayPowerOn = true;
      Serial.println("[POWER] Supply ON for SPI bus");
      delay(100);
   }
#endif
   pinMode(CS_FLASH_PIN, OUTPUT);
   digitalWrite(CS_FLASH_PIN, HIGH);
   pinMode(CS_SD_PIN, OUTPUT);
   digitalWrite(CS_SD_PIN, HIGH);
   pinMode(CS_EPD_PIN, OUTPUT);
   digitalWrite(CS_EPD_PIN, HIGH);
   pinMode(EPD_CS_S, OUTPUT);
   digitalWrite(EPD_CS_S, HIGH);
}

bool waitFlashReady(uint32_t timeoutMs = 10000) {
   unsigned long start = millis();
   while (!SerialFlash.ready()) {
      if (millis() - start > timeoutMs) {
         Serial.println("[FLASH] ERROR: Timeout waiting for SerialFlash ready!");
         return false;
      }
      delay(1);
   }
   return true;
}

bool waitFlashIdle(uint32_t timeoutMs = 10000) {
   unsigned long startMs = millis();
   uint32_t fastPolls = 0;
   while (!SerialFlash.ready()) {
      if (millis() - startMs > timeoutMs) {
         Serial.println("[FLASH] ERROR: Timeout waiting for SerialFlash idle!");
         return false;
      }
      if (fastPolls < 40) {
         delayMicroseconds(50);
         fastPolls++;
      }
      else {
         delay(1);
      }
   }
   return true;
}

static bool writeAndVerifyRangeRaw(uint32_t startAddr, const uint8_t *buf, uint32_t len, uint32_t timeoutMs = 10000) {
   alignas(4) uint8_t verifyBuf[256];
   uint32_t off = 0;
   while (off < len) {
      uint32_t pageAddr = startAddr + off;
      uint32_t maxInPage = 256 - (pageAddr & 0xFF);
      uint32_t chunk = (len - off < maxInPage) ? (len - off) : maxInPage;
      bool ok = false;
      for (int attempt = 0; attempt < 3; attempt++) {
         if (!waitFlashIdle(timeoutMs))
            return false;
         SerialFlash.write(pageAddr, buf + off, chunk);
         if (!waitFlashIdle(timeoutMs))
            return false;
         // The driver clocks out the receive buffer during its full-duplex read.
         memset(verifyBuf, 0xff, sizeof(verifyBuf));
         SerialFlash.read(pageAddr, verifyBuf, chunk);
         if (memcmp(buf + off, verifyBuf, chunk) == 0) {
            ok = true;
            break;
         }
         delay(1);
      }
      if (!ok) {
         for (uint32_t i = 0; i < chunk; ++i) {
            if (buf[off + i] == verifyBuf[i]) continue;
            Serial.printf("[FLASH] Readback mismatch at 0x%08X: expected %02X, read %02X.\n",
                          unsigned(pageAddr + i), unsigned(buf[off + i]), unsigned(verifyBuf[i]));
            break;
         }
         return false;
      }
      off += chunk;
   }
   return true;
}

bool writeAndVerifyFlash(SerialFlashFile &file, uint32_t fileOffset, const uint8_t *data, uint32_t len) {
   if (!file || fileOffset + len > file.size())
      return false;
   prepareSpiBusForFlash();
   uint32_t flashStart = file.getFlashAddress();
   uint32_t baseAddr = flashStart + fileOffset;
   uint8_t verifyBuf[256];
   uint32_t pos = 0;
   int blockRecoveries = 0;
   while (pos < len) {
      uint32_t pageAddr = baseAddr + pos;
      uint32_t maxInPage = 256 - (pageAddr & 0xFF);
      uint32_t chunk = (len - pos < maxInPage) ? (len - pos) : maxInPage;
      bool pageOk = false;
      for (int attempt = 0; attempt < 3; attempt++) {
         if (!waitFlashIdle())
            return false;
         SerialFlash.write(pageAddr, data + pos, chunk);
         if (!waitFlashIdle())
            return false;
         SerialFlash.read(pageAddr, verifyBuf, chunk);
         if (memcmp(data + pos, verifyBuf, chunk) == 0) {
            pageOk = true;
            break;
         }
         Serial.printf("[FLASH] WARN: Page verify mismatch at 0x%08X (attempt %d), retrying...\n",
                       pageAddr, attempt + 1);
         delay(1);
      }
      if (!pageOk) {
         uint32_t bs = SerialFlash.blockSize();
         if (bs == 0)
            bs = 65536;
         uint32_t blockBase = pageAddr & ~(bs - 1);
         if (blockRecoveries < 2 && blockBase >= flashStart && (blockBase + bs) <= (flashStart + file.size())) {
            Serial.printf("[FLASH] WARN: Re-erasing 64KB block 0x%08X to heal NOR 0-bit glitch at 0x%08X...\n",
                          blockBase, pageAddr);
            if (blockBase >= baseAddr) {
               SerialFlash.eraseBlock(blockBase);
               if (!waitFlashIdle())
                  return false;
               pos = blockBase - baseAddr;
               blockRecoveries++;
               continue;
            }
            else {
               uint32_t priorLen = baseAddr - blockBase;
               uint8_t *backup = (uint8_t *)malloc(priorLen);
               if (backup != nullptr) {
                  if (!waitFlashIdle()) {
                     free(backup);
                     return false;
                  }
                  SerialFlash.read(blockBase, backup, priorLen);
                  SerialFlash.eraseBlock(blockBase);
                  if (!waitFlashIdle()) {
                     free(backup);
                     return false;
                  }
                  bool restored = writeAndVerifyRangeRaw(blockBase, backup, priorLen);
                  free(backup);
                  if (restored) {
                     pos = 0;
                     blockRecoveries++;
                     continue;
                  }
               }
            }
         }
         Serial.printf("[FLASH] ERROR: Page verify failed permanently at 0x%08X!\n", pageAddr);
         return false;
      }
      pos += chunk;
   }
   file.seek(fileOffset + len);
   return true;
}

bool verifyFlashSlotCrc(SerialFlashFile &file, uint32_t totalLen, uint8_t *scratchBuf, uint32_t scratchSize, uint32_t &outCrc) {
   if (!file || totalLen == 0 || totalLen > file.size() || scratchBuf == nullptr || scratchSize == 0)
      return false;
   prepareSpiBusForFlash();
   if (!waitFlashIdle())
      return false;
   uint32_t baseAddr = file.getFlashAddress();
   uint32_t crc = 0;
   uint32_t pos = 0;
   while (pos < totalLen) {
      uint32_t chunk = (totalLen - pos < scratchSize) ? (totalLen - pos) : scratchSize;
      SerialFlash.read(baseAddr + pos, scratchBuf, chunk);
      crc = crc32_le(crc, scratchBuf, chunk);
      pos += chunk;
   }
   outCrc = crc;
   return true;
}

void discardFlashSlot(SerialFlashFile &file) {
   if (file) {
      prepareSpiBusForFlash();
      if (file.getFlashAddress() > 0) {
         SerialFlash.eraseBlock(file.getFlashAddress());
      }
      else {
         file.erase();
      }
      waitFlashReady();
      file.close();
      file = SerialFlashFile();
   }
}

bool openSlot(const char *name, uint32_t requiredSize, SerialFlashFile &outFile) {
   prepareSpiBusForFlash();
   if (!waitFlashReady())
      return false;
   outFile = SerialFlash.open(name);
   if (!outFile || requiredSize == 0 || outFile.size() < requiredSize) {
      if (outFile)
         outFile.close();
      outFile = SerialFlashFile();
      Serial.printf("[FLASH] Required slot is missing or too small: %s (%u bytes required).\n", name, requiredSize);
      return false;
   }
   outFile.seek(0);
   return true;
}

static bool openImageSlot(const char *name, SerialFlashFile &outFile) {
   const uint32_t blockSize = SerialFlash.blockSize();
   const uint32_t requiredSize = alignFlashAddress(IMAGE_SLOT_SIZE, blockSize);
   if (requiredSize == 0 || !openSlot(name, requiredSize, outFile))
      return false;
   if (outFile.size() != requiredSize || outFile.getFlashAddress() % blockSize != 0) {
      Serial.printf("[FLASH] Image slot layout is invalid: %s.\n", name);
      outFile.close();
      outFile = SerialFlashFile();
      return false;
   }
   return true;
}

static bool eraseSlotContents(SerialFlashFile &file, uint32_t eraseLength) {
   const uint32_t blockSize = SerialFlash.blockSize();
   if (!file || blockSize == 0 || file.getFlashAddress() == 0 || file.getFlashAddress() % blockSize != 0 ||
       eraseLength == 0 || eraseLength > file.size() || eraseLength % blockSize != 0) {
      Serial.println("[FLASH] Refusing to erase an invalid or unaligned slot range.");
      return false;
   }
   const uint32_t baseAddress = file.getFlashAddress();
   for (uint32_t offset = 0; offset < eraseLength; offset += blockSize) {
      if (!waitFlashReady())
         return false;
      SerialFlash.eraseBlock(baseAddress + offset);
      if (!waitFlashReady())
         return false;
   }
   file.seek(0);
   return true;
}

struct RawSlot
{
   uint32_t written = 0;       // bytes of the file stored so far
   uint32_t erased = 0;        // bytes from the start of the slot that are erased
   uint32_t blockSize = 65536; // erase unit of the flash
   uint32_t capacity = 0;      // maximum payload bytes allowed in the download slot
   bool overflow = false;      // the file is larger than the slot
};
RawSlot rawSlot;

static uint32_t downloadSlotSize() {
   SerialFlashFile downloadSlot = SerialFlash.open(DOWNLOAD_SLOT_NAME);
   if (!downloadSlot)
      return 0;
   return min(downloadSlot.size(), (uint32_t)MAX_DOWNLOAD_SIZE);
}

static void rawSlotBegin(uint32_t capacity) {
   rawSlot = RawSlot();
   const uint32_t bs = SerialFlash.blockSize();
   if (bs != 0)
      rawSlot.blockSize = bs;
   rawSlot.capacity = min(capacity, saveFile.size());
   saveFile.seek(0);
}

// Appends bytes of the downloaded file to the slot (saveFile).
static bool rawSlotWrite(const uint8_t *data, uint32_t len) {
   if (len == 0)
      return true;
   if (rawSlot.written > rawSlot.capacity || len > rawSlot.capacity - rawSlot.written) {
      rawSlot.overflow = true;
      return false;
   }
   while (rawSlot.erased < rawSlot.written + len) {
      if (!waitFlashReady())
         return false;
      SerialFlash.eraseBlock(saveFile.getFlashAddress() + rawSlot.erased);
      if (!waitFlashReady())
         return false;
      rawSlot.erased += rawSlot.blockSize;
   }
   if (saveFile.write(data, len) != len)
      return false;
   rawSlot.written += len;
   return true;
}

bool hasValidFlashImage(const char *name) {
   prepareSpiBusForFlash();
   StoredPictureFile f(SerialFlash.open(name));
   uint8_t magic[2] = {0xFF, 0xFF};
   const uint32_t minimumSize = f.isEncoded() ? EPD_WIDTH * EPD_HEIGHT / 2 : IMAGE_SLOT_SIZE;
   const bool valid = f && f.size() >= minimumSize &&
                      f.read(magic, 2) == 2 && !(magic[0] == 0xFF && magic[1] == 0xFF);
   if (f)
      f.close();
   return valid;
}

// ---------------------------------------------------------------------------
// Image conversion
//
// Turns a downloaded picture into the display raster (IMG_WIDTH x IMG_HEIGHT,
// 4 bit per pixel, row by row) and dithers it to the display colours.
// A picture larger than the display is scaled down to fit, the aspect ratio is
// kept. A smaller picture keeps its size. The picture is centred, the rest of
// the display stays white.
// ---------------------------------------------------------------------------

struct ImageConversion
{
   int outW = 0; // size of the picture on the display
   int outH = 0;
   int offX = 0;              // left margin (the top margin is written as white rows)
   int rowsWritten = 0;       // display rows written so far
   uint8_t *rowRgb = nullptr; // one picture row: outW pixels, 3 bytes (R, G, B) each
};
ImageConversion conv;

#include "candidate_write.h"

struct RasterChecksum {
   CandidatePageWriter &writer;
   bool retry;
   uint32_t length = 0;
   uint32_t crc = 0;
};
// The converter and its output file are owned by the main loop.
static RasterChecksum *rasterChecksum = nullptr;

static bool writeRasterBytes(const uint8_t *data, uint32_t length) {
   if (!rawOutFile || length == 0 || length > rawOutFile.available()) return false;
   if (!rasterChecksum)
      return rawOutFile.write(data, length) == length && waitFlashReady();
   if (!rasterChecksum->writer.write(rawOutFile, data, length, rasterChecksum->retry)) return false;
   rasterChecksum->length += length;
   rasterChecksum->crc = crc32_le(rasterChecksum->crc, data, length);
   return true;
}

// Writes white display rows until rowsWritten reaches untilRow.
static bool convWriteWhiteRows(int untilRow) {
   uint8_t row[IMG_WIDTH / 2];
   memset(row, 0x66, sizeof(row));
   while (conv.rowsWritten < untilRow && conv.rowsWritten < IMG_HEIGHT) {
      if (!writeRasterBytes(row, sizeof(row)))
         return false;
      conv.rowsWritten++;
   }
   return true;
}

static void convRelease() {
   free(conv.rowRgb);
   conv.rowRgb = nullptr;
}

// Places a picture of the given size on the display and writes the white rows above it.
static bool convBegin(int pictureW, int pictureH) {
   if (pictureW <= 0 || pictureH <= 0)
      return false;

   int outW = pictureW;
   int outH = pictureH;
   if (outW > IMG_WIDTH || outH > IMG_HEIGHT) {
      // too large: scale down to fit, keep the aspect ratio
      if ((int64_t)pictureW * IMG_HEIGHT >= (int64_t)pictureH * IMG_WIDTH) {
         outW = IMG_WIDTH;
         outH = (int)((int64_t)pictureH * IMG_WIDTH / pictureW);
      }
      else {
         outH = IMG_HEIGHT;
         outW = (int)((int64_t)pictureW * IMG_HEIGHT / pictureH);
      }
      if (outW < 1)
         outW = 1;
      if (outH < 1)
         outH = 1;
   }

   convRelease();
   conv.rowRgb = (uint8_t *)malloc(outW * 3);
   if (!conv.rowRgb) {
      Serial.println("[IMAGE] OOM allocating row buffer");
      return false;
   }
   conv.outW = outW;
   conv.outH = outH;
   conv.offX = (IMG_WIDTH - outW) / 2;
   conv.rowsWritten = 0;
   memset(err_curr, 0, sizeof(err_curr));
   memset(err_next, 0, sizeof(err_next));
   Serial.printf("[IMAGE] Picture %dx%d -> %dx%d on the %dx%d display\n", pictureW, pictureH, outW, outH, IMG_WIDTH, IMG_HEIGHT);

   if (!convWriteWhiteRows((IMG_HEIGHT - outH) / 2)) {
      convRelease();
      return false;
   }
   return true;
}

// Dithers the picture row in conv.rowRgb (Floyd-Steinberg) and writes it as one display row.
// The error is only spread inside the picture, so the white margin stays clean.
static bool convWriteRow() {
   if (conv.rowsWritten >= IMG_HEIGHT)
      return false;

   uint8_t out_row[IMG_WIDTH / 2];
   memset(out_row, 0x66, sizeof(out_row));
   const uint8_t *rgb = conv.rowRgb;
   const int lastX = conv.outW - 1;

   for (int x = 0; x <= lastX; x++) {
      int orig_r = rgb[x * 3];
      int orig_g = rgb[x * 3 + 1];
      int orig_b = rgb[x * 3 + 2];

      // Clean white & black threshold to prevent noise from JPEG artifacts
      snapColor(orig_r, orig_g, orig_b);

      int r = orig_r + err_curr[x * 3];
      int g = orig_g + err_curr[x * 3 + 1];
      int b = orig_b + err_curr[x * 3 + 2];

      r = (r < 0) ? 0 : (r > 255) ? 255
                                  : r;
      g = (g < 0) ? 0 : (g > 255) ? 255
                                  : g;
      b = (b < 0) ? 0 : (b > 255) ? 255
                                  : b;

      uint8_t best = findClosestColor(r, g, b);
      int err_r = r - (int)((acep_palette[best] >> 16) & 0xFF);
      int err_g = g - (int)((acep_palette[best] >> 8) & 0xFF);
      int err_b = b - (int)(acep_palette[best] & 0xFF);

      if (x < lastX) {
         err_curr[(x + 1) * 3] += (err_r * 7) >> 4;
         err_curr[(x + 1) * 3 + 1] += (err_g * 7) >> 4;
         err_curr[(x + 1) * 3 + 2] += (err_b * 7) >> 4;
      }
      if (x > 0) {
         err_next[(x - 1) * 3] += (err_r * 3) >> 4;
         err_next[(x - 1) * 3 + 1] += (err_g * 3) >> 4;
         err_next[(x - 1) * 3 + 2] += (err_b * 3) >> 4;
      }
      err_next[x * 3] += (err_r * 5) >> 4;
      err_next[x * 3 + 1] += (err_g * 5) >> 4;
      err_next[x * 3 + 2] += (err_b * 5) >> 4;

      if (x < lastX) {
         err_next[(x + 1) * 3] += (err_r * 1) >> 4;
         err_next[(x + 1) * 3 + 1] += (err_g * 1) >> 4;
         err_next[(x + 1) * 3 + 2] += (err_b * 1) >> 4;
      }

      const int px = conv.offX + x;
      if (px % 2 == 0)
         out_row[px / 2] = (out_row[px / 2] & 0x0F) | (best << 4);
      else
         out_row[px / 2] = (out_row[px / 2] & 0xF0) | (best & 0x0F);
   }

   if (!writeRasterBytes(out_row, sizeof(out_row)))
      return false;
   memcpy(err_curr, err_next, sizeof(err_curr));
   memset(err_next, 0, sizeof(err_next));
   conv.rowsWritten++;
   return true;
}

// Writes the white rows below the picture and closes the display image.
static bool convFinish() {
   const bool rowsWritten = convWriteWhiteRows(IMG_HEIGHT);
   convRelease();
   const bool flashReady = waitFlashReady();
   rawOutFile.close();
   return rowsWritten && flashReady && conv.rowsWritten == IMG_HEIGHT;
}

// --- JPEG ---

// The decoder delivers the picture in strips of one MCU row (up to 16 pixel rows). A strip is
// kept already scaled to conv.outW pixels per row, so its size does not depend on the JPEG.
uint16_t *jpgStrip = nullptr; // RGB565
int jpgStripRows = 0;         // rows the strip buffer holds
int jpgStripY = 0;            // decoded row of the first strip row
int jpgStripH = 0;            // strip rows in use
int jpgDecW = 0;              // size the decoder delivers (after its own 1/2, 1/4 or 1/8 scaling)
int jpgDecH = 0;
int jpgNextRow = 0; // next picture row to write

bool jpgFlushStrip() {
   for (int y = 0; y < jpgStripH; y++) {
      const int decY = jpgStripY + y;
      // every picture row that takes its pixels from this decoded row
      while (jpgNextRow < conv.outH && (int)((int64_t)jpgNextRow * jpgDecH / conv.outH) <= decY) {
         const uint16_t *src = jpgStrip + y * conv.outW;
         uint8_t *dst = conv.rowRgb;
         for (int x = 0; x < conv.outW; x++) {
            const uint16_t c = src[x];
            *dst++ = (c & 0xF800) >> 8;
            *dst++ = (c & 0x07E0) >> 3;
            *dst++ = (c & 0x001F) << 3;
         }
         if (!convWriteRow()) {
            return false;
         }
         jpgNextRow++;
      }
   }
   jpgStripH = 0;
   return true;
}

int JPEGDraw(JPEGDRAW *pDraw) {
   if (pDraw->y != jpgStripY && jpgStripH > 0) {
      if (!jpgFlushStrip())
         return 0;
   }
   jpgStripY = pDraw->y;

   const int x0 = pDraw->x;
   int w = pDraw->iWidthUsed;
   if (x0 + w > jpgDecW)
      w = jpgDecW - x0;
   const int h = (pDraw->iHeight < jpgStripRows) ? pDraw->iHeight : jpgStripRows;
   if (x0 < 0 || w <= 0 || h <= 0)
      return 1;
   jpgStripH = h;

   // picture columns that take their pixel from this block (decoded columns x0 .. x0 + w - 1)
   int ox = (int)(((int64_t)x0 * conv.outW + jpgDecW - 1) / jpgDecW);
   for (; ox < conv.outW; ox++) {
      const int sx = (int)((int64_t)ox * jpgDecW / conv.outW);
      if (sx >= x0 + w)
         break;
      if (sx < x0)
         continue;
      const uint16_t *src = pDraw->pPixels + (sx - x0);
      uint16_t *dst = jpgStrip + ox;
      for (int y = 0; y < h; y++) {
         dst[y * conv.outW] = src[y * pDraw->iWidth];
      }
   }
   return 1;
}

static bool convertJpeg(const char *rawFileName, const char *outFileName) {
   if (!jpeg.open(rawFileName, myOpen, myClose, myRead, mySeek, JPEGDraw)) {
      Serial.printf("[IMAGE] JPEG not readable (decoder error %d)\n", jpeg.getLastError());
      return false;
   }

   const int w = jpeg.getWidth();
   const int h = jpeg.getHeight();
   if (w <= 0 || h <= 0 || w > 16384 || h > 16384 ||
       !openImageSlot(outFileName, rawOutFile) || !eraseSlotContents(rawOutFile, rawOutFile.size())) {
      jpeg.close();
      return false;
   }
   bool ok = convBegin(w, h);
   int shift = 0; // the decoder can deliver 1/2, 1/4 or 1/8 of the size

   if (ok) {
      if (jpeg.getJPEGType() == JPEG_MODE_PROGRESSIVE) {
         // JPEGDEC only decodes the first scan of a progressive JPEG: 1/8 of the resolution
         Serial.println("[IMAGE] Progressive JPEG: decoded at 1/8 resolution, use a baseline JPEG for full quality");
         shift = 3;
      }
      else {
         // as small as possible, but not smaller than the picture on the display
         while (shift < 3 && (w >> (shift + 1)) >= conv.outW && (h >> (shift + 1)) >= conv.outH) {
            shift++;
         }
      }
      jpgDecW = (w + (1 << shift) - 1) >> shift;
      jpgDecH = (h + (1 << shift) - 1) >> shift;
      // an MCU row is 16 pixel rows high if the colour is subsampled vertically, otherwise 8
      const int mcuRows = ((jpeg.getSubSample() & 0x0F) == 2) ? 16 : 8;
      jpgStripRows = mcuRows >> shift;
      jpgStrip = (uint16_t *)malloc((size_t)jpgStripRows * conv.outW * sizeof(uint16_t));
      if (!jpgStrip) {
         Serial.println("[IMAGE] OOM allocating JPEG strip buffer");
         ok = false;
      }
   }

   if (ok) {
      static const int scaleOptions[4] = {0, JPEG_SCALE_HALF, JPEG_SCALE_QUARTER, JPEG_SCALE_EIGHTH};
      jpgStripY = 0;
      jpgStripH = 0;
      jpgNextRow = 0;
      ok = (jpeg.decode(0, 0, scaleOptions[shift]) == 1);
      if (ok)
         ok = jpgFlushStrip();
      else
         Serial.printf("[IMAGE] JPEG decoding failed (decoder error %d)\n", jpeg.getLastError());
   }

   jpeg.close();
   free(jpgStrip);
   jpgStrip = nullptr;

   if (!ok) {
      convRelease();
      discardFlashSlot(rawOutFile);
      return false;
   }
   return convFinish();
}

// --- BMP and raw display images ---

// Copies a file that already is a display image (pre-dithered BMP of the display size, raw payload).
template<typename ImageFile>
static bool copyDisplayImage(ImageFile &inFile, const char *outFileName) {
   const uint32_t remainingBytes = (lastDownloadedBytes > 0 && lastDownloadedBytes <= inFile.size())
                                       ? lastDownloadedBytes
                                       : (inFile.size() == (uint32_t)IMG_WIDTH * IMG_HEIGHT / 2 ? inFile.size() : 0);
   if (remainingBytes == 0 || remainingBytes > IMAGE_SLOT_SIZE)
      return false;
   if (!openImageSlot(outFileName, rawOutFile) || !eraseSlotContents(rawOutFile, rawOutFile.size()))
      return false;
   inFile.seek(0);
   uint8_t buf[2048];

   uint32_t remaining = remainingBytes;
   bool ok = true;
   while (remaining > 0) {
      const uint32_t chunk = (remaining < sizeof(buf)) ? remaining : sizeof(buf);
      if (inFile.read(buf, chunk) != chunk || !writeRasterBytes(buf, chunk)) {
         ok = false;
         break;
      }
      remaining -= chunk;
   }
   ok = ok && remaining == 0 && waitFlashReady();
   rawOutFile.close();
   return ok;
}

static uint16_t readLe16(const uint8_t *p) {
   return (uint16_t)(p[0] | (p[1] << 8));
}

static uint32_t readLe32(const uint8_t *p) {
   return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

// Uncompressed BMP with 4, 24 or 32 bit per pixel, any size, stored top-down or bottom-up.
template<typename ImageFile>
static bool convertBmp(ImageFile &inFile, const char *outFileName) {
   uint8_t header[54];
   inFile.seek(0);
   if (inFile.read(header, sizeof(header)) != sizeof(header))
      return false;

   const uint32_t pixelOffset = readLe32(header + 10);
   const uint32_t dibSize = readLe32(header + 14);
   const int32_t width = (int32_t)readLe32(header + 18);
   const int32_t rawHeight = (int32_t)readLe32(header + 22);
   const uint16_t bpp = readLe16(header + 28);
   const uint32_t compression = readLe32(header + 30);
   const uint32_t colorsUsed = readLe32(header + 46);
   if (rawHeight == INT32_MIN) return false;
   const bool topDown = rawHeight < 0;
   const int32_t height = topDown ? -rawHeight : rawHeight;

   const bool formatOk = (bpp == 4 || bpp == 24 || bpp == 32) && (compression == 0 || (compression == 3 && bpp == 32));
   if (dibSize < 40 || !formatOk || width <= 0 || height <= 0 || width > 16384 || height > 16384) {
      Serial.printf("[IMAGE] Unsupported BMP (%ldx%ld, %u bit, compression %lu)\n", (long)width, (long)rawHeight, bpp, (unsigned long)compression);
      return false;
   }

   const uint32_t stride = (((uint32_t)width * bpp + 31) / 32) * 4; // rows are padded to 4 bytes
   const uint32_t fileLen = (lastDownloadedBytes > 0 && lastDownloadedBytes <= inFile.size())
                                ? lastDownloadedBytes
                                : (inFile.size() == (uint32_t)IMG_WIDTH * IMG_HEIGHT / 2 ? inFile.size() : 0);
   const uint32_t paletteEntries = bpp == 4 ? (colorsUsed ? colorsUsed : 16) : 0;
   const uint64_t metadataEnd = 14ULL + dibSize + 4ULL * paletteEntries +
                                (compression == 3 && dibSize == 40 ? 12 : 0);
   if (readLe16(header + 26) != 1 || readLe32(header + 2) != fileLen || paletteEntries > 16 ||
       metadataEnd > pixelOffset || (uint64_t)pixelOffset + (uint64_t)stride * height > fileLen) {
      Serial.println("[IMAGE] BMP is incomplete");
      return false;
   }

   if (compression == 3) {
      uint8_t masks[12];
      inFile.seek(54);
      if ((dibSize != 40 && dibSize < 52) || inFile.read(masks, sizeof(masks)) != sizeof(masks) ||
          readLe32(masks) != 0xff0000 || readLe32(masks + 4) != 0xff00 || readLe32(masks + 8) != 0xff) return false;
   }

   Serial.printf("[IMAGE] %u-bit BMP, %s rows.\n", bpp, topDown ? "top-down" : "bottom-up");

   // colour table of a 4-bit BMP (blue, green, red, reserved)
   uint8_t palette[16][3];
   memset(palette, 0, sizeof(palette));
   if (bpp == 4) {
      const uint32_t colors = (colorsUsed > 0 && colorsUsed < 16) ? colorsUsed : 16;
      uint8_t entry[4];
      inFile.seek(14 + dibSize);
      for (uint32_t i = 0; i < colors; i++) {
         if (inFile.read(entry, 4) != 4)
            return false;
         palette[i][0] = entry[2];
         palette[i][1] = entry[1];
         palette[i][2] = entry[0];
      }
      if (topDown && width == IMG_WIDTH && height == IMG_HEIGHT && colors >= 7) {
         bool nativePalette = true;
         for (uint32_t i = 0; i <= 6; ++i) {
            const uint32_t rgb = (uint32_t(palette[i][0]) << 16) | (uint32_t(palette[i][1]) << 8) | palette[i][2];
            if (i != 4 && rgb != acep_palette[i]) nativePalette = false;
         }
         if (nativePalette) {
            uint8_t pixels[512];
            inFile.seek(pixelOffset);
            uint32_t remaining = stride * height;
            bool nativePixels = true;
            while (remaining && nativePixels) {
               const uint32_t count = min(remaining, (uint32_t)sizeof(pixels));
               if (inFile.read(pixels, count) != count) return false;
               for (uint32_t i = 0; i < count; ++i) {
                  const uint8_t left = pixels[i] >> 4, right = pixels[i] & 15;
                  if (left >= colors || right >= colors) return false;
                  if (left == 4 || left > 6 || right == 4 || right > 6) nativePixels = false;
               }
               remaining -= count;
            }
            if (nativePixels) {
               Serial.println("[IMAGE] Copying native panel BMP.");
               return copyDisplayImage(inFile, outFileName);
            }
         }
      }
   }

   uint8_t *srcRow = (uint8_t *)malloc(stride);
   if (!srcRow) {
      Serial.println("[IMAGE] OOM allocating BMP row buffer");
      return false;
   }
   if (!openImageSlot(outFileName, rawOutFile) || !eraseSlotContents(rawOutFile, rawOutFile.size())) {
      free(srcRow);
      return false;
   }
   if (!convBegin(width, height)) {
      free(srcRow);
      discardFlashSlot(rawOutFile);
      return false;
   }

   const int bytesPerPixel = bpp / 8;
   bool ok = true;
   for (int oy = 0; oy < conv.outH && ok; oy++) {
      const int sy = (int)((int64_t)oy * height / conv.outH);
      const uint32_t fileRow = topDown ? (uint32_t)sy : (uint32_t)(height - 1 - sy);
      inFile.seek(pixelOffset + fileRow * stride);
      if (inFile.read(srcRow, stride) != stride) {
         ok = false;
         break;
      }

      uint8_t *dst = conv.rowRgb;
      for (int ox = 0; ox < conv.outW; ox++) {
         const int sx = (int)((int64_t)ox * width / conv.outW);
         if (bpp == 4) {
            const uint8_t index = (sx % 2 == 0) ? (srcRow[sx / 2] >> 4) : (srcRow[sx / 2] & 0x0F);
            if (index >= paletteEntries) { ok = false; break; }
            *dst++ = palette[index][0];
            *dst++ = palette[index][1];
            *dst++ = palette[index][2];
         }
         else {
            const uint8_t *p = srcRow + sx * bytesPerPixel; // blue, green, red
            *dst++ = p[2];
            *dst++ = p[1];
            *dst++ = p[0];
         }
      }
      if (ok && !convWriteRow())
         ok = false;
   }
   free(srcRow);

   if (!ok) {
      convRelease();
      discardFlashSlot(rawOutFile);
      return false;
   }
   return convFinish();
}

static bool validateRawDisplayImage(SerialFlashFile &inFile) {
   const uint32_t fileLen = (lastDownloadedBytes > 0 && lastDownloadedBytes <= inFile.size()) ? lastDownloadedBytes : inFile.size();
   const uint32_t expectedBytes = (uint32_t)IMG_WIDTH * IMG_HEIGHT / 2;
   if (fileLen != expectedBytes) {
      Serial.printf("[IMAGE] Raw payload size mismatch (%lu / %lu bytes).\n", (unsigned long)fileLen, (unsigned long)expectedBytes);
      return false;
   }
   inFile.seek(0);
   uint8_t buffer[2048];
   uint32_t remaining = fileLen;
   while (remaining > 0) {
      const uint32_t chunk = remaining < sizeof(buffer) ? remaining : sizeof(buffer);
      if (inFile.read(buffer, chunk) != chunk)
         return false;
      for (uint32_t i = 0; i < chunk; i++) {
         const uint8_t high = buffer[i] >> 4;
         const uint8_t low = buffer[i] & 0x0F;
         if ((high != 0 && high != 1 && high != 2 && high != 3 && high != 5 && high != 6) ||
             (low != 0 && low != 1 && low != 2 && low != 3 && low != 5 && low != 6)) {
            Serial.println("[IMAGE] Raw payload contains an unsupported color code.");
            return false;
         }
      }
      remaining -= chunk;
   }
   inFile.seek(0);
   return true;
}

static bool copyStagedImageToSlot(const char *sourceName, const char *outFileName, uint32_t sourceBytes) {
   SerialFlashFile source = SerialFlash.open(sourceName);
   if (!source)
      return false;
   const uint32_t expectedBytes = (uint32_t)IMG_WIDTH * IMG_HEIGHT / 2;
   if (sourceBytes != expectedBytes || sourceBytes > source.size()) {
      source.close();
      return false;
   }
   const uint32_t savedDownloadedBytes = lastDownloadedBytes;
   lastDownloadedBytes = sourceBytes;
   const bool valid = validateRawDisplayImage(source);
   lastDownloadedBytes = savedDownloadedBytes;
   if (!valid) {
      source.close();
      return false;
   }
   if (!openImageSlot(outFileName, rawOutFile) || !eraseSlotContents(rawOutFile, rawOutFile.size())) {
      source.close();
      return false;
   }
   source.seek(0);
   uint8_t buffer[2048];
   uint32_t remaining = sourceBytes;
   bool ok = true;
   while (remaining > 0) {
      const uint32_t chunk = remaining < sizeof(buffer) ? remaining : sizeof(buffer);
      if (source.read(buffer, chunk) != chunk || rawOutFile.write(buffer, chunk) != chunk) {
         ok = false;
         break;
      }
      remaining -= chunk;
   }
   ok = ok && remaining == 0 && waitFlashReady();
   source.close();
   rawOutFile.close();
   return ok;
}

bool processImageFile(const char *rawFileName, const char *outFileName) {
   SerialFlashFile inFile = SerialFlash.open(rawFileName);
   if (!inFile)
      return false;
   uint8_t magic[2] = {0, 0};
   inFile.read(magic, 2);
   Serial.printf("[IMAGE] Read magic: 0x%02X 0x%02X from file '%s'\n", magic[0], magic[1], rawFileName);

   bool ok = false;
   if (magic[0] == 0xFF && magic[1] == 0xD8) {
      Serial.println("[IMAGE] JPEG detected. Dithering on-device...");
      inFile.close(); // the decoder opens the file itself
      return convertJpeg(rawFileName, outFileName);
   }
   else if (magic[0] == 'B' && magic[1] == 'M') {
      ok = convertBmp(inFile, outFileName);
   }
   else if (magic[0] == 0x66 && magic[1] == 0x66) {
      Serial.println("[IMAGE] Raw dithered payload detected.");
      ok = validateRawDisplayImage(inFile) && copyDisplayImage(inFile, outFileName);
   }

   inFile.close();
   return ok;
}

// Power supply display
#ifdef EPD_TYPE_13INCH
bool powerSupplyDisplay(bool enable) {
   bool tempState = systemData.displayPowerOn;
   if (enable) {
      pinMode(DISP_POWER, OUTPUT);
      digitalWrite(DISP_POWER, HIGH);
      systemData.displayPowerOn = true;
   }
   else {
      pinMode(DISP_POWER, INPUT);
      gpio_set_level((gpio_num_t)DISP_POWER, 0);
      systemData.displayPowerOn = false;
   }
   if (tempState != systemData.displayPowerOn) {
      if (enable) {
         Serial.printf("[POWER] Supply ON\n");
         delay(100);
#ifndef PANEL_TRUST_CONFIG
         sdInit();
#endif
      }
      return true;
   }
   else {
      return false;
   }
}
#else
bool powerSupplyDisplay(bool enable) {
   return true;
}
#endif

void WiFiEvent(WiFiEvent_t event) {
   switch (event) {
   case ARDUINO_EVENT_WIFI_STA_GOT_IP:
      if (DEBUG_FLAG)
         Serial.println("[NETWORK] WiFi connected");
      Serial.printf("[NETWORK] IP address: ");
      Serial.println(WiFi.localIP());

      if (wifiSettings.wifiIsConnected != true) {
         wifiSettings.wifiIsConnected = true;
         if (wifiSettings.bleInitOk) {
            uint8_t val = 1;
            wifiConnectedCharacteristic->setValue(&val, 1);
            wifiConnectedCharacteristic->notify();

            if (wifiInfoCharacteristic) {
               JsonDocument doc;
               doc["ip"] = WiFi.localIP().toString();
               doc["rssi"] = WiFi.RSSI();
               doc["ssid"] = WiFi.SSID(); // shown by the web UI next to the IP address
               String json;
               serializeJson(doc, json);
               wifiInfoCharacteristic->setValue(json.c_str());
               wifiInfoCharacteristic->notify();
            }
         }
      }

      break;
   case ARDUINO_EVENT_WIFI_STA_DISCONNECTED:
      Serial.println("[NETWORK] WiFi lost connection");
      wifiSettings.wifiOnboardingFailed = true;
      if (wifiSettings.wifiIsConnected != false) {
         wifiSettings.wifiIsConnected = false;
         if (wifiSettings.bleInitOk) {
            uint8_t val = 0;
            wifiConnectedCharacteristic->setValue(&val, 1);
            wifiConnectedCharacteristic->notify();

            if (wifiInfoCharacteristic) {
               wifiInfoCharacteristic->setValue("{}");
               wifiInfoCharacteristic->notify();
            }
         }
      }
      break;
   default:
      break;
   }
}

// Restarts into the download mode of the ROM, as if the boot button was held during a reset.
void rebootIntoRomBootloader() {
   Serial.println("[SYSTEM] Rebooting into ROM Download Bootloader...");
   Serial.flush();
   delay(100);
#ifdef LP_AON_SYS_CFG_REG
   REG_WRITE(LP_AON_SYS_CFG_REG, REG_READ(LP_AON_SYS_CFG_REG) | LP_AON_FORCE_DOWNLOAD_BOOT);
#endif
   esp_restart();
}

void checkSerialBootloaderCommand() {
   static SerialLine<2048> input;
   while (Serial.available()) {
      const int received = Serial.read();
      const auto event = input.feed(static_cast<char>(received));
      if (event == SerialLine<2048>::Event::Bootloader && systemData.usbConnected) {
         Serial.println("[MAIN] Bootloader command 'B' received via Serial!");
         rebootIntoRomBootloader();
      }
      else if (event == SerialLine<2048>::Event::Line) {
         handleSerialCommand(input.line());
         input.reset();
         if (forceExitSetup || fwRebootPending) break;
      }
      else if (event == SerialLine<2048>::Event::Invalid) {
         serialError("INPUT", "Invalid character or line longer than 2048 bytes; discarded");
      }
   }
}

void timeoutFailsafe(int time) {
   Serial.println("[MAIN] Timeout Failsafe");

   gotToDeepSleep(DEFAULT_SLEEP, true, false);
}

void ledBlinkFunctionOff() {
   analogWrite(LED_PIN, 0);
   perdiodicLedOff.detach();
}

void ledBlinkFunction() {
   analogWrite(LED_PIN, systemData.ledDimValue);
   perdiodicLedOff.attach_ms(periodicLedTimeout * 0.2, ledBlinkFunctionOff);
}

// set blink with timeout in ms
void ledBlink(int timeout, bool on, int dimValue) {
   pinMode(LED_PIN, OUTPUT);
   if (dimValue > 100)
      dimValue = 100;
   if (dimValue < 0)
      dimValue = 0;
   systemData.ledDimValue = (dimValue * 255) / 100;
   static bool statusLogged = false;
   static bool lastOn = false;
   static int lastTimeout = 0;
   static int lastDimValue = 0;
   if (DEBUG_FLAG && (!statusLogged || on != lastOn ||
                      (on && (timeout != lastTimeout || dimValue != lastDimValue)))) {
      Serial.printf("[LED] Set DIM: %d Set Time: %d On: %d (dimInput:%d)\n", systemData.ledDimValue, timeout, on, dimValue);
      statusLogged = true;
      lastOn = on;
      lastTimeout = timeout;
      lastDimValue = dimValue;
   }

   if (on) {
      if (timeout <= 0) {
         perdiodicLed.detach();
         perdiodicLedOff.detach();
         analogWrite(LED_PIN, systemData.ledDimValue); // Dim brightness (0-255)
         return;
      }
      periodicLedIsOn = true;
      periodicLedTimeout = timeout * 2;
      perdiodicLed.attach_ms(periodicLedTimeout, ledBlinkFunction);
   }
   else {
      perdiodicLed.detach();
      perdiodicLedOff.detach();
      analogWrite(LED_PIN, 0);
      delay(periodicLedTimeout * 0.3);
      analogWrite(LED_PIN, 0);
      periodicLedIsOn = false;
   }
}

int readVDD(bool singleReading, bool logReading = true) {
   pinMode(BAT_VOLT_EN_PIN, OUTPUT);
#ifdef EPD_TYPE_13INCH
   digitalWrite(BAT_VOLT_EN_PIN, HIGH);
#else
   digitalWrite(BAT_VOLT_EN_PIN, LOW);
#endif
   delay(3);
   int retries = 1;
   if (!singleReading) {
      retries = 5;
   }
   float rawValue = 0;
   int count = 0;
   for (size_t i = 0; i < retries; i++) {
      float readValue = analogRead(BAT_VOLT_SENSE_PIN);
      delayMicroseconds(18000);
      rawValue += readValue;
      count++;
   }
   if (count > 0) {
      rawValue = rawValue / count;
   }
   pinMode(BAT_VOLT_EN_PIN, INPUT);
   int vdd = int(round(rawValue * VDD_CORRECTION_FACTOR));
   static int lastLoggedVoltage = 0;
   if (logReading && (lastLoggedVoltage == 0 || abs(vdd - lastLoggedVoltage) >= 500)) {
      Serial.printf("[BAT] ADC Raw: %.1f -> VDD: %d mV\n", rawValue, vdd);
      lastLoggedVoltage = vdd;
   }
   return vdd;
}

bool EepromInit(int size) {
   if (!EEPROM.begin(size)) { // Init EEPROM
      Serial.println("[MEM] failed to init EEPROM");
      delay(1000);
      return false;
   }
   else {
      Serial.println("[MEM] EEPROM init OK");
      return true;
   }
}

bool EepromClear() {
   char resetValue = 0;
   for (int i = 0; i < EEPROM_SIZE; i++) {
      EEPROM.write(i, resetValue);
   }
   Serial.println("[MEM] EEPROM clear OK");
   return true;
}

// Stores a string of at most maxLen characters plus terminator, so a long
// value can never run into the neighbouring EEPROM field.
void writeStringToFlash(const char *toStore, int startAddr, int maxLen, bool commit) {
   int len = strlen(toStore);
   if (len > maxLen) {
      Serial.printf("[MEM] WARNING: String at EEPROM %d truncated (%d > %d)\n", startAddr, len, maxLen);
      len = maxLen;
   }
   for (int i = 0; i < len; i++) {
      EEPROM.write(startAddr + i, toStore[i]);
   }
   EEPROM.write(startAddr + len, '\0');
   if (commit)
      EEPROM.commit();
}

String readStringFromFlash(int startAddr) {
   char in[129];
   int i = 0;
   for (; i < 128; i++) {
      char c = EEPROM.read(startAddr + i);
      if (c == '\0' || c == (char)0xFF) {
         break;
      }
      in[i] = c;
   }
   in[i] = '\0';

   return String(in);
}

int readIntFromFlash(int addr) {
   DataLayout data3;
   EEPROM.get(addr, data3);
   return data3.integer;
}

// The charger must never run unless the user switched "Charger Mode" on (normal batteries must
// not be charged). So only a clean 1 in an initialised memory counts as on; an empty, older or
// damaged memory means off.
bool storedChargerMode() {
   return EEPROM.read(499) == 42 && readIntFromFlash(EEPROM_SETTINGS_ADR + 550) == 1;
}

// Writes exactly the 4 bytes of the value. (Writing the whole 8 byte DataLayout
// put 4 uninitialised bytes into the field that follows 5 bytes later.)
void writeIntToFlash(int value, int startAddr, bool commit) {
   EEPROM.put(startAddr, value);
   if (commit)
      EEPROM.commit();
}

bool saveSettingsToFlash(int startAddr) {
   // All fields go to flash in one commit, so a power cut (or a press of the reset
   // button) while saving leaves either the old or the new settings, never a mix.
   const int maxLen = MAX_SETTING_STRING_LEN;
   writeIntToFlash(settings.showBatteryWarning, startAddr + 5, false);
   writeIntToFlash(settings.showWifiWarning, startAddr + 10, false);
   writeIntToFlash(settings.sleepDisabled, startAddr + 15, false);
   writeIntToFlash(settings.imageMode, startAddr + 20, false);
   writeStringToFlash(settings.downloadUrl.c_str(), startAddr + 25, maxLen, false);
   // Mark a validator issued for a verified image. Older firmware replaces this
   // field on its next successful download, invalidating the proof on upgrade.
   String storedValidator = settings.lastModified;
   if (activeImageDigest.length() == 44 && storedValidator.length()) {
      storedValidator = storedValidator.length() + 2 <= maxLen ? "v:" + storedValidator : String("");
   }
   writeStringToFlash(storedValidator.c_str(), startAddr + 155, maxLen, false);
   writeStringToFlash(activeImageDigest.c_str(), IMAGE_DIGEST_ADDRESS, 44, false);
   writeStringToFlash(settings.httpAuthUser.c_str(), startAddr + 285, maxLen, false);
   writeStringToFlash(settings.httpAuthPassword.c_str(), startAddr + 415, maxLen, false);
   writeIntToFlash(settings.motionWakeup, startAddr + 545, false);
   writeIntToFlash(settings.chargerMode, startAddr + 550, false);
   writeStringToFlash(settings.settingsUrl.c_str(), startAddr + 555, maxLen, false);
   writeStringToFlash(settings.settingsLastModified.c_str(), startAddr + 685, maxLen, false);
   writeIntToFlash(settings.autoRotation, startAddr + 815, false);
   writeIntToFlash(settings.requireImageDigest ? 1 : 0, startAddr + 820, false);
   writeIntToFlash(settings.activeSlot == 1 ? 1 : 0, startAddr + 824, false);
   writeIntToFlash(settings.manualOrientation == 1 ? 1 : 0, startAddr + 828, false);
   const bool saved = EEPROM.commit();
   Serial.println(saved ? "[MEM] Settings saved to EEPROM" : "[MEM] Saving settings failed");
   return saved;
}

void restoreSettingsToFlash(int startAddr) {
   wifiSettings.ssid = readStringFromFlash(0);
   wifiSettings.pss = readStringFromFlash(40);
   settings.timeout = storeSleepTimeMem(0);
   settings.showBatteryWarning = readIntFromFlash(startAddr + 5);
   settings.showWifiWarning = readIntFromFlash(startAddr + 10);
   settings.sleepDisabled = readIntFromFlash(startAddr + 15);
   settings.imageMode = readIntFromFlash(startAddr + 20);
   settings.downloadUrl = readStringFromFlash(startAddr + 25);
   settings.lastModified = readStringFromFlash(startAddr + 155);
   activeImageDigest = "";
   if (settings.lastModified.startsWith("v:")) {
      settings.lastModified.remove(0, 2);
      activeImageDigest = readStringFromFlash(IMAGE_DIGEST_ADDRESS);
   }
   settings.httpAuthUser = readStringFromFlash(startAddr + 285);
   settings.httpAuthPassword = readStringFromFlash(startAddr + 415);
   settings.motionWakeup = readIntFromFlash(startAddr + 545);
   settings.chargerMode = storedChargerMode();
   settings.settingsUrl = readStringFromFlash(startAddr + 555);
   settings.settingsLastModified = readStringFromFlash(startAddr + 685);
   int autoRot = readIntFromFlash(startAddr + 815);
   settings.autoRotation = (autoRot == 0) ? false : true;
#ifdef PANEL_TRUST_CONFIG
   settings.requireImageDigest = true;
   EEPROM.get(PROFILE_REVISION_ADDRESS, activeProfileRevision);
   if (activeProfileRevision == UINT32_MAX) activeProfileRevision = 0;
   if (!activeProfileRevision) settings.settingsLastModified = "";
#else
   settings.requireImageDigest = readIntFromFlash(startAddr + 820) == 1;
#endif
   const int activeSlot = readIntFromFlash(startAddr + 824);
   settings.activeSlot = (activeSlot == 1) ? 1 : 0;
   settings.manualOrientation = readIntFromFlash(startAddr + 828) == 1 ? 1 : 0;
   Serial.println("[MEM] Settings restored from EEPROM");
   if (DEBUG_FLAG) {
      Serial.printf("[MEM] Settings - BatteryWarning: %d WifiWarning: %d SleepDisabled: %d ImageMode: %d MotionWakeup: %d ChargerMode: %d\n", settings.showBatteryWarning, settings.showWifiWarning, settings.sleepDisabled, settings.imageMode, settings.motionWakeup, settings.chargerMode);
   }
}

// Device status for the server, sent with every request to the image and settings URL.
// The values are the ones taken at wake-up (battery voltage before WiFi was switched on).
void addTelemetryHeaders(HTTPClient &http) {
#ifdef PANEL_TRUST_CONFIG
   http.addHeader("X-Panel-Profile-Revision", String(activeProfileRevision));
   const bool journalValid = renderJournalStorageOk && validRenderJournal(renderJournal);
   http.addHeader("X-Panel-Render-Stage", journalValid ? renderStageName(renderJournal.stage) : "none");
   if (journalValid) http.addHeader("X-Panel-Render-Attempt", String(renderJournal.attempt));
   if (lastUpdateDiagnostics.valid) {
      const int result = lastUpdateDiagnostics.downloadResult < 0 ? lastUpdateDiagnostics.downloadResult : lastUpdateDiagnostics.renderResult;
      http.addHeader("X-Panel-Update-Result", String(result));
   }
   if (journalValid && renderJournal.stage == RenderStage::Complete && renderJournal.target == DISPLAY_PICTURE &&
       renderJournal.slot == settings.activeSlot && !newImageNeedsRender() && activeImageDigest.length() == 44 &&
       EEPROM.read(EEPROM_DISPLAY_CONTENT_ADR) == DISPLAY_PICTURE && settings.lastModified.startsWith("etag:")) {
      http.addHeader("X-Panel-Displayed-ETag", settings.lastModified.substring(5));
   }
#endif
   http.addHeader("X-OpenPaper-Battery-Millivolts", String(systemData.vddValue));
   http.addHeader("X-OpenPaper-USB-Connected", systemData.usbConnected ? "1" : "0");
   http.addHeader("X-OpenPaper-Charging", systemData.charging ? "1" : "0");
   http.addHeader("X-OpenPaper-Firmware-Version", SOFTWARE_VERSION);
#ifdef EPD_TYPE_13INCH
   http.addHeader("X-OpenPaper-Display", "epd13");
#else
   http.addHeader("X-OpenPaper-Display", "epd7");
#endif
   const char *wakeup = "reset";
   if (systemData.wakeupCause == wakeup_reason_t::BUTTON)
      wakeup = "button";
   else if (systemData.wakeupCause == wakeup_reason_t::MOTION)
      wakeup = "motion";
   else if (systemData.wakeupCause == wakeup_reason_t::TIMER)
      wakeup = "timer";
   else if (systemData.wakeupCause == wakeup_reason_t::USB_RESTORED)
      wakeup = "usb-restored";
   http.addHeader("X-OpenPaper-Wakeup", wakeup);
   http.addHeader("X-OpenPaper-WiFi-RSSI", String(WiFi.RSSI()));
   if (systemData.deviceOrientation >= 0) // -1: the sensor gave no valid reading
      http.addHeader("X-OpenPaper-Orientation", String(systemData.deviceOrientation));
}

// "https://nas.local:8080/dir/file" -> "https://nas.local:8080"
static String urlOrigin(const String &url) {
   const int schemeEnd = url.indexOf("://");
   if (schemeEnd < 0)
      return "";
   int end = url.length();
   for (const char *stop = "/?#"; *stop; stop++) {
      const int i = url.indexOf(*stop, schemeEnd + 3);
      if (i >= 0 && i < end)
         end = i;
   }
   String origin = url.substring(0, end);
   origin.toLowerCase();
   return origin;
}

// sendAuth: send the HTTP login of the picture download with the request
String getRedirect(String url, bool sendAuth = true) {
#ifdef PANEL_TRUST_CONFIG
   return url;
#else
   // Redirects within one protocol are followed by the download itself. Only the change from
   // http:// to https:// needs this extra request.
   if (!url.startsWith("http://"))
      return url;
   WiFiClientSecure secureClient;
   secureClient.setInsecure();
   HTTPClient http;
   http.setFollowRedirects(HTTPC_DISABLE_FOLLOW_REDIRECTS);
   if (url.indexOf("https:") >= 0) {
      http.begin(secureClient, url);
   }
   else {
      http.begin(url);
   }

   if (sendAuth && settings.httpAuthUser.length() > 0) {
      http.setAuthorization(settings.httpAuthUser.c_str(), settings.httpAuthPassword.c_str());
   }

   const char *headerkeys[] = {"Location"};
   size_t headerkeyssize = sizeof(headerkeys) / sizeof(char *);
   http.collectHeaders(headerkeys, headerkeyssize);
   addTelemetryHeaders(http);
   int httpCode = http.GET();

   if (httpCode > 0) {
      if (httpCode == HTTP_CODE_MOVED_PERMANENTLY) {
         String urlNew = http.header("Location").c_str();
         Serial.println("[NETWORK] Redirect with 301");
         http.end();
         return urlNew;
      }
   }
   return url;
#endif
}

// loadImageFromWeb removed from here since it's defined later

#ifndef PANEL_TRUST_CONFIG
uint16_t getBleMaxChunkPayload(NimBLEConnInfo &connInfo) {
   uint16_t mtu = pServer ? pServer->getPeerMTU(connInfo.getConnHandle()) : blePeerMtu;
   if (mtu < 23)
      mtu = blePeerMtu;
   if (mtu < 23)
      mtu = 247;
   uint16_t maxAtt = (mtu - 3 > 512) ? 512 : (mtu - 3);
   uint16_t payload = (maxAtt > 496 + 4) ? 496 : ((maxAtt > 4) ? ((maxAtt - 4) & ~1) : 20);
   return payload;
}

class ServerCallbacks : public NimBLEServerCallbacks
{
   void onConnect(NimBLEServer *pServer, NimBLEConnInfo &connInfo) override {
      if (serialConsoleActive) {
         pServer->disconnect(connInfo.getConnHandle());
         return;
      }
      Serial.printf("\n[BLE]Client address: %s\n", connInfo.getAddress().toString().c_str());
      pServer->updateConnParams(connInfo.getConnHandle(), 6, 12, 0, 400);
      uint16_t peerMtu = pServer->getPeerMTU(connInfo.getConnHandle());
      if (peerMtu >= 23)
         blePeerMtu = peerMtu;
      bleLastActivity = millis();
      isBleClientConnected = true;
      if (wifiSettings.bleInitOk && !serialConsoleActive) {
         Serial.printf("[BLE] restart advertising...\n[");
         NimBLEDevice::startAdvertising();
      }
   }
   void onDisconnect(NimBLEServer *pServer, NimBLEConnInfo &connInfo, int reason) override {
      Serial.printf("\n[BLE] Client disconnected");
      isBleClientConnected = false;
      lastDisconnectTime = millis();
      if (bleFile) {
         Serial.println("\n[BLE] Upload interrupted by disconnect; discarding slot.");
         discardFlashSlot(bleFile);
      }
      if (fwUpdateInProgress) {
         Update.abort();
         fwUpdateInProgress = false;
      }
      if (bleWriteBuffer != nullptr) {
         free(bleWriteBuffer);
         bleWriteBuffer = nullptr;
      }
      bleWriteBufferPos = 0;
      bleExpectedSeq = 0;
      bleExpectedFwBytes = 0;
      bleSeqError = false;
      bleUploadError = false;
      bleDisplayBusy = false;
      bleProtocolV2 = false;
      if (wifiSettings.bleInitOk && !serialConsoleActive) {
         Serial.printf("\n[BLE] restart advertising...\n[");
         NimBLEDevice::startAdvertising();
      }
   };
   void onMTUChange(uint16_t MTU, NimBLEConnInfo &connInfo) override {
      blePeerMtu = MTU;
      Serial.printf("\n[BLE] MTU updated: %u for connection ID: %u\n", MTU, connInfo.getConnHandle());
   }

} serverCallbacks;

// Rejects BLE string values that would not fit into their EEPROM slot.
static bool bleValueFits(const NimBLEAttValue &val, size_t maxLen, const char *name) {
   if (val.length() <= maxLen)
      return true;
   Serial.printf("[BLE] ERROR: %s too long (%u > %u), ignored.\n", name, (unsigned)val.length(), (unsigned)maxLen);
   return false;
}

class CharacteristicCallbacks : public NimBLECharacteristicCallbacks
{
   void onRead(NimBLECharacteristic *pCharacteristic, NimBLEConnInfo &connInfo) override {
      bleLastActivity = millis();
      std::string uuidStr = pCharacteristic->getUUID().toString();
      if (uuidStr == "10000004-0000-0000-0000-000000000001") {
         uint16_t currentPos = bleWriteBufferPos;
         uint16_t statusPos = bleDisplayBusy ? 0xFFFD : (bleUploadError ? 0xFFFF : (bleSeqError ? 0xFFFE : currentPos));
         uint32_t respCrc = 0;
         if (!bleUploadError && !bleSeqError) {
            if (bleWriteBuffer != nullptr && currentPos > 0) {
               respCrc = calcCRC32(bleWriteBuffer, currentPos);
            }
            else if (!bleFile && !fwUpdateInProgress) {
               respCrc = bleFinalFlashCrc;
            }
         }
         uint16_t maxPayload = getBleMaxChunkPayload(connInfo);
         uint8_t resp[8];
         resp[0] = statusPos & 0xFF;
         resp[1] = (statusPos >> 8) & 0xFF;
         resp[2] = respCrc & 0xFF;
         resp[3] = (respCrc >> 8) & 0xFF;
         resp[4] = (respCrc >> 16) & 0xFF;
         resp[5] = (respCrc >> 24) & 0xFF;
         resp[6] = maxPayload & 0xFF;
         resp[7] = (maxPayload >> 8) & 0xFF;
         pCharacteristic->setValue(resp, 8);
         return;
      }
      NimBLEAttValue attrVal = pCharacteristic->getValue();
      Serial.printf("%s : onRead(), value: %s\n",
                    uuidStr.c_str(),
                    attrVal.c_str());
   };

   void onWrite(NimBLECharacteristic *pCharacteristic, NimBLEConnInfo &connInfo) override {
      if (serialConsoleActive) return;
      bleLastActivity = millis();
      std::string uuidStr = pCharacteristic->getUUID().toString();
      NimBLEAttValue attrVal = pCharacteristic->getValue();
      const uint8_t *pData = attrVal.data();
      size_t dataLen = attrVal.length();

      // Serial.printf("%s : onWrite(), value len: %d\n", uuidStr.c_str(), dataLen);

      // Für String-Werte eine sichere Konvertierung mit dem richtigen c_str()
      if (uuidStr == "a62eed84-7b0d-11ed-a1eb-0242ac120002") {
         if (!bleValueFits(attrVal, MAX_WIFI_PASS_LEN, "WiFi password"))
            return;
         wifiSettings.pss = attrVal.c_str();
         pCharacteristic->setValue(""); // do not keep the password in the GATT table
         Serial.printf("[BLE] Set wifi PASS (%u chars)\n", (unsigned)wifiSettings.pss.length());
         wifiSettings.isDeployWifi = true;
      }
      else if (uuidStr == "090b0ef2-7b0d-11ed-a1eb-0242ac120002") {
         if (!bleValueFits(attrVal, MAX_WIFI_SSID_LEN, "WiFi SSID"))
            return;
         wifiSettings.ssid = attrVal.c_str();
         Serial.printf("[BLE] Set wifi SSID: %s\n", wifiSettings.ssid.c_str());
      }
      else if (uuidStr == "10000001-0000-0000-0000-000000000001") {
         if (!bleValueFits(attrVal, MAX_SETTING_STRING_LEN, "Download URL"))
            return;
         settings.downloadUrl = attrVal.c_str();
         settings.lastModified = ""; // Reset lastModified um Download zu erzwingen
         Serial.printf("[BLE] Set URL: %s\n", settings.downloadUrl.c_str());
         if (settings.downloadUrl.length() > 0) {
            settings.imageMode = 1;
         }
      }
      else if (uuidStr == "10000007-0000-0000-0000-000000000001") {
         if (!bleValueFits(attrVal, MAX_SETTING_STRING_LEN, "HTTP user"))
            return;
         settings.httpAuthUser = attrVal.c_str();
         Serial.printf("[BLE] Set HTTP Auth user: %s\n", settings.httpAuthUser.c_str());
      }
      else if (uuidStr == "10000008-0000-0000-0000-000000000001") {
         if (!bleValueFits(attrVal, MAX_SETTING_STRING_LEN, "HTTP password"))
            return;
         settings.httpAuthPassword = attrVal.c_str();
         pCharacteristic->setValue("");
         Serial.println("[BLE] Set HTTP Auth password");
      }
      else if (uuidStr == "10000002-0000-0000-0000-000000000001") {
         int newMode = atoi(attrVal.c_str());
         if (newMode != 0 && newMode != 1) {
            Serial.printf("[BLE] ERROR: Invalid Image Mode %d, ignored.\n", newMode);
            return;
         }
         settings.imageMode = newMode;
         Serial.printf("[BLE] Set Image Mode: %d\n", settings.imageMode);
      }
      else if (uuidStr == "10000005-0000-0000-0000-000000000001") {
         long newTimeout = strtol(attrVal.c_str(), nullptr, 10);
         if (newTimeout < MIN_SLEEP_TIMEOUT || newTimeout > MAX_SLEEP_TIMEOUT) {
            Serial.printf("[BLE] ERROR: Timeout %ld out of range (%d-%d), ignored.\n", newTimeout, MIN_SLEEP_TIMEOUT, MAX_SLEEP_TIMEOUT);
            return;
         }
         settings.timeout = (int)newTimeout;
         Serial.printf("[BLE] Set Timeout/Sleep: %d\n", settings.timeout);
      }
      else if (uuidStr == "10000006-0000-0000-0000-000000000001") {
         String strVal = attrVal.c_str();
      }
      else if (uuidStr == "1000000a-0000-0000-0000-000000000001") {
         String val = attrVal.c_str();
         settings.chargerMode = (val == "1" || val == "true");
         Serial.printf("[BLE] Charger Mode updated to: %d\n", settings.chargerMode);
         saveSettingsToFlash(EEPROM_SETTINGS_ADR);
         chargeMode(settings.chargerMode);
      }
      else if (uuidStr == "1000000c-0000-0000-0000-000000000001") {
         String val = attrVal.c_str();
         settings.autoRotation = (val == "1" || val == "true");
         Serial.printf("[BLE] Auto Rotation updated to: %d\n", settings.autoRotation);
         saveSettingsToFlash(EEPROM_SETTINGS_ADR);
      }
      else if (uuidStr == "1000000b-0000-0000-0000-000000000001") {
         if (!bleValueFits(attrVal, MAX_SETTING_STRING_LEN, "Settings URL"))
            return;
         settings.settingsUrl = attrVal.c_str();
         Serial.printf("[BLE] Set Settings URL: %s\n", settings.settingsUrl.c_str());
         settings.settingsLastModified = ""; // Reset cache on new URL
      }
      else if (uuidStr == "10000009-0000-0000-0000-000000000001") {
         String strVal = attrVal.c_str();
         settings.motionWakeup = (strVal == "1" || strVal == "true");
         Serial.printf("[BLE] Set Motion Wakeup: %d\n", settings.motionWakeup);
      }
      else if (uuidStr == "10000004-0000-0000-0000-000000000001") {
         String cmd = attrVal.c_str();
         Serial.printf("[BLE] Upload CMD: %s\n", cmd.c_str());
         if (cmd == "SCAN_WIFI") {
            wifiScanRequested = true;
            Serial.println("[BLE] WiFi Scan requested via BLE.");
         }
         else if (cmd == "EXIT_SETUP") {
            Serial.println("[BLE] EXIT_SETUP received. Forcing exit...");
            forceExitSetup = true;
         }
         else if (cmd == "V2") {
            bleProtocolV2 = true;
            Serial.println("[BLE] Protocol V2 negotiated.");
         }
         else if (cmd == "START") {
            // The display is being refreshed from the picture slot: it must not be erased now.
            if (applyPending || applyInProgress) {
               Serial.println("[BLE] Upload START refused: display refresh in progress.");
               bleDisplayBusy = true;
               return;
            }
            bleDisplayBusy = false;
            if (fwUpdateInProgress) {
               Update.abort();
               fwUpdateInProgress = false;
            }
            if (bleFile) {
               bleFile.close();
               bleFile = SerialFlashFile();
            }
            bleUploadError = false;
            bleSeqError = false;
            bleExpectedSeq = 0;
            bleExpectedFwBytes = 0;
            bleBytesReceived = 0;
            bleWriteBufferPos = 0;
            bleRunningCrc = 0;
            bleFinalFlashCrc = 0;
            bleProtocolV2 = false;

            if (bleWriteBuffer == nullptr) {
               bleWriteBuffer = (uint8_t *)malloc(BLE_BUFFER_SIZE);
            }
            if (bleWriteBuffer == nullptr) {
               Serial.println("[BLE] ERROR: Failed to allocate memory for image buffer!");
               bleUploadError = true;
               return;
            }
            if (!openSlot(DOWNLOAD_SLOT_NAME, IMAGE_SLOT_SIZE, bleFile) || !eraseSlotContents(bleFile, bleFile.size())) {
               free(bleWriteBuffer);
               bleWriteBuffer = nullptr;
               bleUploadError = true;
               return;
            }
            Serial.println("[BLE] Upload STARTED.");
         }
         else if (cmd == "FLUSH") {
            if (bleSeqError || bleUploadError) {
               Serial.println("[BLE] ERROR: FLUSH rejected due to prior sequence/upload error!");
               bleUploadError = true;
               return;
            }
            if (fwUpdateInProgress && bleWriteBufferPos > 0) {
               if (bleBytesReceived == 0 && bleWriteBuffer[0] != 0xE9) {
                  Serial.printf("[BLE] ERROR: Invalid ESP32 firmware magic byte 0x%02X!\n", bleWriteBuffer[0]);
                  Update.abort();
                  fwUpdateInProgress = false;
                  bleUploadError = true;
                  return;
               }
               if (bleExpectedFwBytes > 0 && (bleBytesReceived + bleWriteBufferPos) > bleExpectedFwBytes) {
                  Serial.println("[BLE] ERROR: Firmware write exceeds declared FW_SIZE!");
                  Update.abort();
                  fwUpdateInProgress = false;
                  bleUploadError = true;
                  return;
               }
               size_t written = Update.write(bleWriteBuffer, bleWriteBufferPos);
               if (written != bleWriteBufferPos) {
                  Serial.println("[BLE] ERROR: Update.write failed during FLUSH!");
                  Update.printError(Serial);
                  Update.abort();
                  fwUpdateInProgress = false;
                  bleUploadError = true;
                  return;
               }
               bleRunningCrc = crc32_le(bleRunningCrc, bleWriteBuffer, bleWriteBufferPos);
               bleBytesReceived += bleWriteBufferPos;
               bleWriteBufferPos = 0;
               bleExpectedSeq = 0;
            }
            else if (bleFile && bleWriteBufferPos > 0) {
               if (!writeAndVerifyFlash(bleFile, bleBytesReceived, bleWriteBuffer, bleWriteBufferPos)) {
                  Serial.println("[BLE] ERROR: Flash write/verify failed during FLUSH!");
                  bleUploadError = true;
                  return;
               }
               bleRunningCrc = crc32_le(bleRunningCrc, bleWriteBuffer, bleWriteBufferPos);
               bleBytesReceived += bleWriteBufferPos;
               bleWriteBufferPos = 0;
               bleExpectedSeq = 0;
            }
         }
         else if (cmd == "CLEAR") {
            bleWriteBufferPos = 0;
            bleExpectedSeq = 0;
            bleSeqError = false;
            Serial.println("[BLE] Buffer CLEARED due to packet loss!");
         }
         else if (cmd == "END" || cmd.startsWith("END:")) {
            const uint32_t expectedImageBytes = (EPD_WIDTH * EPD_HEIGHT / 2);
            bool hasExpectedCrc = cmd.startsWith("END:") && cmd.length() > 4;
            uint32_t expectedTotalCrc = hasExpectedCrc ? (uint32_t)strtoul(cmd.c_str() + 4, nullptr, 16) : 0;

            if (bleFile) {
               if (!bleUploadError && !bleSeqError && bleWriteBufferPos > 0) {
                  if (!writeAndVerifyFlash(bleFile, bleBytesReceived, bleWriteBuffer, bleWriteBufferPos)) {
                     bleUploadError = true;
                  }
                  else {
                     bleRunningCrc = crc32_le(bleRunningCrc, bleWriteBuffer, bleWriteBufferPos);
                     bleBytesReceived += bleWriteBufferPos;
                  }
                  bleWriteBufferPos = 0;
               }

               uint32_t flashCrc = 0;
               bool flashVerifyOk = false;
               if (!bleUploadError && !bleSeqError && bleBytesReceived == expectedImageBytes && bleWriteBuffer != nullptr) {
                  flashVerifyOk = verifyFlashSlotCrc(bleFile, bleBytesReceived, bleWriteBuffer, BLE_BUFFER_SIZE, flashCrc);
                  if (flashVerifyOk && flashCrc != bleRunningCrc) {
                     Serial.printf("[BLE] ERROR: Flash readback CRC mismatch! Flash=0x%08X, RAM=0x%08X\n",
                                   flashCrc, bleRunningCrc);
                     flashVerifyOk = false;
                  }
                  if (flashVerifyOk && hasExpectedCrc && flashCrc != expectedTotalCrc) {
                     Serial.printf("[BLE] ERROR: End-to-end CRC mismatch! Flash=0x%08X, Client=0x%08X\n",
                                   flashCrc, expectedTotalCrc);
                     flashVerifyOk = false;
                  }
               }

               if (bleUploadError || bleSeqError || bleBytesReceived != expectedImageBytes || !flashVerifyOk) {
                  Serial.printf("[BLE] WARNING: Invalid BLE payload (%u / %u bytes, verify=%d, err=%d). Discarding!\n",
                                bleBytesReceived, expectedImageBytes, flashVerifyOk, bleUploadError || bleSeqError);
                  discardFlashSlot(bleFile);
                  bleUploadError = true;
               }
               else {
                  const uint8_t targetSlot = candidateImageSlot();
                  bleFile.close();
                  bleFile = SerialFlashFile();
                  if (!quartersPending() && usbCheckConnect() && copyStagedImageToSlot(DOWNLOAD_SLOT_NAME, imageSlotName(targetSlot), bleBytesReceived) && usbCheckConnect()) {
                     EEPROM.write(PENDING_IMAGE_ADDRESS, PENDING_IMAGE_MARKER);
                     EEPROM.write(QUARTER_PROGRESS_ADDRESS, 0);
                     bleFinalFlashCrc = flashCrc;
                     settings.activeSlot = targetSlot;
                     settings.imageMode = 0;
                     activeImageDigest = "";
                     settings.lastModified = "";
                     saveSettingsToFlash(EEPROM_SETTINGS_ADR);
                  }
                  else {
                     Serial.println("[BLE] ERROR: Could not validate/copy staged image to the inactive slot.");
                     bleUploadError = true;
                  }
               }
            }
            else {
               bleUploadError = true;
            }
            if (bleWriteBuffer != nullptr) {
               free(bleWriteBuffer);
               bleWriteBuffer = nullptr;
            }
            Serial.printf("[BLE] Upload ENDED. Bytes: %u, FlashCRC: 0x%08X (%s)\n",
                          bleBytesReceived, bleFinalFlashCrc, bleUploadError ? "ERROR" : "OK");
         }
         else if (cmd == "APPLY") {
            Serial.println("[BLE] Settings APPLY received.");
            applyPending = true;
         }
         else if (cmd == "SAVE_SETTINGS") {
            Serial.println("[BLE] SAVE_SETTINGS received.");
            storeSleepTimeMem(settings.timeout);
            saveSettingsToFlash(EEPROM_SETTINGS_ADR);
         }
         else if (cmd == "RESET") {
            Serial.println("[BLE] Settings RESET received.");
            resetAll(true);
            // Restart from the main loop (as after a firmware update), so that this write is still
            // answered. A restart in here made the client report a failed reset.
            fwRebootScheduledAt = millis();
            fwRebootPending = true;
         }
         else if (cmd == "START_FW" || cmd.startsWith("START_FW:")) {
            if (bleFile) {
               discardFlashSlot(bleFile);
            }
            if (fwUpdateInProgress) {
               Update.abort();
               fwUpdateInProgress = false;
            }
            fwRebootPending = false;
            bleDisplayBusy = false;
            bleUploadError = false;
            bleSeqError = false;
            bleExpectedSeq = 0;
            bleExpectedFwBytes = (cmd.startsWith("START_FW:") && cmd.length() > 9)
                                     ? (uint32_t)strtoul(cmd.c_str() + 9, nullptr, 10)
                                     : 0;
            bleBytesReceived = 0;
            bleWriteBufferPos = 0;
            bleRunningCrc = 0;
            bleFinalFlashCrc = 0;
            bleProtocolV2 = false;

            if (cmd.startsWith("START_FW:") && (bleExpectedFwBytes < 65536 || bleExpectedFwBytes > MAX_OTA_FW_SIZE)) {
               Serial.printf("[BLE] ERROR: Invalid firmware size %u (max %lu)!\n", bleExpectedFwBytes, (unsigned long)MAX_OTA_FW_SIZE);
               bleUploadError = true;
               return;
            }

            if (bleWriteBuffer == nullptr) {
               bleWriteBuffer = (uint8_t *)malloc(BLE_BUFFER_SIZE);
            }
            if (bleWriteBuffer == nullptr) {
               Serial.println("[BLE] ERROR: Failed to allocate memory for firmware buffer!");
               bleUploadError = true;
               return;
            }
            tickerFailsave.detach();
            size_t beginSize = (bleExpectedFwBytes > 0) ? (size_t)bleExpectedFwBytes : (size_t)UPDATE_SIZE_UNKNOWN;
            if (!Update.begin(beginSize)) {
               Update.printError(Serial);
               free(bleWriteBuffer);
               bleWriteBuffer = nullptr;
               bleUploadError = true;
            }
            else {
               fwUpdateInProgress = true;
               Serial.println("[BLE] Firmware Update STARTED.");
            }
         }
         else if (cmd.startsWith("FW_SIZE:")) {
            uint32_t fwSize = (cmd.length() > 8) ? (uint32_t)strtoul(cmd.c_str() + 8, nullptr, 10) : 0;
            if (!fwUpdateInProgress || bleBytesReceived > 0 || fwSize < 65536 || fwSize > MAX_OTA_FW_SIZE) {
               Serial.printf("[BLE] ERROR: Rejected FW_SIZE %u (max %lu)!\n", fwSize, (unsigned long)MAX_OTA_FW_SIZE);
               if (fwUpdateInProgress) {
                  Update.abort();
                  fwUpdateInProgress = false;
               }
               bleUploadError = true;
               return;
            }
            Update.abort();
            if (!Update.begin(fwSize)) {
               Update.printError(Serial);
               fwUpdateInProgress = false;
               bleUploadError = true;
               return;
            }
            bleExpectedFwBytes = fwSize;
            Serial.printf("[BLE] Firmware target size set to %u bytes.\n", bleExpectedFwBytes);
         }
         else if (cmd == "END_FW" || cmd.startsWith("END_FW:")) {
            bool hasExpectedCrc = cmd.startsWith("END_FW:") && cmd.length() > 7;
            uint32_t expectedTotalCrc = hasExpectedCrc ? (uint32_t)strtoul(cmd.c_str() + 7, nullptr, 16) : 0;

            if (!fwUpdateInProgress) {
               bleUploadError = true;
            }
            if (fwUpdateInProgress && !bleUploadError && !bleSeqError && bleWriteBufferPos > 0) {
               if (bleBytesReceived == 0 && bleWriteBuffer[0] != 0xE9) {
                  bleUploadError = true;
               }
               else if (bleExpectedFwBytes > 0 && (bleBytesReceived + bleWriteBufferPos) > bleExpectedFwBytes) {
                  bleUploadError = true;
               }
               else if (Update.write(bleWriteBuffer, bleWriteBufferPos) != bleWriteBufferPos) {
                  bleUploadError = true;
               }
               else {
                  bleRunningCrc = crc32_le(bleRunningCrc, bleWriteBuffer, bleWriteBufferPos);
                  bleBytesReceived += bleWriteBufferPos;
               }
               bleWriteBufferPos = 0;
            }
            if (bleExpectedFwBytes > 0 && bleBytesReceived != bleExpectedFwBytes) {
               Serial.printf("[BLE] ERROR: Firmware size mismatch! Received=%u, Expected=%u\n",
                             bleBytesReceived, bleExpectedFwBytes);
               bleUploadError = true;
            }
            if (hasExpectedCrc && bleRunningCrc != expectedTotalCrc) {
               Serial.printf("[BLE] ERROR: Firmware CRC mismatch! Device=0x%08X, Client=0x%08X\n",
                             bleRunningCrc, expectedTotalCrc);
               bleUploadError = true;
            }
            bool updateEndOk = (!bleUploadError && !bleSeqError && bleBytesReceived >= 65536)
                                   ? Update.end(bleExpectedFwBytes == 0)
                                   : false;
            fwUpdateInProgress = false;
            if (bleWriteBuffer != nullptr) {
               free(bleWriteBuffer);
               bleWriteBuffer = nullptr;
            }
            if (updateEndOk) {
               bleFinalFlashCrc = bleRunningCrc;
               bleWriteBufferPos = 0;
               fwRebootScheduledAt = millis();
               fwRebootPending = true;
               Serial.printf("[BLE] Firmware Update SUCCESS (Bytes: %u, CRC: 0x%08X). Rebooting shortly...\n",
                             bleBytesReceived, bleFinalFlashCrc);
            }
            else {
               Update.printError(Serial);
               Update.abort();
               Serial.println("[BLE] Firmware Update FAILED.");
               bleUploadError = true;
               bleWriteBufferPos = 0xFFFF;
            }
         }
      }
      else if (uuidStr == "10000003-0000-0000-0000-000000000001") {
         if ((bleFile || fwUpdateInProgress) && pData && bleWriteBuffer != nullptr && !bleUploadError) {
            if (bleProtocolV2) {
               if (bleSeqError || dataLen <= 1)
                  return;
               uint8_t seq = pData[0];
               if (seq != bleExpectedSeq) {
                  Serial.printf("[BLE] Seq Error! Expected %u, got %u\n", bleExpectedSeq, seq);
                  bleSeqError = true;
                  return;
               }
               bleExpectedSeq++;
               size_t actualDataLen = dataLen - 1;
               if (bleWriteBufferPos + actualDataLen <= BLE_BUFFER_SIZE) {
                  memcpy(bleWriteBuffer + bleWriteBufferPos, pData + 1, actualDataLen);
                  bleWriteBufferPos += actualDataLen;
               }
               else {
                  Serial.println("[BLE] ERROR: RAM buffer overflow in V2!");
                  bleSeqError = true;
               }
            }
            else if (dataLen > 4) {
               uint32_t packetCrc = pData[0] | (pData[1] << 8) | (pData[2] << 16) | (pData[3] << 24);
               size_t actualDataLen = dataLen - 4;
               uint32_t calculatedCrc = calcCRC32(pData + 4, actualDataLen);

               if (packetCrc == calculatedCrc) {
                  if (bleWriteBufferPos + actualDataLen <= BLE_BUFFER_SIZE) {
                     memcpy(bleWriteBuffer + bleWriteBufferPos, pData + 4, actualDataLen);
                     bleWriteBufferPos += actualDataLen;
                  }
                  else {
                     Serial.println("[BLE] ERROR: RAM buffer overflow! Checkpoint logic failed.");
                     bleSeqError = true;
                  }
               }
               else {
                  Serial.printf("[BLE] CRC Error! Expected 0x%08X, got 0x%08X\n", calculatedCrc, packetCrc);
                  bleSeqError = true;
               }
            }
         }
      }
   };

   void onStatus(NimBLECharacteristic *pCharacteristic, int code) override {
      Serial.printf("Notification/Indication return code: %d, %s\n", code, NimBLEUtils::returnCodeToString(code));
   }
} chrCallbacks;

/** Handler class for descriptor actions */
class DescriptorCallbacks : public NimBLEDescriptorCallbacks
{
   void onWrite(NimBLEDescriptor *pDescriptor, NimBLEConnInfo &connInfo) override {
      std::string dscVal = pDescriptor->getValue();
      Serial.printf("[BLE] Descriptor written value: %s\n", dscVal.c_str());
   }

   void onRead(NimBLEDescriptor *pDescriptor, NimBLEConnInfo &connInfo) override {
      Serial.printf("[BLE] %s Descriptor read\n", pDescriptor->getUUID().toString().c_str());
   }
} dscCallbacks;
#endif

// System info for the BLE client. setupTimeout: the frame ends the setup mode on its own.
static String systemInfoJson(bool isCharging, bool setupTimeout = false) {
   JsonDocument sysDoc;
   sysDoc["voltage"] = systemData.vddValue;
   sysDoc["usb"] = systemData.usbConnected;
   sysDoc["charging"] = isCharging;
   sysDoc["version"] = SOFTWARE_VERSION;
   sysDoc["fw"] = "offline";
#ifdef EPD_TYPE_13INCH
   sysDoc["display"] = "13";
#else
   sysDoc["display"] = "7";
#endif
   if (setupTimeout)
      sysDoc["setupTimeout"] = true;
   String out;
   serializeJson(sysDoc, out);
   return out;
}

bool BleInit(String deviceId, bool enable) {
#ifdef PANEL_EMERGENCY_CONFIG
   return emergency::enable(deviceId, enable);
#elif defined(PANEL_TRUST_CONFIG)
   // The legacy GATT service grants writes to every connected central.
   // Managed commissioning uses the physically secured workshop port.
   return !enable;
#else
   if (!enable) {
      if (wifiSettings.bleInitOk) {
         ledBlink(500, true);
         wifiSettings.bleInitOk = false;
         pAdvertising->stop();
         esp_bt_controller_enable(ESP_BT_MODE_BLE);
         esp_bt_controller_disable();
         esp_bt_controller_mem_release(ESP_BT_MODE_BTDM);
         // NimBLEDevice::deinit(false); //crashes with panic
         Serial.println("[BLE] BLE stopped");
      }
      return true;
   }
   if (wifiSettings.bleInitOk) {
      Serial.println("[BLE] already initialized, skip...");
      return true;
   }
   String wifiSsidScan;
   WiFi.mode(WIFI_STA);
   delay(1);

   NimBLEDevice::init(deviceId.c_str());
   NimBLEDevice::setMTU(517);
   // NimBLEDevice::setSecurityIOCap(BLE_HS_IO_NO_INPUT_OUTPUT);
   NimBLEDevice::setSecurityAuth(false, false, true);

#ifdef ESP_PLATFORM
   NimBLEDevice::setPower(ESP_PWR_LVL_P9);
#else
   NimBLEDevice::setPower(9);
#endif

   pServer = NimBLEDevice::createServer();
   pServer->setCallbacks(&serverCallbacks);

   NimBLEService *deviceDataService = pServer->createService("7f74170e-7b0e-11ed-a1eb-0242ac120002");
   wifiConnectedCharacteristic = deviceDataService->createCharacteristic("4c578d4c-7b0e-11ed-a1eb-0242ac120002", NIMBLE_PROPERTY::READ | NIMBLE_PROPERTY::NOTIFY);
   wifiInfoCharacteristic = deviceDataService->createCharacteristic("4c578d4d-7b0e-11ed-a1eb-0242ac120002", NIMBLE_PROPERTY::READ | NIMBLE_PROPERTY::NOTIFY);
   wifiScanCharacteristic = deviceDataService->createCharacteristic("5131a3fc-7b0e-11ed-a1eb-0242ac120002", NIMBLE_PROPERTY::READ | NIMBLE_PROPERTY::NOTIFY);
   systemInfoCharacteristic = deviceDataService->createCharacteristic("60000001-7b0e-11ed-a1eb-0242ac120002", NIMBLE_PROPERTY::READ | NIMBLE_PROPERTY::NOTIFY);
   if (wifiSsidScan.length() > 0) {
      wifiScanCharacteristic->setValue(wifiSsidScan.c_str());
   }

   NimBLEService *wifiDataService = pServer->createService("0515c086-7b0c-11ed-a1eb-0242ac120002");
   NimBLECharacteristic *wifiSsidCharacteristic = wifiDataService->createCharacteristic("090b0ef2-7b0d-11ed-a1eb-0242ac120002", NIMBLE_PROPERTY::READ | NIMBLE_PROPERTY::WRITE);
   // Passwords are write-only: BLE has no authentication, a stored password must never be readable.
   NimBLECharacteristic *wifiPwCharacteristic = wifiDataService->createCharacteristic("a62eed84-7b0d-11ed-a1eb-0242ac120002", NIMBLE_PROPERTY::WRITE);

   wifiSsidCharacteristic->setCallbacks(&chrCallbacks);
   wifiPwCharacteristic->setCallbacks(&chrCallbacks);
   wifiConnectedCharacteristic->setCallbacks(&chrCallbacks);
   wifiInfoCharacteristic->setCallbacks(&chrCallbacks);
   wifiScanCharacteristic->setCallbacks(&chrCallbacks);

   NimBLE2904 *wifiSsidDescriptor = (NimBLE2904 *)wifiSsidCharacteristic->createDescriptor("2904");
   NimBLE2904 *wifiPwDescriptor = (NimBLE2904 *)wifiPwCharacteristic->createDescriptor("2904");
   NimBLE2904 *wifiScanDescriptor = (NimBLE2904 *)wifiScanCharacteristic->createDescriptor("2904");

   wifiSsidDescriptor->setDescription(0x00);
   wifiSsidDescriptor->setNamespace(0x00);
   wifiSsidDescriptor->setFormat(NimBLE2904::FORMAT_UTF8);
   wifiSsidDescriptor->setCallbacks(&dscCallbacks);

   wifiPwDescriptor->setDescription(0x00);
   wifiPwDescriptor->setNamespace(0x00);
   wifiPwDescriptor->setFormat(NimBLE2904::FORMAT_UTF8);
   wifiPwDescriptor->setCallbacks(&dscCallbacks);

   wifiScanDescriptor->setDescription(0x00);
   wifiScanDescriptor->setNamespace(0x00);
   wifiScanDescriptor->setFormat(NimBLE2904::FORMAT_UTF8);
   wifiScanDescriptor->setCallbacks(&dscCallbacks);

   NimBLEService *epaperSettingsService = pServer->createService("10000000-0000-0000-0000-000000000001");
   NimBLECharacteristic *urlCharacteristic = epaperSettingsService->createCharacteristic("10000001-0000-0000-0000-000000000001", NIMBLE_PROPERTY::READ | NIMBLE_PROPERTY::WRITE);
   NimBLECharacteristic *imageModeCharacteristic = epaperSettingsService->createCharacteristic("10000002-0000-0000-0000-000000000001", NIMBLE_PROPERTY::READ | NIMBLE_PROPERTY::WRITE);
   NimBLECharacteristic *uploadDataCharacteristic = epaperSettingsService->createCharacteristic("10000003-0000-0000-0000-000000000001", NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::WRITE_NR);
   NimBLECharacteristic *uploadCmdCharacteristic = epaperSettingsService->createCharacteristic("10000004-0000-0000-0000-000000000001", NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::READ);
   NimBLECharacteristic *timeoutCharacteristic = epaperSettingsService->createCharacteristic("10000005-0000-0000-0000-000000000001", NIMBLE_PROPERTY::READ | NIMBLE_PROPERTY::WRITE);
   NimBLECharacteristic *settingsUrlCharacteristic = epaperSettingsService->createCharacteristic("1000000b-0000-0000-0000-000000000001", NIMBLE_PROPERTY::READ | NIMBLE_PROPERTY::WRITE);
   NimBLECharacteristic *httpAuthUserCharacteristic = epaperSettingsService->createCharacteristic("10000007-0000-0000-0000-000000000001", NIMBLE_PROPERTY::READ | NIMBLE_PROPERTY::WRITE);
   NimBLECharacteristic *httpAuthPasswordCharacteristic = epaperSettingsService->createCharacteristic("10000008-0000-0000-0000-000000000001", NIMBLE_PROPERTY::WRITE); // write-only, see WiFi password
   NimBLECharacteristic *motionWakeupCharacteristic = epaperSettingsService->createCharacteristic("10000009-0000-0000-0000-000000000001", NIMBLE_PROPERTY::READ | NIMBLE_PROPERTY::WRITE);
   NimBLECharacteristic *chargerModeCharacteristic = epaperSettingsService->createCharacteristic("1000000a-0000-0000-0000-000000000001", NIMBLE_PROPERTY::READ | NIMBLE_PROPERTY::WRITE);
   NimBLECharacteristic *autoRotationCharacteristic = epaperSettingsService->createCharacteristic("1000000c-0000-0000-0000-000000000001", NIMBLE_PROPERTY::READ | NIMBLE_PROPERTY::WRITE);
   NimBLECharacteristic *fwVersionCharacteristic = epaperSettingsService->createCharacteristic("1000000d-0000-0000-0000-000000000001", NIMBLE_PROPERTY::READ);

   wifiSsidCharacteristic->setCallbacks(&chrCallbacks);
   wifiPwCharacteristic->setCallbacks(&chrCallbacks);
   urlCharacteristic->setCallbacks(&chrCallbacks);
   imageModeCharacteristic->setCallbacks(&chrCallbacks);
   uploadDataCharacteristic->setCallbacks(&chrCallbacks);
   uploadCmdCharacteristic->setCallbacks(&chrCallbacks);
   timeoutCharacteristic->setCallbacks(&chrCallbacks);
   settingsUrlCharacteristic->setCallbacks(&chrCallbacks);
   httpAuthUserCharacteristic->setCallbacks(&chrCallbacks);
   ;
   httpAuthPasswordCharacteristic->setCallbacks(&chrCallbacks);
   motionWakeupCharacteristic->setCallbacks(&chrCallbacks);
   chargerModeCharacteristic->setCallbacks(&chrCallbacks);
   autoRotationCharacteristic->setCallbacks(&chrCallbacks);

   // Services are started when the server is started

   wifiSsidCharacteristic->setValue(wifiSettings.ssid.c_str());
   uint8_t initVal = wifiSettings.wifiIsConnected ? 1 : 0;
   wifiConnectedCharacteristic->setValue(&initVal, 1);
   wifiInfoCharacteristic->setValue("{}");
   wifiScanCharacteristic->setValue(wifiSsidScan);

   bool isChargingInit = false;
   if (settings.chargerMode) {
      isChargingInit = chargeMode(settings.chargerMode);
   }
   systemInfoCharacteristic->setValue(systemInfoJson(isChargingInit).c_str());

   urlCharacteristic->setValue(settings.downloadUrl.c_str());
   char imgModeStr[16];
   snprintf(imgModeStr, sizeof(imgModeStr), "%d", settings.imageMode);
   imageModeCharacteristic->setValue(imgModeStr);

   char timeoutStr[16];
   snprintf(timeoutStr, sizeof(timeoutStr), "%d", settings.timeout);
   timeoutCharacteristic->setValue(timeoutStr);
   settingsUrlCharacteristic->setValue(settings.settingsUrl.c_str());
   httpAuthUserCharacteristic->setValue(settings.httpAuthUser.c_str());
   motionWakeupCharacteristic->setValue(settings.motionWakeup ? "1" : "0");
   chargerModeCharacteristic->setValue(settings.chargerMode ? "1" : "0");
   autoRotationCharacteristic->setValue(settings.autoRotation ? "1" : "0");
   fwVersionCharacteristic->setValue(SOFTWARE_VERSION);

   pAdvertising = NimBLEDevice::getAdvertising();
   pAdvertising->setName(deviceId.c_str());
   pAdvertising->addServiceUUID(wifiDataService->getUUID());
   pAdvertising->addServiceUUID(deviceDataService->getUUID());
   pAdvertising->addServiceUUID(epaperSettingsService->getUUID());
   pAdvertising->enableScanResponse(true);
   pAdvertising->start();
   ledBlink(200, true);
   Serial.printf("[BLE] BLE Advertising started: %s \n", deviceId.c_str());
   wifiSettings.bleInitOk = true;
   return true;
#endif
}
template<typename ImageFile>
static bool verifyDownloadedDigest(ImageFile &file, uint32_t length, const char *expected) {
   prepareSpiBusForFlash();
   if (!waitFlashReady() || !length || length > file.size()) return false;
   file.seek(0);
   mbedtls_sha256_context hash;
   mbedtls_sha256_init(&hash);
   bool ok = mbedtls_sha256_starts(&hash, 0) == 0;
   uint8_t scratch[1024];
   while (ok && length) {
      const uint32_t count = min(length, (uint32_t)sizeof(scratch));
      ok = file.read(scratch, count) == count && mbedtls_sha256_update(&hash, scratch, count) == 0;
      length -= count;
   }
   uint8_t digest[32];
   ok = ok && mbedtls_sha256_finish(&hash, digest) == 0;
   mbedtls_sha256_free(&hash);
   uint8_t encoded[45];
   size_t encodedLength = 0;
   return ok && mbedtls_base64_encode(encoded, sizeof(encoded), &encodedLength, digest, sizeof(digest)) == 0 &&
          encodedLength == 44 && memcmp(encoded, expected, encodedLength) == 0;
}

int downloadAndSaveFile(String fileName, String url) {
   int success = 0;
   tempLastModified = "";
   downloadedDigest = "";
   lastDownloadedBytes = 0;
   serverSleepSeconds = 0;
   WiFi.setSleep(false);
#ifdef PANEL_TRUST_CONFIG
   PanelSecureClient secureClient;
   HTTPClient http;
   http.setTimeout(10000);
#ifdef PANEL_FIXED_IMAGE_CONFIG
   secureClient.fixedImage = url == fixedImageUrl;
   if (secureClient.fixedImage) {
      http.setFollowRedirects(HTTPC_DISABLE_FOLLOW_REDIRECTS);
      if (!http.begin(secureClient, url)) return DL_REQUEST_FAILED;
   } else
#endif
   if (!beginPanelRequest(http, secureClient, url)) return DL_REQUEST_FAILED;
#else
   WiFiClientSecure secureClient;
   secureClient.setInsecure();
   HTTPClient http;
   http.setTimeout(10000);
   http.setReuse(true);
   http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);

   if (url.indexOf("https:") >= 0) {
      Serial.println("[DL] Download HTTPS");
      http.begin(secureClient, url);
   }
   else {
      Serial.println("[DL] Download HTTP");
      http.begin(url);
   }
#endif

   if (settings.httpAuthUser.length() > 0
#ifdef PANEL_FIXED_IMAGE_CONFIG
       && !secureClient.fixedImage
#endif
   ) {
      http.setAuthorization(settings.httpAuthUser.c_str(), settings.httpAuthPassword.c_str());
      Serial.println("[DL] HTTP Auth enabled");
   }

   bool canSkipIfUnchanged = !settings.forceDownload && hasValidFlashImage(activeImageSlotName()) &&
                             (!settings.requireImageDigest || activeImageDigest.length() == 44);
   if (canSkipIfUnchanged && settings.lastModified.length() > 0) {
      if (settings.lastModified.startsWith("etag:"))
         http.addHeader("If-None-Match", settings.lastModified.substring(5));
      else
         http.addHeader("If-Modified-Since", settings.lastModified);
   }

   const char *headerKeys[] = {"Last-Modified", "ETag", "X-OpenPaper-Sleep-Seconds", "Transfer-Encoding", "Content-Digest"};
   http.collectHeaders(headerKeys, 5);
   addTelemetryHeaders(http);

#ifdef PANEL_TRUST_CONFIG
#ifdef PANEL_FIXED_IMAGE_CONFIG
   int httpCode = secureClient.fixedImage ? http.GET() : getPanelResponse(http);
#else
   int httpCode = getPanelResponse(http);
#endif
#else
   int httpCode = http.GET();
#endif
   int srvSleep = http.header("X-OpenPaper-Sleep-Seconds").toInt();
   diagnosticHttpStatus = httpCode;
   uint32_t srvSleepAtMs = millis();

   if (httpCode == HTTP_CODE_NOT_MODIFIED && canSkipIfUnchanged && settings.lastModified.length()) {
      Serial.println("[DL] Image unchanged (HTTP 304); skipping download.");
      if (srvSleep >= 60 && srvSleep <= 86400) {
         serverSleepSeconds = srvSleep;
         serverSleepReceivedMs = srvSleepAtMs;
      }
      http.end();
      return 1;
   }

   if (httpCode > 0) {
      // file found at server
      if (httpCode == HTTP_CODE_OK) {
         char expectedDigest[45];
         const auto digest = readImageDigest(http.header("Content-Digest").c_str(), expectedDigest);
         if (digest == ImageDigestResult::Invalid || (settings.requireImageDigest && digest != ImageDigestResult::Present)) {
            Serial.println("[DL] Required SHA-256 missing or invalid Content-Digest");
            http.end();
            return DL_DIGEST_ERROR;
         }
         String etag = http.header("ETag");
         etag.trim();
         String lastMod = http.header("Last-Modified");
         lastMod.trim();
         String validator = (etag.length() > 0) ? ("etag:" + etag) : lastMod;
         if (validator.length() > MAX_SETTING_STRING_LEN) {
            // Does not fit into EEPROM; a truncated validator would never match.
            validator = (lastMod.length() <= MAX_SETTING_STRING_LEN) ? lastMod : String("");
         }
         const bool validatorMatches = settings.lastModified.startsWith("etag:")
                                           ? (etag.length() > 0 && ("etag:" + etag) == settings.lastModified)
                                           : (etag.length() == 0 && lastMod.length() > 0 && lastMod == settings.lastModified);
         const bool unchanged = canSkipIfUnchanged && validator.length() > 0 && validatorMatches;
         if (unchanged && digest == ImageDigestResult::Missing) {
            Serial.println("[DL] File not modified, skipping download.");
            if (srvSleep >= 60 && srvSleep <= 86400) {
               serverSleepSeconds = srvSleep;
               serverSleepReceivedMs = srvSleepAtMs;
            }
            http.end();
            return 1; // 1 means not modified
         }

         int len = http.getSize(); // -1: the server did not send the length
         httpFileSize = len;
         String transferEncoding = http.header("Transfer-Encoding");
         transferEncoding.toLowerCase();
         const bool chunked = transferEncoding.indexOf("chunked") >= 0;
         if (chunked)
            len = -1; // the end is marked by the last chunk

         const uint32_t downloadCapacity = downloadSlotSize();
         if (!openSlot(fileName.c_str(), downloadCapacity, saveFile)) {
            http.end();
            return DL_FLASH_ERROR;
         }
         if (len > 0 && (uint32_t)len > downloadCapacity) {
            Serial.printf("[DL] File too large (%d bytes, at most %u), not downloaded.\n", len, (unsigned)downloadCapacity);
            saveFile.close();
            http.end();
            return DL_TOO_LARGE;
         }
         rawSlotBegin(downloadCapacity);
         Serial.printf("[DL] Download Size: %d%s\n", len, chunked ? " (chunked)" : "");
         int buff_size = 2048;
         unsigned char *buff = (unsigned char *)malloc(buff_size);
         if (buff == nullptr) {
            Serial.println("[DL] WARNING: Failed to allocate 2048 bytes, trying 512 bytes...");
            buff_size = 512;
            buff = (unsigned char *)malloc(buff_size);
         }
         if (buff == nullptr) {
            Serial.println("[DL] ERROR: Failed to allocate memory for download buffer!");
            discardFlashSlot(saveFile);
            http.end();
            return DL_NO_MEMORY;
         }

         WiFiClient *stream = http.getStreamPtr();
         ChunkedDecoder chunkDecoder;
         unsigned long lastDataTime = millis();
         bool dlFailed = false;

         // The body ends after Content-Length bytes, with the last chunk, or (neither given)
         // when the server closes the connection.
         while (!chunkDecoder.done() && (http.connected() || stream->available() > 0) && (len > 0 || len == -1)) {
            int available_bytes = stream->available();
            if (available_bytes > 0) {
               int to_read = (available_bytes > buff_size) ? buff_size : available_bytes;
               if (len > 0 && to_read > len)
                  to_read = len;
               int c = stream->read(buff, to_read);
               if (c > 0) {
                  lastDataTime = millis();
                  if (len > 0) {
                     len -= c;
                  }
                  const bool stored = chunked ? chunkDecoder.feed(buff, c, rawSlotWrite) : rawSlotWrite(buff, c);
                  if (!stored) {
                     Serial.println(rawSlot.overflow ? "[DL] File does not fit into the flash" : "[DL] Body not readable or flash write failed");
                     dlFailed = true;
                     break;
                  }
               }
               else if (c < 0) {
                  Serial.println("[DL] Stream read error");
                  dlFailed = true;
                  break;
               }
            }
            else {
               // No data available currently
               if (millis() - lastDataTime > 15000) {
                  Serial.println("[DL] Stream read timeout");
                  dlFailed = true;
                  break;
               }
               delay(1);
            }

            if (WiFi.status() != WL_CONNECTED) {
               Serial.println("[DL] WiFi disconnected during download");
               dlFailed = true;
               break;
            }
         }

         free(buff);

         lastDownloadedBytes = rawSlot.written;
         if (rawSlot.overflow) {
            Serial.printf("[DL] File too large (more than %u bytes), discarding.\n", (unsigned)saveFile.size());
            discardFlashSlot(saveFile);
            http.end();
            return DL_TOO_LARGE;
         }
         const bool complete = chunked ? chunkDecoder.done() : (httpFileSize <= 0 || lastDownloadedBytes == (uint32_t)httpFileSize);
         if (dlFailed || WiFi.status() != WL_CONNECTED || lastDownloadedBytes == 0 || !complete || !waitFlashReady()) {
            Serial.printf("[DL] Download incomplete (%u / %d bytes), discarding.\n", lastDownloadedBytes, httpFileSize);
            discardFlashSlot(saveFile);
            http.end();
            return DL_INCOMPLETE;
         }

         tempLastModified = validator;
         if (digest == ImageDigestResult::Present && !verifyDownloadedDigest(saveFile, lastDownloadedBytes, expectedDigest)) {
            Serial.println("[DL] Download slot SHA-256 differs from Content-Digest");
            discardFlashSlot(saveFile);
            http.end();
            return DL_DIGEST_ERROR;
         }
         if (srvSleep >= 60 && srvSleep <= 86400) {
            serverSleepSeconds = srvSleep;
            serverSleepReceivedMs = srvSleepAtMs;
         }
         saveFile.close();
         if (digest == ImageDigestResult::Present) downloadedDigest = expectedDigest;
         if (unchanged && downloadedDigest == activeImageDigest) success = DL_NOT_MODIFIED;
      }
      else {
         Serial.printf("[DL] Server answered with HTTP %d\n", httpCode);
         success = DL_HTTP_STATUS;
      }
   }
   else {
      Serial.printf("[DL] Error on HTTP request: %s\n", http.errorToString(httpCode).c_str());
      success = DL_REQUEST_FAILED;
   }
   http.end();
   return success;
}

// https://github.com/zenmanenergy/ESP8266-Arduino-Examples/blob/master/helloWorld_urlencoded/urlencode.ino
unsigned char h2int(char c) {
   if (c >= '0' && c <= '9') {
      return ((unsigned char)c - '0');
   }
   if (c >= 'a' && c <= 'f') {
      return ((unsigned char)c - 'a' + 10);
   }
   if (c >= 'A' && c <= 'F') {
      return ((unsigned char)c - 'A' + 10);
   }
   return (0);
}

String urldecode(String str) {
   String encodedString = "";
   char c;
   char code0;
   char code1;
   for (int i = 0; i < str.length(); i++) {
      c = str.charAt(i);
      if (c == '+') {
         encodedString += ' ';
      }
      else if (c == '%') {
         i++;
         code0 = str.charAt(i);
         i++;
         code1 = str.charAt(i);
         c = (h2int(code0) << 4) | h2int(code1);
         encodedString += c;
      }
      else {
         encodedString += c;
      }
      yield();
   }
   return encodedString;
}

int storeSleepTimeMem(int updateTime) {
   int returnSleepTime = readIntFromFlash(210);
   if (returnSleepTime == -1)
      returnSleepTime = DEFAULT_SLEEP;
   if (updateTime > 0) {
      if (returnSleepTime != updateTime) {
         systemData.newSleepTimeSet = true;
         if (DEBUG_FLAG)
            Serial.printf("[MEM] Update Sleep Time to %d\n", updateTime);
         writeIntToFlash(updateTime, 210);
      }
      returnSleepTime = updateTime;
   }
   else {
      if (DEBUG_FLAG)
         Serial.printf("[MEM] Get Sleep Time: %d\n", returnSleepTime);
   }
   return returnSleepTime;
}

void debugFS() {
#if DEBUG
   Serial.printf("[MAIN] SPIFFS usage %d/%d heap free: %d/%d\n", SPIFFS.usedBytes(), SPIFFS.totalBytes(), ESP.getFreeHeap(), ESP.getHeapSize());
#endif
}

void logStorageDiagnostics() {
#if DEBUG
   uint8_t id[5] = {0, 0, 0, 0, 0};
   SerialFlash.readID(id);
   const uint32_t capacity = SerialFlash.capacity(id);
   const uint32_t blockSize = SerialFlash.blockSize();
   Serial.printf("[STORAGE] SerialFlash JEDEC ID: %02X %02X %02X %02X %02X\n", id[0], id[1], id[2], id[3], id[4]);
   Serial.printf("[STORAGE] SerialFlash capacity: %u bytes, erase block: %u bytes\n", capacity, blockSize);

   uint64_t lastAllocatedEnd = 0;
   SerialFlash.opendir();
   char filename[64];
   uint32_t listedSize = 0;
   while (SerialFlash.readdir(filename, sizeof(filename), listedSize)) {
      SerialFlashFile file = SerialFlash.open(filename);
      if (!file) {
         Serial.printf("[STORAGE] File unavailable: %s (listed size %u)\n", filename, listedSize);
         continue;
      }
      const uint32_t address = file.getFlashAddress();
      const uint32_t size = file.size();
      const uint64_t end = (uint64_t)address + size;
      if (end > lastAllocatedEnd)
         lastAllocatedEnd = end;
      Serial.printf("[STORAGE] File %s: address %u, size %u, end %llu\n", filename, address, size,
                    (unsigned long long)end);
   }
   const uint32_t tailFree = (capacity > lastAllocatedEnd) ? (uint32_t)(capacity - lastAllocatedEnd) : 0;
   Serial.printf("[STORAGE] Last allocated end: %llu, free tail: %u bytes\n",
                 (unsigned long long)lastAllocatedEnd, tailFree);

   nvs_stats_t nvsStats = {};
   const esp_err_t nvsResult = nvs_get_stats(NULL, &nvsStats);
   if (nvsResult == ESP_OK) {
      Serial.printf("[STORAGE] NVS entries: used %u, free %u, available %u, total %u, namespaces %u\n",
                    (unsigned)nvsStats.used_entries, (unsigned)nvsStats.free_entries,
                    (unsigned)nvsStats.available_entries, (unsigned)nvsStats.total_entries,
                    (unsigned)nvsStats.namespace_count);
   }
   else {
      Serial.printf("[STORAGE] NVS statistics unavailable: %s (0x%x)\n", esp_err_to_name(nvsResult), nvsResult);
   }
#endif
}

static uint32_t alignFlashAddress(uint32_t address, uint32_t blockSize) {
   if (blockSize == 0)
      return 0;
   const uint64_t aligned = ((uint64_t)address + blockSize - 1) / blockSize * blockSize;
   return (aligned <= UINT32_MAX) ? (uint32_t)aligned : 0;
}

static bool findSafeSerialFlashAppendAddress(uint32_t capacity, uint32_t blockSize, uint32_t &appendAddress) {
   if (capacity == 0 || blockSize == 0)
      return false;

   uint32_t directoryHeader[2] = {0, 0};
   SerialFlash.read(0, directoryHeader, sizeof(directoryHeader));
   if (directoryHeader[0] != 0xFA96554C)
      return false;

   const uint32_t maxFiles = directoryHeader[1] & 0xFFFF;
   if (maxFiles == 0)
      return false;
   const uint32_t fileInfoBase = 8 + maxFiles * 2;
   uint32_t firstFreeIndex = maxFiles;
   uint64_t highestEnd = 0;

   for (uint32_t index = 0; index < maxFiles; index++) {
      uint16_t hash = 0xFFFF;
      SerialFlash.read(8 + index * sizeof(hash), &hash, sizeof(hash));
      if (hash == 0xFFFF) {
         if (firstFreeIndex == maxFiles)
            firstFreeIndex = index;
         continue;
      }
      if (firstFreeIndex != maxFiles)
         return false;

      uint32_t fileInfo[3] = {0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF};
      SerialFlash.read(fileInfoBase + index * 10, fileInfo, 10);
      const uint64_t fileEnd = (uint64_t)fileInfo[0] + fileInfo[1];
      if (fileInfo[0] < blockSize || fileInfo[0] >= capacity || fileEnd > capacity || fileEnd <= fileInfo[0])
         return false;
      highestEnd = max(highestEnd, fileEnd);
   }

   if (firstFreeIndex == 0 || firstFreeIndex == maxFiles)
      return false;

   uint32_t previousEntry[3] = {0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF};
   SerialFlash.read(fileInfoBase + (firstFreeIndex - 1) * 10, previousEntry, 10);
   const uint64_t previousEntryEnd = (uint64_t)previousEntry[0] + previousEntry[1];
   if (previousEntry[0] < blockSize || previousEntryEnd > capacity || previousEntryEnd <= previousEntry[0] ||
       previousEntryEnd != highestEnd)
      return false;

   appendAddress = alignFlashAddress((uint32_t)previousEntryEnd, blockSize);
   return appendAddress >= previousEntryEnd && appendAddress < capacity;
}

static bool imageSlotDoesNotOverlap(const char *name, uint32_t start, uint32_t length) {
   SerialFlashFile file = SerialFlash.open(name);
   if (!file)
      return true;
   const uint64_t end = (uint64_t)start + length;
   const uint64_t otherStart = file.getFlashAddress();
   const uint64_t otherEnd = otherStart + file.size();
   return end <= otherStart || otherEnd <= start;
}

static void initializeTransitionImageSlotB() {
   secondaryImageSlotAvailable = false;
   prepareSpiBusForFlash();

   uint8_t id[5] = {0, 0, 0, 0, 0};
   SerialFlash.readID(id);
   const uint32_t capacity = SerialFlash.capacity(id);
   uint32_t blockSize = SerialFlash.blockSize();
   if (blockSize == 0 || capacity == 0) {
      Serial.println("[FLASH] Slot B unavailable: external flash geometry is unknown; using single-slot mode.");
      return;
   }

   const uint32_t slotAllocationSize = alignFlashAddress(IMAGE_SLOT_SIZE, blockSize);
   const uint32_t backupAllocationSize = slotAllocationSize;
   if (slotAllocationSize == 0 || backupAllocationSize == 0) {
      Serial.println("[FLASH] Slot B unavailable: invalid slot geometry; using single-slot mode.");
      return;
   }

   SerialFlashFile slotB = SerialFlash.open(IMAGE_SLOT_B_NAME);
   if (slotB) {
      const uint32_t address = slotB.getFlashAddress();
      const uint32_t size = slotB.size();
      const uint32_t backupStart = capacity - backupAllocationSize;
      if (address % blockSize == 0 && size >= slotAllocationSize &&
          (uint64_t)address + size <= backupStart &&
          imageSlotDoesNotOverlap(IMAGE_SLOT_A_NAME, address, size) &&
          imageSlotDoesNotOverlap(DOWNLOAD_SLOT_NAME, address, size)) {
         secondaryImageSlotAvailable = true;
         Serial.printf("[FLASH] Slot B available at %u (%u bytes); migration backup reserve starts at %u.\n",
                       address, size, backupStart);
      }
      else {
         Serial.println("[FLASH] Slot B has an unexpected layout; preserving it and using single-slot mode.");
      }
      return;
   }

   uint32_t appendAddress = 0;
   if (!findSafeSerialFlashAppendAddress(capacity, blockSize, appendAddress)) {
      Serial.println("[FLASH] Slot B unavailable: directory allocation order is not safely appendable; using single-slot mode.");
      return;
   }

   const uint64_t reserveEnd = (uint64_t)appendAddress + slotAllocationSize + backupAllocationSize;
   if (reserveEnd > capacity) {
      Serial.println("[FLASH] Slot B unavailable: insufficient room for slot B and migration backup; using single-slot mode.");
      return;
   }

   const uint32_t backupStart = capacity - backupAllocationSize;
   if ((uint64_t)appendAddress + slotAllocationSize > backupStart) {
      Serial.println("[FLASH] Slot B unavailable: it would overlap the migration backup reserve; using single-slot mode.");
      return;
   }

   Serial.printf("[FLASH] Adding transition slot B at %u (%u bytes).\n", appendAddress, slotAllocationSize);
   if (!SerialFlash.createErasable(IMAGE_SLOT_B_NAME, IMAGE_SLOT_SIZE)) {
      Serial.println("[FLASH] Slot B allocation failed; preserving the existing directory and using single-slot mode.");
      return;
   }

   slotB = SerialFlash.open(IMAGE_SLOT_B_NAME);
   if (!slotB || slotB.getFlashAddress() != appendAddress || slotB.size() != slotAllocationSize ||
       !imageSlotDoesNotOverlap(IMAGE_SLOT_A_NAME, slotB.getFlashAddress(), slotB.size()) ||
       !imageSlotDoesNotOverlap(DOWNLOAD_SLOT_NAME, slotB.getFlashAddress(), slotB.size())) {
      Serial.println("[FLASH] Slot B allocation verification failed; it will remain unused and the directory will not be rebuilt.");
      return;
   }

   secondaryImageSlotAvailable = true;
   Serial.printf("[FLASH] Slot B ready at %u (%u bytes); migration backup reserve starts at %u.\n",
                 slotB.getFlashAddress(), slotB.size(), backupStart);
}

#if !defined(EPD_TYPE_13INCH) || !defined(PANEL_TRUST_CONFIG)
void sdTest() {
   // Test read/write
   FsFile testFile;
   if (testFile.open("test.txt", O_WRONLY | O_CREAT | O_TRUNC)) {
      Serial.println("Writing to test.txt...");
      testFile.println("Hello SD Card! This is a test of the SdFat library.");
      testFile.close();
      Serial.println("Write complete.");

      if (testFile.open("test.txt", O_RDONLY)) {
         Serial.println("Reading from test.txt:");
         while (testFile.available()) {
            Serial.write(testFile.read());
         }
         testFile.close();
         Serial.println("\nRead complete.");
      }
      else {
         Serial.println("Failed to open test.txt for reading.");
      }
   }
   else {
      Serial.println("Failed to create test.txt.");
   }
}

bool sdInit() {
   if (systemData.sdReady) {
      if (DEBUG_FLAG)
         Serial.println("[SD] skip, init is done...");
      return true;
   }
   if (!sd.begin(SdSpiConfig(CS_SD_PIN, SHARED_SPI, DISPLAY_SPI_SPEED))) {
      Serial.println("[SD] mount failed, attempting to format the card...");
      FatFormatter fatFormatter;
      uint8_t buffer[512];
      SdCardFactory cardFactory;
      SdCard *m_card = cardFactory.newCard(SdSpiConfig(CS_SD_PIN, SHARED_SPI, DISPLAY_SPI_SPEED));

      if (!m_card || m_card->errorCode()) {
         Serial.println("[SD] Hardware error: could not detect SD card!");
         return false;
      }
      else {
         bool formatSuccess = fatFormatter.format(m_card, buffer, &Serial);
         if (formatSuccess) {
            Serial.println("Format complete! Retrying mount...");
            if (sd.begin(SdSpiConfig(CS_SD_PIN, SHARED_SPI, DISPLAY_SPI_SPEED))) {
               Serial.println("[SD] mounted successfully after format.");
               systemData.sdReady = true;
               return true;
            }
            else {
               Serial.println("[SD] mount failed even after format.");
               return false;
            }
         }
         else {
            Serial.println("[SD] Format failed!");
            return false;
         }
      }
   }
   else {
      Serial.println("[SD] initialization done.");
      systemData.sdReady = true;
      return true;
   }
   return false;
}
#endif

static bool isRetryableImageRequestFailure(int result) {
   if (result == DL_REQUEST_FAILED || result == DL_INCOMPLETE)
      return true;
   if (result != DL_HTTP_STATUS)
      return false;
   return diagnosticHttpStatus == 408 || diagnosticHttpStatus == 429 ||
          (diagnosticHttpStatus >= 500 && diagnosticHttpStatus <= 599);
}

int loadImageFromWeb(String url, String fileName) {
   if (url.length() < 1)
      return -2;
   Serial.println("[DL] Requesting configured image");
   // int setImage = 0; // Trigger refresh
   int downloadOk = 0;
   String newUrl = getRedirect(url);
   const int maxRetries = 3;
   const int maxAttempts = maxRetries + 1;
   for (int attempt = 1; attempt <= maxAttempts; attempt++) {
      Serial.printf("[DL] Image request attempt %d/%d\n", attempt, maxAttempts);
      debugFS();
      downloadOk = downloadAndSaveFile(fileName, newUrl);
      if (downloadOk == DL_OK || downloadOk == DL_NOT_MODIFIED) {
         if (settings.forceDownload)
            downloadOk = DL_OK;
         return downloadOk;
      }

      if (!isRetryableImageRequestFailure(downloadOk) || attempt == maxAttempts)
         break;
      Serial.printf("[DL] Temporary image request failure (%d); retry %d/%d in 30 seconds.\n",
                    downloadOk, attempt, maxRetries);
      if (WiFi.status() != WL_CONNECTED) {
         WiFi.disconnect(true);
         WiFi.begin(wifiSettings.ssid.c_str(), wifiSettings.pss.c_str());
      }
      delay(30000);
   }
   Serial.printf("[DL] Download failed (%d)\n", downloadOk);
   return downloadOk;
}

String setLeadingZero(String input) {
   String result = "";
   if (input.length() == 1) {
      result = "0" + input;
   }
   else {
      result = input;
   }

   return result;
}

void setDeviceUid() {
   byte mac[6];
   WiFi.mode(WIFI_STA);
   WiFi.macAddress(mac);
   if (DEBUG_FLAG) {
      Serial.print("[WIFI] MAC: ");
      for (int i = 0; i < 6; i++) {
         Serial.printf("%02X", mac[i]);
         if (i < 5) {
            Serial.print(":");
         }
      }
      Serial.println();
   }
   String uniq = setLeadingZero(String(mac[0], HEX)) + setLeadingZero(String(mac[1], HEX)) + setLeadingZero(String(mac[2], HEX)) + setLeadingZero(String(mac[3], HEX)) + setLeadingZero(String(mac[4], HEX)) + setLeadingZero(String(mac[5], HEX));
   const uint8_t MSG_BUF_SIZE = 100;
   char mesg[MSG_BUF_SIZE] = {'\0'}; // Serial input message buffer
   uniq.toCharArray(mesg, MSG_BUF_SIZE);
   sprintf(CLIENT_ID, "%s%s", EPD_TYPE_IDENTIFIER, mesg);
   Serial.print("[MAIN] UID: ");
   Serial.println(CLIENT_ID);
}

// sleep x seconds
void gotToDeepSleep(int wakeuptimeout, bool showScreen, bool motionWake) {
   Serial.printf("[MAIN] Going to Sleep for %d seconds (MotionWake: %d)\n", wakeuptimeout, motionWake);
   // Standby: the charger is off and stays off (pin held low through deep sleep). Only if the
   // user switched "Charger Mode" on, it keeps charging while the frame sleeps.
   chargeMode(settings.chargerMode);
   checkOrientationInBackground(0, false);
   if (!settings.sleepDisabled)
      WiFi.disconnect(true);
   if (motionWake) {
      accIntSet(80); // Set acc int wakeup /TODO: disable if no motion wakeup
   }
   else {
      accIntSet(0);
   }
   waitDisplayComplete(false);
#if !defined(EPD_TYPE_13INCH) || !defined(PANEL_TRUST_CONFIG)
   if (wakeuptimeout <= 0 && showScreen) {
      displayTurnOn();
      waitDisplayComplete(true);
   }
#endif
   ledBlink(0, false);
   delay(5);
   display.hibernate();
   powerSupplyDisplay(false);
   delay(5);
   // digitalWrite(RST_PIN, 0);
   Serial.flush();
   delay(10);
   if (!settings.sleepDisabled)
      setCpuFrequencyMhz(40);
   delay(5);
   pinMode(RST_PIN, INPUT);
   pinMode(CS_EPD_PIN, INPUT);
   pinMode(DC_PIN, INPUT);
   if (!settings.sleepDisabled)
      pinMode(LED_PIN, INPUT);
   pinMode(CS_FLASH_PIN, INPUT);
   pinMode(SCK_PIN, INPUT);
   pinMode(MOSI_PIN, INPUT);
   pinMode(MISO_PIN, INPUT);
#ifdef EPD_TYPE_13INCH
   // Sample before releasing Wire; the LP core watches for loss even if USB is present now.
   if (!settings.sleepDisabled) {
      usbCheckConnect();
      Wire.end();
   }
#endif
   pinMode(I2C_SDA_PIN, INPUT);
   pinMode(I2C_SCL_PIN, INPUT);
   pinMode(BAT_VOLT_EN_PIN, INPUT);
   pinMode(12, INPUT); // USB TEST PINS
   pinMode(13, INPUT); // USB TEST PINS
   if (settings.sleepDisabled) {
      Serial.printf("[SLEEP] enter soft sleep\n");
      tickerFailsave.detach();
      ledBlink(2000, true);
      while (true) {
         // TODO: add trigger for reboot via wifi or ble for soft sleep
         delay(100);
      }
   }
   esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_ALL);
   if (wakeuptimeout > 0) {
      esp_sleep_enable_timer_wakeup(wakeuptimeout * uS_TO_S_FACTOR);
   }
   else {
      esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_ALL);
   }
   if (motionWake) {
      esp_sleep_enable_ext1_wakeup_io(BUTTON_PIN_BITMASK(GPIO_NUM_0), ESP_EXT1_WAKEUP_ANY_HIGH);
      rtc_gpio_pulldown_en(GPIO_NUM_0);
      rtc_gpio_pullup_dis(GPIO_NUM_0);
   }
#ifdef EPD_TYPE_13INCH
   startUsbPowerWatch(observedUsbLoss);
#endif
   esp_deep_sleep_start();
   ESP.restart(); // will never reach in deep sleep
}

int calculateSleepDuration(int defaultTimeout, bool forceReset, bool getDataOnly) {
   struct timeval now;
   gettimeofday(&now, NULL);

   if (getDataOnly) {
      time_t diff = now.tv_sec - previousWakeup.tv_sec;
      int predictedSleep = defaultTimeout - diff;
      if (predictedSleep < SLEEP_RECALCULATION_PERIOD_SECONDS || predictedSleep <= 0) {
         predictedSleep = defaultTimeout;
      }
      Serial.printf("[SLEEP] Return predicted sleep data only: %d \n", predictedSleep);

      return predictedSleep;
   }

   if (systemData.wakeupCause == wakeup_reason_t::TIMER) {
      if (DEBUG_FLAG)
         Serial.printf("[SLEEP] no manual wakeup (timer) - using full wakeup period...\n");
      previousWakeup = now;
      return defaultTimeout;
   }
   if (systemData.wakeupCause == wakeup_reason_t::BUTTON) {
      // TODO: cloud time feedback is needed here to calculate new wakeup
      if (DEBUG_FLAG)
         Serial.printf("[SLEEP] button wakeup - not able to calculate new sleep internally...\n");
      previousWakeup = now;
      return defaultTimeout;
   }
   if (forceReset) {
      if (DEBUG_FLAG)
         Serial.printf("[SLEEP] force reset - using full wakeup period...\n");
      previousWakeup = now;
      return defaultTimeout;
   }

   if (previousWakeup.tv_sec > now.tv_sec) {
      if (DEBUG_FLAG)
         Serial.printf("[SLEEP] detected invalid previous wakeup, resetting...\n");
      previousWakeup = timeval{
          .tv_sec = 0,
          .tv_usec = 0};
   }

   time_t diff = now.tv_sec - previousWakeup.tv_sec;

   if (diff <= 0) {
      if (DEBUG_FLAG)
         Serial.printf("[SLEEP] detected non positive sleep difference, resetting...\n");
      previousWakeup = now;
      diff = 0;
   }

   Serial.printf("[SLEEP] current time: %lld, previous time: %lld, difference: %lld\n", now.tv_sec, previousWakeup.tv_sec, diff);
   int predictedSleep = defaultTimeout - diff;
   // if the user refreshes less than one minute before the actual refresh will occur, skip that next refresh and use the current one instead.
   if (predictedSleep < SLEEP_RECALCULATION_PERIOD_SECONDS || predictedSleep <= 0) {
      Serial.printf("[SLEEP] manual reset within %d seconds of wakeup window. Reset to full window next\n", SLEEP_RECALCULATION_PERIOD_SECONDS);
      previousWakeup = now;
      return defaultTimeout;
   }

   return predictedSleep;
}

wakeup_reason_t getWakeupReason() {
   int resetReason0 = rtc_get_reset_reason(0);
   int wakeupReason = esp_sleep_get_wakeup_cause();
   Serial.printf("[WAKE] Reset: %s (%d), ROM reason: %d, wake cause: %d\n",
                 resetReasonName(esp_reset_reason()), int(esp_reset_reason()), resetReason0, wakeupReason);
   if (wakeupReason == esp_sleep_wakeup_cause_t::ESP_SLEEP_WAKEUP_UNDEFINED && resetReason0 == 1) {
      Serial.println("[WAKE] Power-on or reset-pin event; a button press cannot be distinguished from a supply interruption.");
      return wakeup_reason_t::BUTTON;
   }
#ifdef EPD_TYPE_13INCH
   if (esp_sleep_get_wakeup_causes() & BIT(ESP_SLEEP_WAKEUP_ULP)) {
      Serial.println("[WAKE] USB power restored");
      return wakeup_reason_t::USB_RESTORED;
   }
#endif
   if (wakeupReason == esp_sleep_wakeup_cause_t::ESP_SLEEP_WAKEUP_EXT1) {
      Serial.printf("[WAKE] Got Motion Wakeup\n");
      return wakeup_reason_t::MOTION;
   }
   if (wakeupReason == esp_sleep_wakeup_cause_t::ESP_SLEEP_WAKEUP_TIMER) {
      Serial.printf("[WAKE] Got Timer Wakeup \n");
      return wakeup_reason_t::TIMER;
   }
   Serial.printf("[WAKE] Got Button System Reset or Others\n");
   return wakeup_reason_t::SYSTEM_RESET;
}

bool usbInit() {
   Wire.beginTransmission(USBC_ADDR);
   Wire.write(0x01);
   Wire.endTransmission(true); // end write operation, as we just wanted to select the starting register

   Wire.requestFrom(USBC_ADDR, 1); // request 6 bytes from peripheral device #8
   char c = Wire.read();           // receive a byte as character
   if (c == 0b00010000) {
      Serial.println("[USB] init OK");
      return true;
   }
   else {
      Serial.println("[USB] init FAIL");
      return false;
   }
}

constexpr uint8_t FUSB_INTERRUPT = 0x14;
constexpr uint8_t FUSB_I_VBUS_CHG = 0x10;

static int readUsbRegister(uint8_t address) {
   Wire.beginTransmission(USBC_ADDR);
   Wire.write(address);
   if (Wire.endTransmission(true) != 0 || Wire.requestFrom(USBC_ADDR, 1) != 1) return -1;
   return Wire.read();
}

bool usbCheckConnect() {
   const int status = readUsbRegister(FUSB_STATUS);
   const bool powered = validVbus(status);
#ifdef EPD_TYPE_13INCH
   if (status >= 0 && !powered) observedUsbLoss = true;
#endif
   return powered;
}

#ifdef EPD_TYPE_13INCH
constexpr uint8_t WEAK_USB_MARKER = 0xD6;
static bool weakUsbSupply() {
   return EEPROM.read(WEAK_USB_ADDRESS) == WEAK_USB_MARKER;
}
#endif

bool usbAllowsFullRefresh() {
#ifdef EPD_TYPE_13INCH
   if (weakUsbSupply()) return false;
   if (renderMonitoring && vbusEventArmed && (renderJournal.usbObservation & VbusOkAtStart)) {
      const int events = readUsbRegister(FUSB_INTERRUPT);
      if (events >= 0 && (events & FUSB_I_VBUS_CHG)) {
         EEPROM.write(WEAK_USB_ADDRESS, WEAK_USB_MARKER); // Committed by finishImageRender.
         return false;
      }
   }
#endif
   return usbCheckConnect();
}

static bool clearVbusChange() {
   Wire.beginTransmission(USBC_ADDR);
   Wire.write(FUSB_INTERRUPT);
   Wire.write(FUSB_I_VBUS_CHG); // Write one to clear only this latched event.
   return Wire.endTransmission(true) == 0;
}

static uint8_t observeRenderUsb(bool armed) {
   uint8_t observation = 0;
   const int events = armed ? readUsbRegister(FUSB_INTERRUPT) : -1;
   if (events >= 0) {
      observation |= VbusChangeKnown;
      if (events & FUSB_I_VBUS_CHG) observation |= VbusChanged;
   }
   const int status = readUsbRegister(FUSB_STATUS);
   if (status >= 0) {
      observation |= VbusStatusKnown;
      if (validVbus(status)) observation |= VbusOk;
   }
   return observation;
}

int accInit(bool skipInit) {
   int orientation = 0;
   if (!skipInit) {
      if (myIMU.begin(6.25, 2, false) == IMU_SUCCESS) {
         if (DEBUG_FLAG)
            Serial.println("[ACC] initialized.");
      }
      else {
         Serial.println("[ACC] Failed to initialize.");
         return -1;
         // while (true);  // stop running sketch if failed
      }

      uint8_t readData = 0;

// Get the ID:
#if DEBUG
      if (myIMU.readRegister(&readData, KXTJ3_WHO_AM_I) ==
          IMU_SUCCESS) {
      }
      else {
         Serial.println("[ACC] Communication error, stopping.");
         return -1;
         // while (true);  // stop running sketch if failed
      }
#endif
   }
   myIMU.standby(false);

   uint8_t dataLowRes = 0;
   int acc_x = 0;
   int acc_y = 0;
   int acc_z = 0;
   bool sampleValid = true;

   if (myIMU.readRegister(&dataLowRes, KXTJ3_XOUT_H) ==
       IMU_SUCCESS) {
      // Read accelerometer data in mg as Float
      float acc_x_loc = myIMU.axisAccel(X);
      acc_x = round((int)(acc_x_loc * 10));
   }
   else {
      sampleValid = false;
   }

   if (myIMU.readRegister(&dataLowRes, KXTJ3_YOUT_H) ==
       IMU_SUCCESS) {
      // Read accelerometer data in mg as Float
      float acc_y_loc = myIMU.axisAccel(Y);
      acc_y = round((int)(acc_y_loc * 10));
   }
   else {
      sampleValid = false;
   }

   if (myIMU.readRegister(&dataLowRes, KXTJ3_ZOUT_H) ==
       IMU_SUCCESS) {
      // Read accelerometer data in mg as Float
      float acc_z_loc = myIMU.axisAccel(Z);
      acc_z = round((int)(acc_z_loc * 10));
   }
   else {
      sampleValid = false;
   }

   if (acc_x > 5 && acc_y < 5 && acc_y > -5) {
      orientation = 0;
   }
   if (acc_x < 5 && acc_x > -5 && acc_y > 5) {
      orientation = 1;
   }
   if (acc_x < -5 && acc_y < 5 && acc_y > -5) {
      orientation = 2;
   }
   if (acc_x < 5 && acc_x > -5 && acc_y < -5) {
      orientation = 3;
   }

   if (DEBUG_FLAG && !skipInit)
      Serial.printf("[ACC] Values: X:%d Y:%d Z:%d Orient: %d \n", acc_x, acc_y, acc_z, orientation);

   // Put IMU back into standby
   myIMU.resetInterrupt();
   myIMU.standby(true);
   return sampleValid ? orientation : -1;
}

bool accIntSet(int sensity) {
   pinMode(INT_PIN, INPUT);
   if (sensity == 0) {
      myIMU.resetInterrupt();
      myIMU.standby(true);
      return true;
   }
   myIMU.resetInterrupt();
   delay(1);
   myIMU.intConf(sensity, 3, 10, HIGH, -1, true, false, true, false, true);
   delay(1);
   return true;
}

void recheckAccOrient(int setOrientValue) {
   if (stopAccRecheck || isEpaperActive() || !settings.autoRotation || bleFile || fwUpdateInProgress)
      return;
   int accCheck = accInit(true);
   if (accCheck >= 0 && accCheck != readIntFromFlash(220)) {
      isOrientUpdate = true;
      systemData.deviceOrientation = accCheck;
      Serial.printf("[ACC] Update Orient to Mem: %d \n", systemData.deviceOrientation);
      writeIntToFlash(systemData.deviceOrientation, 220);
      // writeIntToFlash(0, 150);  // Reset picture version after ota to init update
      if (systemData.deviceOrientation == 2 || systemData.deviceOrientation == 3) {
         displaySetRotation(1);
      }
      else {
         displaySetRotation(0);
      }
   }
}

void checkOrientationInBackground(int setOrientValue, bool isRunning) {
   if (isRunning) {
      stopAccRecheck = false;
      Serial.printf("[ACC] Background update start\n");

      periodicAccCheck.attach_ms(1000, recheckAccOrient, setOrientValue);
   }
   else {
      Serial.printf("[ACC] Background update stop\n");
      stopAccRecheck = true;
      periodicAccCheck.detach();
      return;
   }

   return;
}

bool chargeMode(bool enable) {
   // on  = enable pin released (input), the hold is lifted
   // off = enable pin driven low and held, so it stays low through deep sleep
   bool chargeState = false;
   bool isCharging = false;
   pinMode(CHG_STAT_PIN, INPUT);
   delay(1);
   if (enable) {
      pinMode(CHG_EN_PIN, INPUT);
      gpio_hold_dis((gpio_num_t)CHG_EN_PIN);
      delay(5);
      chargeState = digitalRead(CHG_STAT_PIN);
      if (chargeState == LOW) {
         isCharging = true;
      }
      else {
         isCharging = false;
      }
   }
   else {
      gpio_set_level((gpio_num_t)CHG_EN_PIN, 0); // Preload the latch before enabling the output.
      pinMode(CHG_EN_PIN, OUTPUT);
      digitalWrite(CHG_EN_PIN, LOW);
      gpio_hold_dis((gpio_num_t)CHG_EN_PIN); // renew an older hold
      gpio_hold_en((gpio_num_t)CHG_EN_PIN);  // keeps the level while the chip sleeps
   }
   static bool statusLogged = false;
   static bool lastEnabled = false;
   static bool lastCharging = false;
   if (!statusLogged || enable != lastEnabled || isCharging != lastCharging) {
      Serial.println(!enable ? "[CHARGE] off - Charge OFF" :
                     (isCharging ? "[CHARGE] on - Charger ON" : "[CHARGE] on - Charger DONE"));
      statusLogged = true;
      lastEnabled = enable;
      lastCharging = isCharging;
   }
   systemData.charging = isCharging;
   return isCharging;
}

bool resetAll(bool resetWifi) {
   checkOrientationInBackground(0, false);
   Serial.printf("[MAIN] Reset - WIFI %d \n", resetWifi);
   writeIntToFlash(0, 220);          // restore screen orient to default
   storeSleepTimeMem(DEFAULT_SLEEP); // restore sleep mem store to default
   const char *imageSlots[] = {IMAGE_SLOT_A_NAME, IMAGE_SLOT_B_NAME};
   for (const char *slotName : imageSlots) {
      if (SerialFlash.exists(slotName)) {
         SerialFlashFile slotFile = SerialFlash.open(slotName);
         if (slotFile)
            eraseSlotContents(slotFile, slotFile.size());
      }
   }
   settings.activeSlot = 0;
#ifdef PANEL_EMERGENCY_CONFIG
   EEPROM.write(EMERGENCY_ACTIVE_ADDRESS, 0);
#endif
#ifdef EPD_TYPE_13INCH
   EEPROM.write(WEAK_USB_ADDRESS, 0);
#endif
   EEPROM.write(QUARTER_PROGRESS_ADDRESS, 0);
   EEPROM.write(PENDING_IMAGE_ADDRESS, 0);
   activeImageDigest = "";
   settings.manualOrientation = 0;
   settings.downloadUrl = "";
   settings.lastModified = "";
   settings.settingsLastModified = "";
   settings.imageMode = 1;
   settings.timeout = DEFAULT_SLEEP;
   settings.httpAuthUser = "";
   settings.httpAuthPassword = "";
   settings.chargerMode = false; // after a reset the charger is off until the user switches it on again
   chargeMode(false);
   if (resetWifi) {
      writeStringToFlash("", 0);  // storing ssid at address 0
      writeStringToFlash("", 40); // storing pss at address 40
      wifiSettings.ssid = "";
      wifiSettings.pss = "";
      wifiSettings.wifiRetries = 0;
      EepromClear();
   }
   renderJournal = renderJournalAtBoot = {};
   EEPROM.put(RENDER_JOURNAL_ADDRESS, renderJournal);
   return saveSettingsToFlash(EEPROM_SETTINGS_ADR);
}

void startupCounter(int reset) {
   preferences.begin("my-app", false);
   unsigned int counter = preferences.getUInt("counter", 0);
   counter++;
   if (reset || counter > 16) {
      if (StartCounter >= 5) {
         Serial.println("[MAIN] +5 button presses");
         StartCounter = 0;
         counter = 0;
         preferences.putUInt("counter", counter);
         preferences.end();
         resetAll(true);
         ESP.restart();
         return;
      }
      StartCounter = 0;
      counter = 0;
      Serial.println("[MAIN] Startup Counter RESET");
   }
   preferences.putUInt("counter", counter);
   preferences.end();
   StartCounter = counter;
   if (reset == 0)
      tickerStatupCounter.once_ms(3000, startupCounter, 1);
   return;
}

// inputs: nopicture,turnon,updatepicture,wifiactivate,deviceactivate
void updateDisplayAsyncFunction(int functionNumber) {
   epaperIsUpdating = true;
   if (functionNumber == 1) {
      powerSupplyDisplay(true);
      displaySetText("Connect via Bluetooth", false, true);
   }
   if (functionNumber == 2) {
   }
   if (functionNumber == 3) {
   }
   if (functionNumber == 4) {
   }
   if (functionNumber == 5) {
   }

   epaperIsUpdating = false;
   return;
}

bool updateDisplayAsync(String functionName) {
   int functionNumber = 0;
   if (functionName == "connect_bt") {
      functionNumber = 1;
   }
   if (functionName == "") {
      functionNumber = 2;
   }
   if (functionName == "") {
      functionNumber = 3;
   }
   if (functionName == "") {
      functionNumber = 4;
   }
   if (functionName == "") {
      functionNumber = 5;
   }

   if (epaperIsUpdating || functionNumber < 1) {
      return false;
   }
   onceDisplay.once_ms(100, updateDisplayAsyncFunction, functionNumber);
   return true;
}

static bool storedRasterOffset(StoredPictureFile &file, uint32_t &offset) {
   uint8_t header[54];
   if (!file || file.read(header, sizeof(header)) != sizeof(header)) return false;
   offset = 0;
   if (header[0] == 'B' && header[1] == 'M') {
      if (readLe32(header + 18) != IMG_WIDTH || int32_t(readLe32(header + 22)) != -IMG_HEIGHT ||
          readLe16(header + 28) != 4 || readLe32(header + 30) != 0) return false;
      offset = readLe32(header + 10);
      if (offset < sizeof(header)) return false;
   }
   return offset <= file.size() && file.size() - offset >= IMG_WIDTH * IMG_HEIGHT / 2;
}

// Logs the CRC32 of the display payload stored in a flash slot, so the HIL
// testbench can compare the on-device dithering result against a reference.
void logImageSlotCrc(const char *name) {
   if (!DEBUG_FLAG)
      return;
   prepareSpiBusForFlash();
   StoredPictureFile f(SerialFlash.open(name));
   const uint32_t payloadLen = (EPD_WIDTH * EPD_HEIGHT / 2);
   const uint32_t scratchSize = 4096;
   uint8_t *scratch = (uint8_t *)malloc(scratchSize);
   uint32_t crc = 0;
   uint32_t offset;
   bool valid = scratch && waitFlashIdle() && storedRasterOffset(f, offset);
   if (valid) f.seek(offset);
   for (uint32_t pos = 0; valid && pos < payloadLen;) {
      const uint32_t count = std::min(payloadLen - pos, scratchSize);
      valid = f.read(scratch, count) == count;
      if (valid) crc = crc32_le(crc, scratch, count);
      pos += count;
   }
   if (valid) {
      Serial.printf("[IMAGE] Slot CRC: 0x%08X (%s, %u bytes)\n", crc, name, payloadLen);
   }
   else {
      Serial.printf("[IMAGE] Slot CRC: unavailable (%s)\n", name);
   }
   free(scratch);
   if (f)
      f.close();
}

static uint8_t displayContent() {
   return EEPROM.read(EEPROM_DISPLAY_CONTENT_ADR);
}

#ifdef EPD_TYPE_13INCH
static bool renderStoredBatteryStep(int step) {
   prepareSpiBusForFlash();
   StoredPictureFile candidate(SerialFlash.open(activeImageSlotName()));
   uint32_t offset;
   const bool ok = storedRasterOffset(candidate, offset) &&
                   writeBatteryImageStep13(SPI, candidate, offset, EEPROM.read(QUARTER_ROTATION_ADDRESS) == 1, step);
   if (candidate) candidate.close();
   return ok;
}
#endif

static void loadRenderJournal() {
   static_assert(RENDER_JOURNAL_ADDRESS + sizeof(RenderJournal) <= EEPROM_SIZE, "Render record must fit EEPROM");
   renderJournalStorageOk = eepromReady;
   if (eepromReady) EEPROM.get(RENDER_JOURNAL_ADDRESS, renderJournal);
   if (!validRenderJournal(renderJournal)) renderJournal = {};
   renderJournalAtBoot = renderJournal;
   if (renderNeedsRecovery(renderJournal)) {
      Serial.printf("[IMAGE] Incomplete render at boot: attempt=%lu stage=%s slot=%u result=%d; display recovery required.\n",
                    (unsigned long)renderJournal.attempt, renderStageName(renderJournal.stage),
                    renderJournal.slot, renderJournal.result);
   }
}

static bool saveRenderJournal() {
   if (!eepromReady) {
      renderJournalStorageOk = false;
      Serial.println("[IMAGE] Render state storage is unavailable.");
      return false;
   }
   EEPROM.put(RENDER_JOURNAL_ADDRESS, renderJournal);
   renderJournalStorageOk = EEPROM.commit();
   if (!renderJournalStorageOk) Serial.println("[IMAGE] Could not persist render state.");
   return renderJournalStorageOk;
}

// A hard reset during the same cooldown must never count as a new render failure.
static unsigned renderPowerDelay(esp_reset_reason_t reason, bool timerWake) {
#ifdef EPD_TYPE_13INCH
   // A completed quarter image may be cleaned up on a new USB connection. Require a
   // battery wake with both VSAFE0V and CC detach; an I2C failure is not a disconnect.
   if (weakUsbSupply() && quarterCleanupDue() && !renderNeedsRecovery(renderJournal)) {
      const int status = readUsbRegister(FUSB_STATUS);
      if (status >= 0 && (status & 0x49) == 0x40) {
         EEPROM.write(WEAK_USB_ADDRESS, 0);
         if (!EEPROM.commit()) EEPROM.write(WEAK_USB_ADDRESS, WEAK_USB_MARKER);
      }
   }
#endif
   if (!renderNeedsRecovery(renderJournal) || renderJournal.stage == RenderStage::Failed) return 0;
   constexpr unsigned delays[] = {60, 300, 900, 3600};
   constexpr uint8_t levels = sizeof(delays) / sizeof(delays[0]);
   const bool powerReset = reason == ESP_RST_BROWNOUT || reason == ESP_RST_POWERON || reason == ESP_RST_PWR_GLITCH;
#ifdef EPD_TYPE_13INCH
   // Also adopt interruptions already counted by the previous backoff-only firmware.
   const bool enableQuarters = renderJournal.target == DISPLAY_PICTURE && !weakUsbSupply() &&
                               (powerReset || renderJournal.countedResetReason != 0) &&
                               ((renderJournal.usbObservation & VbusOkAtStart) || usbCheckConnect());
   if (enableQuarters) {
      EEPROM.write(WEAK_USB_ADDRESS, WEAK_USB_MARKER);
      if (renderJournal.countedResetReason && !saveRenderJournal())
         Serial.println("[POWER] Could not persist segmented USB mode.");
   }
#endif
   if (renderJournal.countedResetReason == 0) {
      if (!powerReset) return 0;
      if (renderJournal.powerRetryLevel < levels) ++renderJournal.powerRetryLevel;
      renderJournal.countedResetReason = uint8_t(reason);
      if (!saveRenderJournal()) Serial.println("[POWER] Retry delay could not be persisted.");
   }
   else if (reason == ESP_RST_DEEPSLEEP && timerWake) {
      return 0;
   }
   const uint8_t level = renderJournal.powerRetryLevel;
   return level >= 1 && level <= levels ? delays[level - 1] : delays[levels - 1];
}

void noteRenderStage(RenderStage stage) {
   if (!renderMonitoring || renderJournal.stage == stage) return;
   renderJournal.stage = stage;
   renderJournal.elapsedMs = millis() - renderJournal.startedMs;
   saveRenderJournal();
   Serial.printf("[EPD] Render stage: %s, elapsed=%lu ms, BUSY=%d\n", renderStageName(stage),
                 (unsigned long)renderJournal.elapsedMs, digitalRead(BUSY_PIN));
}

void renderHeartbeat(const void *) {
   if (renderMonitoring && millis() - lastRenderHeartbeat >= 1000) {
      lastRenderHeartbeat = millis();
      const int batteryMv = readVDD(true, false);
      systemData.vddValue = batteryMv;
      renderJournal.batteryMinimumMv = min(renderJournal.batteryMinimumMv, uint16_t(batteryMv));
   }
   const int busyLevel = digitalRead(BUSY_PIN);
   if (renderMonitoring && (busyLevel != lastRenderBusyLevel ||
                            abs(systemData.vddValue - lastRenderLoggedVoltage) >= 500 ||
                            millis() - lastRenderStatusLog >= 10000)) {
      Serial.printf("[EPD] Render waiting: stage=%s elapsed=%lu ms BUSY=%d battery=%d mV sampledMin=%u mV\n",
                    renderStageName(renderJournal.stage), (unsigned long)(millis() - renderJournal.startedMs),
                    busyLevel, systemData.vddValue, renderJournal.batteryMinimumMv);
      lastRenderStatusLog = millis();
      lastRenderLoggedVoltage = systemData.vddValue;
      lastRenderBusyLevel = busyLevel;
   }
   delay(1); // The driver callback replaces its normal delay; keep yielding to the scheduler.
}

static bool beginImageRender(uint8_t target) {
   // Allow a complete refresh even after a long download/retry sequence.
   tickerFailsave.once_ms(FAILSAVE_TIMER * 1000, timeoutFailsafe, 0);
   ledBlink(0, false);
   if (settings.chargerMode) {
      Serial.println("[POWER] Pausing charging for the display update.");
      chargeMode(false);
   }
   systemData.vddValue = readVDD(true);
   const uint32_t attempt = renderJournal.attempt + 1;
   const uint8_t retryLevel = renderNeedsRecovery(renderJournal) ? renderJournal.powerRetryLevel : 0;
   renderJournal = {};
   renderJournal.powerRetryLevel = retryLevel;
   renderJournal.magic = RENDER_JOURNAL_MAGIC;
   renderJournal.attempt = attempt;
   renderJournal.startedMs = millis();
   renderJournal.batteryBeforeMv = renderJournal.batteryMinimumMv = systemData.vddValue;
   renderJournal.target = target;
   renderJournal.slot = settings.activeSlot;
   renderJournal.stage = RenderStage::Preparing;
   if (usbCheckConnect()) renderJournal.usbObservation = VbusOkAtStart;
   renderJournal.result = -1;
   if (!saveRenderJournal()) {
      if (settings.chargerMode) chargeMode(true);
      return false;
   }
   vbusEventArmed = clearVbusChange();
   renderMonitoring = true;
   lastRenderHeartbeat = lastRenderStatusLog = millis();
   lastRenderLoggedVoltage = systemData.vddValue;
   lastRenderBusyLevel = -1;
   display.epd2.setBusyCallback(renderHeartbeat, nullptr);
   Serial.printf("[IMAGE] Render begin: attempt=%lu target=%u slot=%u battery=%u mV\n",
                 (unsigned long)attempt, target, renderJournal.slot, renderJournal.batteryBeforeMv);
   return true;
}

static int finishImageRender(int result, bool segmented = false) {
   const uint8_t oldPresentation = displayContent();
   const uint8_t oldPending = EEPROM.read(PENDING_IMAGE_ADDRESS);
   const uint8_t oldProgress = EEPROM.read(QUARTER_PROGRESS_ADDRESS);
   if (result == 0 && !waitDisplayComplete(false)) result = -1;
   renderJournal.usbObservation |= observeRenderUsb(vbusEventArmed);
#ifdef EPD_TYPE_13INCH
   const uint8_t usb = renderJournal.usbObservation;
   if ((usb & VbusOkAtStart) && ((usb & VbusChanged) || (usb & (VbusStatusKnown | VbusOk)) == VbusStatusKnown))
      EEPROM.write(WEAK_USB_ADDRESS, WEAK_USB_MARKER);
#endif
   renderMonitoring = false;
   display.epd2.setBusyCallback(nullptr, nullptr);
   renderJournal.elapsedMs = millis() - renderJournal.startedMs;
   renderJournal.result = result;
   renderJournal.stage = result == 0 ? RenderStage::Complete : RenderStage::Failed;
   // Commit the completed presentation together with the journal, after BUSY is released.
   if (result == 0) {
      EEPROM.write(EEPROM_DISPLAY_CONTENT_ADR, renderJournal.target);
      if (renderJournal.target == DISPLAY_PICTURE) {
         EEPROM.write(PENDING_IMAGE_ADDRESS, 0);
         EEPROM.write(QUARTER_PROGRESS_ADDRESS, segmented ? QUARTER_CLEANUP_DUE : 0);
      }
   }
   if (!saveRenderJournal()) {
      EEPROM.write(EEPROM_DISPLAY_CONTENT_ADR, oldPresentation);
      EEPROM.write(PENDING_IMAGE_ADDRESS, oldPending);
      EEPROM.write(QUARTER_PROGRESS_ADDRESS, oldProgress);
      renderJournal.stage = RenderStage::Failed;
      renderJournal.result = result = -1;
      EEPROM.put(RENDER_JOURNAL_ADDRESS, renderJournal);
   }
   Serial.printf("[IMAGE] Render %s: result=%d elapsed=%lu ms sampledMin=%u mV\n",
                 result == 0 ? "complete" : "failed", result, (unsigned long)renderJournal.elapsedMs,
                 renderJournal.batteryMinimumMv);
   if (settings.chargerMode) chargeMode(true);
   return result;
}

#ifdef PANEL_QUARTER_TRIAL
struct QuarterTrialRecord {
   uint32_t attempt = 0;
   uint32_t elapsedMs[4] = {};
   uint16_t minimumMv[4] = {};
   uint8_t completed = 0;
   bool usbSeen = false;
};
constexpr int QUARTER_TRIAL_ADDRESS = 1500;
static_assert(QUARTER_TRIAL_ADDRESS + sizeof(QuarterTrialRecord) <= EEPROM_SIZE);
static_assert(QUARTER_TRIAL_ADDRESS > 1452 + sizeof(uint32_t));

// A workshop-only, one-shot comparison. Regular USB recovery always uses the original active slot.
static void runQuarterTrial() {
   const uint32_t start = millis();
   while (usbCheckConnect() && millis() - start < 90000) delay(100);
   if (usbCheckConnect() || readVDD(true) < BAT_OFF_VALUE) return;
   powerSupplyDisplay(true);
   prepareSpiBusForFlash();
   StoredPictureFile previous(SerialFlash.open(activeImageSlotName()));
   StoredPictureFile candidate(SerialFlash.open(imageSlotName(candidateImageSlot())));
   uint32_t oldOffset, newOffset;
   if (!secondaryImageSlotAvailable || !storedRasterOffset(previous, oldOffset) || !storedRasterOffset(candidate, newOffset)) return;
   if (settings.autoRotation) accUpdateOrient();
   else displaySetRotation(settings.manualOrientation);
   EEPROM.write(PENDING_IMAGE_ADDRESS, PENDING_IMAGE_MARKER);
   if (!beginImageRender(6)) return;
   QuarterTrialRecord trial;
   trial.attempt = renderJournal.attempt;
   EEPROM.put(QUARTER_TRIAL_ADDRESS, trial);
   bool ok = saveRenderJournal();
   uint16_t totalMinimum = renderJournal.batteryBeforeMv;
   for (int step = BATTERY_CONDITIONING_STEP; ok && step < BATTERY_IMAGE_STEPS; ++step) {
      trial.usbSeen = trial.usbSeen || usbCheckConnect();
      const int before = readVDD(true);
      if (trial.usbSeen || before < BAT_OFF_VALUE) { ok = false; break; }
      tickerFailsave.once_ms(FAILSAVE_TIMER * 1000, timeoutFailsafe, 0);
      renderJournal.batteryMinimumMv = before;
      const uint32_t started = millis();
      ok = writeBatteryImageStep13(SPI, candidate, newOffset, displaySettings.rotationPicture > 0, step);
      const uint32_t duration = millis() - started;
      if (step >= 0) {
         trial.elapsedMs[step] = duration;
         trial.minimumMv[step] = renderJournal.batteryMinimumMv;
         if (ok) trial.completed++;
      }
      Serial.printf("[EPD] Trial step %d: %lu ms, minimum %u mV, success=%d\n", step,
                    (unsigned long)duration, renderJournal.batteryMinimumMv, ok);
      totalMinimum = min(totalMinimum, renderJournal.batteryMinimumMv);
      trial.usbSeen = trial.usbSeen || usbCheckConnect();
      EEPROM.put(QUARTER_TRIAL_ADDRESS, trial);
      ok = saveRenderJournal() && ok && !trial.usbSeen;
   }
   previous.close();
   candidate.close();
   EEPROM.put(QUARTER_TRIAL_ADDRESS, trial);
   renderJournal.batteryMinimumMv = totalMinimum;
   finishImageRender(ok ? 0 : -1);
}
#endif

#ifdef EPD_TYPE_13INCH
static int showQuarterImage() {
   if (!quartersPending()) {
      // A full redraw, BLE upload or cleanup retry can start without quarter checkpoints.
      const uint8_t oldProgress = EEPROM.read(QUARTER_PROGRESS_ADDRESS);
      const uint8_t oldRotation = EEPROM.read(QUARTER_ROTATION_ADDRESS);
      const uint8_t oldPending = EEPROM.read(PENDING_IMAGE_ADDRESS);
      EEPROM.write(QUARTER_PROGRESS_ADDRESS, QUARTER_START);
      EEPROM.write(QUARTER_ROTATION_ADDRESS, displaySettings.rotationPicture > 0);
      EEPROM.write(PENDING_IMAGE_ADDRESS, PENDING_IMAGE_MARKER);
      if (!EEPROM.commit()) {
         EEPROM.write(QUARTER_PROGRESS_ADDRESS, oldProgress);
         EEPROM.write(QUARTER_ROTATION_ADDRESS, oldRotation);
         EEPROM.write(PENDING_IMAGE_ADDRESS, oldPending);
         return -1;
      }
   }
   int step = nextBatteryImageStep();
   renderPending = true;
   desiredPresentation = DISPLAY_PICTURE;
   if (!beginImageRender(DISPLAY_PICTURE)) return -1;
   const auto runStep = [](int index) {
      tickerFailsave.once_ms(FAILSAVE_TIMER * 1000, timeoutFailsafe, 0);
      return (usbCheckConnect() || readVDD(true) >= BAT_OFF_VALUE) && renderStoredBatteryStep(index);
   };
   int result = 0;
   // A retry starts cold too. A fully checkpointed render only needs the final journal commit.
   if (step < BATTERY_IMAGE_STEPS) {
      if (runStep(BATTERY_CONDITIONING_STEP)) Serial.println("[EPD] Battery conditioning complete.");
      else result = -1;
   }
   while (result == 0 && step < BATTERY_IMAGE_STEPS) {
      if (!runStep(step)) {
         result = -1;
         break;
      }
      const uint8_t previousProgress = EEPROM.read(QUARTER_PROGRESS_ADDRESS);
      EEPROM.write(QUARTER_PROGRESS_ADDRESS, QUARTER_START + step + 1);
      if (!EEPROM.commit()) {
         EEPROM.write(QUARTER_PROGRESS_ADDRESS, previousProgress);
         result = -1;
         break;
      }
      Serial.printf("[EPD] Battery image window %d/%d complete.\n", step + 1, BATTERY_IMAGE_STEPS);
      ++step;
   }
   result = finishImageRender(result, true);
   if (result == 0) {
      renderedPresentation = DISPLAY_PICTURE;
      renderPending = false;
   }
   return result;
}
#endif

static int showUsbNotice(const String &fileName) {
#ifdef EPD_TYPE_13INCH
   const uint8_t previous = displayContent();
   // An existing small warning can stay visible throughout the outage.
   if ((previous == DISPLAY_USB_NOTICE || previous == DISPLAY_ERROR_OVERLAY) &&
       !renderNeedsRecovery(renderJournal)) return 0;
   const bool hasBacking = hasValidFlashImage(fileName.c_str());
   if (renderNeedsRecovery(renderJournal) || previous != DISPLAY_PICTURE || !hasBacking) {
      // A partial warning cannot establish that the underlying full image is complete.
      EEPROM.write(PENDING_IMAGE_ADDRESS, PENDING_IMAGE_MARKER);
   }
   if (!beginImageRender(DISPLAY_USB_NOTICE)) return -1;
   const int result = finishImageRender(showUsbPowerOverlay(hasBacking && !newImageNeedsRender() ? fileName : String()));
   if (result == 0) renderedPresentation = DISPLAY_USB_NOTICE;
   renderPending = true;
   return result;
#else
   (void)fileName;
   return RENDER_USB_REQUIRED;
#endif
}

int showStoredImage(const String &fileName, bool sourceUnchanged = false) {
   bool restoreErrorRegion = false;
#ifdef EPD_TYPE_13INCH
   restoreErrorRegion = sourceUnchanged && !quarterCleanupDue() && !newImageNeedsRender() && (renderedPresentation == DISPLAY_ERROR_OVERLAY ||
                         renderedPresentation == DISPLAY_USB_NOTICE) &&
                        !renderNeedsRecovery(renderJournal);
   if (!restoreErrorRegion && weakUsbSupply()) {
      Serial.println("[POWER] Using battery refresh sequence for weak USB supply.");
      return showQuarterImage();
   }
#else
   (void)sourceUnchanged;
#endif
   if (!usbCheckConnect()) {
#ifdef EPD_TYPE_13INCH
      if (quartersPending()) return showQuarterImage();
#endif
      showUsbNotice(fileName);
      return RENDER_USB_REQUIRED;
   }
   desiredPresentation = DISPLAY_PICTURE;
   renderPending = true;
   if (!beginImageRender(DISPLAY_PICTURE)) return -1;
   if (restoreErrorRegion)
      Serial.println("[IMAGE] Source unchanged; restoring only the error overlay region.");
   else
      logImageSlotCrc(fileName.c_str());
   int result = restoreErrorRegion ? restoreImageErrorOverlay(fileName, renderedPresentation == DISPLAY_USB_NOTICE) : setImageFromFS(fileName);
   result = finishImageRender(result);
   if (result == RENDER_USB_REQUIRED) {
#ifdef EPD_TYPE_13INCH
      if (weakUsbSupply() || quartersPending()) return showQuarterImage();
#endif
      showUsbNotice(fileName);
   }
   if (result == 0) {
      renderedPresentation = DISPLAY_PICTURE;
      renderPending = false;
   }
   return result;
}

static int showImageError(const String &fileName, bool hasPicture) {
   if (!usbCheckConnect()) return showUsbNotice(fileName);
   if (hasPicture && renderNeedsRecovery(renderJournal)) {
      Serial.println("[IMAGE] Recovering the full stored image before applying an error overlay.");
      if (showStoredImage(fileName) != 0) return -1;
   }
   const uint8_t targetPresentation = hasPicture ? DISPLAY_ERROR_OVERLAY : DISPLAY_ERROR_TEXT;
   desiredPresentation = targetPresentation;
   if (!settings.forceDownload && !renderPending && renderedPresentation == targetPresentation)
      return 0;

   renderPending = true;
   if (!beginImageRender(targetPresentation)) return -1;
   if (hasPicture) {
      const int result = finishImageRender(setImageFromFS(fileName, true, true));
      if (result == 0) {
         renderedPresentation = DISPLAY_ERROR_OVERLAY;
         renderPending = false;
      }
      return result;
   }

   if (finishImageRender(displaySetText("Error: Picture download failed, please try again", false, true)) != 0)
      return -1;
   renderedPresentation = DISPLAY_ERROR_TEXT;
   renderPending = false;
   return 0;
}

static void showNotice(uint8_t content, const char *text, const char *text2 = "") {
   if (displayContent() == content && !settings.forceDownload && !renderNeedsRecovery(renderJournal)) {
      Serial.println("[EPD] Notice is already on the display, not drawn again.");
      return;
   }
   renderPending = true;
   if (!beginImageRender(content)) return;
   if (finishImageRender(displaySetText(text, false, true, text2)) != 0)
      return;
   desiredPresentation = content;
   renderedPresentation = content;
   renderPending = false;
}

#ifdef PANEL_EMERGENCY_CONFIG
#include "emergency_service.h"
#endif

void runSetupMode() {
   Serial.println("[MAIN] Setup Mode Triggered");
   prepareSpiBusForFlash();
   serialConsoleReady = true;
   Serial.println("[USB] Ready: HELP, DIAG, CONFIG GET, CONFIG SET {JSON}, WIFI CONNECT, RUN, FORCE REFRESH IMAGE, REBOOT");

   unsigned long setupModeStart = millis();
   unsigned long bleConnectedTime = 0;
   bool bleWasConnected = false;
   bool initialWifiCheckDone = false;

   // Wait for completion, disconnect, or timeout
   while (true) {
#ifdef PANEL_EMERGENCY_CONFIG
      emergency::poll();
#endif
      bool isBleTransferActive = (bool)bleFile || fwUpdateInProgress;

#ifndef PANEL_TRUST_CONFIG
      if (!isBleTransferActive && wifiScanRequested) {
         wifiScanRequested = false;
         Serial.println("[NETWORK] WiFi Scan requested via BLE, starting...");
         WiFi.mode(WIFI_STA);
         delay(1);
         int n = WiFi.scanNetworks();
         String wifiSsidScan = "";
         if (n == 0) {
            Serial.println("[NETWORK] no networks found");
         }
         else {
            Serial.printf("[NETWORK] %d networks found\n", n);
            for (int i = 0; i < n; ++i) {
               String entry = WiFi.SSID(i) + "´" + String(WiFi.RSSI(i)) + "´´";
               // a characteristic holds at most 512 bytes: a longer value would not be set at all
               if (wifiSsidScan.length() + entry.length() > 490) {
                  wifiSsidScan = wifiSsidScan + "´...´...´";
                  break;
               }
               wifiSsidScan = wifiSsidScan + entry;
            }
         }
         if (wifiScanCharacteristic) {
            wifiScanCharacteristic->setValue(wifiSsidScan.c_str());
            wifiScanCharacteristic->notify();
         }
         Serial.println("[NETWORK] Scan completed and notified.");
      }
#endif

      if (pServer && pServer->getConnectedCount() > 0) {
         if (!bleWasConnected) {
            bleWasConnected = true;
            bleConnectedTime = millis();
         }
         if (isBleTransferActive) {
            bleConnectedTime = millis();
         }
         else if (!initialWifiCheckDone && wifiSettings.ssid.length() > 0 && (millis() - bleConnectedTime > 8000)) {
            initialWifiCheckDone = true;
            wifiSettings.isDeployWifi = true;
         }
      }
      else {
         bleWasConnected = false;
      }

      if (!isBleTransferActive && wifiSettings.isDeployWifi) {
         wifiSettings.wifiIsConnected = false;
         wifiSettings.wifiOnboardingFailed = false;
         wifiSettings.isDeployWifi = false;

         if (wifiSettings.bleInitOk && wifiConnectedCharacteristic) {
            uint8_t val = 0;
            wifiConnectedCharacteristic->setValue(&val, 1);
            wifiConnectedCharacteristic->notify();

            if (wifiInfoCharacteristic) {
               wifiInfoCharacteristic->setValue(String("{}").c_str());
               wifiInfoCharacteristic->notify();
            }
         }

         Serial.println("[MAIN] Connecting WiFi...");
         WiFi.disconnect(true);
         delay(100);
         WiFi.mode(WIFI_STA);
         delay(100);

         WiFi.begin(wifiSettings.ssid.c_str(), wifiSettings.pss.c_str());

         unsigned long startWait = millis();
         while (WiFi.status() != WL_CONNECTED && millis() - startWait < 10000) {
            delay(100);
         }

         if (WiFi.status() == WL_CONNECTED) {
            Serial.println("[WIFI] Connected successfully!");
            // check valid wifi connection
            writeStringToFlash(wifiSettings.ssid.c_str(), 0, MAX_WIFI_SSID_LEN);
            writeStringToFlash(wifiSettings.pss.c_str(), 40, MAX_WIFI_PASS_LEN);
         }
         else {
            Serial.println("[WIFI] Connection timeout!");
         }
      }

      if (applyPending) {
         applyInProgress = true;
         applyPending = false;
         bleImageApplied = false;
         Serial.println("[MAIN] Applying new image within setup mode...");
         powerSupplyDisplay(true);
         if (settings.autoRotation) {
            accUpdateOrient();
         }
         bleImageApplied = showStoredImage(activeImageSlotName()) == 0;
         applyInProgress = false;
      }

      if (fwRebootPending && (millis() - fwRebootScheduledAt >= 1200)) {
         fwRebootPending = false;
         Serial.println("[BLE] Rebooting now (firmware update or factory reset)...");
         Serial.flush();
         delay(50);
         ESP.restart();
      }

      if (!isBleTransferActive)
         checkSerialBootloaderCommand();

      if (forceExitSetup) {
         Serial.println("[MAIN] Manual exit requested via Web UI. Switching to fetch/refresh mode.");
         break;
      }

      if (serialConsoleActive && (!systemData.usbConnected || millis() - serialConsoleActivity > SETUP_IDLE_TIMEOUT * 1000UL)) {
         Serial.println("[USB] Session ended: USB disconnected or idle timeout");
         serialConsoleActive = false;
         break;
      }
      if (serialConsoleActive) {
         lastDisconnectTime = millis();
      }
      else if (!isBleClientConnected) {
         if (millis() - lastDisconnectTime > SETUP_MODE_TIMEOUT * 1000) {
            Serial.printf("[MAIN] No BLE connection for %ds. Switching to fetch/refresh mode.\n", SETUP_MODE_TIMEOUT);
            break;
         }
      }
      else {
         lastDisconnectTime = millis(); // Reset timer while connected
      }

      const unsigned long lastActivity = bleLastActivity; // read before millis(): it changes in the BLE task
      if (isBleClientConnected && !isBleTransferActive && !fwRebootPending && !systemData.usbConnected &&
          millis() - lastActivity > SETUP_IDLE_TIMEOUT * 1000UL) {
         Serial.printf("[MAIN] BLE client idle for %d s on battery power. Leaving setup mode.\n", SETUP_IDLE_TIMEOUT);
         if (systemInfoCharacteristic) {
            systemInfoCharacteristic->setValue(systemInfoJson(systemData.charging, true).c_str());
            systemInfoCharacteristic->notify();
         }
         delay(500);
         break;
      }

      static unsigned long lastTelemetryUpdate = 0;
      if (!isBleTransferActive && millis() - lastTelemetryUpdate > 10000) {
         lastTelemetryUpdate = millis();
         systemData.usbConnected = usbCheckConnect();
         systemData.vddValue = readVDD(false);
         bool isCharging = false;
         if (settings.chargerMode) {
            isCharging = chargeMode(settings.chargerMode);
         }

         if (systemInfoCharacteristic) {
            systemInfoCharacteristic->setValue(systemInfoJson(isCharging).c_str());
            if (pServer && pServer->getConnectedCount() > 0) {
               systemInfoCharacteristic->notify();
            }
         }
      }

      delay(100);
   }
   serialConsoleReady = false;
   serialConsoleActive = false;
}

// Connects to the stored WiFi. A failed attempt is not repeated in the same wake-up.
bool ensureWifi() {
   static bool failed = false;
   if (WiFi.status() == WL_CONNECTED)
      return true;
   if (failed || wifiSettings.ssid.length() == 0)
      return false;
   WiFi.begin(wifiSettings.ssid.c_str(), wifiSettings.pss.c_str());
   for (int i = 0; WiFi.status() != WL_CONNECTED && i < WIFI_CONNECT_TIMEOUT * 10; i++) {
      delay(100);
   }
   failed = WiFi.status() != WL_CONNECTED;
   return !failed;
}

int processHttpDownload() {
#ifdef PANEL_EMERGENCY_CONFIG
   if (emergencyImageActive()) return DL_NOT_MODIFIED;
#endif
   int dlSuccess = 0;
   if (ensureWifi()) {
      dlSuccess = loadImageFromWeb(settings.downloadUrl, "tmp_raw.bin");
      bool canUseQuarters = false;
#ifdef EPD_TYPE_13INCH
      canUseQuarters = dlSuccess == DL_OK && downloadedDigest.length() == 44 &&
                       secondaryImageSlotAvailable && hasValidFlashImage(activeImageSlotName());
#endif
      if (dlSuccess == DL_OK && !canUseQuarters && !usbCheckConnect()) dlSuccess = RENDER_USB_REQUIRED;
      if (dlSuccess == 0) {
         if (settings.requireImageDigest && !secondaryImageSlotAvailable && hasValidFlashImage(activeImageSlotName())) {
            Serial.println("[IMAGE] Verified update requires an inactive slot");
            WiFi.setSleep(true);
            return DL_FLASH_ERROR;
         }
         const uint8_t targetSlot = candidateImageSlot();
         const char *targetFileName = imageSlotName(targetSlot);
         if (processImageFile(DOWNLOAD_SLOT_NAME, targetFileName)) {
            if (!canUseQuarters && !usbCheckConnect()) {
               WiFi.setSleep(true);
               return RENDER_USB_REQUIRED;
            }
            const uint8_t previousProgress = EEPROM.read(QUARTER_PROGRESS_ADDRESS);
            const uint8_t previousRotation = EEPROM.read(QUARTER_ROTATION_ADDRESS);
            EEPROM.write(QUARTER_PROGRESS_ADDRESS, canUseQuarters ? QUARTER_START : 0);
            EEPROM.write(QUARTER_ROTATION_ADDRESS, displaySettings.rotationPicture > 0);
            const uint8_t previousPending = EEPROM.read(PENDING_IMAGE_ADDRESS);
            EEPROM.write(PENDING_IMAGE_ADDRESS, PENDING_IMAGE_MARKER);
            const auto oldSlot = settings.activeSlot;
            const String oldValidator = settings.lastModified;
            const String previousDigest = activeImageDigest;
            activeImageDigest = downloadedDigest;
            settings.activeSlot = targetSlot;
            settings.lastModified = tempLastModified;
            if (!saveSettingsToFlash(EEPROM_SETTINGS_ADR)) {
               EEPROM.write(QUARTER_PROGRESS_ADDRESS, previousProgress);
               EEPROM.write(QUARTER_ROTATION_ADDRESS, previousRotation);
               EEPROM.write(PENDING_IMAGE_ADDRESS, previousPending);
               settings.activeSlot = oldSlot;
               settings.lastModified = oldValidator;
               activeImageDigest = previousDigest;
               // Restore the EEPROM buffer before another subsystem commits.
               saveSettingsToFlash(EEPROM_SETTINGS_ADR);
               dlSuccess = DL_FLASH_ERROR;
            }
         }
         else {
            Serial.println("[IMAGE] Failed to process image file");
            dlSuccess = DL_FORMAT_ERROR;
         }
      }
      WiFi.setSleep(true);
   }
   else {
      Serial.println("[DL] WiFi Connection Failed");
      dlSuccess = -1;
   }
   return dlSuccess;
}

void initFirstBoot(void) {
   // First Boot Check
   if (EEPROM.read(499) != 42) {
      Serial.println("[MEM] First boot detected, applying default settings.");
      EepromClear();
      settings.timeout = 3600;
      settings.showBatteryWarning = true;
      settings.showWifiWarning = true;
      settings.sleepDisabled = false;
      settings.imageMode = 1;
      settings.motionWakeup = false;
      settings.chargerMode = false;
      settings.settingsUrl = "";
      settings.settingsLastModified = "";
      settings.downloadUrl = "";
      settings.httpAuthUser = "";
      settings.httpAuthPassword = "";
      settings.lastModified = "";

      storeSleepTimeMem(3600);
      saveSettingsToFlash(EEPROM_SETTINGS_ADR);
      EEPROM.write(499, 42);
      EEPROM.commit();
   }
}

// Collects an HTTP body up to a size limit (target of HTTPClient::writeToStream()).
class LimitedBody : public Stream
{
 public:
   explicit LimitedBody(size_t maxLength) : limit(maxLength) {}
   size_t write(uint8_t c) override { return write(&c, 1); }
   size_t write(const uint8_t *data, size_t len) override {
      if (text.length() + len > limit) {
         overflow = true;
         return 0;
      }
      return text.concat((const char *)data, len) ? len : 0;
   }
   int available() override { return 0; }
   int read() override { return -1; }
   int peek() override { return -1; }

   String text;
   bool overflow = false;

 private:
   size_t limit;
};

bool fetchRemoteSettings() {
   bool accepted = false;
   if (settings.settingsUrl.length() == 0)
      return false;
   if (WiFi.status() != WL_CONNECTED)
      return false;

   Serial.println("[HTTP] Fetching remote JSON settings...");
   // The login belongs to the server of the picture: it is only sent if the settings file is
   // on that server as well (same protocol, host and port).
   const String settingsOrigin = urlOrigin(settings.settingsUrl);
   const bool sendAuth = settings.httpAuthUser.length() > 0 && settingsOrigin.length() > 0 &&
                         settingsOrigin == urlOrigin(settings.downloadUrl);
   const String url = getRedirect(settings.settingsUrl, sendAuth);

#ifdef PANEL_TRUST_CONFIG
   PanelSecureClient secureClient;
   HTTPClient http;
   http.setTimeout(10000);
   if (!beginPanelRequest(http, secureClient, url)) return false;
#else
   WiFiClientSecure secureClient;
   secureClient.setInsecure();
   HTTPClient http;
   http.setTimeout(10000);
   http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
   if (url.startsWith("https:")) {
      http.begin(secureClient, url);
   }
   else {
      http.begin(url);
   }
#endif
   if (sendAuth) {
      http.setAuthorization(settings.httpAuthUser.c_str(), settings.httpAuthPassword.c_str());
   }
   if (settings.settingsLastModified.length() > 0) {
      if (settings.settingsLastModified.startsWith("etag:"))
         http.addHeader("If-None-Match", settings.settingsLastModified.substring(5));
      else
         http.addHeader("If-Modified-Since", settings.settingsLastModified);
   }

   const char *headerKeys[] = {"Last-Modified", "ETag", "X-Panel-Emergency-Generation"};
   http.collectHeaders(headerKeys, 3);
   addTelemetryHeaders(http);

#ifdef PANEL_TRUST_CONFIG
   int httpCode = getPanelResponse(http);
#ifdef PANEL_EMERGENCY_CONFIG
   if (httpCode == 200 || httpCode == 304) emergency::rememberGeneration(http.header("X-Panel-Emergency-Generation"));
#endif
#else
   int httpCode = http.GET();
#endif
   if (httpCode == HTTP_CODE_OK) {
      LimitedBody body(MAX_SETTINGS_JSON_SIZE);
      const bool tooLarge = http.getSize() > MAX_SETTINGS_JSON_SIZE;
      const int received = tooLarge ? 0 : http.writeToStream(&body);
      if (tooLarge || body.overflow) {
         Serial.printf("[HTTP] Settings JSON is larger than %d bytes, ignored.\n", MAX_SETTINGS_JSON_SIZE);
         http.end();
         return false;
      }
      if (received < 0) {
         Serial.printf("[HTTP] Reading the settings JSON failed: %s\n", http.errorToString(received).c_str());
         http.end();
         return false;
      }
#ifdef PANEL_TRUST_CONFIG
      ManagedProfile profile;
      if (parseManagedProfile(body.text.c_str(), body.text.length(), activeProfileRevision, profile)) {
         const Settings previous = settings;
         const uint32_t previousRevision = activeProfileRevision;
         settings.timeout = profile.interval;
         settings.motionWakeup = profile.motionWakeup;
         const String tag = http.header("ETag");
         settings.settingsLastModified = tag.length() && tag.length() + 5 <= MAX_SETTING_STRING_LEN ? "etag:" + tag : String("");
         writeIntToFlash(profile.interval, 210, false);
         EEPROM.put(PROFILE_REVISION_ADDRESS, profile.revision);
         accepted = saveSettingsToFlash(EEPROM_SETTINGS_ADR);
         if (accepted) {
            activeProfileRevision = profile.revision;
            systemData.sleepPrediction = calculateSleepDuration(settings.timeout, true, false);
         } else {
            settings = previous;
            writeIntToFlash(previous.timeout, 210, false);
            EEPROM.put(PROFILE_REVISION_ADDRESS, previousRevision);
            saveSettingsToFlash(EEPROM_SETTINGS_ADR);
         }
      }
#else
      JsonDocument doc;
      DeserializationError error = deserializeJson(doc, body.text);
      if (!error) {
         accepted = true;
         bool changed = false;

         if (doc["timeout"].is<int>()) {
            int newTimeout = doc["timeout"];
            if (newTimeout >= MIN_SLEEP_TIMEOUT && newTimeout <= MAX_SLEEP_TIMEOUT) {
               settings.timeout = newTimeout;
               changed = true;
               // sleepPrediction was already computed in setup() with the old timeout
               systemData.newSleepTimeSet = false;
               storeSleepTimeMem(settings.timeout);
               if (systemData.newSleepTimeSet)
                  systemData.sleepPrediction = calculateSleepDuration(settings.timeout, true, false);
            }
         }
         if (doc["motionWakeup"].is<bool>()) {
            settings.motionWakeup = doc["motionWakeup"];
            changed = true;
         }
         if (doc["chargerMode"].is<bool>()) {
            // Only switched off from here. Switching it on needs the confirmation in the web UI
            // that rechargeable batteries are inserted.
            if (!doc["chargerMode"].as<bool>()) {
               settings.chargerMode = false;
               changed = true;
            }
            else if (!settings.chargerMode) {
               Serial.println("[HTTP] chargerMode: true ignored, switch it on over Bluetooth.");
            }
         }
         if (doc["autoRotation"].is<bool>()) {
            settings.autoRotation = doc["autoRotation"];
            changed = true;
         }
         if (doc["downloadUrl"].is<String>()) {
            String newDownloadUrl = doc["downloadUrl"].as<String>();
            if (newDownloadUrl.length() > MAX_SETTING_STRING_LEN) {
               Serial.println("[HTTP] ERROR: downloadUrl too long, ignored.");
            }
            else {
               if (newDownloadUrl != settings.downloadUrl) {
                  settings.downloadUrl = newDownloadUrl;
                  settings.lastModified = "";
               }
               changed = true;
               // Same rule as for a URL written over BLE: an empty URL does not switch a frame
               // that shows a picture sent over Bluetooth to the (then failing) download.
               if (newDownloadUrl.length() > 0)
                  settings.imageMode = 1;
            }
         }
         if (doc["httpAuthUser"].is<String>()) {
            String v = doc["httpAuthUser"].as<String>();
            if (v.length() <= MAX_SETTING_STRING_LEN) {
               settings.httpAuthUser = v;
               changed = true;
            }
         }
         if (doc["httpAuthPassword"].is<String>()) {
            String v = doc["httpAuthPassword"].as<String>();
            if (v.length() <= MAX_SETTING_STRING_LEN) {
               settings.httpAuthPassword = v;
               changed = true;
            }
         }

         // validator for the next request, ETag preferred (as for the picture)
         String etag = http.header("ETag");
         etag.trim();
         String lastMod = http.header("Last-Modified");
         lastMod.trim();
         String validator = (etag.length() > 0) ? ("etag:" + etag) : lastMod;
         if (validator.length() > MAX_SETTING_STRING_LEN) {
            validator = (lastMod.length() <= MAX_SETTING_STRING_LEN) ? lastMod : String("");
         }
         if (validator != settings.settingsLastModified) {
            settings.settingsLastModified = validator;
            changed = true;
         }

         if (changed) {
            Serial.println("[HTTP] JSON settings applied and saved.");
            saveSettingsToFlash(EEPROM_SETTINGS_ADR);
         }
      }
      else {
         Serial.println("[HTTP] JSON parse failed");
      }
#endif
   }
   else if (httpCode == HTTP_CODE_NOT_MODIFIED) {
      accepted = settings.settingsLastModified.length() > 0;
      Serial.println("[HTTP] JSON settings not modified.");
   }
   else {
      Serial.printf("[HTTP] GET failed, error: %s\n", http.errorToString(httpCode).c_str());
   }
   http.end();
   return accepted;
}

void accUpdateOrient() {
   systemData.deviceOrientation = accInit();
   if (systemData.deviceOrientation == 2 || systemData.deviceOrientation == 3) {
      displaySetRotation(1);
   }
   else {
      displaySetRotation(0);
   }
   return;
}

#include "serial_console.h"

void test() {
   // adcAttachPin(14);  // Any pin that is ADC capable
   ledBlink(0, false);
   char charBuffer[128];
   pinMode(INT_PIN, OUTPUT);
   digitalWrite(INT_PIN, LOW);
   Serial.println("[DEBUG] Test Function");
   ledBlink(200, false);

   powerSupplyDisplay(true);
   setImageFromFS("tmp_raw.bin");
   while (true) {
   }
   // displayWipe(false);

   // displaySetText("Connect via Bluetooth", false, true);
   delay(5000);
   gotToDeepSleep(0, true, false);

   int timeout;
   timeout = calculateSleepDuration(DEFAULT_SLEEP, false, false);
   Serial.printf("time to next update: %d\n", timeout);
   while (true) {
      float temperature = temperatureRead();
      Serial.printf("Temp onBoard = %.2f °C\n", temperature);
      // bool testCharge = chargeMode(false);
      systemData.vddValue = readVDD(false);
      Serial.printf("VDD: %d mV\n", systemData.vddValue);
      delay(5000);
   };
   gotToDeepSleep(60, false, true);

   // display.powerOff();
   //  BleInit(CLIENT_ID, true);
}

#ifdef PANEL_TRUST_CONFIG
// The large button resets the CPU. Arm a second reset only while the LED is lit.
// Managed panels must never enter the legacy five-press factory reset path.
static bool detectServerRefreshPress(bool powerOn) {
   constexpr int address = 1463;
   constexpr uint8_t armed = 0xD6;
   if (!eepromReady) return false;
   if (EEPROM.read(address) == armed) {
      EEPROM.write(address, 0);
      return EEPROM.commit() && powerOn;
   }
   if (!powerOn) return false;
   EEPROM.write(address, armed);
   if (!EEPROM.commit()) {
      EEPROM.write(address, 0);
      return false;
   }
   Serial.println("[IMAGE] Press reset again while the LED is lit to reload the server image.");
   digitalWrite(LED_PIN, HIGH);
   delay(3000);
   digitalWrite(LED_PIN, LOW);
   EEPROM.write(address, 0);
   if (!EEPROM.commit()) Serial.println("[IMAGE] Could not clear reset detection window.");
   return false;
}
#endif

void setup() {
   chargeMode(false); // charger off until the stored setting is known
   powerSupplyDisplay(false);
   pinMode(BAT_VOLT_EN_PIN, OUTPUT);
#ifdef EPD_TYPE_13INCH
   digitalWrite(BAT_VOLT_EN_PIN, HIGH);
#else
   digitalWrite(BAT_VOLT_EN_PIN, LOW);
#endif
#ifdef EPD_TYPE_13INCH
   stopUsbPowerWatch();
#endif
   Wire.begin(I2C_SDA_PIN, I2C_SCL_PIN);
   pinMode(LED_PIN, OUTPUT);
   digitalWrite(LED_PIN, LOW);
   Serial.setRxBufferSize(4096);
   Serial.begin(115200);
   Serial.println("[MAIN] test mode check..."); // flashers wait for this line, then send 'B'
   analogReadResolution(12);
   systemData.usbConnected = usbCheckConnect();
   delay(80);

   systemData.vddValue = readVDD(false);
   checkSerialBootloaderCommand();
   eepromReady = EepromInit(EEPROM_SIZE);
   loadRenderJournal();
   const esp_reset_reason_t reason = esp_reset_reason();
   const unsigned powerDelay = renderPowerDelay(reason, esp_sleep_get_wakeup_cause() == ESP_SLEEP_WAKEUP_TIMER);
#ifdef PANEL_TRUST_CONFIG
   const bool timerWake = reason == ESP_RST_DEEPSLEEP && esp_sleep_get_wakeup_cause() == ESP_SLEEP_WAKEUP_TIMER;
   buttonServerRefresh = detectServerRefreshPress(reason == ESP_RST_POWERON);
   buttonServerRefresh |= timerWake && refreshAfterPowerDelay;
   refreshAfterPowerDelay = powerDelay && buttonServerRefresh;
#endif
   if (powerDelay) {
      Serial.printf("[POWER] Render %lu interrupted (%s, stage=%s). Retry level %u, sleeping %u seconds.\n",
                    (unsigned long)renderJournal.attempt, resetReasonName(esp_reset_reason_t(renderJournal.countedResetReason)),
                    renderStageName(renderJournal.stage), renderJournal.powerRetryLevel, powerDelay);
      Serial.flush();
      // The panel and radio have not been initialized. Keep charging and motion wake off.
      esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_ALL);
      esp_sleep_enable_timer_wakeup(uint64_t(powerDelay) * uS_TO_S_FACTOR);
      esp_deep_sleep_start();
   }
   if (!systemData.usbConnected && systemData.vddValue < BAT_OFF_VALUE) {
      if (DEBUG_FLAG)
         Serial.printf("[MAIN] Bat low protection: %dmV\n", systemData.vddValue);
      analogWrite(LED_PIN, LED_DIM_VALUE);
      // Empty rechargeable batteries must be able to charge when USB is plugged in while the
      // frame sleeps: take the charger setting from the memory (off unless the user switched it on).
      bool drawNotice = false;
      if (eepromReady) {
         settings.chargerMode = storedChargerMode();
         // The display says once that the batteries are empty (see loop()). After that, and
         // with an empty memory, the frame only sleeps.
         drawNotice = EEPROM.read(499) == 42 && readIntFromFlash(EEPROM_SETTINGS_ADR + 5) != 0 &&
                      displayContent() != DISPLAY_BATTERY_EMPTY;
      }
      if (!drawNotice)
         gotToDeepSleep(86000, false, false);
      batteryEmpty = true;
   }
   systemData.wakeupCause = getWakeupReason();
   tickerFailsave.once_ms(FAILSAVE_TIMER * 1000, timeoutFailsafe, 0);

   if (systemData.wakeupCause == wakeup_reason_t::BUTTON) {
      buttonWake = true;
#ifndef PANEL_TRUST_CONFIG
      startupCounter(false);
      buttonServerRefresh = StartCounter >= 2;
#endif
   }

   // pinMode(DISP_POWER, INPUT); // USB TEST PINS TODO: only paper 7
   pinMode(INT_PIN, INPUT);
   pinMode(BUSY_PIN, INPUT);
   pinMode(RST_PIN, OUTPUT);
   pinMode(CS_EPD_PIN, OUTPUT);
   pinMode(EPD_CS_S, OUTPUT);
   pinMode(CS_SD_PIN, OUTPUT);
   pinMode(SCK_PIN, OUTPUT);
   pinMode(MOSI_PIN, OUTPUT);
   digitalWrite(CS_EPD_PIN, HIGH);
   digitalWrite(EPD_CS_S, HIGH);
   digitalWrite(CS_SD_PIN, HIGH);

   gpio_set_drive_capability((gpio_num_t)SCK_PIN, GPIO_DRIVE_CAP_1);
   gpio_set_drive_capability((gpio_num_t)MOSI_PIN, GPIO_DRIVE_CAP_1);
   initFirstBoot();

   // Load credentials & settings from EEPROM
   restoreSettingsToFlash(EEPROM_SETTINGS_ADR);
   displaySetOverlayOption(DEVICE_INFO_STRING, true);
   displaySetRotation(settings.autoRotation ? 0 : settings.manualOrientation);
   // myEsp32FOTA removed
   char firmwareVersion[] = SOFTWARE_VERSION;

   ledBlink(500, true);
   Serial.begin(115200);
   sleep(1);

   Serial.printf("[MAIN] INIT Device V: %s\n", firmwareVersion);
   Serial.println("[MAIN] FW: offline"); // lets tools tell this firmware apart from the cloud firmware
   const esp_partition_t *runningApp = esp_ota_get_running_partition();
   Serial.printf("[MAIN] App slot: %s\n", runningApp ? runningApp->label : "unknown"); // app0 or app1
   if (DEBUG_FLAG)
      Serial.printf("[MAIN] Current counter value: %u VDD: %d\n", StartCounter, systemData.vddValue);
   spiffsReady = SPIFFS.begin(false);
   if (!spiffsReady) {
      Serial.println("[MEM] SPIFFS initialisation failed!");
   }
   if (buttonServerRefresh) {
      settings.forceDownload = true;
      settings.skipSetupMode = true;
   }
   WiFi.onEvent(WiFiEvent);
   WiFi.mode(WIFI_STA);

   SPI.begin(SCK_PIN, MISO_PIN, MOSI_PIN); // SCK(), MISO(),MOSI(), SS()
   SPI.setFrequency(DISPLAY_SPI_SPEED);
   SerialFlash.begin(CS_FLASH_PIN, DISPLAY_SPI_SPEED); // proceed even if begin() fails
   powerSupplyDisplay(true);
   prepareSpiBusForFlash();
   serialFlashReady = SerialFlash.begin(CS_FLASH_PIN, FLASH_SPI_SPEED); // proceed even if begin() fails
   logStorageDiagnostics();
   initializeTransitionImageSlotB();
   captureSerialStorage();
   initEpaperDisplay(SPI);
   powerSupplyDisplay(false);
   chargeMode(settings.chargerMode);

   setDeviceUid();
   setDisplayData(CLIENT_ID, systemData.vddValue);
#if defined(PANEL_EMERGENCY_CONFIG) && defined(EPD_TYPE_13INCH)
   if (!batteryEmpty) localPicture::restore();
#endif
   // TODO: maybe do a function to generally check updated mem values
   float temperature = temperatureRead();
   if (DEBUG_FLAG)
      Serial.printf("[MAIN] Temp Main: %.2f °C\n", temperature);
   if (temperature < 21.0) {
      Serial.printf("[MAIN] Low Temp detected: %.2f °C - disable quick refresh\n", temperature);
      displaySetQuickRefresh(false);
   }

#if DEBUG
   // test(); //-----------------test---------please remove
#endif

   if ((buttonWake || systemData.usbConnected) && systemData.wakeupCause != wakeup_reason_t::USB_RESTORED &&
       !settings.skipSetupMode && !batteryEmpty) {
      tickerFailsave.detach();
      BleInit(CLIENT_ID, true);
      // updateDisplayAsync("connect_bt");
      runSetupMode();
#if defined(PANEL_EMERGENCY_CONFIG) && defined(EPD_TYPE_13INCH)
      localPicture::restore();
#endif
      if (fwRebootPending) {
         // a restart was requested just as the setup mode ended
         Serial.flush();
         ESP.restart();
      }

      Serial.println("[MAIN] Setup Mode Completed or Timeout");
      BleInit(CLIENT_ID, false); // Stop BLE advertising to save memory
      // Always proceed to loop to fetch URL or refresh picture
      downloadStart = true;
      delay(200);
      tickerFailsave.once_ms(FAILSAVE_TIMER * 1000, timeoutFailsafe, 0);
   }
   else {
      Serial.println("[MAIN] skip setup Mode");
   }

   ledBlink(500, true);
   saveSettingsToFlash(EEPROM_SETTINGS_ADR);
   storeSleepTimeMem(settings.timeout);

   systemData.sleepPrediction = calculateSleepDuration(settings.timeout, systemData.newSleepTimeSet, false);

   if (SPIFFS.usedBytes() > 10000) {
      Serial.println("[MEM] SPIFFS seems to full ...");
   }

   delay(10);
}

static int retryDelaySeconds(uint8_t failures, int regularSleep) {
   if (failures <= 1)
      return constrain(regularSleep, 60, 300);
   if (failures == 2)
      return 900;
   if (failures == 3)
      return 3600;
   return max(settings.timeout, 3600);
}

void loop() {

   if (!presentationStateInitialized) {
      const uint8_t storedPresentation = displayContent();
      renderedPresentation = storedPresentation <= DISPLAY_USB_NOTICE ? storedPresentation : DISPLAY_PICTURE;
      desiredPresentation = renderedPresentation;
      renderPending = newImageNeedsRender() || renderedPresentation == DISPLAY_ERROR_TEXT || renderNeedsRecovery(renderJournal);
      presentationStateInitialized = true;
   }

   if (downloadStart) {
      BleInit(CLIENT_ID, false);
      powerSupplyDisplay(true);
      downloadStart = false;
      if (settings.autoRotation) {
         accUpdateOrient();
         checkOrientationInBackground(systemData.deviceOrientation, true);
      }
      else {
         systemData.deviceOrientation = accInit(); // only reported to the server, the picture is not rotated
         displaySetRotation(settings.manualOrientation);
      }

      bool allowBatteryDownload = false;
#ifdef EPD_TYPE_13INCH
      allowBatteryDownload = quartersPending() || settings.imageMode == 1;
#endif
      if (batteryEmpty || (!allowBatteryDownload && !usbCheckConnect())) {
         if (!batteryEmpty) showUsbNotice(activeImageSlotName());
         const int nextWake = batteryEmpty ? 86000 : max(60, settings.timeout);
         gotToDeepSleep(nextWake, false, settings.motionWakeup && !batteryEmpty);
         return;
      }

      delay(200);
      String fileName = activeImageSlotName();
      int dlSuccess = 0;

      // Fallback: If in BLE mode but the file is missing and we have a download URL configured, switch to URL mode
      bool forcedImageRefresh = forceStoredImageRefresh || quartersPending();
#ifdef EPD_TYPE_13INCH
      forcedImageRefresh |= weakUsbSupply() && renderNeedsRecovery(renderJournal) &&
                            renderJournal.target == DISPLAY_PICTURE && renderJournal.slot == settings.activeSlot;
#endif
#ifdef PANEL_EMERGENCY_CONFIG
      forcedImageRefresh |= emergencyImageActive() && newImageNeedsRender();
#endif
      forceStoredImageRefresh = false;
      bool reloadServerImage = buttonServerRefresh && settings.imageMode == 1;
#ifdef PANEL_EMERGENCY_CONFIG
      reloadServerImage &= !emergencyImageActive();
#endif
      if (reloadServerImage) {
         forcedImageRefresh = false;
         Serial.println("[IMAGE] Reset button requested a fresh server image and complete redraw.");
      }

      if (!forcedImageRefresh && settings.imageMode == 0 && !hasValidFlashImage(fileName.c_str()) && settings.downloadUrl.length() > 0) {
         Serial.printf("[IMAGE] BLE mode active but image slot %s is invalid. Fallback to URL mode.\n", fileName.c_str());
         settings.imageMode = 1;
         saveSettingsToFlash(EEPROM_SETTINGS_ADR);
      }

      if (!reloadServerImage && !forcedImageRefresh && settings.settingsUrl.length() > 0 && ensureWifi()) {
         fetchRemoteSettings(); // This might change imageMode or downloadUrl!
      }
      fileName = activeImageSlotName();

      const bool canDownload = wifiSettings.ssid.length() > 0 && settings.downloadUrl.length() > 0;
      const bool hasPicture = hasValidFlashImage(fileName.c_str());
      if (forcedImageRefresh && !hasPicture) {
         Serial.println("[IMAGE] Forced refresh unavailable: no valid stored image.");
         const int regularSleep = (settings.timeout > 0) ? systemData.sleepPrediction : DEFAULT_SLEEP;
         gotToDeepSleep(regularSleep, false, false);
         return;
      }
      if (!forcedImageRefresh && ((settings.imageMode == 1 && !canDownload) || (settings.imageMode == 0 && !hasPicture))) {
         Serial.println("[MAIN] Not set up: nothing to download and no picture sent over Bluetooth.");
         if (!hasPicture) { // a stored picture stays on the display
            showNotice(DISPLAY_SETUP_HINT, "Not set up: press button, connect via Bluetooth",
                       "paperlesspaper.github.io/paperlesspaper-firmware-offline");
         }

         const bool pollSettings = settings.imageMode == 1 && wifiSettings.ssid.length() > 0 && settings.settingsUrl.length() > 0;
         const int regularSleep = (settings.timeout > 0) ? systemData.sleepPrediction : DEFAULT_SLEEP;
         gotToDeepSleep(pollSettings ? max(60, regularSleep) : 0, false, false);
      }

      const uint32_t downloadStarted = millis();
      diagnosticHttpStatus = 0;
      lastDownloadedBytes = 0;
      if (forcedImageRefresh) {
         Serial.println("[IMAGE] Forced refresh requested; rendering the stored image without contacting the server.");
         dlSuccess = DL_OK;
      }
      else if (settings.imageMode == 1) { // URL Mode
         dlSuccess = processHttpDownload();
         fileName = activeImageSlotName();
      }
      else { // BLE Mode (Mode 0)
         Serial.printf("[IMAGE] Using BLE uncompressed image slot %s.\n", fileName.c_str());
      }

      const uint32_t downloadDuration = millis() - downloadStarted;
      const uint32_t renderStarted = millis();
      waitDisplayComplete(false);
      delay(25);

      int setSuccess = 0;
      if (dlSuccess == RENDER_USB_REQUIRED) {
         showUsbNotice(fileName);
         setSuccess = RENDER_USB_REQUIRED;
      }
      else if (dlSuccess == 0 || dlSuccess == 1) { // 0 = downloaded/ok, 1 = not modified
         if (!forcedImageRefresh && settings.imageMode == 0 && bleImageApplied) {
            Serial.println("[IMAGE] Image was already applied during setup mode, skipping refresh.");
            setSuccess = 0;
         }
         else if (dlSuccess == 0 || settings.imageMode == 0 ||
                  renderedPresentation != DISPLAY_PICTURE || renderPending || (quarterCleanupDue() && usbAllowsFullRefresh())) {
            WiFi.disconnect(true);
            setSuccess = showStoredImage(fileName, dlSuccess == DL_NOT_MODIFIED);
         }
         else {
            Serial.println("[IMAGE] Not rendering, image not modified");
            setSuccess = 0;
         }
      }
      else {
         const bool preserveImage = reloadServerImage || (hasPicture && settings.requireImageDigest &&
            (dlSuccess == DL_DIGEST_ERROR || dlSuccess == DL_FORMAT_ERROR || dlSuccess == DL_INCOMPLETE ||
             dlSuccess == DL_TOO_LARGE || dlSuccess == DL_FLASH_ERROR));
         const int overlayResult = preserveImage ? 0 : showImageError(fileName, hasPicture);
         setSuccess = overlayResult == 0 ? -1 : overlayResult;
      }

      lastUpdateDiagnostics = {true, dlSuccess, setSuccess, diagnosticHttpStatus, lastDownloadedBytes,
                               downloadDuration, millis() - renderStarted};
      debugFS();
      Serial.println("[MAIN] End of Update");
      if (settings.imageMode == 0) {
         gotToDeepSleep(0, false, false);
      }
      bool doMotionWake = (settings.imageMode == 1) ? settings.motionWakeup : false;
      int nextSleep = (settings.timeout > 0) ? systemData.sleepPrediction : DEFAULT_SLEEP;
      if (settings.imageMode == 1 && (dlSuccess < 0 || setSuccess < 0)) {
         if (failedUpdates < 255)
            failedUpdates++;
         nextSleep = retryDelaySeconds(failedUpdates, nextSleep);
         Serial.printf("[SLEEP] Update failed %u time(s) in a row; retry in %d seconds\n", failedUpdates, nextSleep);
      }
      else {
         failedUpdates = 0;
         if (settings.imageMode == 1 && serverSleepSeconds > 0) {
            int elapsed = (millis() - serverSleepReceivedMs) / 1000;
            nextSleep = max(60, serverSleepSeconds - elapsed);
            Serial.printf("[SLEEP] Server-directed wake in %d seconds\n", nextSleep);
         }
      }
      gotToDeepSleep(nextSleep, false, doMotionWake);
   }

   // Keep alive for setup mode / BLE configs
   delay(500);
}
