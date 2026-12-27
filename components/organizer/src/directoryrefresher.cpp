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

#include "directoryrefresher.h"
#include "shared/fileentry.h"
#include "shared/filesorigin.h"

#include "envfs.h"
#include "game_features.h"
#include "iplugingame.h"
#include "modinfo.h"
#include "modinfodialogfwd.h"
#include "organizercore.h"
#include "report.h"
#include "settings.h"
#include "shared/util.h"
#include "utility.h"

#include <gameplugins.h>

#include <windows.h>
#include <atomic>
#include <chrono>
#include <cstring>
#include <deque>
#include <memory>
#include <string_view>
#include <thread>
#include <unordered_map>

#include <QApplication>
#include <QDir>
#include <QString>

#include <fstream>

using namespace MOBase;
using namespace MOShared;

DirectoryStats::DirectoryStats()
{
  std::memset(this, 0, sizeof(DirectoryStats));
}

DirectoryStats& DirectoryStats::operator+=(const DirectoryStats& o)
{
  dirTimes += o.dirTimes;
  fileTimes += o.fileTimes;
  sortTimes += o.sortTimes;

  subdirLookupTimes += o.subdirLookupTimes;
  addDirectoryTimes += o.addDirectoryTimes;

  filesLookupTimes += o.filesLookupTimes;
  addFileTimes += o.addFileTimes;
  addOriginToFileTimes += o.addOriginToFileTimes;
  addFileToOriginTimes += o.addFileToOriginTimes;
  addFileToRegisterTimes += o.addFileToRegisterTimes;

  originExists += o.originExists;
  originCreate += o.originCreate;
  originsNeededEnabled += o.originsNeededEnabled;

  subdirExists += o.subdirExists;
  subdirCreate += o.subdirCreate;

  fileExists += o.fileExists;
  fileCreate += o.fileCreate;
  filesInsertedInRegister += o.filesInsertedInRegister;
  filesAssignedInRegister += o.filesAssignedInRegister;

  return *this;
}

std::string DirectoryStats::csvHeader()
{
  QStringList sl = {"dirTimes",
                    "fileTimes",
                    "sortTimes",
                    "subdirLookupTimes",
                    "addDirectoryTimes",
                    "filesLookupTimes",
                    "addFileTimes",
                    "addOriginToFileTimes",
                    "addFileToOriginTimes",
                    "addFileToRegisterTimes",
                    "originExists",
                    "originCreate",
                    "originsNeededEnabled",
                    "subdirExists",
                    "subdirCreate",
                    "fileExists",
                    "fileCreate",
                    "filesInsertedInRegister",
                    "filesAssignedInRegister"};

  return sl.join(",").toStdString();
}

std::string DirectoryStats::toCsv() const
{
  QStringList oss;

  auto s = [](auto ns) {
    return ns.count() / 1000.0 / 1000.0 / 1000.0;
  };

  oss << QString::number(s(dirTimes)) << QString::number(s(fileTimes))
      << QString::number(s(sortTimes))

      << QString::number(s(subdirLookupTimes)) << QString::number(s(addDirectoryTimes))

      << QString::number(s(filesLookupTimes)) << QString::number(s(addFileTimes))
      << QString::number(s(addOriginToFileTimes))
      << QString::number(s(addFileToOriginTimes))
      << QString::number(s(addFileToRegisterTimes))

      << QString::number(originExists) << QString::number(originCreate)
      << QString::number(originsNeededEnabled)

      << QString::number(subdirExists) << QString::number(subdirCreate)

      << QString::number(fileExists) << QString::number(fileCreate)
      << QString::number(filesInsertedInRegister)
      << QString::number(filesAssignedInRegister);

  return oss.join(",").toStdString();
}

void dumpStats(std::vector<DirectoryStats>& stats)
{
  static int run = 0;
  static const std::string file("c:\\tmp\\data.csv");

  if (run == 0) {
    std::ofstream out(file, std::ios::out | std::ios::trunc);
    out << std::format("what,run,{}", DirectoryStats::csvHeader()) << "\n";
  }

  std::sort(stats.begin(), stats.end(), [](auto&& a, auto&& b) {
    return (naturalCompare(QString::fromStdString(a.mod),
                           QString::fromStdString(b.mod)) < 0);
  });

  std::ofstream out(file, std::ios::app);

  DirectoryStats total;
  for (const auto& s : stats) {
    out << std::format("{},{},{}", s.mod, run, s.toCsv()) << "\n";
    total += s;
  }

  out << std::format("total,{},{}", run, total.toCsv()) << "\n";

  ++run;
}

DirectoryRefresher::DirectoryRefresher(OrganizerCore* core, std::size_t threadCount)
    : m_Core(*core), m_threadCount(threadCount), m_lastFileCount(0)
{}

DirectoryEntry* DirectoryRefresher::stealDirectoryStructure()
{
  QMutexLocker locker(&m_RefreshLock);
  return m_Root.release();
}

