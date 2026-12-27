/*
Copyright (C) 2012 Sebastian Herbord. All rights reserved.

This file is part of Mod Organizer.

Mod Organizer is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

Mod Organizer is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with Mod Organizer.  If not, see <http://www.gnu.org/licenses/>.
*/

#include "moapplication.h"
#include <chrono>
#include <thread>
#include <vector>
#include <cstring>
#include <wincodec.h>
#include "commandline.h"
#include "instancemanager.h"
#include "loglist.h"
#include "mainwindow.h"
#include "modinforegular.h"
#include "messagedialog.h"
#include "multiprocess.h"
#include "nexusinterface.h"
#include "nxmaccessmanager.h"
#include "organizercore.h"
#include "sanitychecks.h"
#include "settings.h"
#include "shared/appconfig.h"
#include "shared/util.h"
#include "thread_utils.h"
#include "tutorialmanager.h"
#include <QDebug>
#include <QTimer>
#include <QHash>
#include <QVector>
#include <QFile>
#include <QFileInfo>
#include <QMimeDatabase>
#include <QFont>
#include <QFontInfo>
#include <QPainter>
#include <QProxyStyle>
#include <QSSLSocket>
#include <QStringList>
#include <QStyleFactory>
#include <QStyleOption>
#include <iplugingame.h>
#include <log.h>
#include <report.h>
#include <scopeguard.h>
#include <utility.h>

// The web engine DLLs are delay-loaded (see target_link_options in
// src/CMakeLists.txt) so process startup does not map Qt6WebEngineCore (~150
// MB) and its Qml/Quick dependencies; they load on first real use.
#pragma comment(lib, "delayimp.lib")

// see addDllsToPath() below
#pragma comment(linker, "/manifestDependency:\""                                       \
                        "name='dlls' "                                                 \
                        "processorArchitecture='x86' "                                 \
                        "version='1.0.0.0' "                                           \
                        "type='win32' \"")

using namespace MOBase;
using namespace MOShared;

namespace {

struct EarlySplashState {
  std::thread thread;
  std::vector<unsigned char> pixels;
  int width = 0;
  int height = 0;
  bool ok = false;
  QString path;
};

EarlySplashState& earlySplashState()
{
  static EarlySplashState state;
  return state;
}

// Decode a PNG to straight BGRA bytes using only COM/WIC. This runs in a
// worker thread concurrently with QApplication construction, so it must not
// touch any Qt API (a Qt QImage decode there raced Qt initialization and
// crashed intermittently).
void decodePngWithWic(const std::wstring& path, EarlySplashState& state)
{
  HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  const bool comInitialized = SUCCEEDED(hr);
  IWICImagingFactory* factory = nullptr;
  IWICBitmapDecoder* decoder = nullptr;
  IWICBitmapFrameDecode* frame = nullptr;
  IWICFormatConverter* converter = nullptr;
  if (SUCCEEDED(hr)) {
    hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                          IID_PPV_ARGS(&factory));
  }
  if (SUCCEEDED(hr)) {
    hr = factory->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ,
                                            WICDecodeMetadataCacheOnDemand, &decoder);
  }
  if (SUCCEEDED(hr)) {
    hr = decoder->GetFrame(0, &frame);
  }
  UINT w = 0;
  UINT h = 0;
  if (SUCCEEDED(hr)) {
    hr = frame->GetSize(&w, &h);
  }
  if (SUCCEEDED(hr)) {
    hr = factory->CreateFormatConverter(&converter);
  }
  if (SUCCEEDED(hr)) {
    hr = converter->Initialize(frame, GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone,
                               nullptr, 0.0, WICBitmapPaletteTypeCustom);
  }
  if (SUCCEEDED(hr) && w > 0 && h > 0) {
    state.pixels.resize(static_cast<size_t>(w) * h * 4);
    hr = converter->CopyPixels(nullptr, w * 4, static_cast<UINT>(state.pixels.size()),
                               state.pixels.data());
    if (SUCCEEDED(hr)) {
      state.width = static_cast<int>(w);
      state.height = static_cast<int>(h);
      state.ok = true;
    }
  }
  if (converter) {
    converter->Release();
  }
  if (frame) {
    frame->Release();
  }
  if (decoder) {
    decoder->Release();
  }
  if (factory) {
    factory->Release();
  }
  if (comInitialized) {
    CoUninitialize();
  }
}

}  // namespace

void startEarlySplashDecode()
{
  if (qEnvironmentVariableIsSet("MO2_NO_SPLASH_WARM")) {
    return;
  }
  auto& state = earlySplashState();
  if (state.thread.joinable() || !state.pixels.empty()) {
    return;
  }
  wchar_t exePath[MAX_PATH];
  const DWORD len = ::GetModuleFileNameW(nullptr, exePath, MAX_PATH);
  if (len == 0 || len >= MAX_PATH) {
    return;
  }
  QString dir = QDir::fromNativeSeparators(
      QString::fromWCharArray(exePath, static_cast<int>(len)));
  const int slash = qMax(dir.lastIndexOf(L'\\'), dir.lastIndexOf(L'/'));
  if (slash <= 0) {
    return;
  }
  dir.truncate(slash);
  const QString path = dir + QStringLiteral("/splash.png");
  const std::wstring nativePath = QDir::toNativeSeparators(path).toStdWString();
  const DWORD attrs = ::GetFileAttributesW(nativePath.c_str());
  if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0) {
    return;
  }
  state.path = path;
  state.thread = std::thread([nativePath]() {
    decodePngWithWic(nativePath, earlySplashState());
  });
}

