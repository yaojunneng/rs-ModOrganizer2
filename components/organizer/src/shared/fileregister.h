#ifndef MO_REGISTER_FILESREGISTER_INCLUDED
#define MO_REGISTER_FILESREGISTER_INCLUDED

#include "fileregisterfwd.h"
#include <boost/shared_ptr.hpp>
#include <mutex>

namespace MOShared
{

class FileRegister
{
public:
  FileRegister(boost::shared_ptr<OriginConnection> originConnection);

  // noncopyable
  FileRegister(const FileRegister&)            = delete;
  FileRegister& operator=(const FileRegister&) = delete;

  bool indexValid(FileIndex index) const;

  FileEntryPtr createFile(std::wstring name, DirectoryEntry* parent,
                          DirectoryStats& stats);

  // same as createFile() without locking: only valid while the register is not
  // shared with other threads (used by the single-threaded Rust tree builder)
  FileEntryPtr createFileSingle(std::wstring name, DirectoryEntry* parent,
                                DirectoryStats& stats);

  // parallel Rust tree builder: pre-size the register once, then each thread
  // writes the slot for the index it obtained from the atomic counter
  void reserveFiles(std::size_t count);
  FileEntryPtr createFileConcurrent(std::wstring name, DirectoryEntry* parent,
                                    DirectoryStats& stats);

  FileEntryPtr getFile(FileIndex index) const;

  size_t highestCount() const
  {
    std::scoped_lock lock(m_Mutex);
    return m_Files.size();
  }

  bool removeFile(FileIndex index);
  void removeOrigin(FileIndex index, OriginID originID);
  void removeOriginMulti(std::set<FileIndex> indices, OriginID originID);

  void sortOrigins();

  // Rust refresher path: sort only the files whose origin list was modified
  // by later addOrigin() calls (steal files / BSA archives). Calling the full
  // sortOrigins() on every file is unnecessary for the already-sorted Rust
  // loose entries.
  void sortMarkedOrigins();

private:
  using FileMap = std::deque<FileEntryPtr>;

  mutable std::mutex m_Mutex;
  FileMap m_Files;
  boost::shared_ptr<OriginConnection> m_OriginConnection;
  std::atomic<FileIndex> m_NextIndex;

  void unregisterFile(FileEntryPtr file);
  FileIndex generateIndex();
};

}  // namespace MOShared

#endif  // MO_REGISTER_FILESREGISTER_INCLUDED
