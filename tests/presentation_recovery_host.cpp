// Exercise production render journaling and presentation recovery through simulated power loss.
#include <algorithm>
#include <array>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include "render_journal.h"
#include "usb_power_status.h"
using std::min;
using String = std::string;
constexpr uint8_t DISPLAY_PICTURE = 0;
constexpr uint8_t DISPLAY_ERROR_TEXT = 2;
constexpr uint8_t DISPLAY_USB_NOTICE = 5;
constexpr int RENDER_USB_REQUIRED = -11;
constexpr int PENDING_IMAGE_ADDRESS = 1332;
constexpr int PENDING_IMAGE_MARKER = 0x53;
bool usbPower = true;
bool hasBacking = true;
int warningCalls = 0;
enum esp_reset_reason_t { ESP_RST_POWERON = 1, ESP_RST_SW = 3, ESP_RST_DEEPSLEEP = 8,
                          ESP_RST_BROWNOUT = 9, ESP_RST_PWR_GLITCH = 14 };
#ifdef EPD_TYPE_13INCH
bool observedUsbLoss;
#endif
bool vbusEventArmed;
struct {
   uint8_t address, data;
   int writes, latched;
   bool failClear, failStatus, failEvents;
   void beginTransmission(int device) { assert(device == USBC_ADDR); writes = 0; }
   void write(uint8_t value) {
      if (writes++ == 0) address = value;
      else data = value;
   }
   int endTransmission(bool) {
      if (writes == 2) {
         assert(address == 0x14 && data == 0x10);
         if (failClear) return 1;
         latched &= ~data;
      }
      return 0;
   }
   int requestFrom(int, int) const {
      return (address == 0x14 ? !failEvents : !failStatus);
   }
   int read() const { return address == 0x14 ? latched : usbPower ? 0x08 : 0x40; }
} Wire;
bool hasValidFlashImage(const char *) { return hasBacking; }
constexpr uint8_t DISPLAY_ERROR_OVERLAY = 4;
constexpr int EEPROM_DISPLAY_CONTENT_ADR = 230;
constexpr int EEPROM_SIZE = 2048;
constexpr int FAILSAVE_TIMER = 180;
constexpr int BUSY_PIN = 18;
#ifdef EPD_TYPE_13INCH
constexpr int BAT_OFF_VALUE = 4000;
#endif
uint8_t desiredPresentation;
uint8_t renderedPresentation;
bool renderPending;
bool panelReady;
bool eepromReady;
bool renderJournalStorageOk;
bool renderMonitoring;
uint32_t elapsedMs;
uint32_t lastRenderHeartbeat;
uint32_t lastRenderStatusLog;
int lastRenderLoggedVoltage;
int lastRenderBusyLevel;
RenderJournal renderJournal;
RenderJournal renderJournalAtBoot;
int renderResult;
int partialCalls;
int fullCalls;
int crcReads;
int batteryMv = 5350;
int batterySamples = 0;
bool interruptRender;
struct PowerCut {};
#ifdef EPD_TYPE_13INCH
struct { int rotationPicture; } displaySettings;
#endif
struct { bool chargerMode; uint8_t activeSlot; } settings;
struct { int vddValue; } systemData;
struct {
   std::array<uint8_t, EEPROM_SIZE> memory{}, persisted{};
   bool failCommit = false;
   int commits = 0;
   template<class T> void get(int address, T &value) { std::memcpy(&value, memory.data() + address, sizeof(T)); }
   template<class T> void put(int address, const T &value) { std::memcpy(memory.data() + address, &value, sizeof(T)); }
   void write(int address, uint8_t value) { memory[address] = value; }
   uint8_t read(int address) { return memory[address]; }
   bool commit() {
      if (failCommit) return false;
      persisted = memory;
      commits++;
      return true;
   }
} EEPROM;
struct {
   int logCount = 0;
   void println(const char *) { logCount++; }
   template<typename... Args> void printf(const char *, Args...) { logCount++; }
} Serial;
struct { struct { void setBusyCallback(void (*)(const void *), const void *) {} } epd2; } display;
struct { template<typename... Args> void once_ms(Args...) {} } tickerFailsave;
void timeoutFailsafe(int) {}
void ledBlink(int, bool) {}
void chargeMode(bool) {}
int readVDD(bool, bool = true) { batterySamples++; return batteryMv; }
int digitalRead(int) { return panelReady ? 1 : 0; }
uint32_t millis() { return elapsedMs; }
void delay(uint32_t ms) { elapsedMs += ms; }
void logImageSlotCrc(const char *) { crcReads++; }
bool waitDisplayComplete(bool) { return panelReady; }
int performRender() {
   noteRenderStage(RenderStage::Streaming);
   noteRenderStage(RenderStage::Refreshing);
   elapsedMs += 1500;
   renderHeartbeat(nullptr);
   if (interruptRender) throw PowerCut{};
   return renderResult;
}
bool usbAllowsFullRefresh();
bool vbusDipBeforeCommand = false;
int setImageFromFS(const String &) {
   fullCalls++;
   if (vbusDipBeforeCommand) {
      Wire.latched |= 0x10;
      if (!usbAllowsFullRefresh()) return RENDER_USB_REQUIRED;
   }
   return performRender();
}
int restoreImageErrorOverlay(const String &, bool) { partialCalls++; return performRender(); }