// Starts the CPython interpreter initialization on a worker thread as soon as the
// splash is on screen. The worker initializes the interpreter and runs the
// Python-level setup (mobase import, stream/logging configuration), overlapping
// plugin loading; PythonRunner::initialize() on the main thread only joins the
// thread and checks the result. Failures are ignored: the proxy then falls back
// to the regular initialization path.
static void startEarlyPythonPreinit()
{
  if (qEnvironmentVariableIsSet("MO2_NO_PYPREINIT")) {
    return;
  }
  const QString runnerName = QCoreApplication::applicationDirPath() +
      QStringLiteral("/plugins/plugin_python/dlls/runner.dll");
  if (!QFile::exists(runnerName)) {
    return;
  }
  const std::wstring nativeRunner =
      QDir::toNativeSeparators(runnerName).toStdWString();
  HMODULE mod = ::LoadLibraryExW(nativeRunner.c_str(), nullptr,
                                 LOAD_WITH_ALTERED_SEARCH_PATH);
  if (!mod) {
    log::debug("python preinit: failed to load runner.dll ({})", ::GetLastError());
    return;
  }
  using PreinitFn = void(__cdecl*)();
  auto fn = reinterpret_cast<PreinitFn>(
      ::GetProcAddress(mod, "mo2PythonPreinitStart"));
  if (fn) {
    fn();
    log::debug("python preinit: started");
  }
}


// Warm the CLR for installer_fomod_csharp.dll (a C++/CLI mixed-mode assembly)
// on a worker thread. Its QPluginLoader::instance() otherwise pays ~23 ms of
// CLR startup on the main thread; mo2WarmClr() only touches a managed type, so
// the plugin QObject is still constructed on the main thread later.
static void startEarlyClrWarm()
{
  if (qEnvironmentVariableIsSet("MO2_NO_CLRWARM")) {
    return;
  }
  const QString pluginPath = QCoreApplication::applicationDirPath() +
      QStringLiteral("/plugins/installer_fomod_csharp.dll");
  if (!QFile::exists(pluginPath)) {
    return;
  }
  std::thread([pluginPath]() {
    const std::wstring native = QDir::toNativeSeparators(pluginPath).toStdWString();
    HMODULE mod =
        ::LoadLibraryExW(native.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!mod) {
      log::debug("clr warm: failed to load installer_fomod_csharp.dll ({})",
                 ::GetLastError());
      return;
    }
    using WarmFn = void(__cdecl*)();
    auto fn = reinterpret_cast<WarmFn>(::GetProcAddress(mod, "mo2WarmClr"));
    if (fn) {
      fn();
      log::debug("clr warm: done");
    }
  }).detach();
}

// style proxy that changes the appearance of drop indicators
//
class ProxyStyle : public QProxyStyle
{
public:
  ProxyStyle(QStyle* baseStyle = 0) : QProxyStyle(baseStyle) {}

  void drawPrimitive(PrimitiveElement element, const QStyleOption* option,
                     QPainter* painter, const QWidget* widget) const override
  {
    if (element == QStyle::PE_IndicatorItemViewItemDrop) {

      // 0. Fix a bug that made the drop indicator sometimes appear on top
      // of the mod list when selecting a mod.
      if (option->rect.height() == 0 && option->rect.bottomRight() == QPoint(-1, -1)) {
        return;
      }

      // 1. full-width drop indicator
      QRect rect(option->rect);
      if (auto* view = qobject_cast<const QTreeView*>(widget)) {
        rect.setLeft(view->indentation());
        rect.setRight(widget->width());
      }

      // 2. stylish drop indicator
      painter->setRenderHint(QPainter::Antialiasing, true);

      QColor col(option->palette.windowText().color());
      QPen pen(col);
      pen.setWidth(2);
      col.setAlpha(50);

      painter->setPen(pen);
      painter->setBrush(QBrush(col));
      if (rect.height() == 0) {
        QPoint tri[3] = {rect.topLeft(), rect.topLeft() + QPoint(-5, 5),
                         rect.topLeft() + QPoint(-5, -5)};
        painter->drawPolygon(tri, 3);
        painter->drawLine(rect.topLeft(), rect.topRight());
      } else {
        painter->drawRoundedRect(rect, 5, 5);
      }
    } else {
      QProxyStyle::drawPrimitive(element, option, painter, widget);
    }
  }
};

// This adds the `dlls` directory to the path so the dlls can be found. How
// MO is able to find dlls in there is a bit convoluted:
//
// Dependencies on DLLs can be baked into an executable by passing a
// `manifestdependency` option to the linker. This can be done on the command
// line or with a pragma. Typically, the dependency will not be a hardcoded
// filename, but an assembly name, such as Microsoft.Windows.Common-Controls.
//
// When Windows loads the exe, it will look for this assembly in a variety of
// places, such as in the WinSxS folder, but also in the program's folder. It
// will look for `assemblyname.dll` or `assemblyname/assemblyname.dll` and try
// to load that.
//
// If these files don't exist, then the loader gets creative and looks for
// `assemblyname.manifest` and `assemblyname/assemblyname.manifest`. A manifest
// file is just an XML file that can contain a list of DLLs to load for this
// assembly.
//
// In MO's case, there's a `pragma` at the beginning of this file which adds
// `dlls` as an "assembly" dependency. This is a bit of a hack to just force
// the loader to eventually find `dlls/dlls.manifest`, which contains the list
// of all the DLLs MO requires to load.
//
// This file was handwritten in `modorganizer/src/dlls.manifest.qt5` and
// is copied and renamed in CMakeLists.txt into `bin/dlls/dlls.manifest`. Note
// that the useless and incorrect .qt5 extension is removed.
//
void addDllsToPath()
{
  const auto dllsPath =
      QDir::toNativeSeparators(QCoreApplication::applicationDirPath() + "/dlls");

  QCoreApplication::setLibraryPaths(QStringList(dllsPath) +
                                    QCoreApplication::libraryPaths());

  env::prependToPath(dllsPath);
}

