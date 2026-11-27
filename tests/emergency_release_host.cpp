#include <cassert>
#include <cstdint>
#include <string>

struct String : std::string {
   using std::string::string;
   String(const std::string &value) : std::string(value) {}
   bool isEmpty() const { return empty(); }
};

struct {
   String downloadUrl, settingsUrl, httpAuthUser, httpAuthPassword, lastModified;
   int imageMode;
} settings;
static const String origin = "https://panel.test:8443";
static const String personalBase = origin + "/panel-management/api/panel/me/";
static String panelOrigin() { return origin; }
static bool allowedPanelUrl(const String &url) { return url.find(panelOrigin() + "/") == 0; }
static constexpr int EMERGENCY_ACTIVE_ADDRESS = 0, EEPROM_SETTINGS_ADR = 1;
struct {
   uint8_t marker = 1;
   void write(int, uint8_t value) { marker = value; }
   uint8_t read(int) const { return marker; }
} EEPROM;
static bool storageAvailable = true;
static bool saveSettingsToFlash(int) { return storageAvailable; }
static bool emergencyImageActive() { return EEPROM.marker == 1; }
namespace localPicture { static bool active = true; }
#ifdef PANEL_FIXED_IMAGE_CONFIG
static const char fixedImageUrl[] = "https://192.168.50.1:8443/";
#endif
#include "../src/emergency_release.h"

int main() {
   settings = {personalBase + "image", personalBase + "settings", "device", "password", "emergency:interim", 0};
   storageAvailable = false;
   assert(!releasePicture() && emergencyImageActive());
   assert(settings.downloadUrl == personalBase + "image" && settings.imageMode == 0);
   assert(settings.lastModified == "emergency:interim");
   storageAvailable = true;
   assert(releasePicture() && !emergencyImageActive());
   assert(settings.downloadUrl == personalBase + "image" && settings.imageMode == 1);
   assert(settings.lastModified.empty() && settings.httpAuthUser == "device" && settings.httpAuthPassword == "password");
   EEPROM.marker = 1;
   settings.downloadUrl = "http://other.test/image";
   assert(!releasePicture() && emergencyImageActive());
#ifdef PANEL_FIXED_IMAGE_CONFIG
   settings.downloadUrl = fixedImageUrl;
   assert(releasePicture() && settings.downloadUrl == personalBase + "image");
   settings.downloadUrl.clear();
   settings.settingsUrl.clear();
   assert(!releasePicture());
   settings.httpAuthUser.clear();
   settings.httpAuthPassword.clear();
   assert(releasePicture() && settings.downloadUrl == fixedImageUrl);
#else
   settings.downloadUrl.clear();
   assert(!releasePicture());
#endif
}