int showUsbPowerOverlay(const String &) { warningCalls++; return performRender(); }
uint8_t displayContent() { return EEPROM.read(EEPROM_DISPLAY_CONTENT_ADR); }
bool newImageNeedsRender() { return EEPROM.read(PENDING_IMAGE_ADDRESS) == PENDING_IMAGE_MARKER; }

std::vector<int> attemptedWindows;
int cutDuringWindow = -2;
int failCheckpointAfterStep = -2;
int dischargeAfterStep = -2;
bool renderStoredBatteryStep(int step) {
   attemptedWindows.push_back(step);
   if (step == cutDuringWindow) throw PowerCut{};
   const bool ok = performRender() == 0;
   if (step == dischargeAfterStep) batteryMv = 0;
   if (step == failCheckpointAfterStep) EEPROM.failCommit = true;
   return ok;
}

// PRODUCTION_SOURCE

void reset(uint8_t presentation = DISPLAY_ERROR_OVERLAY) {
   Wire = {};
#ifdef EPD_TYPE_13INCH
   observedUsbLoss = false;
#endif
   vbusDipBeforeCommand = false;
   attemptedWindows.clear();
   cutDuringWindow = dischargeAfterStep = failCheckpointAfterStep = -2;
   usbPower = hasBacking = true;
   warningCalls = 0;
   EEPROM = {};
   EEPROM.write(EEPROM_DISPLAY_CONTENT_ADR, presentation);
   EEPROM.commit();
   renderedPresentation = desiredPresentation = presentation;
   renderPending = renderMonitoring = interruptRender = false;
   panelReady = eepromReady = renderJournalStorageOk = true;
   renderResult = partialCalls = fullCalls = crcReads = 0;
   renderJournal = renderJournalAtBoot = {};
   settings = {true, 0};
   batteryMv = 5350;
   batterySamples = 0;
   elapsedMs = 100;
}
void reboot() {
   EEPROM.memory = EEPROM.persisted;
   renderMonitoring = false;
   loadRenderJournal();
   renderedPresentation = EEPROM.read(EEPROM_DISPLAY_CONTENT_ADR);
   renderPending = renderNeedsRecovery(renderJournal);
   interruptRender = false;
}
void checkCalls(bool partialRequested) {
#ifdef EPD_TYPE_13INCH
   const bool partialExpected = partialRequested;
#else
   (void)partialRequested;
   const bool partialExpected = false;
#endif
   assert(partialCalls == (partialExpected ? 1 : 0));
   assert(fullCalls == (partialExpected ? 0 : 1));
}
void testPowerRecovery() {
   reset(DISPLAY_PICTURE);
   EEPROM.write(PENDING_IMAGE_ADDRESS, PENDING_IMAGE_MARKER);
   assert(renderPowerDelay(ESP_RST_POWERON, false) == 0);
   for (unsigned expectedDelay : {60U, 300U, 900U, 3600U, 3600U}) {
      assert(beginImageRender(DISPLAY_PICTURE));
      noteRenderStage(RenderStage::Refreshing);
      reboot();
      assert(renderPowerDelay(ESP_RST_SW, false) == 0);
      assert(renderPowerDelay(ESP_RST_DEEPSLEEP, true) == 0);
      assert(renderPowerDelay(ESP_RST_BROWNOUT, false) == expectedDelay);
      auto level = renderJournal.powerRetryLevel;
      auto commits = EEPROM.commits;
      for (auto reason : {ESP_RST_POWERON, ESP_RST_SW, ESP_RST_DEEPSLEEP}) {
         reboot();
         assert(renderPowerDelay(reason, false) == expectedDelay);
         assert(renderJournal.powerRetryLevel == level && EEPROM.commits == commits);
      }
      reboot();
      assert(renderPowerDelay(ESP_RST_DEEPSLEEP, true) == 0);
      assert(newImageNeedsRender() && renderJournal.stage == RenderStage::Refreshing);
   }
   assert(showStoredImage("slot", true) == 0);
   reboot();
   assert(renderPowerDelay(ESP_RST_POWERON, false) == 0 && !newImageNeedsRender());
   assert(beginImageRender(DISPLAY_PICTURE) && renderJournal.powerRetryLevel == 0);
   reboot();
   assert(renderPowerDelay(ESP_RST_POWERON, false) == 60);
   assert(renderJournal.countedResetReason == ESP_RST_POWERON);
   assert(renderPowerDelay(ESP_RST_DEEPSLEEP, true) == 0);
   assert(beginImageRender(DISPLAY_PICTURE));
   assert(finishImageRender(-1) < 0);
   reboot();
   assert(renderPowerDelay(ESP_RST_BROWNOUT, false) == 0);
   reset();
   assert(beginImageRender(DISPLAY_PICTURE));
   reboot();
   EEPROM.failCommit = true;
   assert(renderPowerDelay(ESP_RST_PWR_GLITCH, false) == 60 && !renderJournalStorageOk);
}