MOApplication::MOApplication(int& argc, char** argv) : QApplication(argc, argv)
{
  TimeThis tt("MOApplication()");

  qputenv("QML_DISABLE_DISK_CACHE", "true");

  // Adopt the WIC splash decode started in main() before QApplication was
  // constructed; fall back to starting a Qt decode here if main() did not.
  if (!qEnvironmentVariableIsSet("MO2_NO_SPLASH_WARM")) {
    auto& early = earlySplashState();
    if (early.thread.joinable()) {
      m_SplashPreloadPath = early.path;
      m_SplashWarm = std::move(early.thread);
    } else {
      const QString appSplash = QCoreApplication::applicationDirPath() + "/splash.png";
      if (QFile::exists(appSplash)) {
        m_SplashPreloadPath = appSplash;
        m_SplashWarm = std::thread([this, appSplash]() {
          m_SplashPreloadImage = QImage(appSplash);
        });
      }
    }
  }

  connect(&m_styleWatcher, &QFileSystemWatcher::fileChanged, [&](auto&& file) {
    log::debug("style file '{}' changed, reloading", file);
    updateStyle(file);
  });

  m_defaultStyle = "windowsvista";
  updateStyle(m_defaultStyle);
  addDllsToPath();
}

MOApplication::~MOApplication()
{
  m_splash.reset();
  if (m_fontWarm.joinable()) {
    m_fontWarm.join();
  }
  if (m_MimeWarm.joinable()) {
    m_MimeWarm.join();
  }
  if (m_SplashWarm.joinable()) {
    m_SplashWarm.join();
  }
  waitMetaIniCacheLoad();
}

OrganizerCore& MOApplication::core()
{
  return *m_core;
}

void MOApplication::firstTimeSetup(MOMultiProcess& multiProcess)
{
  connect(
      &multiProcess, &MOMultiProcess::messageSent, this,
      [this](auto&& s) {
        externalMessage(s);
      },
      Qt::QueuedConnection);
}

