/*
Userspace Virtual Filesystem

Copyright (C) 2015 Sebastian Herbord. All rights reserved.

This file is part of usvfs.

usvfs is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

usvfs is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with usvfs. If not, see <http://www.gnu.org/licenses/>.
*/
#include "usvfs.h"
#include "usvfs_version.h"
#include "hookmanager.h"
#include "usvfsparametersprivate.h"
#include "redirectiontree.h"
#include "loghelpers.h"
#include <shmlogger.h>
#include <winapi.h>
#include <ttrampolinepool.h>
#include <stringcast.h>
#include <inject.h>
#include <spdlog/sinks/stdout_sinks.h>
#include <spdlog/sinks/null_sink.h>

// note that there's a mix of boost and std filesystem stuff in this file and
// that they're not completely compatible
#include <filesystem>
#include <chrono>
#include <cstdlib>
#include <atomic>
#include <thread>

namespace bfs = boost::filesystem;
namespace ush = usvfs::shared;
namespace bip = boost::interprocess;
namespace ba  = boost::algorithm;

using usvfs::log::ConvertLogLevel;

usvfs::HookManager *manager = nullptr;
usvfs::HookContext *context = nullptr;
HMODULE dllModule = nullptr;
PVOID exceptionHandler = nullptr;
CrashDumpsType usvfs_dump_type = CrashDumpsType::None;
std::wstring usvfs_dump_path;

typedef std::codecvt_utf8_utf16<wchar_t> u8u16_convert;

// this is called for every single file, so it's a bit long winded, but it's
// as fast as it gets, probably
//
template <std::size_t LongestExtension, std::size_t ExtensionsCount>
bool extensionMatchesCI(
  std::string_view name,
  const std::array<std::string_view, ExtensionsCount>& extensionsLC,
  const std::array<std::string_view, ExtensionsCount>& extensionsUC)
{
  constexpr std::size_t longestExtensionWithDot = LongestExtension + 1;

  // quick check
  if (name.size() < longestExtensionWithDot) {
    return false;
  }

  // for each extension
  for (std::size_t i=0; i<ExtensionsCount; ++i) {
    const std::size_t extensionLength = extensionsLC[i].size();
    const std::size_t extensionLengthWithDot = extensionLength + 1;

    // check size
    if (name.size() < extensionLengthWithDot) {
      continue;
    }

    // check dot
    if (name[name.size() - extensionLengthWithDot] != '.') {
      continue;
    }

    // starts at one past the dot
    const auto* p = name.data() + name.size() - extensionLength;

    // set to false as soon as a character doesn't match
    bool found = true;

    // for each character in extension
    for (std::size_t c=0; c<extensionLength; ++c) {
      // checking both lowercase and uppercase
      if (*p != extensionsLC[i][c] && *p != extensionsUC[i][c]) {
        // neither
        found = false;
        break;
      }

      // matches, check next
      ++p;
    }

    if (found) {
      return true;
    }
  }

  return false;
}

bool shouldAddToInverseTree(std::string_view name)
{
  static std::array<std::string_view, 3> extensionsLC{"exe", "dll"};
  static std::array<std::string_view, 3> extensionsUC{"EXE", "DLL"};

  // must be changed if any extension longer than 3 letters is added
  constexpr std::size_t longestExtension = 3;

  return extensionMatchesCI<longestExtension>(name, extensionsLC, extensionsUC);
}

//
// Logging
//

void InitLoggingInternal(bool toConsole, bool connectExistingSHM)
{
  try {
    if (!toConsole && !SHMLogger::isInstantiated()) {
      if (connectExistingSHM) {
        SHMLogger::open("usvfs");
      } else {
        SHMLogger::create("usvfs");
      }
    }

    // a temporary logger was created in DllMain
    spdlog::drop("usvfs");
    #pragma message("need a customized name for the shm")
    auto logger = spdlog::get("usvfs");
    if (logger.get() == nullptr) {
      logger = toConsole ? spdlog::create<spdlog::sinks::stdout_sink_mt>("usvfs")
                         : spdlog::create<usvfs::sinks::shm_sink>("usvfs", "usvfs");
      logger->set_pattern("%H:%M:%S.%e [%L] %v");
    }
    logger->set_level(spdlog::level::debug);

    spdlog::drop("hooks");
    logger = spdlog::get("hooks");
    if (logger.get() == nullptr) {
      logger = toConsole ? spdlog::create<spdlog::sinks::stdout_sink_mt>("hooks")
                         : spdlog::create<usvfs::sinks::shm_sink>("hooks", "usvfs");
      logger->set_pattern("%H:%M:%S.%e <%P:%t> [%L] %v");
    }
    logger->set_level(spdlog::level::debug);
  } catch (const std::exception&) {
    // TODO should really report this
    //OutputDebugStringA((boost::format("init exception: %1%\n") % e.what()).str().c_str());
    if (spdlog::get("usvfs").get() == nullptr) {
      spdlog::create<spdlog::sinks::null_sink_mt>("usvfs");
    }
    if (spdlog::get("hooks").get() == nullptr) {
      spdlog::create<spdlog::sinks::null_sink_mt>("hooks");
    }
  }

  spdlog::get("usvfs")->info("usvfs dll {} initialized in process {}", USVFS_VERSION_STRING, GetCurrentProcessId());
}


void WINAPI usvfsInitLogging(bool toConsole)
{
  InitLoggingInternal(toConsole, false);
}

extern "C" DLLEXPORT bool WINAPI usvfsGetLogMessages(
  LPSTR buffer, size_t size, bool blocking)
{
  buffer[0] = '\0';
  try {
    if (blocking) {
      SHMLogger::instance().get(buffer, size);
      return true;
    } else {
      return SHMLogger::instance().tryGet(buffer, size);
    }
  } catch (const std::exception &e) {
    _snprintf_s(buffer, size, _TRUNCATE, "Failed to retrieve log messages: %s",
               e.what());
    return false;
  }
}

void SetLogLevel(LogLevel level)
{
  spdlog::get("usvfs")->set_level(ConvertLogLevel(level));
  spdlog::get("hooks")->set_level(ConvertLogLevel(level));
}

void WINAPI usvfsUpdateParameters(usvfsParameters* p)
{
  spdlog::get("usvfs")->info(
    "updating parameters:\n"
    " . debugMode: {}\n"
    " . log level: {}\n"
    " . dump type: {}\n"
    " . dump path: {}\n"
    " . delay process: {}ms",
    p->debugMode, usvfsLogLevelToString(p->logLevel),
    usvfsCrashDumpTypeToString(p->crashDumpsType), p->crashDumpsPath,
    p->delayProcessMs);

  // update actual values used:
  usvfs_dump_type = p->crashDumpsType;
  usvfs_dump_path = ush::string_cast<std::wstring>(
    p->crashDumpsPath, ush::CodePage::UTF8);
  SetLogLevel(p->logLevel);

  // update parameters in context so spawned process will inherit changes:
  context->setDebugParameters(
    p->logLevel, p->crashDumpsType, p->crashDumpsPath,
    std::chrono::milliseconds(p->delayProcessMs));
}


//
// Structured Exception handling
//

std::wstring generate_minidump_name(const wchar_t* dumpPath)
{
  DWORD pid = GetCurrentProcessId();
  wchar_t pname[100];
  if (GetModuleBaseName(GetCurrentProcess(), NULL, pname, _countof(pname)) == 0)
    return std::wstring();

  // find an available name:
  wchar_t dmpFile[MAX_PATH];
  int count = 0;
  _snwprintf_s(dmpFile, _TRUNCATE, L"%s\\%s-%lu.dmp", dumpPath, pname, pid);
  while (winapi::ex::wide::fileExists(dmpFile)) {
    if (++count > 99)
      return std::wstring();
    _snwprintf_s(dmpFile, _TRUNCATE, L"%s\\%s-%lu_%02d.dmp", dumpPath, pname, pid, count);
  }
  return dmpFile;
}