void DirectoryRefresher::setMods(
    const std::vector<std::tuple<QString, QString, int>>& mods,
    const std::set<QString>& managedArchives)
{
  QMutexLocker locker(&m_RefreshLock);

  m_Mods.clear();
  for (auto mod = mods.begin(); mod != mods.end(); ++mod) {
    QString name      = std::get<0>(*mod);
    ModInfo::Ptr info = ModInfo::getByIndex(ModInfo::getIndex(name));
    m_Mods.push_back(EntryInfo(name, std::get<1>(*mod), info->stealFiles(),
                               info->archives(), std::get<2>(*mod)));
  }

  m_EnabledArchives = managedArchives;
}

void DirectoryRefresher::cleanStructure(DirectoryEntry* structure)
{
  static const wchar_t* files[] = {L"meta.ini", L"readme.txt"};
  for (int i = 0; i < sizeof(files) / sizeof(wchar_t*); ++i) {
    structure->removeFile(files[i]);
  }

  static const wchar_t* dirs[] = {L"fomod"};
  for (int i = 0; i < sizeof(dirs) / sizeof(wchar_t*); ++i) {
    structure->removeDir(std::wstring(dirs[i]));
  }
}

void DirectoryRefresher::addModBSAToStructure(DirectoryEntry* root,
                                              const QString& modName, int priority,
                                              const QString& directory,
                                              const QStringList& archives)
{
  QStringList loadOrder;

  auto gamePlugins = m_Core.gameFeatures().gameFeature<GamePlugins>();
  if (gamePlugins) {
    loadOrder = gamePlugins->getLoadOrder();
  }

  std::vector<std::wstring> lo;
  for (auto&& s : loadOrder) {
    lo.push_back(s.toStdWString());
  }

  std::vector<std::wstring> archivesW;
  for (auto&& a : archives) {
    archivesW.push_back(a.toStdWString());
  }

  std::set<std::wstring> enabledArchives;
  for (auto&& a : m_EnabledArchives) {
    enabledArchives.insert(a.toStdWString());
  }

  DirectoryStats dummy;

  root->addFromAllBSAs(modName.toStdWString(),
                       QDir::toNativeSeparators(directory).toStdWString(), priority,
                       archivesW, enabledArchives, lo, dummy);
}

void DirectoryRefresher::stealModFilesIntoStructure(DirectoryEntry* directoryStructure,
                                                    const QString& modName,
                                                    int priority,
                                                    const QString& directory,
                                                    const QStringList& stealFiles)
{
  std::wstring directoryW = ToWString(QDir::toNativeSeparators(directory));

  // instead of adding all the files of the target directory, we just change the root of
  // the specified files to this mod
  DirectoryStats dummy;
  FilesOrigin& origin =
      directoryStructure->createOrigin(ToWString(modName), directoryW, priority, dummy);

  for (const QString& filename : stealFiles) {
    if (filename.isEmpty()) {
      log::warn("Trying to find file with no name");
      log::warn(" . modName: {}", modName);
      log::warn(" . directory: {}", directory);
      log::warn(" . priority: {}", priority);
      for (int i = 0; i < stealFiles.length(); ++i)
        log::warn(" . stealFiles[{}]: {}", i, stealFiles[i]);
      continue;
    }
    QFileInfo fileInfo(filename);
    FileEntryPtr file = directoryStructure->findFile(ToWString(fileInfo.fileName()));
    if (file.get() != nullptr) {
      if (file->getOrigin() == 0) {
        // replace data as the origin on this bsa
        file->removeOrigin(0);
      }
      origin.addFile(file->getIndex());
      file->addOrigin(origin.getID(), file->getFileTime(), L"", -1);
    } else {
      QString warnStr = fileInfo.absolutePath();
      if (warnStr.isEmpty())
        warnStr = filename;
      log::warn("file not found: {}", warnStr);
    }
  }
}

void DirectoryRefresher::addModFilesToStructure(DirectoryEntry* directoryStructure,
                                                const QString& modName, int priority,
                                                const QString& directory,
                                                const QStringList& stealFiles)
{
  TimeThis tt("DirectoryRefresher::addModFilesToStructure()");

  std::wstring directoryW = ToWString(QDir::toNativeSeparators(directory));
  DirectoryStats dummy;

  if (stealFiles.length() > 0) {
    stealModFilesIntoStructure(directoryStructure, modName, priority, directory,
                               stealFiles);
  } else {
    directoryStructure->addFromOrigin(ToWString(modName), directoryW, priority, dummy);
  }
}

