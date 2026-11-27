#pragma once

#ifdef EPD_TYPE_13INCH
static String localReturnUrl() {
#ifdef PANEL_FIXED_IMAGE_CONFIG
   if (settings.downloadUrl.isEmpty() || settings.downloadUrl == fixedImageUrl) {
      // Older firmware could replace a commissioned panel's URL with the shared image.
      const String personalBase = panelOrigin() + "/panel-management/api/panel/me/";
      if (settings.settingsUrl == personalBase + "settings") return personalBase + "image";
      if (settings.settingsUrl.isEmpty() && settings.httpAuthUser.isEmpty() && settings.httpAuthPassword.isEmpty())
         return fixedImageUrl;
      return "";
   }
#endif
   return allowedPanelUrl(settings.downloadUrl) ? settings.downloadUrl : String();
}
#endif

static bool releasePicture() {
#ifdef EPD_TYPE_13INCH
   const String previousUrl = settings.downloadUrl;
   const auto previousMode = settings.imageMode;
   if (localPicture::active) {
      const String target = localReturnUrl();
      if (target.isEmpty()) return false;
      settings.downloadUrl = target;
      settings.imageMode = 1;
   } else
#endif
   if (!emergencyImageActive()) return false;
   const String oldTag = settings.lastModified;
   const uint8_t oldOverride = EEPROM.read(EMERGENCY_ACTIVE_ADDRESS);
   EEPROM.write(EMERGENCY_ACTIVE_ADDRESS, 0);
   settings.lastModified = "";
   if (saveSettingsToFlash(EEPROM_SETTINGS_ADR)) return true;
#ifdef EPD_TYPE_13INCH
   settings.downloadUrl = previousUrl;
   settings.imageMode = previousMode;
#endif
   settings.lastModified = oldTag;
   EEPROM.write(EMERGENCY_ACTIVE_ADDRESS, oldOverride);
   saveSettingsToFlash(EEPROM_SETTINGS_ADR);
   return false;
}