int createMiniDumpImpl(PEXCEPTION_POINTERS exceptionPtrs, CrashDumpsType type, const wchar_t* dumpPath, HMODULE dbgDLL)
{
  typedef BOOL (WINAPI *FuncMiniDumpWriteDump)(HANDLE process, DWORD pid, HANDLE file, MINIDUMP_TYPE dumpType,
                                               const PMINIDUMP_EXCEPTION_INFORMATION exceptionParam,
                                               const PMINIDUMP_USER_STREAM_INFORMATION userStreamParam,
                                               const PMINIDUMP_CALLBACK_INFORMATION callbackParam);

  // notice we avoid logging here on purpose because this is called from the VEHandler
  // and the logger can crash it in extreme cases.
  // additionally it is also called for MO crashes which use it's own logging.
  winapi::ex::wide::createPath(dumpPath);

  auto dmpName = generate_minidump_name(dumpPath);
  if (dmpName.empty())
    return 4;

  FuncMiniDumpWriteDump funcDump = reinterpret_cast<FuncMiniDumpWriteDump>(GetProcAddress(dbgDLL, "MiniDumpWriteDump"));
  if (!funcDump)
    return 5;

  HANDLE dumpFile = winapi::wide::createFile(dmpName).createAlways().access(GENERIC_WRITE).share(FILE_SHARE_WRITE)();
  if (dumpFile != INVALID_HANDLE_VALUE) {
    DWORD dumpType = MiniDumpNormal | MiniDumpWithHandleData | MiniDumpWithUnloadedModules | MiniDumpWithProcessThreadData;
    if (type == CrashDumpsType::Data)
      dumpType |= MiniDumpWithDataSegs;
    if (type == CrashDumpsType::Full)
      dumpType |= MiniDumpWithFullMemory;

    _MINIDUMP_EXCEPTION_INFORMATION exceptionInfo;
    exceptionInfo.ThreadId = GetCurrentThreadId();
    exceptionInfo.ExceptionPointers = exceptionPtrs;
    exceptionInfo.ClientPointers = FALSE;

    BOOL success =
      funcDump(GetCurrentProcess(), GetCurrentProcessId(), dumpFile, static_cast<MINIDUMP_TYPE>(dumpType), &exceptionInfo, nullptr, nullptr);

    CloseHandle(dumpFile);

    return success ? 0 : 7;
  }
  else
    return 6;
}

int WINAPI usvfsCreateMiniDump(PEXCEPTION_POINTERS exceptionPtrs, CrashDumpsType type, const wchar_t* dumpPath)
{
  if (type == CrashDumpsType::None)
    return 0;

  int res = 1;
  if (HMODULE dbgDLL = LoadLibraryW(L"dbghelp.dll"))
  {
    try {
      res = createMiniDumpImpl(exceptionPtrs, type, dumpPath, dbgDLL);
    }
    catch (...) {
      res = 2;
    }
    FreeLibrary(dbgDLL);
  }
  return res;
}

static bool exceptionInUSVFS(PEXCEPTION_POINTERS exceptionPtrs) {
  if (!dllModule) // shouldn't happen, check just in case
    return true;  // create dump to better understand how this could happen

  std::pair<uintptr_t, uintptr_t> range = winapi::ex::getSectionRange(dllModule);

  uintptr_t exceptionAddress =
    reinterpret_cast<uintptr_t>(exceptionPtrs->ExceptionRecord->ExceptionAddress);

  return range.first <= exceptionAddress && exceptionAddress < range.second;
}

LONG WINAPI VEHandler(PEXCEPTION_POINTERS exceptionPtrs)
{
  // NOTICE: don't use logger in VEHandler as it can cause another fault causing VEHandler
  // to be called again and so on.

  if (   (exceptionPtrs->ExceptionRecord->ExceptionCode  < 0x80000000)      // non-critical
      || (exceptionPtrs->ExceptionRecord->ExceptionCode == 0xe06d7363)) {   // cpp exception
    // don't report non-critical exceptions
    return EXCEPTION_CONTINUE_SEARCH;
  }
  /*
  if (((exceptionPtrs->ExceptionRecord->ExceptionFlags & EXCEPTION_NONCONTINUABLE) != 0) ||
      (exceptionPtrs->ExceptionRecord->ExceptionCode == 0xe06d7363)) {
    // don't want to break on non-critical exceptions. 0xe06d7363 indicates a C++ exception. why are those marked non-continuable?
    return EXCEPTION_CONTINUE_SEARCH;
  }
  */

  // VEHandler is called on "first-chance" exceptions which might be caught and handled.
  // Ideally we would like to use an UnhandledExceptionFilter but that fails to catch crashes
  // inside our hooks at least on x64, which is the main reason why want a crash collection
  // from usvfs.
  // As a workaround/compromise we catch vectored exception but only ones that originate
  // directly within the usvfs code:
  if (!exceptionInUSVFS(exceptionPtrs))
    return EXCEPTION_CONTINUE_SEARCH;

  // disable our hooking mechanism to increase chances the dump writing won't crash
  HookLib::TrampolinePool& trampPool = HookLib::TrampolinePool::instance();
  if (&trampPool) { // need to test this in case of crash before TrampolinePool initialized
    trampPool.forceUnlockBarrier();
    trampPool.setBlock(true);
  }

  usvfsCreateMiniDump(exceptionPtrs, usvfs_dump_type, usvfs_dump_path.c_str());

  return EXCEPTION_CONTINUE_SEARCH;
}

//
// Exported functions
//

void __cdecl InitHooks(LPVOID parameters, size_t)
{
  InitLoggingInternal(false, true);

  const usvfsParameters* params = reinterpret_cast<usvfsParameters*>(parameters);
  usvfs_dump_type = params->crashDumpsType;
  usvfs_dump_path = ush::string_cast<std::wstring>(params->crashDumpsPath, ush::CodePage::UTF8);

  if (params->delayProcessMs > 0) {
    ::Sleep(static_cast<unsigned long>(params->delayProcessMs));
  }

  SetLogLevel(params->logLevel);

  if (exceptionHandler == nullptr) {
    if (usvfs_dump_type != CrashDumpsType::None)
      exceptionHandler = ::AddVectoredExceptionHandler(0, VEHandler);
  } else {
    spdlog::get("usvfs")->info("vectored exception handler already active");
    // how did this happen??
  }

  spdlog::get("usvfs")
      ->info("inithooks called {0} in process {1}:{2} (log level {3}, dump type {4}, dump path {5})",
              params->instanceName,
              winapi::ansi::getModuleFileName(nullptr),
              ::GetCurrentProcessId(),
              static_cast<int>(params->logLevel),
              static_cast<int>(params->crashDumpsType),
              params->crashDumpsPath);

  try {
    manager = new usvfs::HookManager(*params, dllModule);

    auto context = manager->context();
    auto exePath = boost::dll::program_location();
    auto libraries = context->librariesToForceLoad(exePath.filename().c_str());
    for (auto library : libraries) {
      if (std::filesystem::exists(library)) {
        const auto ret = LoadLibraryExW(library.c_str(), NULL, 0);
        if (ret) {
          spdlog::get("usvfs")
            ->info("inithooks succeeded to force load {0}", ush::string_cast<std::string>(library).c_str());
        } else {
          spdlog::get("usvfs")
            ->critical("inithooks failed to force load {0}", ush::string_cast<std::string>(library).c_str());
        }
      }
    }

    spdlog::get("usvfs")
      ->info("inithooks in process {0} successful", ::GetCurrentProcessId());

  } catch (const std::exception &e) {
    spdlog::get("usvfs")->debug("failed to initialise hooks: {0}", e.what());
  }
}


void WINAPI usvfsGetCurrentVFSName(char *buffer, size_t size)
{
  ush::strncpy_sz(buffer, context->callParameters().currentSHMName, size);
}


BOOL WINAPI usvfsCreateVFS(const usvfsParameters* p)
{
  usvfs::HookContext::remove(p->instanceName);
  return usvfsConnectVFS(p);
}


BOOL WINAPI usvfsConnectVFS(const usvfsParameters* params)
{
  if (spdlog::get("usvfs").get() == nullptr) {
    // create temporary logger so we don't get null-pointer exceptions
    spdlog::create<spdlog::sinks::null_sink_mt>("usvfs");
  }

  try {
    usvfsDisconnectVFS();
    context = new usvfs::HookContext(*params, dllModule);

    return TRUE;
  } catch (const std::exception &e) {
    spdlog::get("usvfs")->debug("failed to connect to vfs: {}", e.what());
    return FALSE;
  }
}


void WINAPI usvfsDisconnectVFS()
{
  if (spdlog::get("usvfs").get() == nullptr) {
    // create temporary logger so we don't get null-pointer exceptions
    spdlog::create<spdlog::sinks::null_sink_mt>("usvfs");
  }

  spdlog::get("usvfs")->debug("remove from process {}", GetCurrentProcessId());

  if (manager != nullptr) {
    delete manager;
    manager = nullptr;
  }

  if (context != nullptr) {
    delete context;
    context = nullptr;
    spdlog::get("usvfs")->debug("vfs unloaded");
  }
}


bool processStillActive(DWORD pid)
{
  HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);

  if (proc == nullptr) {
    return false;
  }

  ON_BLOCK_EXIT([&]() {
	  if (proc != INVALID_HANDLE_VALUE)
		  ::CloseHandle(proc);
  });

  DWORD exitCode;
  if (!GetExitCodeProcess(proc, &exitCode)) {
    spdlog::get("usvfs")->warn("failed to query exit code on process {}: {}",
                               pid, ::GetLastError());
    return false;
  } else {
    return exitCode == STILL_ACTIVE;
  }
}