void testVbusObservation() {
   reset();
#ifdef EPD_TYPE_13INCH
   Wire.failStatus = true;
   assert(!usbCheckConnect() && !observedUsbLoss);
   Wire.failStatus = false;
#endif
   Wire.latched = 0x30;
   assert(beginImageRender(DISPLAY_PICTURE));
   assert(Wire.latched == 0x20);
   Wire.latched |= 0x10;
#ifdef EPD_TYPE_13INCH
   assert(!usbAllowsFullRefresh() && weakUsbSupply());
#endif
   assert(finishImageRender(0) == 0);
   reboot();
   assert(renderJournal.usbObservation == (VbusOkAtStart | VbusChangeKnown | VbusChanged | VbusStatusKnown | VbusOk));

   usbPower = false;
   assert(beginImageRender(DISPLAY_PICTURE));
#ifdef EPD_TYPE_13INCH
   assert(observedUsbLoss);
#endif
   assert(finishImageRender(-1) < 0);
   assert(renderJournal.usbObservation == (VbusChangeKnown | VbusStatusKnown));
   Wire.failClear = true;
   Wire.latched |= 0x10;
   assert(beginImageRender(DISPLAY_PICTURE));
   assert(finishImageRender(0) == 0 && renderJournal.usbObservation == VbusStatusKnown);
   Wire.failClear = false;
   Wire.failEvents = Wire.failStatus = true;
   assert(!usbCheckConnect());
   assert(beginImageRender(DISPLAY_PICTURE));
   assert(finishImageRender(0) == 0 && renderJournal.usbObservation == 0);
}