int MOApplication::setup(MOMultiProcess& multiProcess, bool forceSelect)
{
  TimeThis tt("MOApplication setup()");

  // makes plugin data path available to plugins, see
  // IOrganizer::getPluginDataPath()
  MOBase::details::setPluginDataPath(OrganizerCore::pluginDataPath());

  // figuring out the current instance
  m_instance = getCurrentInstance(forceSelect);
  if (!m_instance) {
    return 1;
  }

  // first time the data path is available, set the global property and log
  // directory, then log a bunch of debug stuff
  const QString dataPath = m_instance->directory();
  setProperty("dataPath", dataPath);

  if (!setLogDirectory(dataPath)) {
    reportError(tr("Failed to create log folder."));
    InstanceManager::singleton().clearCurrentInstance();
    return 1;
  }

  log::debug("command line: '{}'", QString::fromWCharArray(GetCommandLineW()));

  log::info("starting Mod Organizer version {} revision {} in {}, usvfs: {}",
            createVersionInfo().displayString(3), GITID,
            QCoreApplication::applicationDirPath(), MOShared::getUsvfsVersionString());

  if (multiProcess.secondary()) {
    log::debug("another instance of MO is running but --multiple was given");
  }

  log::info("data path: {}", m_instance->directory());
  log::info("working directory: {}", QDir::currentPath());

  // Start the Python interpreter initialization (~75 ms: interpreter + mobase
  // import + logging setup) as early as possible: the plugin data path and
  // QApplication already exist, so it can overlap the settings load and splash
  // show. The Python proxy later joins this worker.
  startEarlyPythonPreinit();
  startEarlyClrWarm();

  tt.start("MOApplication::doOneRun() settings");

  // deleting old files, only for the main instance
  if (!multiProcess.secondary()) {
    purgeOldFiles();
  }

  // loading settings
  m_settings.reset(new Settings(m_instance->iniPath(), true));
  log::getDefault().setLevel(m_settings->diagnostics().logLevel());
  log::debug("using ini at '{}'", m_settings->filename());

  OrganizerCore::setGlobalCoreDumpType(m_settings->diagnostics().coreDumpType());

  // Start reading the persistent meta.ini cache in parallel with plugin load.
  startMetaIniCacheLoad(QFileInfo(m_settings->paths().mods()).absolutePath());

  // Qt populates its font database lazily the first time a font is queried
  // (when the mod list measures its first row during show()). On CJK systems
  // that walks every installed font through GDI (~170 ms). Start it on a
  // worker thread here so it overlaps plugin/core setup instead of delaying
  // the first frame; Qt guards the font database with its own mutex.
  if (!qEnvironmentVariableIsSet("MO2_NO_FONTWARM") && !m_fontWarm.joinable()) {
    m_fontWarm = std::thread([]() {
      // QFontInfo() on a non-existent family goes through findFont(): that
      // first populates the family list, then (because the family does not
      // match) calls the platform's populateFamilyAliases() which walks every
      // installed family and reads its font tables through GDI (~170 ms on
      // CJK systems). Both happen behind the font database mutex, so the main
      // thread can overlap this with plugin/core startup and then reuse the
      // populated cache.
      QFontInfo warmInfo(QFont(QStringLiteral("__mo2_font_warm__")));
      const QString warmFamily = warmInfo.family();
      const bool warmExact = warmInfo.exactMatch();
      log::debug("font warm-up finished: {} exact={}", warmFamily, warmExact);
    });
  }

  // QIcon::addFile() on icons whose resource alias has no extension (the
  // first ones in setupUi, e.g. ":/MO/gui/profiles") asks QMimeDatabase to
  // sniff the content; the first lookup loads the shared MIME database
  // (~70-100 ms). It is a process-wide singleton guarded by a mutex, so warm
  // it here on a worker thread while plugins and core initialize.
  if (!qEnvironmentVariableIsSet("MO2_NO_MIMEWARM") && !m_MimeWarm.joinable()) {
    m_MimeWarm = std::thread([]() {
      QMimeDatabase db;
      const QMimeType type =
          db.mimeTypeForFile(QFileInfo(QStringLiteral(":/MO/gui/profiles")));
      log::debug("mime warm-up finished: {} ({})", type.name(), type.preferredSuffix());
    });
  }

  // Show the splash as soon as settings are known: it used to wait for plugin
  // loading and OrganizerCore setup (~200 ms) during which the user saw
  // nothing. An instance-local splash.png needs no game plugin here.
  if (!m_splash && m_settings->useSplash()) {
    const QString earlySplash = dataPath + "/splash.png";
    if (QFile::exists(earlySplash) && m_SplashPreloadPath == earlySplash) {
      if (m_SplashWarm.joinable()) {
        m_SplashWarm.join();
      }
      auto& early = earlySplashState();
      if (m_SplashPreloadImage.isNull() && early.ok && early.width > 0 &&
          early.height > 0 &&
          early.pixels.size() ==
              static_cast<size_t>(early.width) * early.height * 4) {
        QImage image(early.width, early.height, QImage::Format_ARGB32);
        if (!image.isNull()) {
          const size_t rowBytes = static_cast<size_t>(early.width) * 4;
          for (int y = 0; y < early.height; ++y) {
            std::memcpy(image.scanLine(y),
                        early.pixels.data() + static_cast<size_t>(y) * rowBytes,
                        rowBytes);
          }
          m_SplashPreloadImage = std::move(image);
        }
        early.pixels.clear();
        early.pixels.shrink_to_fit();
        early.ok = false;
      }
      m_splash = std::make_unique<MOSplash>(*m_settings, dataPath, nullptr,
                                            &m_SplashPreloadPath, &m_SplashPreloadImage);
      if (!m_splash->isOpen()) {
        m_splash.reset();
      }
    }
  }

  // Overlap CPython initialization and the Python-level setup (interpreter init,
  // mobase/PyQt6 imports, logging/stream configuration, ~70 ms) with the
  // log/checks, core and native plugin loading that follow. The Python proxy's
  // initialize() joins this worker instead of running the setup on the main
  // thread.

  // Decode the splash PNG on a worker thread while plugins/core initialize:
  // constructing QPixmap from a file would otherwise decode it (~13-15 ms) on
  // the critical path right before MainWindow is created.
  if (!qEnvironmentVariableIsSet("MO2_NO_SPLASH_WARM") && m_settings->useSplash()) {
    const QString splashPath = dataPath + "/splash.png";
    if (QFile::exists(splashPath) && m_SplashPreloadPath != splashPath) {
      if (m_SplashWarm.joinable()) {
        m_SplashWarm.join();
      }
      earlySplashState().pixels.clear();
      earlySplashState().pixels.shrink_to_fit();
      earlySplashState().ok = false;
      m_SplashPreloadPath = splashPath;
      m_SplashPreloadImage = QImage();
      m_SplashWarm = std::thread([this, splashPath]() {
        m_SplashPreloadImage = QImage(splashPath);
      });
    }
  }

  tt.start("MOApplication::doOneRun() log and checks");

  // logging and checking
  env::Environment env;
  // the module incompatibility check enumerates all loaded modules with their
  // version info (~19 ms); it only logs warnings and runs in the late
  // diagnostics instead
  sanity::checkEnvironmentEarly(env);

  m_modules = std::move(env.onModuleLoaded(qApp, [](auto&& m) {
    if (m.interesting()) {
      log::debug("loaded module {}", m.toString());
    }

    sanity::checkIncompatibleModule(m);
  }));

  // nexus interface
  tt.start("MOApplication::doOneRun() NexusInterface");
  log::debug("initializing nexus interface");
  m_nexus.reset(new NexusInterface(m_settings.get()));

  // organizer core
  tt.start("MOApplication::doOneRun() OrganizerCore");
  log::debug("initializing core");

  m_core.reset(new OrganizerCore(*m_settings));
  if (!m_core->bootstrap()) {
    reportError(tr("Failed to set up data paths."));
    InstanceManager::singleton().clearCurrentInstance();
    return 1;
  }

  // plugins
  tt.start("MOApplication::doOneRun() plugins");
  log::debug("initializing plugins");

  m_plugins = std::make_unique<PluginContainer>(m_core.get());
  m_plugins->loadPlugins();

  // instance
  if (auto r = setupInstanceLoop(*m_instance, *m_plugins)) {
    return *r;
  }

  if (m_instance->isPortable()) {
    log::debug("this is a portable instance");
  }

  tt.start("MOApplication::doOneRun() OrganizerCore setup");

  sanity::checkPaths(*m_instance->gamePlugin(), *m_settings);

  // setting up organizer core
  m_core->setManagedGame(m_instance->gamePlugin());
  m_core->createDefaultProfile();

  log::info("using game plugin '{}' ('{}', variant {}, steam id '{}') at {}",
            m_instance->gamePlugin()->gameName(),
            m_instance->gamePlugin()->gameShortName(),
            (m_settings->game().edition().value_or("").isEmpty()
                 ? "(none)"
                 : *m_settings->game().edition()),
            m_instance->gamePlugin()->steamAPPId(),
            m_instance->gamePlugin()->gameDirectory().absolutePath());

  CategoryFactory::instance().loadCategories();
  m_core->updateExecutablesList();
  m_core->updateModInfoFromDisc();
  m_core->setDeferRefreshForSplash(true);
  m_core->setCurrentProfile(m_instance->profileName());

  if (m_SplashWarm.joinable()) {
    m_SplashWarm.join();
  }

  return 0;
}