BOOL WINAPI usvfsGetVFSProcessList(size_t *count, LPDWORD processIDs)
{
  if (count == nullptr) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  if (context == nullptr) {
    *count = 0;
  } else {
    std::vector<DWORD> pids = context->registeredProcesses();
    size_t realCount = 0;
    for (DWORD pid : pids) {
      if (processStillActive(pid)) {
        if ((realCount < *count) && (processIDs != nullptr)) {
          processIDs[realCount] = pid;
        }

        ++realCount;
      } // else the process has already ended
    }
    *count = realCount;
  }
  return TRUE;
}

BOOL WINAPI usvfsGetVFSProcessList2(size_t* count, DWORD** buffer)
{
  if (!count || !buffer) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  *count = 0;
  *buffer = nullptr;

  std::vector<DWORD> pids = context->registeredProcesses();
  auto last = std::remove_if(pids.begin(), pids.end(), [](DWORD id) {
    return !processStillActive(id);
  });

  pids.erase(last, pids.end());

  if (pids.empty()) {
    return TRUE;
  }

  *count = pids.size();
  *buffer = static_cast<DWORD*>(std::calloc(pids.size(), sizeof(DWORD)));

  std::copy(pids.begin(), pids.end(), *buffer);

  return TRUE;
}

void WINAPI usvfsClearVirtualMappings()
{
  context->redirectionTable().bumpGeneration();
  context->redirectionTable()->clear();
  context->inverseTable()->clear();
}

/// ensure the specified path exists. If a physical path of the same name
/// exists, it is inserted into the virtual directory as an empty reference. If
/// the path doesn't exist virtually and can't be cloned from a physical
/// directory, this returns false
/// \todo if this fails (i.e. not all intermediate directories exists) any
/// intermediate directories already created aren't removed
bool assertPathExists(usvfs::RedirectionTreeContainer &table, LPCWSTR path)
{
  bfs::path p(path);
  p = p.parent_path();

  usvfs::RedirectionTree::NodeT *current = table.get();

  for (auto iter = p.begin(); iter != p.end();
       iter = ush::nextIter(iter, p.end())) {
    if (current->exists(iter->string().c_str())) {
      // subdirectory exists virtually, all good
      usvfs::RedirectionTree::NodePtrT found
          = current->node(iter->string().c_str());
      current = found.get().get();
    } else {
      // targetPath is relative to the last rerouted "real" path. This means
      // that if virtual c:/foo maps to real c:/windows then creating virtual
      // c:/foo/bar will map to real c:/windows/bar
      bfs::path targetPath
          = current->data().linkTarget.size() > 0
                ? bfs::path(current->data().linkTarget.c_str()) / *iter
                : *iter / "\\";

      // is_directory returns false for symlinks and reparse points,
      // which causes this function to fail if the target path contains
      // either of those. paths containing reparse points is a common
      // scenario when running under Wine, so check for those explicitly.
      // this check could have a false positive if the path contains a
      // symlink to a file, but such a scenario is extremely unlikely.
      if (is_directory(targetPath) || is_symlink(targetPath) ||
	  status(targetPath).type() == bfs::file_type::reparse_file) {
        usvfs::RedirectionTree::NodePtrT newNode = table.addDirectory(
            current->path() / *iter, targetPath.string().c_str(),
            ush::FLAG_DUMMY, false);
        current = newNode.get().get();
      } else {
        spdlog::get("usvfs")->info("{} doesn't exist", targetPath.c_str());
        return false;
      }
    }
  }

  return true;
}

static bool fileNameInSkipSuffixes(const std::string& fileNameUtf8,
                                   const std::vector<std::string>& skipFileSuffixes)
{
  for (const auto& skipFileSuffix : skipFileSuffixes) {
    if (boost::algorithm::iends_with(fileNameUtf8, skipFileSuffix)) {
      spdlog::get("usvfs")->debug(
          "file '{}' should be skipped, matches file suffix '{}'", fileNameUtf8,
          skipFileSuffix);
      return true;
    }
  }
  return false;
}

static bool fileNameInSkipDirectories(const std::string& directoryNameUtf8,
                                      const std::vector<std::string>& skipDirectories)
{
  for (const auto& skipDir : skipDirectories) {
    if (boost::algorithm::iequals(directoryNameUtf8, skipDir)) {
      spdlog::get("usvfs")->debug("directory '{}' should be skipped",
                                  directoryNameUtf8);
      return true;
    }
  }
  return false;
}

BOOL WINAPI usvfsVirtualLinkFile(LPCWSTR source, LPCWSTR destination,
                            unsigned int flags)
{
  // TODO difference between winapi and ntdll api regarding system32 vs syswow64
  // (and other windows links?)
  try {
    if (!assertPathExists(context->redirectionTable(), destination)) {
      SetLastError(ERROR_PATH_NOT_FOUND);
      return FALSE;
    }

    const auto skipFileSuffixes = context->skipFileSuffixes();

    std::string sourceU8 = ush::string_cast<std::string>(source, ush::CodePage::UTF8);

    // Check if the file should be skipped
    if (fileNameInSkipSuffixes(sourceU8, skipFileSuffixes)) {
      // return false when we want to fail when the file is skipped
      return (flags & LINKFLAG_FAILIFSKIPPED) ? FALSE : TRUE;
    }

    auto res = context->redirectionTable().addFile(
        bfs::path(destination), usvfs::RedirectionDataLocal(sourceU8),
        !(flags & LINKFLAG_FAILIFEXISTS));

    if (shouldAddToInverseTree(sourceU8)) {
      std::string destinationU8
          = ush::string_cast<std::string>(destination, ush::CodePage::UTF8);

      context->inverseTable().addFile(
          bfs::path(source), usvfs::RedirectionDataLocal(destinationU8), true);
    }

    context->updateParameters();

    if (res.get() == nullptr) {
      // the tree structure currently doesn't provide useful error codes but
      // this is currently the only reason
      // we would return a nullptr.
      SetLastError(ERROR_FILE_EXISTS);
      return FALSE;
    } else {
      return TRUE;
    }
  } catch (const std::exception &e) {
    spdlog::get("usvfs")->error("failed to copy file {}", e.what());
    // TODO: no clue what's wrong
    SetLastError(ERROR_INVALID_DATA);
    return FALSE;
  }
}

/**
 * @brief extract the flags relevant to redirection
 */
static usvfs::shared::TreeFlags convertRedirectionFlags(unsigned int flags)
{
  usvfs::shared::TreeFlags result = 0;
  if (flags & LINKFLAG_CREATETARGET) {
    result |= usvfs::shared::FLAG_CREATETARGET;
  }
  return result;
}

static std::string utf16ToUtf8(LPCWSTR s, size_t len)
{
  bool ascii = true;
  for (size_t i = 0; i < len; ++i) {
    if (s[i] >= 128) {
      ascii = false;
      break;
    }
  }
  if (ascii) {
    std::string out(len, '\0');
    for (size_t i = 0; i < len; ++i) {
      out[i] = static_cast<char>(s[i]);
    }
    return out;
  }
  const int n = WideCharToMultiByte(CP_UTF8, 0, s, static_cast<int>(len), nullptr, 0,
                                    nullptr, nullptr);
  std::string out(static_cast<size_t>(n), '\0');
  if (n > 0) {
    WideCharToMultiByte(CP_UTF8, 0, s, static_cast<int>(len), out.data(), n, nullptr,
                        nullptr);
  }
  return out;
}

struct FastEnumContext {
  usvfs::HookContext *ctx = nullptr;
  const std::string *sourceDirU8Slash = nullptr;
  const std::string *destDirU8Slash = nullptr;
  const std::wstring *sourceDir = nullptr;
  const usvfs::RedirectionTree::NodePtrT *destNode = nullptr;
  unsigned int flags = 0;
  const std::vector<std::string> *skipDirectories = nullptr;
  const std::vector<std::string> *skipFileSuffixes = nullptr;
  std::string *filePathBuf = nullptr;

  struct ChildDir {
    std::wstring nameW;
    std::string nameU8;
  };
  std::vector<ChildDir> childDirs;
};