void DirectoryRefresher::addModToStructure(DirectoryEntry* directoryStructure,
                                           const QString& modName, int priority,
                                           const QString& directory,
                                           const QStringList& stealFiles,
                                           const QStringList& archives)
{
  TimeThis tt("DirectoryRefresher::addModToStructure()");

  DirectoryStats dummy;

  if (stealFiles.length() > 0) {
    stealModFilesIntoStructure(directoryStructure, modName, priority, directory,
                               stealFiles);
  } else {
    std::wstring directoryW = ToWString(QDir::toNativeSeparators(directory));
    directoryStructure->addFromOrigin(ToWString(modName), directoryW, priority, dummy);
  }

  if (Settings::instance().archiveParsing()) {
    addModBSAToStructure(directoryStructure, modName, priority, directory, archives);
  }
}

struct ModThread
{
  GameFeatures* gameFeatures;
  DirectoryRefreshProgress* progress = nullptr;
  DirectoryEntry* ds                 = nullptr;
  std::wstring modName;
  std::wstring path;
  int prio = -1;
  std::vector<std::wstring> archives;
  std::set<std::wstring> enabledArchives;
  DirectoryStats* stats = nullptr;
  env::DirectoryWalker walker;

  std::condition_variable cv;
  std::mutex mutex;
  bool ready = false;

  void wakeup()
  {
    {
      std::scoped_lock lock(mutex);
      ready = true;
    }

    cv.notify_one();
  }

  void run()
  {
    std::unique_lock lock(mutex);
    cv.wait(lock, [&] {
      return ready;
    });

    SetThisThreadName(QString::fromStdWString(modName + L" refresher"));
    ds->addFromOrigin(walker, modName, path, prio, *stats);

    if (Settings::instance().archiveParsing()) {
      QStringList loadOrder;
      auto gamePlugins = gameFeatures->gameFeature<GamePlugins>();
      if (gamePlugins) {
        loadOrder = gamePlugins->getLoadOrder();
      }

      std::vector<std::wstring> lo;
      for (auto&& s : loadOrder) {
        lo.push_back(s.toStdWString());
      }

      ds->addFromAllBSAs(modName, path, prio, archives, enabledArchives, lo, *stats);
    }

    if (progress) {
      progress->addDone();
    }

    SetThisThreadName(QString::fromStdWString(L"idle refresher"));
    ready = false;
  }
};

env::ThreadPool<ModThread> g_threads;

void DirectoryRefresher::updateProgress(const DirectoryRefreshProgress* p)
{
  // careful: called from multiple threads
  emit progress(p);
}

void DirectoryRefresher::addMultipleModsFilesToStructure(
    MOShared::DirectoryEntry* directoryStructure, const std::vector<EntryInfo>& entries,
    DirectoryRefreshProgress* progress)
{
  std::vector<DirectoryStats> stats(entries.size());

  if (progress) {
    progress->start(entries.size());
  }

  log::debug("refresher: using {} threads", m_threadCount);
  g_threads.setMax(m_threadCount);

  for (std::size_t i = 0; i < entries.size(); ++i) {
    const auto& e  = entries[i];
    const int prio = e.priority + 1;

    if constexpr (DirectoryStats::EnableInstrumentation) {
      stats[i].mod = entries[i].modName.toStdString();
    }

    try {
      if (e.stealFiles.length() > 0) {
        stealModFilesIntoStructure(directoryStructure, e.modName, prio, e.absolutePath,
                                   e.stealFiles);

        if (progress) {
          progress->addDone();
        }
      } else {
        auto& mt = g_threads.request();

        mt.gameFeatures = &m_Core.gameFeatures();
        mt.progress     = progress;
        mt.ds           = directoryStructure;
        mt.modName      = e.modName.toStdWString();
        mt.path         = QDir::toNativeSeparators(e.absolutePath).toStdWString();
        mt.prio         = prio;

        mt.archives.clear();
        for (auto&& a : e.archives) {
          mt.archives.push_back(a.toStdWString());
        }

        mt.enabledArchives.clear();
        for (auto&& a : m_EnabledArchives) {
          mt.enabledArchives.insert(a.toStdWString());
        }

        mt.stats = &stats[i];

        mt.wakeup();
      }
    } catch (const std::exception& ex) {
      emit error(tr("failed to read mod (%1): %2").arg(e.modName, ex.what()));
    }
  }

  g_threads.waitForAll();

  if constexpr (DirectoryStats::EnableInstrumentation) {
    dumpStats(stats);
  }
}

// ===========================================================================
// Optional Rust refresher backend (mo2core.dll from the rust/mo2core crate).
// The DLL is loaded from the directory of ModOrganizer.exe; when it is absent
// or MO2_RUST_REFRESHER=0 is set, the original C++ walker runs unchanged.
// ===========================================================================
namespace {

using RustScanBinaryFn = unsigned char* (*)(const char*, unsigned int, std::size_t*);
using RustFreeBufferFn = void (*)(unsigned char*, std::size_t);
using RustSetPriorityFn = void (*)(int);

struct RustCoreApi {
  HMODULE module             = nullptr;
  RustScanBinaryFn scanBinary = nullptr;
  RustFreeBufferFn freeBuffer = nullptr;
  RustSetPriorityFn setWorkerPriority = nullptr;
  std::string version;