namespace {

const char* evName(int t)
{
  switch ((QEvent::Type)t) {
  case QEvent::Polish: return "Polish";
  case QEvent::ChildPolished: return "ChildPolished";
  case QEvent::PolishRequest: return "PolishRequest";
  case QEvent::Show: return "Show";
  case QEvent::ShowToParent: return "ShowToParent";
  case QEvent::Hide: return "Hide";
  case QEvent::Resize: return "Resize";
  case QEvent::Move: return "Move";
  case QEvent::LayoutRequest: return "LayoutRequest";
  case QEvent::Paint: return "Paint";
  case QEvent::UpdateRequest: return "UpdateRequest";
  case QEvent::MetaCall: return "MetaCall";
  case QEvent::Timer: return "Timer";
  case QEvent::StyleChange: return "StyleChange";
  case QEvent::PaletteChange: return "PaletteChange";
  case QEvent::FontChange: return "FontChange";
  case QEvent::WindowActivate: return "WindowActivate";
  case QEvent::WindowStateChange: return "WindowStateChange";
  case QEvent::PlatformSurface: return "PlatformSurface";
  case QEvent::Expose: return "Expose";
  case QEvent::ParentChange: return "ParentChange";
  case QEvent::ActionAdded: return "ActionAdded";
  case QEvent::ActionChanged: return "ActionChanged";
  case QEvent::ApplicationActivate: return "ApplicationActivate";
  case QEvent::DynamicPropertyChange: return "DynamicPropertyChange";
  case QEvent::StatusTip: return "StatusTip";
  case QEvent::ToolTip: return "ToolTip";
  case QEvent::WindowTitleChange: return "WindowTitleChange";
  case QEvent::ZOrderChange: return "ZOrderChange";
  case QEvent::ActivationChange: return "ActivationChange";
  default: return "Other";
  }
}

// temporary diagnostic (gated by MO2_EVENTPROF): attributes wall time during
// QWidget::show() to the event type whose dispatch/handler just finished, plus
// lists individual gaps >= 6 ms with the object they happened on.
struct ShowEventProfiler : QObject {
  QWidget* target;
  bool active = true;
  bool haveLast = false;
  QObject* lastObj = nullptr;
  int lastType = -1;
  std::chrono::steady_clock::time_point lastNow;
  QHash<int, double> msByType;
  QHash<int, int> countByType;
  struct Gap { double ms; int type; QString obj; };
  QVector<Gap> bigGaps;

  explicit ShowEventProfiler(QWidget* t) : target(t) { lastNow = std::chrono::steady_clock::now(); }

  void resetBucket()
  {
    msByType.clear();
    countByType.clear();
    bigGaps.clear();
    haveLast = false;
    lastObj = nullptr;
    lastType = -1;
  }

  void dump(const char* tag)
  {
    std::vector<QPair<double, int>> v;
    for (int k : msByType.keys()) v.push_back({msByType.value(k), k});
    std::sort(v.begin(), v.end(), [](const QPair<double, int>& a, const QPair<double, int>& b) { return a.first > b.first; });
    double tot = 0;
    int n = 0;
    for (const auto& c : countByType) n += c;
    for (const auto& p : v) tot += p.first;
    log::debug("EVPROF [{}] attributed {:.1f} ms over {} events", tag, tot, n);
    for (size_t i = 0; i < v.size() && i < 12; ++i) {
      log::debug("EVPROF [{}]   {} ({}) : {:.1f} ms x{}", tag, evName(v[i].second), v[i].second, v[i].first, countByType.value(v[i].second));
    }
    for (const auto& g : bigGaps) {
      log::debug("EVPROF [{}]   gap {:.1f} ms after {} on {}", tag, g.ms, evName(g.type), g.obj.toStdString());
    }
  }

  bool eventFilter(QObject* obj, QEvent* ev) override
  {
    if (!active) return false;
    const auto now = std::chrono::steady_clock::now();
    if (haveLast) {
      const double dt = std::chrono::duration<double, std::milli>(now - lastNow).count();
      msByType[lastType] += dt;
      if (dt >= 6.0 && bigGaps.size() < 80) {
        QString d;
        if (lastObj) {
          d = QString::fromLatin1(lastObj->metaObject()->className()) + QStringLiteral("/") + lastObj->objectName();
          QObject* par = lastObj->parent();
          for (int k = 0; k < 4 && par; ++k, par = par->parent()) {
            d += QStringLiteral(" < ") + QString::fromLatin1(par->metaObject()->className()) + QStringLiteral("/") + par->objectName();
          }
        } else {
          d = QStringLiteral("null");
        }
        bigGaps.push_back({dt, lastType, d});
      }
    } else {
      haveLast = true;
    }
    lastNow = now;
    lastType = int(ev->type());
    lastObj = obj;
    countByType[lastType] += 1;
    if (obj == target && ev->type() == QEvent::Show) {
      dump("pre-showEvent");
      resetBucket();
    }
    return false;
  }
};

}  // namespace