static void fastEnumEntry(void *rawCtx, LPCWSTR fileName, size_t nameLen,
                          ULONG attributes)
{
  auto &c = *static_cast<FastEnumContext *>(rawCtx);
  if (nameLen == 1 && fileName[0] == L'.') {
    return;
  }
  if (nameLen == 2 && fileName[0] == L'.' && fileName[1] == L'.') {
    return;
  }

  const std::string nameU8 = utf16ToUtf8(fileName, nameLen);
  if (attributes & FILE_ATTRIBUTE_DIRECTORY) {
    if (fileNameInSkipDirectories(nameU8, *c.skipDirectories)) {
      return;
    }
    c.childDirs.push_back({std::wstring(fileName, nameLen), nameU8});
  } else {
    if (fileNameInSkipSuffixes(nameU8, *c.skipFileSuffixes)) {
      return;
    }
    c.filePathBuf->assign(*c.sourceDirU8Slash);
    c.filePathBuf->append(nameU8);
    c.ctx->redirectionTable().addChildNode(
        *c.destNode, nameU8, usvfs::RedirectionDataView{c.filePathBuf->c_str()},
        static_cast<usvfs::shared::TreeFlags>(0), true);
    if (shouldAddToInverseTree(nameU8)) {
      c.ctx->inverseTable().addFile(
          bfs::path(*c.sourceDir) / nameU8,
          usvfs::RedirectionDataLocal(*c.destDirU8Slash + nameU8), true);
    }
  }
}

static BOOL linkDirectoryStaticLegacy(LPCWSTR source, LPCWSTR destination, unsigned int flags)
{
  // original path-based implementation, kept as fallback for unexpected layouts
  try {
    if ((flags & LINKFLAG_FAILIFEXISTS)
        && winapi::ex::wide::fileExists(destination)) {
      SetLastError(ERROR_FILE_EXISTS);
      return FALSE;
    }

    if (!assertPathExists(context->redirectionTable(), destination)) {
      SetLastError(ERROR_PATH_NOT_FOUND);
      return FALSE;
    }

    std::string sourceU8
        = ush::string_cast<std::string>(source, ush::CodePage::UTF8) + "\\";

    context->redirectionTable().addDirectory(
          destination, usvfs::RedirectionDataLocal(sourceU8),
          usvfs::shared::FLAG_DIRECTORY | convertRedirectionFlags(flags),
          (flags & LINKFLAG_CREATETARGET) != 0);

    const auto skipDirectories  = context->skipDirectories();
    const auto skipFileSuffixes = context->skipFileSuffixes();

    if ((flags & LINKFLAG_RECURSIVE) != 0) {
      std::wstring sourceP(source);
      std::wstring sourceW      = sourceP + L"\\";
      std::wstring destinationW = std::wstring(destination) + L"\\";
      if (sourceP.length() >= MAX_PATH && !ush::startswith(sourceP.c_str(), LR"(\\?\)"))
        sourceP = LR"(\\?\)" + sourceP;

      for (winapi::ex::wide::FileResult file :
           winapi::ex::wide::quickFindFiles(sourceP.c_str(), L"*")) {
        if (file.attributes & FILE_ATTRIBUTE_DIRECTORY) {
          if ((file.fileName != L".") && (file.fileName != L"..")) {

            const auto nameU8 = ush::string_cast<std::string>(file.fileName.c_str(),
                                                              ush::CodePage::UTF8);
            // Check if the directory should be skipped
            if (fileNameInSkipDirectories(nameU8, skipDirectories)) {
              // Fail if we desire to fail when a dir/file is skipped
              if (flags & LINKFLAG_FAILIFSKIPPED) {
                spdlog::get("usvfs")->debug("directory '{}' skipped, failing as defined by link flags", nameU8);
                return FALSE;
              }

              continue;
            }

            linkDirectoryStaticLegacy((sourceW + file.fileName).c_str(),
                                      (destinationW + file.fileName).c_str(), flags);
          }
        } else {
          const auto nameU8 = ush::string_cast<std::string>(file.fileName.c_str(), ush::CodePage::UTF8);

          // Check if the file should be skipped
          if (fileNameInSkipSuffixes(nameU8, skipFileSuffixes)) {
            // Fail if we desire to fail when a dir/file is skipped
            if (flags & LINKFLAG_FAILIFSKIPPED) {
              spdlog::get("usvfs")->debug("file '{}' skipped, failing as defined by link flags", nameU8);
              return FALSE;
            }

            continue;
          }

          context->redirectionTable().addFile(
              bfs::path(destination) / nameU8,
              usvfs::RedirectionDataLocal(sourceU8 + nameU8), true);

          if (shouldAddToInverseTree(nameU8)) {
            std::string destinationU8 = ush::string_cast<std::string>(
                                            destination, ush::CodePage::UTF8)
                                        + "\\";

            context->inverseTable().addFile(
                bfs::path(source) / nameU8,
                usvfs::RedirectionDataLocal(destinationU8 + nameU8), true);
          }
        }
      }
    }

    context->updateParameters();
    return TRUE;
  } catch (const std::exception &e) {
    spdlog::get("usvfs")->error("failed to copy file {}", e.what());
    SetLastError(ERROR_INVALID_DATA);
    return FALSE;
  }
}

// Fast recursive directory linker: inserts children directly under the known
// destination node instead of decomposing/walking the full destination path
// from the root for every single entry.
static void linkDirectoryChildrenFast(
    usvfs::HookContext *ctx, HANDLE sourceHandle, const std::wstring &sourceDir,
    const std::string &sourceDirU8Slash, const std::wstring &destDirW,
    const std::string &destDirU8Slash,
    const usvfs::RedirectionTree::NodePtrT &destNode, unsigned int flags,
    bool overwriteDirs, const std::vector<std::string> &skipDirectories,
    const std::vector<std::string> &skipFileSuffixes)
{
  const std::wstring sourcePrefix = sourceDir + L"\\";
  const std::wstring destPrefix = destDirW + L"\\";

  std::string filePathBuf;
  filePathBuf.reserve(sourceDirU8Slash.size() + 64);

  FastEnumContext fctx;
  fctx.ctx = ctx;
  fctx.sourceDir = &sourceDir;
  fctx.sourceDirU8Slash = &sourceDirU8Slash;
  fctx.destDirU8Slash = &destDirU8Slash;
  fctx.destNode = &destNode;
  fctx.flags = flags;
  fctx.skipDirectories = &skipDirectories;
  fctx.skipFileSuffixes = &skipFileSuffixes;
  fctx.filePathBuf = &filePathBuf;
  fctx.childDirs.reserve(8);

  winapi::ex::wide::quickForEachFileInHandle(sourceHandle, &fctx, &fastEnumEntry);

  for (const auto &child : fctx.childDirs) {
    const std::wstring childSource = sourcePrefix + child.nameW;
    const std::wstring childDestW = destPrefix + child.nameW;
    const std::string childSourceU8Slash = sourceDirU8Slash + child.nameU8 + "\\";
    const std::string childDestU8Slash = destDirU8Slash + child.nameU8 + "\\";

    auto childNode = ctx->redirectionTable().addChildNode(
        destNode, child.nameU8, usvfs::RedirectionDataLocal(childSourceU8Slash),
        static_cast<usvfs::shared::TreeFlags>(
            usvfs::shared::FLAG_DIRECTORY | convertRedirectionFlags(flags)),
        overwriteDirs);
    if (!childNode) {
      childNode = destNode.get().get()->node(child.nameU8);
    }
    if (childNode) {
      HANDLE childHandle = winapi::ex::wide::openRelativeDirectoryForEnumeration(
          sourceHandle, child.nameW.c_str(), child.nameW.size());
      if (childHandle != INVALID_HANDLE_VALUE) {
        linkDirectoryChildrenFast(ctx, childHandle, childSource, childSourceU8Slash,
                                  childDestW, childDestU8Slash, childNode, flags,
                                  overwriteDirs, skipDirectories, skipFileSuffixes);
        ::CloseHandle(childHandle);
      }
    }
  }
}
BOOL WINAPI usvfsVirtualLinkDirectoryStatic(LPCWSTR source, LPCWSTR destination, unsigned int flags)
{
  // TODO change notification not yet implemented
  try {
    if ((flags & LINKFLAG_FAILIFEXISTS)
        && winapi::ex::wide::fileExists(destination)) {
      SetLastError(ERROR_FILE_EXISTS);
      return FALSE;
    }

    if (!assertPathExists(context->redirectionTable(), destination)) {
      SetLastError(ERROR_PATH_NOT_FOUND);
      return FALSE;
    }

    const std::wstring sourceDirW(source);
    const std::wstring destDirW(destination);
    const std::string sourceDirU8 = ush::string_cast<std::string>(source, ush::CodePage::UTF8);
    const std::string sourceU8 = sourceDirU8 + "\\";
    const std::string destDirU8 = ush::string_cast<std::string>(destination, ush::CodePage::UTF8);
    const std::string destDirU8Slash = destDirU8 + "\\";

    const auto sep = destDirW.find_last_of(L"\\/");
    const std::wstring parentW = (sep == std::wstring::npos) ? std::wstring() : destDirW.substr(0, sep);
    const std::wstring leafW = (sep == std::wstring::npos) ? destDirW : destDirW.substr(sep + 1);
    const std::string leafU8 = leafW.empty()
        ? std::string()
        : ush::string_cast<std::string>(leafW.c_str(), ush::CodePage::UTF8);

    const bool overwriteDirs = (flags & LINKFLAG_CREATETARGET) != 0;
    const auto treeFlags = static_cast<usvfs::shared::TreeFlags>(
        usvfs::shared::FLAG_DIRECTORY | convertRedirectionFlags(flags));
    const auto skipDirectories = context->skipDirectories();
    const auto skipFileSuffixes = context->skipFileSuffixes();

    for (int attempt = 0;; ++attempt) {
      try {
        auto parentNode = parentW.empty()
            ? usvfs::RedirectionTree::NodePtrT()
            : context->redirectionTable()->findNode(bfs::path(parentW));
        if (!parentNode) {
          // unexpected path layout: fall back to the original path-based linker
          spdlog::get("usvfs")->warn("fast directory link fallback: parent not found for '{}'",
                                    ush::string_cast<std::string>(parentW.c_str(), ush::CodePage::UTF8));
          return linkDirectoryStaticLegacy(source, destination, flags);
        }

        auto destNode = context->redirectionTable().addChildNode(
            parentNode, leafU8, usvfs::RedirectionDataLocal(sourceU8), treeFlags,
            overwriteDirs);
        if (!destNode) {
          destNode = parentNode.get().get()->node(leafU8);
        }

        if (destNode && ((flags & LINKFLAG_RECURSIVE) != 0)) {
          std::wstring findDir = sourceDirW;
          if (findDir.length() >= MAX_PATH &&
              !ush::startswith(findDir.c_str(), LR"(\\?\)")) {
            findDir = LR"(\\?\)" + findDir;
          }
          HANDLE rootHandle =
              winapi::ex::wide::openDirectoryForEnumeration(findDir.c_str());
          if (rootHandle != INVALID_HANDLE_VALUE) {
            linkDirectoryChildrenFast(context, rootHandle, sourceDirW, sourceU8,
                                      destDirW, destDirU8Slash, destNode, flags,
                                      overwriteDirs, skipDirectories, skipFileSuffixes);
            ::CloseHandle(rootHandle);
          }
        }

        context->updateParameters();
        return TRUE;
      } catch (const bip::bad_alloc &) {
        if (attempt >= 8) {
          throw;
        }
        context->redirectionTable().grow();
      }
    }
  } catch (const std::exception &e) {
    spdlog::get("usvfs")->error("failed to copy file {}", e.what());
    SetLastError(ERROR_INVALID_DATA);
    return FALSE;
  }
}