#ifdef EPD_TYPE_13INCH
void testSegmentedUsbRecovery() {
   reset(DISPLAY_PICTURE);
   displaySettings.rotationPicture = 1;
   interruptRender = true;
   try { showStoredImage("slot"); assert(false); } catch (const PowerCut &) {}
   reboot();
   assert(renderPowerDelay(ESP_RST_POWERON, false) == 60);
   reboot();
   assert(renderPowerDelay(ESP_RST_DEEPSLEEP, true) == 0);
   assert(usbCheckConnect() && !usbAllowsFullRefresh());
   cutDuringWindow = 2;
   try { showStoredImage("slot"); assert(false); } catch (const PowerCut &) {}
   assert(EEPROM.read(QUARTER_ROTATION_ADDRESS) == 1);
   assert(attemptedWindows == std::vector<int>({-1, 0, 1, 2}));
   reboot();
   assert(renderPowerDelay(ESP_RST_POWERON, false) == 300);
   reboot();
   assert(renderPowerDelay(ESP_RST_DEEPSLEEP, true) == 0);
   cutDuringWindow = -2;
   attemptedWindows.clear();
   assert(showStoredImage("slot") == 0);
   assert(attemptedWindows == std::vector<int>({-1, 2, 3}) && fullCalls == 1);
   reboot();
   assert(quarterCleanupDue() && !renderPending && !usbAllowsFullRefresh());
   Wire.failStatus = true;
   renderPowerDelay(ESP_RST_DEEPSLEEP, true);
   assert(weakUsbSupply());
   Wire.failStatus = false;
   usbPower = false;
   renderPowerDelay(ESP_RST_DEEPSLEEP, true);
   assert(!weakUsbSupply());
   usbPower = true;
   assert(usbAllowsFullRefresh() && showStoredImage("slot", true) == 0 && fullCalls == 2);

   // A dip during controller startup can recover before the command's live status check.
   reset(DISPLAY_PICTURE);
   vbusDipBeforeCommand = true;
   assert(showStoredImage("slot") == 0);
   assert(usbCheckConnect() && weakUsbSupply() && quarterCleanupDue() && !renderPending);
   assert(attemptedWindows == std::vector<int>({-1, 0, 1, 2, 3}));
   reboot();
   attemptedWindows.clear();
   assert(showStoredImage("new-active-slot") == 0 && fullCalls == 1 && attemptedWindows.size() == 5);

   // Upgrade after the prior firmware has already counted this attempt (field log 109).
   reset(DISPLAY_PICTURE);
   assert(beginImageRender(DISPLAY_PICTURE));
   renderJournal.stage = RenderStage::Refreshing;
   renderJournal.usbObservation = 0;
   renderJournal.powerRetryLevel = 2;
   renderJournal.countedResetReason = ESP_RST_POWERON;
   assert(saveRenderJournal());
   reboot();
   assert(renderPowerDelay(ESP_RST_DEEPSLEEP, true) == 0 && weakUsbSupply());
   assert(showStoredImage("slot") == 0 && fullCalls == 0 && attemptedWindows.size() == 5);
}
#endif