int MOApplication::run(MOMultiProcess& multiProcess)
{
  // checking command line
  TimeThis tt("MOApplication::run()");

  // show splash
  tt.start("MOApplication::doOneRun() splash");

  if (!m_splash) {
    m_splash = std::make_unique<MOSplash>(*m_settings, m_instance->directory(),
                                          m_instance->gamePlugin(), &m_SplashPreloadPath,
                                          &m_SplashPreloadImage);
  }
  // the splash is now visible: safe to start the deferred initial refresh
  m_core->startDeferredRefresh();

  tt.start("MOApplication::doOneRun() finishing");

  // start an api check
  QString apiKey;
  if (GlobalSettings::nexusApiKey(apiKey)) {
    m_nexus->getAccessManager()->apiCheck(apiKey);
  }

  // tutorials
  log::debug("initializing tutorials");
  TutorialManager::init(qApp->applicationDirPath() + "/" +
                            QString::fromStdWString(AppConfig::tutorialsPath()) + "/",
                        m_core.get());

  // styling
  if (!setStyleFile(m_settings->interface().styleName().value_or(""))) {
    // disable invalid stylesheet
    m_settings->interface().setStyleName("");
  }

  int res = 1;

  {
    tt.start("MOApplication::doOneRun() MainWindow setup");
    MainWindow mainWindow(*m_settings, *m_core, *m_plugins);
    // the nexus interface can show dialogs, make sure they're parented to the
    // main window
    m_nexus->getAccessManager()->setTopLevelWidget(&mainWindow);

    connect(
        &mainWindow, &MainWindow::styleChanged, this,
        [this](auto&& file) {
          setStyleFile(file);
        },
        Qt::QueuedConnection);

    log::debug("displaying main window");
    std::unique_ptr<ShowEventProfiler> evProf;
    if (qEnvironmentVariableIsSet("MO2_EVENTPROF")) {
      evProf.reset(new ShowEventProfiler(&mainWindow));
      qApp->installEventFilter(evProf.get());
    }
    auto w0 = std::chrono::steady_clock::now();
    mainWindow.show();
    auto w1 = std::chrono::steady_clock::now();
    if (evProf) {
      evProf->active = false;
      evProf->dump("post+rest");
      qApp->removeEventFilter(evProf.get());
    }
    mainWindow.activateWindow();
    auto w2 = std::chrono::steady_clock::now();
    if (m_splash) {
      m_splash->close();
    }
    auto w3 = std::chrono::steady_clock::now();
    auto msdW = [](auto a, auto b) {
      return std::chrono::duration<double, std::milli>(b - a).count();
    };
    log::debug("window show timing: show {:.0f} ms, activate {:.0f} ms, splash close {:.0f} ms",
               msdW(w0, w1), msdW(w1, w2), msdW(w2, w3));

    tt.stop();

    // Environment diagnostics and the OpenSSL runtime version are purely
    // informational but expensive (security-product query, per-module version
    // info, loading the OpenSSL DLLs: ~100 ms together). Keep them out of the
    // first seconds so an early click on Launch is not delayed by a main-thread
    // spike; they are still emitted a few seconds after startup.
    QTimer::singleShot(3500, this, [this]() {
      if (!m_settings) {
        return;
      }
      m_settings->dump();
      env::Environment lateEnv;
      lateEnv.dump(*m_settings);
      sanity::checkIncompatibilities(lateEnv);
      auto sslBuildVersion = QSslSocket::sslLibraryBuildVersionString();
      auto sslVersion      = QSslSocket::sslLibraryVersionString();
      log::debug("SSL Build Version: {}, SSL Runtime Version {}", sslBuildVersion,
                 sslVersion);
    });

    // test hook: trigger an extra refresh while the UI is idle (simulates the
    // user pressing refresh) so the two refresher backends can be compared
    if (qEnvironmentVariableIsSet("MO2_REFRESH_TEST_MS")) {
      const int ms = qMax(50, qEnvironmentVariableIntValue("MO2_REFRESH_TEST_MS"));
      log::info("refresh test hook scheduled in {} ms", ms);
      QTimer::singleShot(ms, [core = m_core.get()]() {
        log::info("refresh test hook firing");
        core->refresh();
      });
    }

    res = exec();
    mainWindow.close();

    // main window is about to be destroyed
    m_nexus->getAccessManager()->setTopLevelWidget(nullptr);
  }

  // reset geometry if the flag was set from the settings dialog
  m_settings->geometry().resetIfNeeded();

  return res;
}

void MOApplication::externalMessage(const QString& message)
{
  log::debug("received external message '{}'", message);

  MOShortcut moshortcut(message);

  if (moshortcut.isValid()) {
    if (moshortcut.hasExecutable()) {
      try {
        m_core->processRunner()
            .setFromShortcut(moshortcut)
            .setWaitForCompletion(ProcessRunner::TriggerRefresh)
            .run();
      } catch (std::exception&) {
        // user was already warned
      }
    }
  } else if (isNxmLink(message)) {
    MessageDialog::showMessage(tr("Download started"), qApp->activeWindow(), false);
    m_core->downloadRequestedNXM(message);
  } else {
    cl::CommandLine cl;

    if (auto r = cl.process(message.toStdWString())) {
      log::debug("while processing external message, command line wants to "
                 "exit; ignoring");

      return;
    }

    if (auto i = cl.instance()) {
      const auto ci = InstanceManager::singleton().currentInstance();

      if (*i != ci->displayName()) {
        reportError(
            tr("This shortcut or command line is for instance '%1', but the current "
               "instance is '%2'.")
                .arg(*i)
                .arg(ci->displayName()));

        return;
      }
    }

    if (auto p = cl.profile()) {
      if (*p != m_core->profileName()) {
        reportError(
            tr("This shortcut or command line is for profile '%1', but the current "
               "profile is '%2'.")
                .arg(*p)
                .arg(m_core->profileName()));

        return;
      }
    }

    cl.runPostOrganizer(*m_core);
  }
}

