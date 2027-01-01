#ifndef SETTINGS_TYPES_H
#define SETTINGS_TYPES_H

typedef enum Setting {
  SettingAudioVolume = 0,
  SettingBacklight,
  SettingPlayingMode,
  SettingRomPath,
  SettingScaleMode,
  SettingWifi,
  SettingAlg,
  SettingUiTheme,
  SettingBacklightTimeout,
  SettingMusicSessionArmed,
  SettingMusicSessionPath,
  SettingEqPreset,
  SettingMusicMetadata,
  SettingKeepScreenOnCharging,
  SettingSdLogEnabled,
  SettingContrast,
  SettingMax,
} Setting;

#endif /* SETTINGS_TYPES_H */
