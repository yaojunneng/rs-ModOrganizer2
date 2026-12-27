#ifndef WEBENGINEPROFILECONFIG_H
#define WEBENGINEPROFILECONFIG_H

#include <QWebEngineProfile>
#include "settings.h"

// The default QtWebEngine profile is created lazily on the first call to
// QWebEngineProfile::defaultProfile(), and creating it costs a few hundred ms
// of QtWebEngine/Chromium setup. MO2 only needs a web engine for the
// integrated browser and the Nexus / Loot / update dialogs, so the profile is
// configured at the first real use instead of during MainWindow construction
// (which made every startup pay for a feature most sessions never touch).
namespace webEngineProfileConfig
{
inline bool& configuredFlag()
{
  static bool configured = false;
  return configured;
}

inline bool isConfigured()
{
  return configuredFlag();
}

inline void configure()
{
  if (configuredFlag()) {
    return;
  }
  configuredFlag() = true;

  auto* profile = QWebEngineProfile::defaultProfile();
  profile->setPersistentCookiesPolicy(QWebEngineProfile::NoPersistentCookies);
  profile->setHttpCacheMaximumSize(52428800);
  const QString cache = Settings::instance().paths().cache();
  profile->setCachePath(cache);
  profile->setPersistentStoragePath(cache);
}
}  // namespace webEngineProfileConfig

#endif  // WEBENGINEPROFILECONFIG_H