struct BatchLinkEntry {
  std::string nameU8;
  std::string linkTarget;   // full source path; directories end with '\\'
  std::string inverseDest;  // only for exe/dll files
  uint32_t parentSlot = 0;  // 0 = request destination root
  bool isDir = false;
  bool inverse = false;
};

static constexpr unsigned long long kBatchHashSeedLo = 1469598103934665603ULL;
static constexpr unsigned long long kBatchHashSeedHi = 0x27D4EB2F165667C5ULL;

static inline void batchHashBytes(unsigned long long &lo, unsigned long long &hi,
                                  const void *data, size_t len)
{
  const unsigned char *p = static_cast<const unsigned char *>(data);
  for (size_t i = 0; i < len; ++i) {
    lo = (lo ^ p[i]) * 1099511628211ULL;
    hi = (hi ^ p[i]) * 0xC2B2AE3D27D4EB4FULL;
  }
}

static inline void batchHashU32(unsigned long long &lo, unsigned long long &hi,
                                unsigned int v)
{
  batchHashBytes(lo, hi, &v, sizeof(v));
}

static inline void batchHashEntry(unsigned long long &lo, unsigned long long &hi,
                                  const BatchLinkEntry &e)
{
  // linkTarget / inverseDest are fully determined by the request root paths
  // (hashed once per request) plus the parent-name chain, so hashing the name,
  // parent slot and flags is enough to detect any entry change.
  batchHashU32(lo, hi, static_cast<unsigned int>(e.nameU8.size()));
  batchHashBytes(lo, hi, e.nameU8.data(), e.nameU8.size());
  batchHashU32(lo, hi, e.parentSlot);
  const unsigned char flags =
      static_cast<unsigned char>((e.isDir ? 1 : 0) | (e.inverse ? 2 : 0));
  batchHashBytes(lo, hi, &flags, 1);
  const unsigned char endMarker = 0x7F;
  batchHashBytes(lo, hi, &endMarker, 1);
}

static size_t utf16ToUtf8Stack(LPCWSTR s, size_t len, char *out, size_t outCap)
{
  size_t outLen = 0;
  for (size_t i = 0; i < len; ++i) {
    const unsigned int cp = static_cast<unsigned int>(s[i]);
    if (cp < 0x80) {
      out[outLen++] = static_cast<char>(cp);
    } else if (cp < 0x800) {
      out[outLen++] = static_cast<char>(0xC0 | (cp >> 6));
      out[outLen++] = static_cast<char>(0x80 | (cp & 0x3F));
    } else if (cp >= 0xD800 && cp <= 0xDBFF) {
      if (i + 1 < len && s[i + 1] >= 0xDC00 && s[i + 1] <= 0xDFFF) {
        const unsigned int low = static_cast<unsigned int>(s[i + 1]);
        const unsigned int full = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00);
        out[outLen++] = static_cast<char>(0xF0 | (full >> 18));
        out[outLen++] = static_cast<char>(0x80 | ((full >> 12) & 0x3F));
        out[outLen++] = static_cast<char>(0x80 | ((full >> 6) & 0x3F));
        out[outLen++] = static_cast<char>(0x80 | (full & 0x3F));
        ++i;
      } else {
        goto fallback;
      }
    } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
      goto fallback;
    } else {
      out[outLen++] = static_cast<char>(0xE0 | (cp >> 12));
      out[outLen++] = static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
      out[outLen++] = static_cast<char>(0x80 | (cp & 0x3F));
    }
  }
  return outLen;
fallback:
  {
    const int n = WideCharToMultiByte(CP_UTF8, 0, s, static_cast<int>(len), nullptr, 0,
                                      nullptr, nullptr);
    if (n <= 0 || static_cast<size_t>(n) > outCap) {
      return 0;
    }
    WideCharToMultiByte(CP_UTF8, 0, s, static_cast<int>(len), out, n, nullptr, nullptr);
    return static_cast<size_t>(n);
  }
}

static inline void batchHashEntryFields(unsigned long long &lo, unsigned long long &hi,
                                        const char *name, size_t nameLen,
                                        uint32_t parentSlot, bool isDir, bool inverse)
{
  batchHashU32(lo, hi, static_cast<unsigned int>(nameLen));
  batchHashBytes(lo, hi, name, nameLen);
  batchHashU32(lo, hi, parentSlot);
  const unsigned char flags =
      static_cast<unsigned char>((isDir ? 1 : 0) | (inverse ? 2 : 0));
  batchHashBytes(lo, hi, &flags, 1);
  const unsigned char endMarker = 0x7F;
  batchHashBytes(lo, hi, &endMarker, 1);
}

static bool hashNameInSkipSuffixes(const char *name, size_t len,
                                   const std::vector<std::string> &skipSuffixes)
{
  for (const auto &suffix : skipSuffixes) {
    if (suffix.size() <= len &&
        _strnicmp(name + (len - suffix.size()), suffix.c_str(), suffix.size()) == 0) {
      return true;
    }
  }
  return false;
}

static bool hashNameInSkipDirectories(const char *name, size_t len,
                                      const std::vector<std::string> &skipDirectories)
{
  for (const auto &dir : skipDirectories) {
    if (dir.size() == len && _strnicmp(name, dir.c_str(), len) == 0) {
      return true;
    }
  }
  return false;
}

struct BatchEnumState {
  const std::vector<std::string> *skipDirectories = nullptr;
  const std::vector<std::string> *skipFileSuffixes = nullptr;
  std::vector<BatchLinkEntry> *entries = nullptr;
  unsigned long long *hashLo = nullptr;
  unsigned long long *hashHi = nullptr;
  struct ChildDir {
    std::wstring nameW;
    std::string nameU8;
    uint32_t slot = 0;
  };
  std::vector<ChildDir> childDirs;
  uint32_t currentSlot = 0;
  std::string sourceDirU8Slash;
  std::string destDirU8Slash;
};

