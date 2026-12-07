//
// Ath - The Distributed Filesystem
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "ath/fs/write_buffer.h"

#include <algorithm>
#include <cstdint>
#include <iterator>
#include <utility>

namespace ath::fs {

void WriteBuffer::add(uint64_t offset, std::span<const uint8_t> bytes) {
  if (bytes.empty()) return;
  const uint64_t end = offset + bytes.size();
  // Every range that overlaps or touches [offset, end) is folded into one.
  uint64_t start = offset;
  uint64_t last = end;
  auto first = _ranges.lower_bound(offset);
  if (first != _ranges.begin()) {
    const auto before = std::prev(first);
    if (before->first + before->second.size() >= offset) first = before;
  }
  auto it = first;
  while (it != _ranges.end() && it->first <= end) {
    start = std::min(start, it->first);
    last = std::max(last, it->first + it->second.size());
    ++it;
  }
  data::Bytes joined(last - start);
  for (auto old = first; old != it; ++old) {
    std::copy(old->second.begin(), old->second.end(), joined.begin() + static_cast<std::ptrdiff_t>(old->first - start));
    _bytes -= old->second.size();
  }
  std::copy(bytes.begin(), bytes.end(), joined.begin() + static_cast<std::ptrdiff_t>(offset - start));
  _ranges.erase(first, it);
  _bytes += joined.size();
  _ranges.emplace(start, std::move(joined));
}

void WriteBuffer::overlay(uint64_t offset, std::span<uint8_t> out) const {
  if (out.empty()) return;
  const uint64_t end = offset + out.size();
  auto it = _ranges.upper_bound(offset);
  if (it != _ranges.begin()) it = std::prev(it);
  for (; it != _ranges.end() && it->first < end; ++it) {
    const uint64_t from = std::max(offset, it->first);
    const uint64_t to = std::min(end, it->first + it->second.size());
    if (from >= to) continue;
    std::copy_n(it->second.begin() + static_cast<std::ptrdiff_t>(from - it->first), to - from, out.begin() + static_cast<std::ptrdiff_t>(from - offset));
  }
}

void WriteBuffer::truncate(uint64_t size) { drop(size, UINT64_MAX - size); }

void WriteBuffer::drop(uint64_t offset, uint64_t length) {
  if (length == 0) return;
  const uint64_t end = offset + length;
  auto it = _ranges.upper_bound(offset);
  if (it != _ranges.begin()) it = std::prev(it);
  Ranges kept;
  while (it != _ranges.end() && it->first < end) {
    const uint64_t start = it->first;
    const uint64_t stop = start + it->second.size();
    if (stop <= offset) {
      ++it;
      continue;
    }
    if (start < offset) kept.emplace(start, data::Bytes(it->second.begin(), it->second.begin() + static_cast<std::ptrdiff_t>(offset - start)));
    if (stop > end) kept.emplace(end, data::Bytes(it->second.begin() + static_cast<std::ptrdiff_t>(end - start), it->second.end()));
    _bytes -= it->second.size();
    it = _ranges.erase(it);
  }
  for (auto& [at, bytes] : kept) {
    _bytes += bytes.size();
    _ranges.emplace(at, std::move(bytes));
  }
}

WriteBuffer WriteBuffer::slice(uint64_t offset, uint64_t length) const {
  WriteBuffer out;
  if (length == 0) return out;
  const uint64_t end = offset + length;
  auto it = _ranges.upper_bound(offset);
  if (it != _ranges.begin()) it = std::prev(it);
  for (; it != _ranges.end() && it->first < end; ++it) {
    const uint64_t from = std::max(offset, it->first);
    const uint64_t to = std::min(end, it->first + it->second.size());
    if (from >= to) continue;
    const auto begin = it->second.begin() + static_cast<std::ptrdiff_t>(from - it->first);
    out._ranges.emplace(from, data::Bytes(begin, begin + static_cast<std::ptrdiff_t>(to - from)));
    out._bytes += to - from;
  }
  return out;
}

WriteBuffer::Ranges WriteBuffer::take() {
  _bytes = 0;
  return std::exchange(_ranges, Ranges{});
}

void WriteBuffer::restore(const Ranges& ranges) {
  WriteBuffer newer = std::move(*this);
  *this = WriteBuffer{};
  for (const auto& [offset, bytes] : ranges) add(offset, bytes);
  for (const auto& [offset, bytes] : newer._ranges) add(offset, bytes);
}

uint64_t WriteBuffer::end() const noexcept {
  if (_ranges.empty()) return 0;
  const auto& last = *_ranges.rbegin();
  return last.first + last.second.size();
}

}  // namespace ath::fs