  RustCoreApi()
  {
    wchar_t exePath[MAX_PATH] = {};
    const DWORD n = GetModuleFileNameW(nullptr, exePath, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) {
      return;
    }
    std::wstring dllPath(exePath);
    const auto slash = dllPath.find_last_of(L"\\/");
    if (slash == std::wstring::npos) {
      return;
    }
    dllPath.resize(slash + 1);
    dllPath += L"mo2core.dll";

    module = LoadLibraryW(dllPath.c_str());
    if (module == nullptr) {
      return;
    }
    scanBinary = reinterpret_cast<RustScanBinaryFn>(
        GetProcAddress(module, "mo2core_scan_manifest_binary"));
    freeBuffer = reinterpret_cast<RustFreeBufferFn>(
        GetProcAddress(module, "mo2core_free_buffer"));
    setWorkerPriority = reinterpret_cast<RustSetPriorityFn>(
        GetProcAddress(module, "mo2core_set_worker_priority"));
    auto versionFn = reinterpret_cast<const char* (*)()>(
        GetProcAddress(module, "mo2core_version"));
    if (scanBinary == nullptr || freeBuffer == nullptr) {
      FreeLibrary(module);
      module = nullptr;
      scanBinary = nullptr;
      return;
    }
    version = versionFn ? versionFn() : "unknown";
  }

  ~RustCoreApi()
  {
    if (module != nullptr) {
      FreeLibrary(module);
    }
  }

  bool available() const { return scanBinary != nullptr && freeBuffer != nullptr; }
};

RustCoreApi& rustCoreApi()
{
  static RustCoreApi api;
  return api;
}

bool rustRefresherEnabled()
{
  if (qEnvironmentVariableIsSet("MO2_RUST_REFRESHER")) {
    const QByteArray v = qgetenv("MO2_RUST_REFRESHER").trimmed().toLower();
    if (v == "0" || v == "off" || v == "false" || v == "no") {
      return false;
    }
  }
  return true;
}

// resolves symlinks/junctions to the real directory so the Rust walker reads the
// same (shorter, real) paths as the original C++ walker would
std::wstring resolveRealPathUncached(const std::wstring& path);
std::wstring resolveRealPath(const std::wstring& path)
{
  // junction/symlink targets rarely change within a session: cache results
  static std::mutex cacheMutex;
  static std::unordered_map<std::wstring, std::wstring> cache;
  {
    std::scoped_lock lock(cacheMutex);
    auto it = cache.find(path);
    if (it != cache.end()) {
      return it->second;
    }
  }
  const std::wstring resolved = resolveRealPathUncached(path);
  {
    std::scoped_lock lock(cacheMutex);
    cache.emplace(path, resolved);
  }
  return resolved;
}

std::wstring resolveRealPathUncached(const std::wstring& path)
{
  const DWORD attrs = GetFileAttributesW(path.c_str());
  if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_REPARSE_POINT) == 0) {
    return path;  // regular directory: nothing to resolve
  }
  HANDLE h = CreateFileW(path.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                         nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
  if (h == INVALID_HANDLE_VALUE) {
    return path;
  }
  wchar_t buf[1024];
  const DWORD n = GetFinalPathNameByHandleW(h, buf, 1024, FILE_NAME_NORMALIZED);
  CloseHandle(h);
  if (n == 0 || n >= 1024) {
    return path;
  }
  std::wstring out(buf, n);
  if (out.rfind(L"\\\\?\\", 0) == 0) {
    out.erase(0, 4);
  } else if (out.rfind(L"\\??\\", 0) == 0) {
    out.erase(0, 4);
  }
  return out;
}

std::wstring utf8ToWString(const char* data, std::size_t length)
{
  if (length == 0) {
    return {};
  }
  // fast path: pure-ASCII names (the vast majority) avoid the two Win32
  // MultiByteToWideChar calls and a second pass
  unsigned char orBits = 0;
  for (std::size_t i = 0; i < length; ++i) {
    orBits |= static_cast<unsigned char>(data[i]);
  }
  if (orBits < 0x80) {
    std::wstring out(length, L'\0');
    wchar_t* d = out.data();
    for (std::size_t i = 0; i < length; ++i) {
      d[i] = static_cast<wchar_t>(static_cast<unsigned char>(data[i]));
    }
    return out;
  }
  const int count = MultiByteToWideChar(CP_UTF8, 0, data, static_cast<int>(length),
                                        nullptr, 0);
  if (count <= 0) {
    return {};
  }
  std::wstring out(static_cast<std::size_t>(count), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, data, static_cast<int>(length), out.data(), count);
  return out;
}

struct RustParseStats {
  std::size_t files = 0;
  std::size_t badLines = 0;
};

}  // namespace