static void batchEnumEntry(void *rawCtx, LPCWSTR fileName, size_t nameLen, ULONG attributes)
{
  auto &c = *static_cast<BatchEnumState *>(rawCtx);
  if (nameLen == 1 && fileName[0] == L'.') {
    return;
  }
  if (nameLen == 2 && fileName[0] == L'.' && fileName[1] == L'.') {
    return;
  }

  const std::string nameU8 = utf16ToUtf8(fileName, nameLen);
  if (attributes & FILE_ATTRIBUTE_DIRECTORY) {
    if (fileNameInSkipDirectories(nameU8, *c.skipDirectories)) {
      return;
    }
    BatchLinkEntry e;
    e.nameU8 = nameU8;
    e.isDir = true;
    e.parentSlot = c.currentSlot;
    e.linkTarget = c.sourceDirU8Slash + nameU8 + "\\";
    if (c.hashLo) {
      batchHashEntry(*c.hashLo, *c.hashHi, e);
    }
    c.entries->push_back(std::move(e));
    const uint32_t slot = static_cast<uint32_t>(c.entries->size());
    c.childDirs.push_back({std::wstring(fileName, nameLen), nameU8, slot});
  } else {
    if (fileNameInSkipSuffixes(nameU8, *c.skipFileSuffixes)) {
      return;
    }
    BatchLinkEntry e;
    e.nameU8 = nameU8;
    e.isDir = false;
    e.parentSlot = c.currentSlot;
    e.linkTarget = c.sourceDirU8Slash + nameU8;
    if (shouldAddToInverseTree(nameU8)) {
      e.inverse = true;
      e.inverseDest = c.destDirU8Slash + nameU8;
    }
    if (c.hashLo) {
      batchHashEntry(*c.hashLo, *c.hashHi, e);
    }
    c.entries->push_back(std::move(e));
  }
}

static void enumerateDirBatch(HANDLE dirHandle, const std::wstring &sourceDirW,
                              const std::string &sourceDirU8Slash,
                              const std::string &destDirU8Slash, uint32_t currentSlot,
                              std::vector<BatchLinkEntry> &entries,
                              unsigned long long &hashLo, unsigned long long &hashHi,
                              const std::vector<std::string> &skipDirectories,
                              const std::vector<std::string> &skipFileSuffixes)
{
  BatchEnumState state;
  state.skipDirectories = &skipDirectories;
  state.skipFileSuffixes = &skipFileSuffixes;
  state.entries = &entries;
  state.hashLo = &hashLo;
  state.hashHi = &hashHi;
  state.currentSlot = currentSlot;
  state.sourceDirU8Slash = sourceDirU8Slash;
  state.destDirU8Slash = destDirU8Slash;
  state.childDirs.reserve(8);

  winapi::ex::wide::quickForEachFileInHandle(dirHandle, &state, &batchEnumEntry);

  const std::wstring sourcePrefix = sourceDirW + L"\\";
  for (const auto &child : state.childDirs) {
    const std::wstring childSourceW = sourcePrefix + child.nameW;
    const std::string childSourceU8Slash = sourceDirU8Slash + child.nameU8 + "\\";
    const std::string childDestU8Slash = destDirU8Slash + child.nameU8 + "\\";
    HANDLE childHandle = winapi::ex::wide::openRelativeDirectoryForEnumeration(
        dirHandle, child.nameW.c_str(), child.nameW.size());
    if (childHandle != INVALID_HANDLE_VALUE) {
      enumerateDirBatch(childHandle, childSourceW, childSourceU8Slash,
                        childDestU8Slash, child.slot, entries, hashLo, hashHi,
                        skipDirectories, skipFileSuffixes);
      ::CloseHandle(childHandle);
    }
  }
}

struct BatchRequestData {
  std::wstring source;
  std::wstring dest;
  unsigned int flags = 0;
  bool batchable = false;
  unsigned long long hashLo = kBatchHashSeedLo;
  unsigned long long hashHi = kBatchHashSeedHi;
  unsigned long long hashEntryCount = 0;
  std::vector<BatchLinkEntry> entries;
};

static void initRequestHash(BatchRequestData &req)
{
  req.hashLo = kBatchHashSeedLo;
  req.hashHi = kBatchHashSeedHi;
  req.hashEntryCount = 0;
  batchHashU32(req.hashLo, req.hashHi, static_cast<unsigned int>(req.source.size()));
  batchHashBytes(req.hashLo, req.hashHi, req.source.data(),
                 req.source.size() * sizeof(wchar_t));
  batchHashU32(req.hashLo, req.hashHi, static_cast<unsigned int>(req.dest.size()));
  batchHashBytes(req.hashLo, req.hashHi, req.dest.data(),
                 req.dest.size() * sizeof(wchar_t));
  batchHashU32(req.hashLo, req.hashHi, req.flags);
}

static void enumerateBatchRequest(BatchRequestData &req,
                                  const std::vector<std::string> &skipDirectories,
                                  const std::vector<std::string> &skipFileSuffixes)
{
  initRequestHash(req);
  req.entries.clear();
  std::wstring findDir = req.source;
  if (findDir.length() >= MAX_PATH && !ush::startswith(findDir.c_str(), LR"(\\?\)")) {
    findDir = LR"(\\?\)" + findDir;
  }
  HANDLE h = winapi::ex::wide::openDirectoryForEnumeration(findDir.c_str());
  if (h == INVALID_HANDLE_VALUE) {
    return;
  }
  const std::string rootSourceU8Slash =
      ush::string_cast<std::string>(req.source.c_str(), ush::CodePage::UTF8) + "\\";
  const std::string rootDestU8Slash =
      ush::string_cast<std::string>(req.dest.c_str(), ush::CodePage::UTF8) + "\\";
  enumerateDirBatch(h, req.source, rootSourceU8Slash, rootDestU8Slash, 0, req.entries,
                    req.hashLo, req.hashHi, skipDirectories, skipFileSuffixes);
  req.hashEntryCount = static_cast<unsigned long long>(req.entries.size());
  ::CloseHandle(h);
}

struct HashEnumState {
  const std::vector<std::string> *skipDirectories = nullptr;
  const std::vector<std::string> *skipFileSuffixes = nullptr;
  unsigned long long *hashLo = nullptr;
  unsigned long long *hashHi = nullptr;
  uint32_t currentSlot = 0;
  uint32_t *entryCounter = nullptr;
  struct ChildDir {
    std::wstring nameW;
    uint32_t slot = 0;
  };
  std::vector<ChildDir> childDirs;
};

static void hashEnumEntry(void *rawCtx, LPCWSTR fileName, size_t nameLen, ULONG attributes)
{
  auto &c = *static_cast<HashEnumState *>(rawCtx);
  if (nameLen == 1 && fileName[0] == L'.') {
    return;
  }
  if (nameLen == 2 && fileName[0] == L'.' && fileName[1] == L'.') {
    return;
  }
  char nameBuf[2048];
  const size_t nameLenU8 = utf16ToUtf8Stack(fileName, nameLen, nameBuf, sizeof(nameBuf));
  if (attributes & FILE_ATTRIBUTE_DIRECTORY) {
    if (hashNameInSkipDirectories(nameBuf, nameLenU8, *c.skipDirectories)) {
      return;
    }
    ++(*c.entryCounter);
    batchHashEntryFields(*c.hashLo, *c.hashHi, nameBuf, nameLenU8, c.currentSlot, true, false);
    c.childDirs.push_back({std::wstring(fileName, nameLen), *c.entryCounter});
  } else {
    if (hashNameInSkipSuffixes(nameBuf, nameLenU8, *c.skipFileSuffixes)) {
      return;
    }
    ++(*c.entryCounter);
    const bool inverse = shouldAddToInverseTree(std::string_view(nameBuf, nameLenU8));
    batchHashEntryFields(*c.hashLo, *c.hashHi, nameBuf, nameLenU8, c.currentSlot, false,
                         inverse);
  }
}

static void hashDirBatch(HANDLE dirHandle, uint32_t currentSlot, uint32_t &entryCounter,
                         unsigned long long &hashLo, unsigned long long &hashHi,
                         const std::vector<std::string> &skipDirectories,
                         const std::vector<std::string> &skipFileSuffixes)
{
  HashEnumState state;
  state.skipDirectories = &skipDirectories;
  state.skipFileSuffixes = &skipFileSuffixes;
  state.hashLo = &hashLo;
  state.hashHi = &hashHi;
  state.currentSlot = currentSlot;
  state.entryCounter = &entryCounter;
  state.childDirs.reserve(8);
  winapi::ex::wide::quickForEachFileInHandle(dirHandle, &state, &hashEnumEntry);
  for (const auto &child : state.childDirs) {
    HANDLE childHandle = winapi::ex::wide::openRelativeDirectoryForEnumeration(
        dirHandle, child.nameW.c_str(), child.nameW.size());
    if (childHandle != INVALID_HANDLE_VALUE) {
      hashDirBatch(childHandle, child.slot, entryCounter, hashLo, hashHi, skipDirectories,
                   skipFileSuffixes);
      ::CloseHandle(childHandle);
    }
  }
}

