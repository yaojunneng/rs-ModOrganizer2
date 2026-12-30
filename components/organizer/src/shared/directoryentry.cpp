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

#include "directoryentry.h"
#include "../envfs.h"
#include "fileentry.h"
#include "filesorigin.h"
#include "originconnection.h"
#include "util.h"
#include "windows_error.h"
#include <log.h>
#include <utility.h>
#include <algorithm>
#include <bit>
#include <cstdint>

namespace MOShared
{

using namespace MOBase;
const int MAXPATH_UNICODE = 32767;

template <class F>
void elapsedImpl(std::chrono::nanoseconds& out, F&& f)
{
  if constexpr (DirectoryStats::EnableInstrumentation) {
    const auto start = std::chrono::high_resolution_clock::now();
    f();
    const auto end = std::chrono::high_resolution_clock::now();
    out += (end - start);
  } else {
    f();
  }
}

// elapsed() is not optimized out when EnableInstrumentation is false even
// though it's equivalent that this macro
#define elapsed(OUT, F) (F)();
// #define elapsed(OUT, F) elapsedImpl(OUT, F);

static bool SupportOptimizedFind()
{
  // large fetch and basic info for FindFirstFileEx is supported on win server 2008 r2,
  // win 7 and newer

  OSVERSIONINFOEX versionInfo;
  versionInfo.dwOSVersionInfoSize = sizeof(OSVERSIONINFOEX);
  versionInfo.dwMajorVersion      = 6;
  versionInfo.dwMinorVersion      = 1;

  ULONGLONG mask = ::VerSetConditionMask(
      ::VerSetConditionMask(0, VER_MAJORVERSION, VER_GREATER_EQUAL), VER_MINORVERSION,
      VER_GREATER_EQUAL);

  return (::VerifyVersionInfo(&versionInfo, VER_MAJORVERSION | VER_MINORVERSION,
                              mask) == TRUE);
}

bool DirCompareByName::operator()(const DirectoryEntry* lhs,
                                  const DirectoryEntry* rhs) const
{
  return _wcsicmp(lhs->getName().c_str(), rhs->getName().c_str()) < 0;
}

DirectoryEntry::DirectoryEntry(std::wstring name, DirectoryEntry* parent, int originID)
    : m_OriginConnection(new OriginConnection), m_Name(std::move(name)),
      m_Parent(parent), m_Populated(false), m_TopLevel(true)
{
  m_FileRegister.reset(new FileRegister(m_OriginConnection));
  m_Origins.insert(originID);
}

DirectoryEntry::DirectoryEntry(std::wstring name, DirectoryEntry* parent, int originID,
                               boost::shared_ptr<FileRegister> fileRegister,
                               boost::shared_ptr<OriginConnection> originConnection)
    : m_FileRegister(fileRegister), m_OriginConnection(originConnection),
      m_Name(std::move(name)), m_Parent(parent), m_Populated(false), m_TopLevel(false)
{
  m_Origins.insert(originID);
}

DirectoryEntry::~DirectoryEntry()
{
  clear();
}

void DirectoryEntry::clear()
{
  for (auto itor = m_SubDirectories.rbegin(); itor != m_SubDirectories.rend(); ++itor) {
    delete *itor;
  }

  m_Files.clear();
  m_FilesLookup.clear();
  m_SubDirectories.clear();
  m_SubDirectoriesLookup.clear();
}

void DirectoryEntry::addFromOrigin(const std::wstring& originName,
                                   const std::wstring& directory, int priority,
                                   DirectoryStats& stats)
{
  env::DirectoryWalker walker;
  addFromOrigin(walker, originName, directory, priority, stats);
}

void DirectoryEntry::addFromOrigin(env::DirectoryWalker& walker,
                                   const std::wstring& originName,
                                   const std::wstring& directory, int priority,
                                   DirectoryStats& stats)
{
  FilesOrigin& origin = createOrigin(originName, directory, priority, stats);

  if (!directory.empty()) {
    addFiles(walker, origin, directory, stats);
  }

  m_Populated = true;
}

void DirectoryEntry::addFromList(const std::wstring& originName,
                                 const std::wstring& directory, env::Directory& root,
                                 int priority, DirectoryStats& stats)
{
  stats = {};

  FilesOrigin& origin = createOrigin(originName, directory, priority, stats);
  addDir(origin, root, stats);
}

void DirectoryEntry::addDir(FilesOrigin& origin, env::Directory& d,
                            DirectoryStats& stats)
{
  elapsed(stats.dirTimes, [&] {
    for (auto& sd : d.dirs) {
      auto* sdirEntry = getSubDirectory(sd, true, stats, origin.getID());
      sdirEntry->addDir(origin, sd, stats);
    }
  });

  elapsed(stats.fileTimes, [&] {
    for (auto& f : d.files) {
      insert(f, origin, L"", -1, stats);
    }
  });

  m_Populated = true;
}

void DirectoryEntry::addFromAllBSAs(const std::wstring& originName,
                                    const std::wstring& directory, int priority,
                                    const std::vector<std::wstring>& archives,
                                    const std::set<std::wstring>& enabledArchives,
                                    const std::vector<std::wstring>& loadOrder,
                                    DirectoryStats& stats)
{
  // Precompute plugin stem prefixes once per call instead of per archive:
  // loadOrder has ~166 entries and every archive used to rebuild its stem via
  // std::filesystem::path + ToLowerCopy and re-run std::find on each match.
  // Semantics preserved exactly: order is the first index of the last matching
  // loadOrder entry (duplicates resolve to their first index via find()).
  struct PluginStemPrefix
  {
    std::wstring prefixDash;  // <stem-lc> + " - "
    std::wstring prefixDot;   // <stem-lc> + "."
    int firstIndex;
  };
  std::vector<PluginStemPrefix> prefixes;
  prefixes.reserve(loadOrder.size());
  for (std::size_t i = 0; i < loadOrder.size(); ++i) {
    const auto& plugin = loadOrder[i];
    const auto it = std::find(loadOrder.begin(), loadOrder.begin() + i, plugin);
    if (it != loadOrder.begin() + i) {
      continue;  // duplicate plugin name: original find() never picks index > i
    }
    auto stemLc = ToLowerCopy(std::filesystem::path(plugin).stem().native());
    PluginStemPrefix p;
    p.prefixDash = stemLc + L" - ";
    p.prefixDot  = std::move(stemLc) + L".";
    p.firstIndex = static_cast<int>(i);
    prefixes.push_back(std::move(p));
  }

  for (const auto& archive : archives) {
    const std::filesystem::path archivePath(archive);
    const auto filename = archivePath.filename().native();

    if (!enabledArchives.contains(filename)) {
      continue;
    }

    const auto filenameLc = ToLowerCopy(filename);

    int order = -1;

    for (const auto& p : prefixes) {
      if (filenameLc.starts_with(p.prefixDash) ||
          filenameLc.starts_with(p.prefixDot)) {
        order = p.firstIndex;
      }
    }

    addFromBSA(originName, directory, archivePath.native(), priority, order, stats);
  }
}

void DirectoryEntry::addFromBSA(const std::wstring& originName,
                                const std::wstring& directory,
                                const std::wstring& archivePath, int priority,
                                int order, DirectoryStats& stats)
{
  FilesOrigin& origin    = createOrigin(originName, directory, priority, stats);
  const auto archiveName = std::filesystem::path(archivePath).filename().native();

  if (containsArchive(archiveName)) {
    return;
  }

  BSA::Archive archive;
  BSA::EErrorCode res = BSA::ERROR_NONE;

  try {
    // read() can return an error, but it can also throw if the file is not a
    // valid bsa
    res = archive.read(ToString(archivePath, false).c_str(), false);
  } catch (std::exception& e) {
    log::error("invalid bsa '{}', error {}", archivePath, e.what());
    return;
  }

  if ((res != BSA::ERROR_NONE) && (res != BSA::ERROR_INVALIDHASHES)) {
    log::error("invalid bsa '{}', error {}", archivePath, res);
    return;
  }

  std::error_code ec;
  const auto lwt = std::filesystem::last_write_time(archivePath, ec);
  FILETIME ft    = {};

  if (ec) {
    log::warn("failed to get last modified date for '{}', {}", archivePath,
              ec.message());
  } else {
    ft = ToFILETIME(lwt);
  }

  addFiles(origin, archive.getRoot(), ft, archiveName, order, stats);

  m_Populated = true;
}

void DirectoryEntry::propagateOrigin(int origin)
{
  {
    std::scoped_lock lock(m_OriginsMutex);
    m_Origins.insert(origin);
  }

  if (m_Parent != nullptr) {
    m_Parent->propagateOrigin(origin);
  }
}

bool DirectoryEntry::originExists(const std::wstring& name) const
{
  return m_OriginConnection->exists(name);
}

FilesOrigin& DirectoryEntry::getOriginByID(int ID) const
{
  return m_OriginConnection->getByID(ID);
}

FilesOrigin& DirectoryEntry::getOriginByName(const std::wstring& name) const
{
  return m_OriginConnection->getByName(name);
}

const FilesOrigin* DirectoryEntry::findOriginByID(int ID) const
{
  return m_OriginConnection->findByID(ID);
}

int DirectoryEntry::anyOrigin() const
{
  bool ignore;

  for (auto iter = m_Files.begin(); iter != m_Files.end(); ++iter) {
    FileEntryPtr entry = m_FileRegister->getFile(iter->second);
    if ((entry.get() != nullptr) && !entry->isFromArchive()) {
      return entry->getOrigin(ignore);
    }
  }

  // if we got here, no file directly within this directory is a valid indicator for a
  // mod, thus we continue looking in subdirectories
  for (DirectoryEntry* entry : m_SubDirectories) {
    int res = entry->anyOrigin();
    if (res != InvalidOriginID) {
      return res;
    }
  }

  return *(m_Origins.begin());
}

std::vector<FileEntryPtr> DirectoryEntry::getFiles() const
{
  std::vector<FileEntryPtr> result;
  result.reserve(m_Files.size());

  for (auto iter = m_Files.begin(); iter != m_Files.end(); ++iter) {
    result.push_back(m_FileRegister->getFile(iter->second));
  }

  return result;
}

DirectoryEntry* DirectoryEntry::findSubDirectory(const std::wstring& name,
                                                 bool alreadyLowerCase) const
{
  SubDirectoriesLookup::const_iterator itor;

  if (alreadyLowerCase) {
    itor = m_SubDirectoriesLookup.find(name);
  } else {
    itor = m_SubDirectoriesLookup.find(ToLowerCopy(name));
  }

  if (itor == m_SubDirectoriesLookup.end()) {
    return nullptr;
  }

  return itor->second;
}

DirectoryEntry* DirectoryEntry::findSubDirectoryRecursive(const std::wstring& path)
{
  DirectoryStats dummy;
  return getSubDirectoryRecursive(path, false, dummy, InvalidOriginID);
}

const FileEntryPtr DirectoryEntry::findFile(const std::wstring& name,
                                            bool alreadyLowerCase) const
{
  FilesLookup::const_iterator iter;

  if (alreadyLowerCase) {
    iter = m_FilesLookup.find(name);
  } else {
    const std::wstring lower = ToLowerCopy(name);
    iter = m_FilesLookup.find(lower);
  }

  if (iter != m_FilesLookup.end()) {
    return m_FileRegister->getFile(iter->second);
  } else {
    return FileEntryPtr();
  }
}

const FileEntryPtr DirectoryEntry::findFile(const DirectoryEntryFileKey& key) const
{
  auto iter = m_FilesLookup.find(std::wstring_view(key.value));

  if (iter != m_FilesLookup.end()) {
    return m_FileRegister->getFile(iter->second);
  } else {
    return FileEntryPtr();
  }
}

bool DirectoryEntry::hasFile(const std::wstring& name) const
{
  return m_Files.contains(ToLowerCopy(name));
}

bool DirectoryEntry::containsArchive(std::wstring archiveName)
{
  for (auto iter = m_Files.begin(); iter != m_Files.end(); ++iter) {
    FileEntryPtr entry = m_FileRegister->getFile(iter->second);
    if (entry->isFromArchive(archiveName)) {
      return true;
    }
  }

  return false;
}

const FileEntryPtr DirectoryEntry::searchFile(const std::wstring& path,
                                              const DirectoryEntry** directory) const
{
  if (directory != nullptr) {
    *directory = nullptr;
  }

  if ((path.length() == 0) || (path == L"*")) {
    // no file name -> the path ended on a (back-)slash
    if (directory != nullptr) {
      *directory = this;
    }

    return FileEntryPtr();
  }

  const size_t len = path.find_first_of(L"\\/");

  if (len == std::string::npos) {
    // no more path components
    auto iter = m_Files.find(ToLowerCopy(path));

    if (iter != m_Files.end()) {
      return m_FileRegister->getFile(iter->second);
    } else if (directory != nullptr) {
      DirectoryEntry* temp = findSubDirectory(path);
      if (temp != nullptr) {
        *directory = temp;
      }
    }
  } else {
    // file is in a subdirectory, recurse into the matching subdirectory
    std::wstring pathComponent = path.substr(0, len);
    DirectoryEntry* temp       = findSubDirectory(pathComponent);

    if (temp != nullptr) {
      if (len >= path.size()) {
        log::error("{}", QObject::tr("unexpected end of path"));
        return FileEntryPtr();
      }

      return temp->searchFile(path.substr(len + 1), directory);
    }
  }

  return FileEntryPtr();
}

void DirectoryEntry::removeFile(FileIndex index)
{
  removeFileFromList(index);
}

bool DirectoryEntry::removeFile(const std::wstring& filePath, int* origin)
{
  size_t pos = filePath.find_first_of(L"\\/");

  if (pos == std::string::npos) {
    return this->remove(filePath, origin);
  }

  std::wstring dirName = filePath.substr(0, pos);
  std::wstring rest    = filePath.substr(pos + 1);

  DirectoryStats dummy;
  DirectoryEntry* entry = getSubDirectoryRecursive(dirName, false, dummy);

  if (entry != nullptr) {
    return entry->removeFile(rest, origin);
  } else {
    return false;
  }
}

void DirectoryEntry::removeDir(const std::wstring& path)
{
  size_t pos = path.find_first_of(L"\\/");

  if (pos == std::string::npos) {
    for (auto iter = m_SubDirectories.begin(); iter != m_SubDirectories.end(); ++iter) {
      DirectoryEntry* entry = *iter;

      if (CaseInsensitiveEqual(entry->getName(), path)) {
        entry->removeDirRecursive();
        removeDirectoryFromList(iter);
        delete entry;
        break;
      }
    }
  } else {
    std::wstring dirName = path.substr(0, pos);
    std::wstring rest    = path.substr(pos + 1);

    DirectoryStats dummy;
    DirectoryEntry* entry = getSubDirectoryRecursive(dirName, false, dummy);

    if (entry != nullptr) {
      entry->removeDir(rest);
    }
  }
}

bool DirectoryEntry::remove(const std::wstring& fileName, int* origin)
{
  const auto lcFileName = ToLowerCopy(fileName);

  auto iter = m_Files.find(lcFileName);
  bool b    = false;

  if (iter != m_Files.end()) {
    if (origin != nullptr) {
      FileEntryPtr entry = m_FileRegister->getFile(iter->second);
      if (entry.get() != nullptr) {
        bool ignore;
        *origin = entry->getOrigin(ignore);
      }
    }

    b = m_FileRegister->removeFile(iter->second);
  }

  return b;
}

bool DirectoryEntry::hasContentsFromOrigin(int originID) const
{
  return m_Origins.find(originID) != m_Origins.end();
}

FilesOrigin& DirectoryEntry::createOrigin(const std::wstring& originName,
                                          const std::wstring& directory, int priority,
                                          DirectoryStats& stats)
{
  auto r = m_OriginConnection->getOrCreate(originName, directory, priority,
                                           m_FileRegister, m_OriginConnection, stats);

  if (r.second) {
    ++stats.originCreate;
  } else {
    ++stats.originExists;
  }

  return r.first;
}

void DirectoryEntry::removeFiles(const std::set<FileIndex>& indices)
{
  removeFilesFromList(indices);
}

DirectoryEntry* DirectoryEntry::subDirectoryFromRust(std::wstring_view dirPath,
                                                    DirectoryStats& stats,
                                                    OriginID creator)
{
  if (dirPath.empty()) {
    return this;
  }
  return getSubDirectoryRecursive(std::wstring(dirPath), true, stats, creator);
}

FileEntryPtr DirectoryEntry::addFileFromRust(std::wstring name,
                                             FilesOrigin* const* origins,
                                             std::size_t originCount, FILETIME fileTime,
                                             DirectoryStats& stats)
{
  return addFileWithOrigins(std::move(name), origins, originCount, fileTime, stats, false);
}

FileEntryPtr DirectoryEntry::addFileWithOrigins(std::wstring name,
                                                FilesOrigin* const* origins,
                                                std::size_t originCount, FILETIME fileTime,
                                                DirectoryStats& stats, bool propagate)
{
  // fast ASCII lowercase (the original uses CharLowerBuffW); fall back to the
  // locale-aware helper for non-ASCII names
  std::wstring lower;
  lower.reserve(name.size());
  bool ascii = true;
  for (wchar_t c : name) {
    if (c >= 128) {
      ascii = false;
      break;
    }
    lower.push_back((c >= L'A' && c <= L'Z') ? static_cast<wchar_t>(c + 32) : c);
  }
  if (!ascii) {
    lower = ToLowerCopy(name);
  }

  FileEntryPtr fe;
  {
    std::unique_lock lock(m_FilesMutex);

    // The Rust-built tree is already deduplicated by lowercase path, so this
    // file cannot exist here yet: create it directly and skip the map lookup.
    fe = m_FileRegister->createFileConcurrent(std::move(name), this, stats);
    addFileToList(std::move(lower), fe->getIndex());
  }

  if (fe && origins != nullptr && originCount > 0) {
    fe->setOrigins(origins, originCount, fileTime, propagate);
    const FileIndex fi = fe->getIndex();
    if (propagate) {
      for (std::size_t i = 0; i < originCount; ++i) {
        origins[i]->addFile(fi);
      }
    } else {
      for (std::size_t i = 0; i < originCount; ++i) {
        const OriginID id = origins[i]->getID();
        const std::size_t word = static_cast<std::size_t>(id) >> 6;
        if (m_RustOriginBits.size() <= word) {
          m_RustOriginBits.resize(word + 1, 0);
        }
        m_RustOriginBits[word] |= (std::uint64_t{1} << (static_cast<std::size_t>(id) & 63));
        m_RustOriginAdds.emplace_back(fi, id);
      }
    }
  }

  return fe;
}

void DirectoryEntry::rebuildOriginsFromRustRecursive(
    std::vector<std::vector<FileIndex>>* perOrigin, std::size_t words,
    std::vector<std::vector<std::uint64_t>>& scratch, std::size_t depth)
{
  // one bitset per depth: each call starts from its own zeroed buffer, ORs in
  // the direct-file origin bits and every child's subtree bitset, then writes
  // the result into m_Origins in ascending order (emplace_hint keeps each
  // insert amortised O(1))
  auto& bits = scratch[depth];
  std::fill(bits.begin(), bits.end(), 0);
  const std::size_t localWords = std::min(m_RustOriginBits.size(), words);
  for (std::size_t w = 0; w < localWords; ++w) {
    bits[w] |= m_RustOriginBits[w];
  }
  for (const auto& pr : m_RustOriginAdds) {
    (*perOrigin)[static_cast<std::size_t>(pr.second)].push_back(pr.first);
  }
  {
    std::scoped_lock lock(m_SubDirMutex);
    for (DirectoryEntry* d : m_SubDirectories) {
      if (d == nullptr) {
        continue;
      }
      d->rebuildOriginsFromRustRecursive(perOrigin, words, scratch, depth + 1);
      const auto& childBits = scratch[depth + 1];
      for (std::size_t w = 0; w < words; ++w) {
        bits[w] |= childBits[w];
      }
    }
  }
  {
    std::scoped_lock lock(m_OriginsMutex);
    for (std::size_t w = 0; w < words; ++w) {
      std::uint64_t v = bits[w];
      while (v != 0) {
        const unsigned bit = static_cast<unsigned>(std::countr_zero(v));
        m_Origins.emplace_hint(m_Origins.end(), static_cast<OriginID>(w * 64 + bit));
        v &= v - 1;
      }
    }
  }
}

void DirectoryEntry::finishRustTree(std::size_t originCount)
{
  std::vector<std::vector<FileIndex>> perOrigin(originCount);
  const std::size_t words = (originCount + 63) / 64;
  // one zero-initialised bitset buffer per directory depth (the deepest mod
  // path is far below 256 components)
  std::vector<std::vector<std::uint64_t>> scratch;
  scratch.reserve(256);
  for (std::size_t i = 0; i < 256; ++i) {
    scratch.emplace_back(words, 0);
  }
  rebuildOriginsFromRustRecursive(&perOrigin, words, scratch, 0);
  for (std::size_t i = 0; i < originCount; ++i) {
    if (!perOrigin[i].empty()) {
      m_OriginConnection->getByID(static_cast<OriginID>(i)).addFiles(std::move(perOrigin[i]));
    }
  }
}

FileEntryPtr DirectoryEntry::insert(std::wstring_view fileName, FilesOrigin& origin,
                                    FILETIME fileTime, std::wstring_view archive,
                                    int order, DirectoryStats& stats)
{
  std::wstring fileNameLower = ToLowerCopy(fileName);
  FileEntryPtr fe;

  {
    std::unique_lock lock(m_FilesMutex);

    FilesLookup::iterator itor;

    elapsed(stats.filesLookupTimes, [&] {
      itor = m_FilesLookup.find(fileNameLower);
    });

    if (itor != m_FilesLookup.end()) {
      lock.unlock();
      ++stats.fileExists;
      fe = m_FileRegister->getFile(itor->second);
    } else {
      ++stats.fileCreate;
      fe = m_FileRegister->createFile(std::wstring(fileName.begin(), fileName.end()),
                                      this, stats);

      elapsed(stats.addFileTimes, [&] {
        addFileToList(std::move(fileNameLower), fe->getIndex());
      });

      // fileNameLower has moved from this point
    }
  }

  elapsed(stats.addOriginToFileTimes, [&] {
    fe->addOrigin(origin.getID(), fileTime, archive, order);
  });

  elapsed(stats.addFileToOriginTimes, [&] {
    origin.addFile(fe->getIndex());
  });

  return fe;
}

FileEntryPtr DirectoryEntry::insert(env::File& file, FilesOrigin& origin,
                                    std::wstring_view archive, int order,
                                    DirectoryStats& stats)
{
  FileEntryPtr fe;

  {
    std::unique_lock lock(m_FilesMutex);

    FilesMap::iterator itor;

    elapsed(stats.filesLookupTimes, [&] {
      itor = m_Files.find(file.lcname);
    });

    if (itor != m_Files.end()) {
      lock.unlock();
      ++stats.fileExists;
      fe = m_FileRegister->getFile(itor->second);
    } else {
      ++stats.fileCreate;
      fe = m_FileRegister->createFile(std::move(file.name), this, stats);
      // file.name has been moved from this point

      elapsed(stats.addFileTimes, [&] {
        addFileToList(std::move(file.lcname), fe->getIndex());
      });

      // file.lcname has been moved from this point
    }
  }

  elapsed(stats.addOriginToFileTimes, [&] {
    fe->addOrigin(origin.getID(), file.lastModified, archive, order);
  });

  elapsed(stats.addFileToOriginTimes, [&] {
    origin.addFile(fe->getIndex());
  });

  return fe;
}

struct DirectoryEntry::Context
{
  FilesOrigin& origin;
  DirectoryStats& stats;
  std::stack<DirectoryEntry*> current;
};

void DirectoryEntry::addFiles(env::DirectoryWalker& walker, FilesOrigin& origin,
                              const std::wstring& path, DirectoryStats& stats)
{
  Context cx = {origin, stats};
  cx.current.push(this);

  walker.forEachEntry(
      path, &cx,
      [](void* pcx, std::wstring_view path) {
        onDirectoryStart((Context*)pcx, path);
      },

      [](void* pcx, std::wstring_view path) {
        onDirectoryEnd((Context*)pcx, path);
      },

      [](void* pcx, std::wstring_view path, FILETIME ft, uint64_t) {
        onFile((Context*)pcx, path, ft);
      });
}

void DirectoryEntry::onDirectoryStart(Context* cx, std::wstring_view path)
{
  elapsed(cx->stats.dirTimes, [&] {
    auto* sd =
        cx->current.top()->getSubDirectory(path, true, cx->stats, cx->origin.getID());

    cx->current.push(sd);
  });
}

void DirectoryEntry::onDirectoryEnd(Context* cx, std::wstring_view path)
{
  elapsed(cx->stats.dirTimes, [&] {
    cx->current.pop();
  });
}

void DirectoryEntry::onFile(Context* cx, std::wstring_view path, FILETIME ft)
{
  elapsed(cx->stats.fileTimes, [&] {
    cx->current.top()->insert(path, cx->origin, ft, L"", -1, cx->stats);
  });
}

void DirectoryEntry::addFiles(FilesOrigin& origin, const BSA::Folder::Ptr archiveFolder,
                              FILETIME fileTime, const std::wstring& archiveName,
                              int order, DirectoryStats& stats)
{
  // add files
  const auto fileCount = archiveFolder->getNumFiles();
  for (unsigned int i = 0; i < fileCount; ++i) {
    const BSA::File::Ptr file = archiveFolder->getFile(i);

    auto f = insert(ToWString(file->getName(), true), origin, fileTime, archiveName,
                    order, stats);

    if (f) {
      if (file->getUncompressedFileSize() > 0) {
        f->setFileSize(file->getFileSize(), file->getUncompressedFileSize());
      } else {
        f->setFileSize(file->getFileSize(), FileEntry::NoFileSize);
      }
    }
  }

  // recurse into subdirectories
  const auto dirCount = archiveFolder->getNumSubFolders();
  for (unsigned int i = 0; i < dirCount; ++i) {
    const BSA::Folder::Ptr folder = archiveFolder->getSubFolder(i);

    DirectoryEntry* folderEntry = getSubDirectoryRecursive(
        ToWString(folder->getName(), true), true, stats, origin.getID());

    folderEntry->addFiles(origin, folder, fileTime, archiveName, order, stats);
  }
}

DirectoryEntry* DirectoryEntry::getSubDirectory(std::wstring_view name, bool create,
                                                DirectoryStats& stats, int originID)
{
  std::wstring nameLc = ToLowerCopy(name);

  std::scoped_lock lock(m_SubDirMutex);

  SubDirectoriesLookup::iterator itor;
  elapsed(stats.subdirLookupTimes, [&] {
    itor = m_SubDirectoriesLookup.find(nameLc);
  });

  if (itor != m_SubDirectoriesLookup.end()) {
    ++stats.subdirExists;
    return itor->second;
  }

  if (create) {
    ++stats.subdirCreate;

    auto* entry = new DirectoryEntry(std::wstring(name.begin(), name.end()), this,
                                     originID, m_FileRegister, m_OriginConnection);

    elapsed(stats.addDirectoryTimes, [&] {
      addDirectoryToList(entry, std::move(nameLc));
      // nameLc is moved from this point
    });

    return entry;
  } else {
    return nullptr;
  }
}

DirectoryEntry* DirectoryEntry::getSubDirectory(env::Directory& dir, bool create,
                                                DirectoryStats& stats, int originID)
{
  SubDirectoriesLookup::iterator itor;

  std::scoped_lock lock(m_SubDirMutex);

  elapsed(stats.subdirLookupTimes, [&] {
    itor = m_SubDirectoriesLookup.find(dir.lcname);
  });

  if (itor != m_SubDirectoriesLookup.end()) {
    ++stats.subdirExists;
    return itor->second;
  }

  if (create) {
    ++stats.subdirCreate;

    auto* entry = new DirectoryEntry(std::move(dir.name), this, originID,
                                     m_FileRegister, m_OriginConnection);
    // dir.name is moved from this point

    elapsed(stats.addDirectoryTimes, [&] {
      addDirectoryToList(entry, std::move(dir.lcname));
    });

    // dir.lcname is moved from this point

    return entry;
  } else {
    return nullptr;
  }
}

DirectoryEntry* DirectoryEntry::getSubDirectoryRecursive(const std::wstring& path,
                                                         bool create,
                                                         DirectoryStats& stats,
                                                         int originID)
{
  if (path.length() == 0) {
    // path ended with a backslash?
    return this;
  }

  const size_t pos = path.find_first_of(L"\\/");

  if (pos == std::wstring::npos) {
    return getSubDirectory(path, create, stats);
  } else {
    DirectoryEntry* nextChild =
        getSubDirectory(path.substr(0, pos), create, stats, originID);

    if (nextChild == nullptr) {
      return nullptr;
    } else {
      return nextChild->getSubDirectoryRecursive(path.substr(pos + 1), create, stats,
                                                 originID);
    }
  }
}

void DirectoryEntry::removeDirRecursive()
{
  while (!m_Files.empty()) {
    m_FileRegister->removeFile(m_Files.begin()->second);
  }

  m_FilesLookup.clear();

  for (DirectoryEntry* entry : m_SubDirectories) {
    entry->removeDirRecursive();
    delete entry;
  }

  m_SubDirectories.clear();
  m_SubDirectoriesLookup.clear();
}

void DirectoryEntry::addDirectoryToList(DirectoryEntry* e, std::wstring nameLc)
{
  m_SubDirectories.insert(e);
  m_SubDirectoriesLookup.emplace(std::move(nameLc), e);
}

void DirectoryEntry::removeDirectoryFromList(SubDirectories::iterator itor)
{
  const auto* entry = *itor;

  {
    auto itor2 = std::find_if(m_SubDirectoriesLookup.begin(),
                              m_SubDirectoriesLookup.end(), [&](auto&& d) {
                                return (d.second == entry);
                              });

    if (itor2 == m_SubDirectoriesLookup.end()) {
      log::error("entry {} not in sub directories map", entry->getName());
    } else {
      m_SubDirectoriesLookup.erase(itor2);
    }
  }

  m_SubDirectories.erase(itor);
}

void DirectoryEntry::removeFileFromList(FileIndex index)
{
  auto removeFrom = [&](auto& list) {
    auto iter = std::find_if(list.begin(), list.end(), [&index](auto&& pair) {
      return (pair.second == index);
    });

    if (iter == list.end()) {
      auto f = m_FileRegister->getFile(index);

      if (f) {
        log::error("can't remove file '{}', not in directory entry '{}'", f->getName(),
                   getName());
      } else {
        log::error("can't remove file with index {}, not in directory entry '{}' and "
                   "not in register",
                   index, getName());
      }
    } else {
      list.erase(iter);
    }
  };

  removeFrom(m_FilesLookup);
  removeFrom(m_Files);
}

void DirectoryEntry::removeFilesFromList(const std::set<FileIndex>& indices)
{
  for (auto iter = m_Files.begin(); iter != m_Files.end();) {
    if (indices.find(iter->second) != indices.end()) {
      iter = m_Files.erase(iter);
    } else {
      ++iter;
    }
  }

  for (auto iter = m_FilesLookup.begin(); iter != m_FilesLookup.end();) {
    if (indices.find(iter->second) != indices.end()) {
      iter = m_FilesLookup.erase(iter);
    } else {
      ++iter;
    }
  }
}

void DirectoryEntry::addFileToList(std::wstring fileNameLower, FileIndex index)
{
  // the lookup map stores views into the (node-based) m_Files keys: no copy
  const std::wstring& stored = m_Files.emplace(std::move(fileNameLower), index).first->first;
  m_FilesLookup.emplace(std::wstring_view(stored), index);
}

struct DumpFailed : public std::runtime_error
{
  using runtime_error::runtime_error;
};

void DirectoryEntry::dump(const std::wstring& file) const
{
  try {
    std::FILE* f = nullptr;
    auto e       = _wfopen_s(&f, file.c_str(), L"wb");

    if (e != 0 || !f) {
      throw DumpFailed(std::format("failed to open, {} ({})", std::strerror(e), e));
    }

    Guard g([&] {
      std::fclose(f);
    });

    dump(f, L"Data");
  } catch (DumpFailed& e) {
    log::error("failed to write list to '{}': {}",
               QString::fromStdWString(file).toStdString(), e.what());
  }
}

void DirectoryEntry::dump(std::FILE* f, const std::wstring& parentPath) const
{
  {
    std::scoped_lock lock(m_FilesMutex);

    for (auto&& index : m_Files) {
      const auto file = m_FileRegister->getFile(index.second);
      if (!file) {
        continue;
      }

      if (file->isFromArchive()) {
        // TODO: don't list files from archives. maybe make this an option?
        continue;
      }

      const auto& o   = m_OriginConnection->getByID(file->getOrigin());
      const auto path = parentPath + L"\\" + file->getName();
      const auto line = path + L"\t(" + o.getName() + L")\r\n";

      const auto lineu8 = MOShared::ToString(line, true);

      if (std::fwrite(lineu8.data(), lineu8.size(), 1, f) != 1) {
        const auto e = errno;
        throw DumpFailed(std::format("failed to write, {} ({})", std::strerror(e), e));
      }
    }
  }

  {
    std::scoped_lock lock(m_SubDirMutex);
    for (auto&& d : m_SubDirectories) {
      const auto path = parentPath + L"\\" + d->m_Name;
      d->dump(f, path);
    }
  }
}

}  // namespace MOShared
