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
#pragma once

#include <directory_tree.h>
#include <cstring>
#include <ostream>
#include <stdexcept>

namespace usvfs {

//typedef boost::interprocess::basic_string<char, std::char_traits<char>, shared::CharAllocatorT> StringT;

namespace shared {
  static const TreeFlags FLAG_CREATETARGET = FLAG_FIRSTUSERFLAG + 0x00;
}


struct RedirectionDataLocal {

  RedirectionDataLocal(const char *target)
    : linkTarget(target)
  {}

  RedirectionDataLocal(const std::string &target)
    : linkTarget(target)
  {}

  std::string linkTarget;
};


// Shared-memory string pool for redirection link targets.
// Every node previously allocated its own StringT (full path, ~100 B), costing
// ~199k allocations per batch. Chunks are append-only and addressed by relative
// offsets, so they stay valid across processes and across segment reassign()
// (copyTree re-populates the destination segment's pool).
struct LinkTargetPool {
  static constexpr std::uint32_t kChunkSize = 1024 * 1024;
  struct Chunk {
    shared::OffsetPtrT<Chunk> next;
    std::uint32_t used = 0;
    char data[kChunkSize - 16];
  };
  shared::OffsetPtrT<Chunk> head;

  const char *store(const char *s, std::size_t len, shared::SegmentManagerT *sm)
  {
    if (len == 0) return "";
    if (len + 1 > kChunkSize - 16) {
      throw std::length_error("link target exceeds pool chunk size");
    }
    Chunk *c = head.get();
    if (c == nullptr || c->used + len + 1 > kChunkSize - 16) {
      Chunk *nc = sm->construct<Chunk>(bi::anonymous_instance)();
      nc->next = c;
      nc->used = 0;
      head = nc;
      c = nc;
    }
    char *dst = c->data + c->used;
    std::memcpy(dst, s, len);
    dst[len] = '\0';
    c->used += static_cast<std::uint32_t>(len + 1);
    return dst;
  }
};

struct SharedStringRef {
  shared::OffsetPtrT<const char> ptr;
  std::uint32_t len = 0;

  SharedStringRef() = default;

  static LinkTargetPool *poolFor(shared::SegmentManagerT *sm)
  {
    // Cache the named pool per segment (address + size distinguishes a fresh
    // segment after reassign(), which may reuse the same base address).
    thread_local shared::SegmentManagerT *lastSm = nullptr;
    thread_local std::size_t lastSize = 0;
    thread_local LinkTargetPool *lastPool = nullptr;
    const std::size_t smSize = sm->get_size();
    if (lastSm != sm || lastSize != smSize || lastPool == nullptr) {
      lastSm = sm;
      lastSize = smSize;
      lastPool = sm->find_or_construct<LinkTargetPool>("LinkTargetPool")();
    }
    return lastPool;
  }

  SharedStringRef(const char *s, const shared::VoidAllocatorT &allocator)
  {
    if (s == nullptr || *s == '\0') return;
    const std::size_t n = std::strlen(s);
    auto *sm = allocator.get_segment_manager();
    ptr = poolFor(sm)->store(s, n, sm);
    len = static_cast<std::uint32_t>(n);
  }

  const char *c_str() const { return ptr.get() != nullptr ? ptr.get() : ""; }
  std::size_t length() const { return len; }
  std::size_t size() const { return len; }
  bool empty() const { return len == 0; }
};

inline std::ostream &operator<<(std::ostream &stream, const SharedStringRef &ref)
{
  return stream << ref.c_str();
}

struct RedirectionData {

  RedirectionData(const RedirectionData &reference, const shared::VoidAllocatorT &allocator)
    : linkTarget(reference.linkTarget.c_str(), allocator)
  {}

  RedirectionData(const RedirectionDataLocal &reference, const shared::VoidAllocatorT &allocator)
    : linkTarget(reference.linkTarget.c_str(), allocator)
  {}

  RedirectionData(const char *target, const shared::VoidAllocatorT &allocator)
    : linkTarget(target, allocator)
  {}

  SharedStringRef linkTarget;

};


std::ostream &operator<<(std::ostream &stream, const RedirectionData &data);


template <> inline void shared::dataAssign<RedirectionData>(
    RedirectionData &destination, const RedirectionData &source,
    const shared::VoidAllocatorT &allocator)
{
  destination.linkTarget = SharedStringRef(source.linkTarget.c_str(), allocator);
}

template <> inline RedirectionData shared::createDataEmpty<RedirectionData>(const VoidAllocatorT &allocator)
{
  return RedirectionData("", allocator);
}


// lightweight reference to an already-built, null-terminated link target;
// avoids the intermediate RedirectionDataLocal std::string copy per entry
struct RedirectionDataView {
  const char *target;
};

template <typename T>
struct shared::SHMDataCreator<RedirectionData, T> {
  static RedirectionData create(T source, const VoidAllocatorT &allocator) {
    return RedirectionData(source, allocator);
  }
};

template <>
struct shared::SHMDataCreator<RedirectionData, RedirectionDataView> {
  static RedirectionData create(RedirectionDataView source, const VoidAllocatorT &allocator) {
    return RedirectionData(source.target, allocator);
  }
};

template <>
struct shared::SHMDataCreator<RedirectionData, RedirectionData> {
  static RedirectionData create(const RedirectionData &source, const VoidAllocatorT &allocator) {
    return RedirectionData(source, allocator);
  }
};

typedef shared::DirectoryTree<RedirectionData> RedirectionTree;
typedef shared::TreeContainer<RedirectionTree> RedirectionTreeContainer;


}