static void hashBatchRequest(BatchRequestData &req,
                             const std::vector<std::string> &skipDirectories,
                             const std::vector<std::string> &skipFileSuffixes)
{
  initRequestHash(req);
  std::wstring findDir = req.source;
  if (findDir.length() >= MAX_PATH && !ush::startswith(findDir.c_str(), LR"(\\?\\)")) {
    findDir = LR"(\\?\\)" + findDir;
  }
  HANDLE h = winapi::ex::wide::openDirectoryForEnumeration(findDir.c_str());
  if (h == INVALID_HANDLE_VALUE) {
    return;
  }
  uint32_t counter = 0;
  hashDirBatch(h, 0, counter, req.hashLo, req.hashHi, skipDirectories, skipFileSuffixes);
  req.hashEntryCount = static_cast<unsigned long long>(counter);
  ::CloseHandle(h);
}

static unsigned long long g_lastBatchSigLo = 0;
static unsigned long long g_lastBatchSigHi = 0;

static inline unsigned long long batchMix64(unsigned long long x)
{
  x += 0x9E3779B97F4A7C15ULL;
  x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ULL;
  x = (x ^ (x >> 27)) * 0x94D049BB133111EBULL;
  return x ^ (x >> 31);
}

static void computeBatchSignature(const std::vector<BatchRequestData> &data, size_t count,
                                  unsigned long long &sigLo, unsigned long long &sigHi)
{
  sigLo = 0;
  sigHi = 0;
  for (size_t i = 0; i < count; ++i) {
    const auto &req = data[i];
    const unsigned long long cnt = req.hashEntryCount;
    sigLo += batchMix64(req.hashLo ^ (cnt * 0x100000001B3ULL) ^ req.hashHi);
    sigHi ^= batchMix64(req.hashHi + (cnt << 32) + req.hashLo + 0xA0761D6478BD642FULL);
  }
}

BOOL WINAPI usvfsVirtualLinkDirectoriesStaticBatch(const usvfsDirLinkRequest *requests,
                                                    size_t count, size_t threadCount)
{
  if (requests == nullptr && count > 0) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  if (count == 0) {
    return TRUE;
  }

  const bool profileVfs = std::getenv("MO2_VFS_PROFILE") != nullptr;
  const auto tProfileStart = std::chrono::steady_clock::now();
  double addChildMs = 0.0;
  size_t profileEntries = 0;

  try {
    std::vector<BatchRequestData> data(count);
    std::vector<size_t> parallelIndices;
    parallelIndices.reserve(count);

    for (size_t i = 0; i < count; ++i) {
      data[i].source = requests[i].source ? requests[i].source : L"";
      data[i].dest = requests[i].destination ? requests[i].destination : L"";
      data[i].flags = requests[i].flags;
      const bool unsupported =
          (requests[i].flags &
           (LINKFLAG_FAILIFEXISTS | LINKFLAG_FAILIFSKIPPED | LINKFLAG_MONITORCHANGES)) != 0 ||
          ((requests[i].flags & LINKFLAG_RECURSIVE) == 0);
      data[i].batchable = !unsupported;
      if (data[i].batchable) {
        parallelIndices.push_back(i);
      }
    }

    const auto skipDirectories = context->skipDirectories();
    const auto skipFileSuffixes = context->skipFileSuffixes();

    // enumeration of the batchable requests runs on worker threads while the
    // main thread inserts already-enumerated requests in request order
    std::vector<std::atomic<unsigned char>> ready(count);
    for (size_t i = 0; i < count; ++i) {
      ready[i].store(0, std::memory_order_relaxed);
    }

    size_t workers = threadCount == 0 ? std::thread::hardware_concurrency() : threadCount;
    workers = std::max<size_t>(
        1, std::min<size_t>(workers, parallelIndices.empty() ? 1 : parallelIndices.size()));

    std::atomic<size_t> next{0};
    std::vector<std::thread> pool;
    pool.reserve(workers > 1 ? workers : 0);
    struct ThreadJoiner {
      std::vector<std::thread> &pool;
      ~ThreadJoiner() {
        for (auto &th : pool) {
          if (th.joinable()) {
            th.join();
          }
        }
      }
    } joiner{pool};

    if (parallelIndices.empty()) {
      // nothing to enumerate
    } else if (workers <= 1) {
      for (size_t idx : parallelIndices) {
        enumerateBatchRequest(data[idx], skipDirectories, skipFileSuffixes);
        ready[idx].store(1, std::memory_order_release);
      }
    } else {
      for (size_t t = 0; t < workers; ++t) {
        pool.emplace_back([&]() {
          for (;;) {
            const size_t k = next.fetch_add(1, std::memory_order_relaxed);
            if (k >= parallelIndices.size()) {
              break;
            }
            const size_t idx = parallelIndices[k];
            enumerateBatchRequest(data[idx], skipDirectories, skipFileSuffixes);
            ready[idx].store(1, std::memory_order_release);
          }
        });
      }
    }

    // insertion in request order (same overwrite semantics)
    for (int attempt = 0;; ++attempt) {
      try {
        for (size_t i = 0; i < count; ++i) {
          auto &req = data[i];
          if (!req.batchable) {
            usvfsVirtualLinkDirectoryStatic(req.source.c_str(), req.dest.c_str(), req.flags);
            continue;
          }
          while (ready[i].load(std::memory_order_acquire) == 0) {
            std::this_thread::yield();
          }
          if (!assertPathExists(context->redirectionTable(), req.dest.c_str())) {
            continue;
          }
          const auto sep = req.dest.find_last_of(L"\\/");
          const std::wstring parentW =
              (sep == std::wstring::npos) ? std::wstring() : req.dest.substr(0, sep);
          const std::wstring leafW =
              (sep == std::wstring::npos) ? req.dest : req.dest.substr(sep + 1);
          const std::string leafU8 =
              leafW.empty()
                  ? std::string()
                  : ush::string_cast<std::string>(leafW.c_str(), ush::CodePage::UTF8);
          auto parentNode =
              parentW.empty()
                  ? usvfs::RedirectionTree::NodePtrT()
                  : context->redirectionTable()->findNode(bfs::path(parentW));
          if (!parentNode) {
            usvfsVirtualLinkDirectoryStatic(req.source.c_str(), req.dest.c_str(),
                                            req.flags);
            continue;
          }

          const bool overwriteDirs = (req.flags & LINKFLAG_CREATETARGET) != 0;
          const auto treeFlags = static_cast<usvfs::shared::TreeFlags>(
              usvfs::shared::FLAG_DIRECTORY | convertRedirectionFlags(req.flags));
          const std::string sourceU8 =
              ush::string_cast<std::string>(req.source.c_str(), ush::CodePage::UTF8) +
              "\\";
          auto destNode = context->redirectionTable().addChildNode(
              parentNode, leafU8, usvfs::RedirectionDataLocal(sourceU8), treeFlags,
              overwriteDirs);
          if (!destNode) {
            destNode = parentNode.get().get()->node(leafU8);
          }
          if (!destNode) {
            continue;
          }

          profileEntries += req.entries.size();
          std::vector<usvfs::RedirectionTree::NodePtrT> slots(req.entries.size() + 1);
          slots[0] = destNode;
          for (size_t j = 0; j < req.entries.size(); ++j) {
            const auto &e = req.entries[j];
            auto &parent = slots[e.parentSlot];
            if (!parent) {
              continue;
            }
            const auto tAdd = profileVfs ? std::chrono::steady_clock::now()
                                         : std::chrono::steady_clock::time_point();
            if (e.isDir) {
              auto node = context->redirectionTable().addChildNode(
                  parent, e.nameU8, usvfs::RedirectionDataView{e.linkTarget.c_str()},
                  treeFlags, overwriteDirs);
              if (!node) {
                node = parent.get().get()->node(e.nameU8);
              }
              slots[j + 1] = node;
            } else {
              context->redirectionTable().addChildNode(
                  parent, e.nameU8, usvfs::RedirectionDataView{e.linkTarget.c_str()},
                  static_cast<usvfs::shared::TreeFlags>(0), true);
              if (e.inverse) {
                context->inverseTable().addFile(
                    bfs::path(e.linkTarget.c_str()),
                    usvfs::RedirectionDataLocal(e.inverseDest), true);
              }
            }
            if (profileVfs) {
              addChildMs += std::chrono::duration<double, std::milli>(
                                std::chrono::steady_clock::now() - tAdd).count();
            }
          }
        }
        const auto tInsertEnd = std::chrono::steady_clock::now();
        computeBatchSignature(data, count, g_lastBatchSigLo, g_lastBatchSigHi);
        if (profileVfs) {
          const auto tEnd = std::chrono::steady_clock::now();
          spdlog::get("usvfs")->info(
              "MO2_VFS_PROFILE requests={} entries={} addChild={:.1f}ms insert={:.1f}ms "
              "total={:.1f}ms",
              count, profileEntries, addChildMs,
              std::chrono::duration<double, std::milli>(tInsertEnd - tProfileStart).count(),
              std::chrono::duration<double, std::milli>(tEnd - tProfileStart).count());
        }
        context->updateParameters();
        return TRUE;
      } catch (const bip::bad_alloc &) {
        if (attempt >= 8) {
          throw;
        }
        context->redirectionTable().grow();
      }
    }
  } catch (const std::exception &e) {
    spdlog::get("usvfs")->error("failed batch link: {}", e.what());
    SetLastError(ERROR_INVALID_DATA);
    return FALSE;
  }
}