std::unique_ptr<Instance> MOApplication::getCurrentInstance(bool forceSelect)
{
  auto& m              = InstanceManager::singleton();
  auto currentInstance = m.currentInstance();

  if (forceSelect || !currentInstance) {
    // clear any overrides that might have been given on the command line
    m.clearOverrides();
    currentInstance = selectInstance();
  } else {
    if (!QDir(currentInstance->directory()).exists()) {
      // the previously used instance doesn't exist anymore

      // clear any overrides that might have been given on the command line
      m.clearOverrides();

      if (m.hasAnyInstances()) {
        reportError(QObject::tr("Instance at '%1' not found. Select another instance.")
                        .arg(currentInstance->directory()));
      } else {
        reportError(
            QObject::tr("Instance at '%1' not found. You must create a new instance")
                .arg(currentInstance->directory()));
      }

      currentInstance = selectInstance();
    }
  }

  return currentInstance;
}

std::optional<int> MOApplication::setupInstanceLoop(Instance& currentInstance,
                                                    PluginContainer& pc)
{
  for (;;) {
    const auto setupResult = setupInstance(currentInstance, pc);

    if (setupResult == SetupInstanceResults::Okay) {
      return {};
    } else if (setupResult == SetupInstanceResults::TryAgain) {
      continue;
    } else if (setupResult == SetupInstanceResults::SelectAnother) {
      InstanceManager::singleton().clearCurrentInstance();
      return ReselectExitCode;
    } else {
      return 1;
    }
  }
}

void MOApplication::purgeOldFiles()
{
  // remove the temporary backup directory in case we're restarting after an
  // update
  QString backupDirectory = qApp->applicationDirPath() + "/update_backup";
  if (QDir(backupDirectory).exists()) {
    shellDelete(QStringList(backupDirectory));
  }

  // cycle log files; plain QFile::remove instead of removeOldFiles(), whose
  // shellDelete() initializes the shell COM just to delete a log file
  // (~90 ms on startup once the log folder holds more than five usvfs logs)
  const QString logDir = qApp->property("dataPath").toString() + "/" +
                         QString::fromStdWString(AppConfig::logPath());
  const QFileInfoList files = QDir(logDir).entryInfoList(QStringList("usvfs*.log"),
                                                         QDir::Files, QDir::Name);
  constexpr int numToKeep = 5;
  for (int i = 0; i < files.count() - numToKeep; ++i) {
    QFile::remove(files.at(i).absoluteFilePath());
  }
}

void MOApplication::resetForRestart()
{
  if (m_splash) {
    m_splash->close();
  }
  m_splash.reset();
  LogModel::instance().clear();
  ResetExitFlag();

  // make sure the log file isn't locked in case MO was restarted and
  // the previous instance gets deleted
  log::getDefault().setFile({});

  // clear instance and profile overrides
  InstanceManager::singleton().clearOverrides();

  m_core     = {};
  m_plugins  = {};
  m_nexus    = {};
  m_settings = {};
  m_instance = {};
}

bool MOApplication::setStyleFile(const QString& styleName)
{
  // remove all files from watch
  QStringList currentWatch = m_styleWatcher.files();
  if (currentWatch.count() != 0) {
    m_styleWatcher.removePaths(currentWatch);
  }
  // set new stylesheet or clear it
  if (styleName.length() != 0) {
    QString styleSheetName = applicationDirPath() + "/" +
                             MOBase::ToQString(AppConfig::stylesheetsPath()) + "/" +
                             styleName;
    if (QFile::exists(styleSheetName)) {
      m_styleWatcher.addPath(styleSheetName);
      updateStyle(styleSheetName);
    } else {
      updateStyle(styleName);
    }
  } else {
    setStyle(new ProxyStyle(QStyleFactory::create(m_defaultStyle)));
    setStyleSheet("");
  }
  return true;
}

bool MOApplication::notify(QObject* receiver, QEvent* event)
{
  try {
    return QApplication::notify(receiver, event);
  } catch (const std::exception& e) {
    log::error("uncaught exception in handler (object {}, eventtype {}): {}",
               receiver->objectName(), event->type(), e.what());
    reportError(tr("an error occurred: %1").arg(e.what()));
    return false;
  } catch (...) {
    log::error("uncaught non-std exception in handler (object {}, eventtype {})",
               receiver->objectName(), event->type());
    reportError(tr("an error occurred"));
    return false;
  }
}