bool DirectoryRefresher::refreshLooseFilesWithRust(DirectoryRefreshProgress* progress)
{
  auto& api = rustCoreApi();
  if (!api.available() || !rustRefresherEnabled()) {
    return false;
  }

  IPluginGame* game = qApp->property("managed_game").value<IPluginGame*>();
  if (game == nullptr) {
    return false;
  }

  struct ManifestOrigin {
    std::string nameUtf8;
    std::wstring name;
    std::wstring path;          // used for createOrigin()
    std::wstring manifestPath;  // resolved real path used for the Rust scan
    int priority;
  };
  std::size_t resolvedPaths = 0;

  std::vector<ManifestOrigin> origins;
  origins.reserve(m_Mods.size() + 2);

  auto addDataOrigin = [&](const QString& name, const QString& directory) {
    ManifestOrigin o;
    o.nameUtf8 = name.toUtf8().toStdString();
    o.name     = name.toStdWString();
    o.path     = QDir::toNativeSeparators(directory).toStdWString();
    o.manifestPath = o.path;
    o.priority = 0;
    origins.push_back(std::move(o));
  };

  addDataOrigin(QStringLiteral("data"), game->dataDirectory().absolutePath());
  for (const auto& directory : game->secondaryDataDirectories().toStdMap()) {
    addDataOrigin(directory.first, directory.second.absolutePath());
  }

  // non-steal mods participate in the Rust scan; steal-file mods (unmanaged
  // DLC/CC) are applied afterwards by stealModFilesIntoStructure
  for (const auto& e : m_Mods) {
    if (e.stealFiles.length() > 0) {
      continue;
    }
    ManifestOrigin o;
    o.nameUtf8 = e.modName.toUtf8().toStdString();
    o.name     = e.modName.toStdWString();
    o.path     = QDir::toNativeSeparators(e.absolutePath).toStdWString();
    o.manifestPath = resolveRealPath(o.path);
    if (o.manifestPath != o.path) {
      ++resolvedPaths;
    }
    o.priority = e.priority + 1;
    origins.push_back(std::move(o));
  }

  // manifest (UTF-8 TSV): priority, name, path
  QByteArray manifest;
  manifest.reserve(static_cast<int>(origins.size() * 128 + 64));
  for (const auto& o : origins) {
    manifest += QByteArray::number(o.priority);
    manifest += '\t';
    manifest += QByteArray::fromStdString(o.nameUtf8);
    manifest += '\t';
    manifest += QString::fromStdWString(o.manifestPath).toUtf8();
    manifest += '\n';
  }

  // use at least hardware concurrency (slightly oversubscribed, capped at 16):
  // the scan is dominated by filesystem enumeration, and on busy machines more
  // runnable workers get a larger share of the CPU
  const unsigned int hw = std::thread::hardware_concurrency();
  const unsigned int threads = std::max<unsigned int>(
      static_cast<unsigned int>(std::max<std::size_t>(1, m_threadCount)),
      std::min<unsigned int>(hw == 0 ? 4 : hw * 4 / 3, 16));
  // While MO2 is still building its UI, refresh workers must yield to the UI
  // thread: the refresh is hidden behind the splash anyway, and boosting it
  // starved the main thread (measured +320 ms on splash/window setup).
  // For user-triggered refreshes they get above-normal priority instead.
  const bool uiReady = m_Core.userInterface() != nullptr;
  if (api.setWorkerPriority != nullptr) {
    api.setWorkerPriority(uiReady ? 1 : -1);
  }
  struct PriorityGuard {
    int previous;
    bool raised;
    explicit PriorityGuard(bool raise)
        : previous(GetThreadPriority(GetCurrentThread())), raised(raise)
    {
      if (raise) {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
      }
    }
    ~PriorityGuard()
    {
      if (raised && previous != THREAD_PRIORITY_ERROR_RETURN) {
        SetThreadPriority(GetCurrentThread(), previous);
      }
    }
  } priorityGuard(uiReady);
  log::debug("rust refresher: sample path '{}', {} origins, {} paths resolved",
             QString::fromStdWString(origins.size() > 1 ? origins[1].manifestPath : std::wstring())
                 .toUtf8()
                 .toStdString(),
             origins.size(), resolvedPaths);

  // binary tree export: display paths + origin indices, nothing else
  const auto callStart = std::chrono::steady_clock::now();
  std::size_t reportLen = 0;
  unsigned char* reportRaw = api.scanBinary(manifest.constData(), threads, &reportLen);
  const auto callEnd = std::chrono::steady_clock::now();
  if (reportRaw == nullptr || reportLen < 20) {
    log::warn("rust refresher: mo2core_scan_manifest_binary failed (len {})", reportLen);
    if (reportRaw != nullptr) {
      api.freeBuffer(reportRaw, reportLen);
    }
    return false;
  }
  struct BufferGuard {
    unsigned char* p;
    std::size_t n;
    RustFreeBufferFn f;
    ~BufferGuard()
    {
      if (p != nullptr) {
        f(p, n);
      }
    }
  } reportGuard{reportRaw, reportLen, api.freeBuffer};

  // little-endian u32 accessors over the byte buffer (memcpy avoids alignment UB)
  auto rd32 = [reportRaw](std::size_t wordIndex) -> std::uint32_t {
    std::uint32_t v = 0;
    std::memcpy(&v, reportRaw + wordIndex * 4, 4);
    return v;
  };

  const std::uint32_t magic        = rd32(0);
  const std::uint32_t version      = rd32(1);
  const std::uint32_t originCount  = rd32(2);
  const std::uint32_t fileCount    = rd32(3);
  const std::uint32_t altPoolCount = rd32(4);
  constexpr std::uint32_t kMagic   = 0x4D4F3243u;
  if (magic != kMagic || version != 1 || originCount != origins.size()) {
    log::warn("rust refresher: bad binary header (magic {:x}, version {}, origins {}/{})",
              magic, version, originCount, origins.size());
    return false;
  }

  const std::size_t tableBase     = 5;
  const std::size_t poolBase      = tableBase + static_cast<std::size_t>(fileCount) * 5;
  const std::size_t blobBaseBytes = (poolBase + static_cast<std::size_t>(altPoolCount)) * 4;
  if (reportLen < blobBaseBytes) {
    log::warn("rust refresher: truncated binary report");
    return false;
  }
  const char* blob    = reinterpret_cast<const char*>(reportRaw) + blobBaseBytes;
  const std::size_t blobLen = reportLen - blobBaseBytes;

  // create the origins in manifest order
  DirectoryStats dummy;
  std::vector<OriginID> originIdsByIndex;
  std::vector<FilesOrigin*> originPtrsByIndex;
  originIdsByIndex.reserve(origins.size());
  originPtrsByIndex.reserve(origins.size());
  for (const auto& o : origins) {
    FilesOrigin& fo = m_Root->createOrigin(o.name, o.path, o.priority, dummy);
    originIdsByIndex.push_back(fo.getID());
    originPtrsByIndex.push_back(&fo);
  }
  // pre-size the file register: worker threads fill distinct slots concurrently
  m_Root->getFileRegister()->reserveFiles(fileCount);

  // Build the tree in parallel: files are sharded by the FNV hash of their
  // parent directory path. Each directory (and its locked maps) is therefore
  // owned by exactly one worker, while large top-level trees such as "meshes/"
  // or "textures/" are spread across workers instead of overloading one.
  const std::size_t treeThreads =
      std::min<std::size_t>(std::max<std::size_t>(1, threads), 16);
  const std::size_t shardCount = (fileCount > 4096 && treeThreads > 1) ? treeThreads : 1;
  std::vector<RustParseStats> shardStats(shardCount);

  // Partition the record indices once on this thread (cheap: one decode/hash
  // per record) so workers don't each have to scan and hash the whole table.
  std::vector<std::vector<std::uint32_t>> shardIndices(shardCount);
  if (shardCount > 1) {
    for (std::uint32_t i = 0; i < fileCount; ++i) {
      const std::size_t rec = tableBase + static_cast<std::size_t>(i) * 5;
      const std::uint32_t dispOff = rd32(rec);
      const std::uint32_t dispLen = rd32(rec + 1);
      if (dispLen == 0 || static_cast<std::size_t>(dispOff) + dispLen > blobLen) {
        shardIndices[0].push_back(i);  // reported as a bad line by the worker
        continue;
      }
      const char* f2 = blob + dispOff;
      const char* t3 = f2 + dispLen;
      std::size_t keyLen = 0;
      for (const char* q = t3; q != f2;) {
        --q;
        if (*q == '/') {
          keyLen = static_cast<std::size_t>(q - f2);
          break;
        }
      }
      std::uint64_t h = 1469598103934665603ull;
      for (std::size_t k = 0; k < keyLen; ++k) {
        h ^= static_cast<unsigned char>(f2[k]);
        h *= 1099511628211ull;
      }
      shardIndices[static_cast<std::size_t>(h) % shardCount].push_back(i);
    }
  } else {
    shardIndices[0].reserve(fileCount);
    for (std::uint32_t i = 0; i < fileCount; ++i) {
      shardIndices[0].push_back(i);
    }
  }

  auto buildShard = [&](std::size_t shardId) {
    RustParseStats& localStats = shardStats[shardId];
    DirectoryStats dirStats;
    std::unordered_map<std::string_view, DirectoryEntry*> dirCache;
    dirCache.reserve(1024);
    dirCache.max_load_factor(0.7f);
    std::vector<FilesOrigin*> heapOrigins;
    for (std::uint32_t i : shardIndices[shardId]) {
      const std::size_t rec = tableBase + static_cast<std::size_t>(i) * 5;
      const std::uint32_t dispOff  = rd32(rec);
      const std::uint32_t dispLen  = rd32(rec + 1);
      const std::uint32_t primary  = rd32(rec + 2);
      const std::uint32_t altCount = rd32(rec + 3);
      const std::uint32_t altStart = rd32(rec + 4);
      if (static_cast<std::size_t>(dispOff) + dispLen > blobLen || dispLen == 0 ||
          primary >= originCount ||
          static_cast<std::size_t>(altStart) + altCount > altPoolCount) {
        ++localStats.badLines;
        continue;
      }
      const char* f2 = blob + dispOff;
      const char* t3 = f2 + dispLen;
      const char* slashPtr = nullptr;
      for (const char* q = t3; q != f2;) {
        --q;
        if (*q == '/') {
          slashPtr = q;
          break;
        }
      }

      constexpr std::size_t kInlineOrigins = 32;
      FilesOrigin* inlineOrigins[kInlineOrigins];
      FilesOrigin** originArr = inlineOrigins;
      const std::size_t originCnt = static_cast<std::size_t>(altCount) + 1;
      if (originCnt > kInlineOrigins) {
        heapOrigins.resize(originCnt);
        originArr = heapOrigins.data();
      }
      for (std::uint32_t k = 0; k < altCount; ++k) {
        originArr[k] = originPtrsByIndex[rd32(poolBase + altStart + k)];
      }
      originArr[altCount] = originPtrsByIndex[primary];

      if (slashPtr == nullptr) {
        m_Root->addFileFromRust(utf8ToWString(f2, static_cast<std::size_t>(t3 - f2)),
                                originArr, originCnt, FILETIME{}, dirStats);
      } else {
        const std::string_view dirView(f2, static_cast<std::size_t>(slashPtr - f2));
        DirectoryEntry* parent = nullptr;
        auto it = dirCache.find(dirView);
        if (it != dirCache.end()) {
          parent = it->second;
        } else {
          std::wstring dirW = utf8ToWString(f2, dirView.size());
          parent = m_Root->subDirectoryFromRust(dirW, dirStats, originArr[0]->getID());
          dirCache.emplace(dirView, parent);
        }
        const char* namePtr = slashPtr + 1;
        parent->addFileFromRust(
            utf8ToWString(namePtr, static_cast<std::size_t>(t3 - namePtr)), originArr,
            originCnt, FILETIME{}, dirStats);
      }
      ++localStats.files;
    }
  };

  RustParseStats stats;
  if (shardCount == 1) {
    buildShard(0);
    stats = shardStats[0];
  } else {
    std::vector<std::thread> pool;
    pool.reserve(shardCount);
    for (std::size_t t = 0; t < shardCount; ++t) {
      pool.emplace_back([&buildShard, t]() { buildShard(t); });
    }
    for (auto& th : pool) {
      th.join();
    }
    for (const auto& st : shardStats) {
      stats.files += st.files;
      stats.badLines += st.badLines;
    }
  }
  const auto loopEnd = std::chrono::steady_clock::now();
  // one pass over the built tree: rebuild m_Origins and register all files
  // with their origins in bulk (instead of per-file locks / propagateOrigin)
  m_Root->finishRustTree(origins.size());
  const auto treeEnd = std::chrono::steady_clock::now();
  {
    auto msd = [](auto a, auto b) {
      return std::chrono::duration<double, std::milli>(b - a).count();
    };
    log::debug("rust refresher tree detail: lines {:.1f} ms, rebuild origins {:.1f} ms",
               msd(callEnd, loopEnd), msd(loopEnd, treeEnd));
  }

  // unmanaged DLC/CC "stolen" files, same as the original refresher
  for (const auto& e : m_Mods) {
    if (e.stealFiles.length() > 0) {
      stealModFilesIntoStructure(m_Root.get(), e.modName, e.priority + 1,
                                 e.absolutePath, e.stealFiles);
    }
  }

  // BSA parsing stays on the original C++ path (bsatk)
  if (Settings::instance().archiveParsing()) {
    QStringList loadOrder;
    auto gamePlugins = m_Core.gameFeatures().gameFeature<GamePlugins>();
    if (gamePlugins) {
      loadOrder = gamePlugins->getLoadOrder();
    }
    std::vector<std::wstring> lo;
    lo.reserve(static_cast<std::size_t>(loadOrder.size()));
    for (const auto& s : loadOrder) {
      lo.push_back(s.toStdWString());
    }
    std::set<std::wstring> enabledArchives;
    for (const auto& a : m_EnabledArchives) {
      enabledArchives.insert(a.toStdWString());
    }

    std::vector<const EntryInfo*> jobs;
    for (const auto& e : m_Mods) {
      if (e.stealFiles.length() == 0 && e.archives.length() > 0) {
        jobs.push_back(&e);
      }
    }
    const std::size_t nThreads = std::min<std::size_t>(
        std::max<std::size_t>(1, m_threadCount), std::max<std::size_t>(1, jobs.size()));
    std::atomic<std::size_t> next{0};
    auto runJob = [&]() {
      for (;;) {
        const std::size_t i = next.fetch_add(1);
        if (i >= jobs.size()) {
          break;
        }
        const auto& e = *jobs[i];
        std::vector<std::wstring> archivesW;
        archivesW.reserve(static_cast<std::size_t>(e.archives.size()));
        for (const auto& a : e.archives) {
          archivesW.push_back(a.toStdWString());
        }
        DirectoryStats bsaStats;
        m_Root->addFromAllBSAs(e.modName.toStdWString(),
                               QDir::toNativeSeparators(e.absolutePath).toStdWString(),
                               e.priority + 1, archivesW, enabledArchives, lo, bsaStats);
      }
    };
    if (nThreads <= 1) {
      runJob();
    } else {
      std::vector<std::thread> pool;
      pool.reserve(nThreads);
      for (std::size_t t = 0; t < nThreads; ++t) {
        pool.emplace_back(runJob);
      }
      for (auto& th : pool) {
        th.join();
      }
    }
  }
  // BSA / steal insertions happened after the Rust-set origin lists, so run
  // the same final normalisation as the original flow (loose files always
  // outrank archives; archives are ordered by load order)
  m_Root->getFileRegister()->sortMarkedOrigins();

  const auto allEnd = std::chrono::steady_clock::now();

  auto ms = [](auto a, auto b) {
    return std::chrono::duration<double, std::milli>(b - a).count();
  };
  log::info("rust refresher: {} files from {} origins in {:.1f} ms "
            "(scan {:.1f} ms, tree {:.1f} ms, steal+bsa {:.1f} ms), {} bad lines, {} threads, {}",
            stats.files, origins.size(), ms(callStart, allEnd), ms(callStart, callEnd),
            ms(callEnd, treeEnd), ms(treeEnd, allEnd), stats.badLines, threads,
            api.version);

  if (stats.files == 0) {
    log::warn("rust refresher: empty tree, falling back to the C++ implementation");
    return false;
  }

  if (progress != nullptr) {
    progress->start(m_Mods.size());
    for (std::size_t i = 0; i < m_Mods.size(); ++i) {
      progress->addDone();
    }
  }
  return true;
}