void WINAPI usvfsGetLastBatchSignature(unsigned long long *outLo, unsigned long long *outHi)
{
  if (outLo) {
    *outLo = g_lastBatchSigLo;
  }
  if (outHi) {
    *outHi = g_lastBatchSigHi;
  }
}

unsigned long long WINAPI usvfsMappingGeneration()
{
  if (!context) {
    return 0ULL;
  }
  return context->redirectionTable().generation();
}

BOOL WINAPI usvfsVirtualLinkDirectoriesStaticBatchSignature(
    const usvfsDirLinkRequest *requests, size_t count, size_t threadCount,
    unsigned long long *outLo, unsigned long long *outHi)
{
  if ((requests == nullptr && count > 0) || outLo == nullptr || outHi == nullptr) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  if (count == 0) {
    *outLo = 0;
    *outHi = 0;
    return TRUE;
  }
  try {
    std::vector<BatchRequestData> data(count);
    std::vector<size_t> indices;
    indices.reserve(count);
    for (size_t i = 0; i < count; ++i) {
      data[i].source = requests[i].source ? requests[i].source : L"";
      data[i].dest = requests[i].destination ? requests[i].destination : L"";
      data[i].flags = requests[i].flags;
      const bool unsupported =
          (requests[i].flags &
           (LINKFLAG_FAILIFEXISTS | LINKFLAG_FAILIFSKIPPED | LINKFLAG_MONITORCHANGES)) != 0 ||
          ((requests[i].flags & LINKFLAG_RECURSIVE) == 0);
      data[i].batchable = !unsupported;
      if (data[i].batchable) {
        indices.push_back(i);
      }
    }
    const auto skipDirectories = context->skipDirectories();
    const auto skipFileSuffixes = context->skipFileSuffixes();
    if (!indices.empty()) {
      size_t workers = threadCount == 0 ? std::thread::hardware_concurrency() : threadCount;
      workers = std::max<size_t>(1, std::min<size_t>(workers, indices.size()));
      if (workers <= 1) {
        for (size_t idx : indices) {
          hashBatchRequest(data[idx], skipDirectories, skipFileSuffixes);
        }
      } else {
        std::atomic<size_t> next{0};
        std::vector<std::thread> pool;
        pool.reserve(workers);
        for (size_t t = 0; t < workers; ++t) {
          pool.emplace_back([&]() {
            for (;;) {
              const size_t k = next.fetch_add(1, std::memory_order_relaxed);
              if (k >= indices.size()) {
                break;
              }
              hashBatchRequest(data[indices[k]], skipDirectories, skipFileSuffixes);
            }
          });
        }
        for (auto &th : pool) {
          th.join();
        }
      }
    }
    unsigned long long lo = 0;
    unsigned long long hi = 0;
    computeBatchSignature(data, count, lo, hi);
    *outLo = lo;
    *outHi = hi;
    return TRUE;
  } catch (const std::exception &e) {
    spdlog::get("usvfs")->error("failed batch signature: {}", e.what());
    SetLastError(ERROR_INVALID_DATA);
    return FALSE;
  }
}

BOOL WINAPI usvfsCreateProcessHooked(LPCWSTR lpApplicationName
                                , LPWSTR lpCommandLine
                                , LPSECURITY_ATTRIBUTES lpProcessAttributes
                                , LPSECURITY_ATTRIBUTES lpThreadAttributes
                                , BOOL bInheritHandles
                                , DWORD dwCreationFlags
                                , LPVOID lpEnvironment
                                , LPCWSTR lpCurrentDirectory
                                , LPSTARTUPINFOW lpStartupInfo
                                , LPPROCESS_INFORMATION lpProcessInformation)
{
  BOOL susp = dwCreationFlags & CREATE_SUSPENDED;
  DWORD flags = dwCreationFlags | CREATE_SUSPENDED;

  BOOL blacklisted = context->executableBlacklisted(lpApplicationName, lpCommandLine);

  BOOL res = CreateProcessW(lpApplicationName, lpCommandLine
                            , lpProcessAttributes, lpThreadAttributes
                            , bInheritHandles, flags
                            , lpEnvironment, lpCurrentDirectory
                            , lpStartupInfo, lpProcessInformation);
  if (!res) {
    spdlog::get("usvfs")->error("failed to spawn {}", ush::string_cast<std::string>(lpCommandLine));
    return FALSE;
  }

  if (!blacklisted) {
    std::wstring applicationDirPath = winapi::wide::getModuleFileName(dllModule);
    boost::filesystem::path p(applicationDirPath);
    try {
      usvfs::injectProcess(p.parent_path().wstring(), context->callParameters(),
                           *lpProcessInformation);
    } catch (const std::exception &e) {
      spdlog::get("usvfs")->error("failed to inject: {}", e.what());
      logExtInfo(e, LogLevel::Error);
      ::TerminateProcess(lpProcessInformation->hProcess, 1);
      ::SetLastError(ERROR_INVALID_PARAMETER);
      return FALSE;
    }
  }

  if (!susp) {
    ResumeThread(lpProcessInformation->hThread);
  }

  return TRUE;
}


BOOL WINAPI usvfsCreateVFSDump(LPSTR buffer, size_t *size)
{
  assert(size != nullptr);
  std::ostringstream output;
  usvfs::shared::dumpTree(output, *context->redirectionTable().get());
  std::string str = output.str();
  if ((buffer != NULL) && (*size > 0)) {
    strncpy_s(buffer, *size, str.c_str(), _TRUNCATE);
  }
  bool success = *size >= str.length();
  *size = str.length();
  return success ? TRUE : FALSE;
}


VOID WINAPI usvfsBlacklistExecutable(LPWSTR executableName)
{
  context->blacklistExecutable(executableName);
}


VOID WINAPI usvfsClearExecutableBlacklist()
{
  context->clearExecutableBlacklist();
}


VOID WINAPI usvfsAddSkipFileSuffix(LPWSTR fileSuffix)
{
  context->addSkipFileSuffix(fileSuffix);
}


VOID WINAPI usvfsClearSkipFileSuffixes()
{
  context->clearSkipFileSuffixes();
}


VOID WINAPI usvfsAddSkipDirectory(LPWSTR directory)
{
  context->addSkipDirectory(directory);
}


VOID WINAPI usvfsClearSkipDirectories()
{
  context->clearSkipDirectories();
}


VOID WINAPI usvfsForceLoadLibrary(LPWSTR processName, LPWSTR libraryPath)
{
  context->forceLoadLibrary(processName, libraryPath);
}


VOID WINAPI usvfsClearLibraryForceLoads()
{
  context->clearLibraryForceLoads();
}


VOID WINAPI usvfsPrintDebugInfo()
{
  spdlog::get("usvfs")
      ->warn("===== debug {} =====", context->redirectionTable().shmName());
  void *buffer = nullptr;
  size_t bufferSize = 0;
  context->redirectionTable().getBuffer(buffer, bufferSize);
  std::ostringstream temp;
  for (size_t i = 0; i < bufferSize; ++i) {
    temp << std::hex << std::setfill('0') << std::setw(2) << (unsigned)reinterpret_cast<char*>(buffer)[i] << " ";
    if ((i % 16) == 15) {
      spdlog::get("usvfs")->info("{}", temp.str());
      temp.str("");
      temp.clear();
    }
  }
  if (!temp.str().empty()) {
    spdlog::get("usvfs")->info("{}", temp.str());
  }
  spdlog::get("usvfs")
      ->warn("===== / debug {} =====", context->redirectionTable().shmName());
}

const char* WINAPI usvfsVersionString()
{
  return USVFS_VERSION_STRING;
}

//
// DllMain
//

BOOL APIENTRY DllMain(HMODULE module,
                      DWORD  reasonForCall,
                      LPVOID)
{
  switch (reasonForCall) {
    case DLL_PROCESS_ATTACH: {
      dllModule = module;
    } break;
    case DLL_PROCESS_DETACH: {
      if (exceptionHandler)
        ::RemoveVectoredExceptionHandler(exceptionHandler);
    } break;
    case DLL_THREAD_ATTACH: {
    } break;
    case DLL_THREAD_DETACH: {
    } break;
  }

  return TRUE;
}