namespace
{
QStringList extractTopStyleSheetComments(QFile& stylesheet)
{
  if (!stylesheet.open(QFile::ReadOnly)) {
    log::error("failed to open stylesheet file {}", stylesheet.fileName());
    return {};
  }
  ON_BLOCK_EXIT([&stylesheet]() {
    stylesheet.close();
  });

  QStringList topComments;

  while (true) {
    const auto byteLine = stylesheet.readLine();
    if (byteLine.isNull()) {
      break;
    }

    const auto line = QString(byteLine).trimmed();

    // skip empty lines
    if (line.isEmpty()) {
      continue;
    }

    // only handle single line comments
    if (!line.startsWith("/*")) {
      break;
    }

    topComments.push_back(line.mid(2, line.size() - 4).trimmed());
  }

  return topComments;
}

QString extractBaseStyleFromStyleSheet(QFile& stylesheet, const QString& defaultStyle)
{
  // read the first line of the files that are either empty or comments
  //
  const auto topLines = extractTopStyleSheetComments(stylesheet);

  const auto factoryStyles = QStyleFactory::keys();

  QString style = defaultStyle;

  for (const auto& line : topLines) {
    if (!line.startsWith("mo2-base-style")) {
      continue;
    }

    const auto parts = line.split(":");
    if (parts.size() != 2) {
      log::warn("found invalid top-comment for mo2 in {}: {}", stylesheet.fileName(),
                line);
      continue;
    }

    const auto tmpStyle = parts[1].trimmed();
    const auto index    = factoryStyles.indexOf(tmpStyle, 0, Qt::CaseInsensitive);
    if (index == -1) {
      log::warn("base style '{}' from style '{}' not found", tmpStyle,
                stylesheet.fileName(), line);
      continue;
    }

    style = factoryStyles[index];
    log::info("found base style '{}' for style '{}'", style, stylesheet.fileName());
    break;
  }

  return style;
}

}  // namespace

void MOApplication::updateStyle(const QString& fileName)
{
  if (QStyleFactory::keys().contains(fileName)) {
    setStyleSheet("");
    setStyle(new ProxyStyle(QStyleFactory::create(fileName)));
  } else {
    QFile stylesheet(fileName);
    if (stylesheet.exists()) {
      setStyle(new ProxyStyle(QStyleFactory::create(
          extractBaseStyleFromStyleSheet(stylesheet, m_defaultStyle))));
      setStyleSheet(QString("file:///%1").arg(fileName));
    } else {
      log::warn("invalid stylesheet: {}", fileName);
    }
  }
}

MOSplash::MOSplash(const Settings& settings, const QString& dataPath,
                   const MOBase::IPluginGame* game, const QString* preloadedPath,
                   const QImage* preloadedImage)
{
  auto t0 = std::chrono::steady_clock::now();
  auto msd = [](auto a, auto b) {
    return std::chrono::duration<double, std::milli>(b - a).count();
  };
  const auto splashPath = getSplashPath(settings, dataPath, game);
  auto t1 = std::chrono::steady_clock::now();
  if (splashPath.isEmpty()) {
    return;
  }

  QPixmap image;
  if (preloadedPath != nullptr && preloadedImage != nullptr &&
      !preloadedImage->isNull() && *preloadedPath == splashPath) {
    image = QPixmap::fromImage(*preloadedImage);
  } else {
    image = QPixmap(splashPath);
  }
  auto t2 = std::chrono::steady_clock::now();
  if (image.isNull()) {
    log::error("failed to load splash from {}", splashPath);
    return;
  }

  // QSplashScreen::show() blocks for ~1 s on this Qt/Windows setup (measured;
  // a plain QWidget/QLabel with the same flags shows in <10 ms), so use a
  // lightweight QLabel window for the splash instead.
  auto* splashLabel = new QLabel;
  splashLabel->setWindowFlags(Qt::SplashScreen | Qt::FramelessWindowHint |
                              Qt::WindowStaysOnTopHint);
  // keep QSplashScreen's per-pixel alpha (splash.png has transparency)
  splashLabel->setAttribute(Qt::WA_TranslucentBackground, true);
  splashLabel->setAttribute(Qt::WA_ShowWithoutActivating, true);
  splashLabel->setPixmap(image);
  splashLabel->adjustSize();
  ss_.reset(splashLabel);
  auto t3 = std::chrono::steady_clock::now();
  settings.geometry().centerOnMainWindowMonitor(ss_.get());
  auto t4 = std::chrono::steady_clock::now();

  ss_->show();
  auto t5 = std::chrono::steady_clock::now();
  ss_->activateWindow();
  auto t6 = std::chrono::steady_clock::now();
  log::debug("splash timing: path {:.0f} ms, pixmap {:.0f} ms, ctor {:.0f} ms, "
             "center {:.0f} ms, show {:.0f} ms, activate {:.0f} ms (path '{}')",
             msd(t0, t1), msd(t1, t2), msd(t2, t3), msd(t3, t4), msd(t4, t5),
             msd(t5, t6), splashPath.toStdString());
}

void MOSplash::close()
{
  if (ss_) {
    // plain QLabel splash: just hide/close it (QSplashScreen::finish was the
    // source of the ~1 s show cost on this Qt build)
    ss_->close();
  }
}

QString MOSplash::getSplashPath(const Settings& settings, const QString& dataPath,
                                const MOBase::IPluginGame* game) const
{
  if (!settings.useSplash()) {
    return {};
  }

  // try splash from instance directory: only check existence here, MOSplash
  // decodes the pixmap once; validating with a throw-away QImage cost ~300 ms
  // on the startup path
  const QString splashPath = dataPath + "/splash.png";
  if (QFile::exists(splashPath)) {
    return splashPath;
  }

  // try splash from plugin
  if (game != nullptr) {
    QString pluginSplash = QString(":/%1/splash").arg(game->gameShortName());
    if (QFile::exists(pluginSplash)) {
      QImage image(pluginSplash);
      if (!image.isNull()) {
        image.save(splashPath);
        return pluginSplash;
      }
    }
  }

  // try default splash from resource
  QString defaultSplash = ":/MO/gui/splash";
  if (QFile::exists(defaultSplash)) {
    QImage image(defaultSplash);
    if (!image.isNull()) {
      return defaultSplash;
    }
  }

  return splashPath;
}