int main() {
#ifdef EPD_TYPE_13INCH
   testSegmentedUsbRecovery();
#endif
   testPowerRecovery();
   testVbusObservation();
   reset();
   assert(showStoredImage("slot", true) == 0);
   checkCalls(true);
   assert(!renderPending && renderedPresentation == DISPLAY_PICTURE);
   assert(EEPROM.read(EEPROM_DISPLAY_CONTENT_ADR) == DISPLAY_PICTURE);
   reboot();
   assert(!renderPending && renderJournal.stage == RenderStage::Complete);
   assert(renderJournal.batteryMinimumMv == 5350);

   reset();
   assert(showStoredImage("new-slot", false) == 0);
   checkCalls(false);
   reset(DISPLAY_ERROR_TEXT);
   assert(showStoredImage("slot", true) == 0);
   checkCalls(false);

   // Unchanged HTTP success must fully redraw after an interrupted refresh, even if the
   // previous completed presentation was an overlay and would normally use a small window.
   for (const uint8_t previous : {DISPLAY_PICTURE, DISPLAY_ERROR_OVERLAY}) {
      reset(previous);
      interruptRender = true;
      try { showStoredImage("slot"); assert(false); } catch (const PowerCut &) {}
      reboot();
      assert(renderPending && renderJournalAtBoot.stage == RenderStage::Refreshing);
      assert(EEPROM.read(EEPROM_DISPLAY_CONTENT_ADR) == previous);
      partialCalls = fullCalls = 0;
      assert(showStoredImage("slot", true) == 0);
      checkCalls(false);
      reboot();
      assert(!renderPending && renderJournal.stage == RenderStage::Complete);
   }

   reset(DISPLAY_PICTURE);
   usbPower = false;
   assert(showStoredImage("slot") == RENDER_USB_REQUIRED);
   assert(fullCalls == 0 && partialCalls == 0);
#ifdef EPD_TYPE_13INCH
   assert(warningCalls == 1 && displayContent() == DISPLAY_USB_NOTICE);
   reboot();
   assert(validRenderJournal(renderJournal));
   assert(showStoredImage("slot", true) == RENDER_USB_REQUIRED && warningCalls == 1);
#endif
   usbPower = true;
   assert(showStoredImage("slot", true) == 0);
   checkCalls(true);

#ifdef EPD_TYPE_13INCH
   for (int cut = BATTERY_CONDITIONING_STEP; cut < BATTERY_IMAGE_STEPS; ++cut) {
      reset(DISPLAY_PICTURE);
      usbPower = false;
      EEPROM.write(PENDING_IMAGE_ADDRESS, PENDING_IMAGE_MARKER);
      EEPROM.write(QUARTER_PROGRESS_ADDRESS, QUARTER_START);
      cutDuringWindow = cut;
      try { showStoredImage("slot"); assert(false); } catch (const PowerCut &) {}
      reboot();
      assert(renderPowerDelay(ESP_RST_BROWNOUT, false) == 60);
      reboot();
      assert(renderPowerDelay(ESP_RST_DEEPSLEEP, true) == 0);
      assert(quartersPending() && !quarterCleanupDue());
      assert(EEPROM.read(QUARTER_PROGRESS_ADDRESS) == QUARTER_START + std::max(0, cut));
      attemptedWindows.clear();
      cutDuringWindow = -2;
      assert(showStoredImage("slot") == 0 && fullCalls == 0);
      std::vector<int> expected{BATTERY_CONDITIONING_STEP};
      for (int step = std::max(0, cut); step < BATTERY_IMAGE_STEPS; ++step) expected.push_back(step);
      assert(attemptedWindows == expected);
      assert(!newImageNeedsRender() && !quartersPending() && quarterCleanupDue());
      reboot();
      assert(quarterCleanupDue() && !renderPending);
      usbPower = true;
      assert(showStoredImage("slot", true) == 0 && fullCalls == 1 && partialCalls == 0);
      assert(!quarterCleanupDue());
   }
   for (bool loseBattery : {false, true}) {
      const int lastQuarter = BATTERY_IMAGE_STEPS - 1;
      reset(DISPLAY_PICTURE);
      usbPower = false;
      EEPROM.write(PENDING_IMAGE_ADDRESS, PENDING_IMAGE_MARKER);
      EEPROM.write(QUARTER_PROGRESS_ADDRESS, QUARTER_START + lastQuarter);
      if (loseBattery) dischargeAfterStep = BATTERY_CONDITIONING_STEP;
      else failCheckpointAfterStep = lastQuarter;
      assert(showStoredImage("slot") < 0);
      assert(attemptedWindows.size() == (loseBattery ? 1u : 2u));
      reboot();
      assert(quartersPending() && nextBatteryImageStep() == lastQuarter);
   }
   for (int oldProgress : {0xA0, 0xA1, 0xA2, 0xA3, 0xA4, 0xA8, 0xA9, 0xAA, 0xAB, 0xAC, 0xAD}) {
      reset(DISPLAY_PICTURE);
      usbPower = false;
      EEPROM.write(PENDING_IMAGE_ADDRESS, PENDING_IMAGE_MARKER);
      EEPROM.write(QUARTER_PROGRESS_ADDRESS, oldProgress);
      assert(showStoredImage("slot") == 0 && fullCalls == 0);
      assert(attemptedWindows == std::vector<int>({-1, 0, 1, 2, 3}));
   }
   reset(DISPLAY_PICTURE);
   usbPower = false;
   EEPROM.write(PENDING_IMAGE_ADDRESS, PENDING_IMAGE_MARKER);
   EEPROM.write(QUARTER_PROGRESS_ADDRESS, QUARTER_START + BATTERY_IMAGE_STEPS);
   assert(showStoredImage("slot") == 0 && attemptedWindows.empty() && quarterCleanupDue());
   reset(DISPLAY_PICTURE);
   usbPower = false;
   EEPROM.write(PENDING_IMAGE_ADDRESS, PENDING_IMAGE_MARKER);
   EEPROM.write(QUARTER_PROGRESS_ADDRESS, QUARTER_START + 2);
   batteryMv = BAT_OFF_VALUE - 1;
   assert(showStoredImage("slot") < 0 && attemptedWindows.empty() && quartersPending());
   assert(EEPROM.read(QUARTER_PROGRESS_ADDRESS) == QUARTER_START + 2);
#else
   EEPROM.write(QUARTER_PROGRESS_ADDRESS, QUARTER_START);
   assert(!quartersPending() && !quarterCleanupDue());
#endif

   reset(DISPLAY_ERROR_OVERLAY);
   EEPROM.write(PENDING_IMAGE_ADDRESS, PENDING_IMAGE_MARKER);
   assert(showStoredImage("new-slot", true) == 0);
   checkCalls(false);
   assert(!newImageNeedsRender());

   for (const bool busyTimeout : {false, true}) {
      reset();
      if (busyTimeout) panelReady = false;
      else renderResult = -1;
      assert(showStoredImage("slot", true) == -1);
      assert(renderPending && renderedPresentation == DISPLAY_ERROR_OVERLAY);
      reboot();
      assert(renderPending && renderJournal.stage == RenderStage::Failed);
      assert(EEPROM.read(EEPROM_DISPLAY_CONTENT_ADR) == DISPLAY_ERROR_OVERLAY);
   }

   reset();
   EEPROM.failCommit = true;
   assert(showStoredImage("slot") == -1);
   assert(fullCalls == 0 && partialCalls == 0 && !renderJournalStorageOk);

   reset();
   EEPROM.memory.fill(0xff);
   loadRenderJournal();
   assert(!validRenderJournal(renderJournal) && !renderNeedsRecovery(renderJournal));

   reset();
   assert(beginImageRender(DISPLAY_PICTURE));
   renderHeartbeat(nullptr);
   const int initialLogs = Serial.logCount;
   const int initialCommits = EEPROM.commits;
   for (int second = 1; second <= 9; second++) {
      elapsedMs = renderJournal.startedMs + second * 1000;
      renderHeartbeat(nullptr);
   }
   assert(Serial.logCount == initialLogs && batterySamples == 10);
   elapsedMs = renderJournal.startedMs + 10000;
   renderHeartbeat(nullptr);
   assert(Serial.logCount == initialLogs + 1);
   batteryMv -= 499;
   elapsedMs += 1000;
   renderHeartbeat(nullptr);
   assert(Serial.logCount == initialLogs + 1);
   batteryMv -= 1;
   elapsedMs += 1000;
   renderHeartbeat(nullptr);
   assert(Serial.logCount == initialLogs + 2 && renderJournal.batteryMinimumMv == 4850);
   panelReady = false;
   renderHeartbeat(nullptr);
   assert(Serial.logCount == initialLogs + 3);
   assert(EEPROM.commits == initialCommits);
   std::puts("PASS: render recovery, power-reset backoff, USB refresh selection and VBUS observations.");
}