void DirectoryRefresher::refresh()
{
  SetThisThreadName("DirectoryRefresher");
  TimeThis tt("DirectoryRefresher::refresh()");
  auto* p = new DirectoryRefreshProgress(this);

  {
    QMutexLocker locker(&m_RefreshLock);

    m_Root.reset(new DirectoryEntry(L"data", nullptr, 0));

    IPluginGame* game = qApp->property("managed_game").value<IPluginGame*>();

    std::wstring dataDirectory =
        QDir::toNativeSeparators(game->dataDirectory().absolutePath()).toStdWString();

    std::sort(m_Mods.begin(), m_Mods.end(), [](auto lhs, auto rhs) {
      return lhs.priority < rhs.priority;
    });

    // Prefer the Rust refresher backend (mo2core.dll next to the executable);
    // it builds the same DirectoryEntry tree much faster. Falls back to the
    // original C++ walker if the DLL is missing or the scan fails.
    bool refreshedWithRust = false;
    if (rustRefresherEnabled() && rustCoreApi().available()) {
      refreshedWithRust = refreshLooseFilesWithRust(p);
      if (!refreshedWithRust) {
        log::warn("rust refresher gave up, falling back to the C++ refresher");
        m_Root.reset(new DirectoryEntry(L"data", nullptr, 0));
      }
    }

    if (!refreshedWithRust) {
      {
        DirectoryStats dummy;
        m_Root->addFromOrigin(L"data", dataDirectory, 0, dummy);
      }

      for (auto directory : game->secondaryDataDirectories().toStdMap()) {
        DirectoryStats dummy;
        m_Root->addFromOrigin(
            directory.first.toStdWString(),
            QDir::toNativeSeparators(directory.second.absolutePath()).toStdWString(), 0,
            dummy);
      }

      addMultipleModsFilesToStructure(m_Root.get(), m_Mods, p);

      m_Root->getFileRegister()->sortOrigins();

      cleanStructure(m_Root.get());
    }

    if (qEnvironmentVariableIsSet("MO2_REFRESH_DUMP")) {
      const QString dumpPath =
          QString::fromUtf8(qgetenv("MO2_REFRESH_DUMP"));
      if (!dumpPath.isEmpty()) {
        m_Root->dump(dumpPath.toStdWString());
        log::info("refresher dumped tree to {}", dumpPath.toStdString());
      }
    }
    m_lastFileCount = m_Root->getFileRegister()->highestCount();
    log::debug("refresher saw {} files", m_lastFileCount);
  }

  p->finish();

  emit progress(p);
  emit refreshed();
}
