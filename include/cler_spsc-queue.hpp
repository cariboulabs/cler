// Copyright (c) 2024 Andrew Drogalis
//
// Permission is hereby granted, free of charge, to any person obtaining a copy
// of this software and associated documentation files (the "Software"), to deal
// in the Software without restriction, including without limitation the rights
// to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
// copies of the Software, and to permit persons to whom the Software is
// furnished to do so, subject to the following conditions:
//
// The above copyright notice and this permission notice shall be included in
// all copies or substantial portions of the Software.

#ifndef DRO_SPSC_QUEUE
#define DRO_SPSC_QUEUE

#include <algorithm>   // for std::copy_n
#include <array>       // for std::array
#include <atomic>      // for atomic, memory_order
#include <cstddef>     // for size_t
#include <limits>      // for numeric_limits
#include <new>         // for std::hardware_destructive_interference_size
#include <memory>      // for std::allocator_traits
#include <type_traits> // for std::is_default_constructible
#include <utility>     // for forward
#include <cstring>     // for std::memcpy
#include <cassert>     // for assert
#include "cler_platform.hpp"

// Include platform-specific virtual memory support
#if defined(__linux__) || defined(__APPLE__) || defined(__FreeBSD__)
    #include "virtual_memory/cler_vmem_posix.hpp"
#else
    #include "virtual_memory/cler_vmem_none.hpp"
#endif

namespace dro {

namespace details {

// Use platform-aware cache line size from cler_platform.hpp
static constexpr std::size_t cacheLineSize = cler::platform::cache_line_size;

static constexpr std::size_t MAX_BYTES_ON_STACK = 2'097'152; // 2 MBs

 static constexpr std::size_t DOUBLY_MAPPED_MIN_SIZE = 4096; // 4 Kbs

// C++17 version using type traits
template <typename T>
using SPSC_Type = std::enable_if_t<
    std::is_default_constructible<T>::value &&
    std::is_nothrow_destructible<T>::value &&
    (std::is_move_assignable_v<T> || std::is_copy_assignable_v<T>)
>;

// C++17 version using type traits
template <typename T, typename... Args>
using SPSC_NoThrow_Type = std::enable_if_t<
    std::is_nothrow_constructible_v<T, Args &&...> &&
    ((std::is_nothrow_copy_assignable_v<T> && std::is_copy_assignable_v<T>) ||
     (std::is_nothrow_move_assignable_v<T> && std::is_move_assignable_v<T>))
>;

// Prevents Stack Overflow - C++17 version
template <typename T, std::size_t N>
using MAX_STACK_SIZE = std::enable_if_t<(N <= (MAX_BYTES_ON_STACK / sizeof(T)))>;

// Enhanced heap buffer that tries doubly mapped first, falls back to standard
template <typename T, typename Allocator = std::allocator<T>,
          typename = SPSC_Type<T>>
struct AdaptiveHeapBuffer {
  const std::size_t capacity_;           // Always page-aligned when DBF is used
  T* buffer_;
  [[no_unique_address]] Allocator allocator_;
  bool is_doubly_mapped_ = false;
  // Software mirror when the OS cannot double-map (wasm, exotic kernels): three halves.
  // [0,cap) is the ring; write_dbf lets the writer overflow into [cap,2cap) and commit_write
  // folds that tail back; read_dbf linearizes a window that crosses the end into [2cap,3cap).
  // Costs a copy at the wrap only; the two sides never touch each other's spare half.
  bool is_mirrored_ = false;

  static constexpr std::size_t padding = ((cacheLineSize - 1) / sizeof(T)) + 1;
  static constexpr std::size_t MAX_SIZE_T = std::numeric_limits<std::size_t>::max();

  // Get the actual mapped size (for doubly-mapped buffers)
  std::size_t get_mapped_size() const noexcept {
    return is_doubly_mapped_ ? vmem_allocation_.size() : 0;
  }

private:
  cler::vmem::DoublyMappedAllocation vmem_allocation_;
  T* raw_allocation_ = nullptr;  // For standard allocation cleanup
  
public:
  explicit AdaptiveHeapBuffer(const std::size_t capacity,
                             const Allocator &allocator = Allocator())
      : capacity_([&]() -> std::size_t {
          // +1 prevents live lock e.g. reader and writer share 1 slot for size 1
          const std::size_t requested_capacity = capacity + 1;
          const std::size_t buffer_bytes = requested_capacity * sizeof(T);
          
          // If DBF is possible, align capacity to page boundary
          if (cler::platform::supports_doubly_mapped_buffers() &&
              buffer_bytes >= DOUBLY_MAPPED_MIN_SIZE) {
            const std::size_t page_size = cler::platform::get_page_size();
            const std::size_t aligned_bytes = ((buffer_bytes + page_size - 1) / page_size) * page_size;
            if (aligned_bytes % sizeof(T) == 0) {
              return aligned_bytes / sizeof(T);  // Return page-aligned capacity
            }
          }
          return requested_capacity;  // Return regular capacity
        }()),
        buffer_(nullptr), 
        allocator_(allocator) {
    assert(capacity >= 1 && "Capacity must be a positive number; Heap allocations require capacity argument");
    // (2 * padding) is for preventing cache contention between adjacent memory
    assert(capacity_ <= MAX_SIZE_T - (2 * padding) && "Capacity with padding exceeds std::size_t. Reduce size of queue.");
    
    const std::size_t buffer_bytes = capacity_ * sizeof(T);
    
    // Try doubly mapped allocation for buffers ≥32KB (typical SDR buffer size)
    if (cler::platform::supports_doubly_mapped_buffers() &&
        buffer_bytes >= DOUBLY_MAPPED_MIN_SIZE &&
        buffer_bytes % cler::platform::get_page_size() == 0) {
      
      // capacity_ is already page-aligned from the lambda above
      if (vmem_allocation_.create(buffer_bytes)) {
        buffer_ = static_cast<T*>(vmem_allocation_.data());
        if (buffer_) {
          is_doubly_mapped_ = true;
          
          // Initialize ALL elements up to capacity_
          if constexpr (!std::is_trivially_constructible_v<T>) {
            for (std::size_t i = 0; i < capacity_; ++i) {
              std::allocator_traits<Allocator>::construct(allocator_, buffer_ + i);
            }
          }
          return; // Success!
        }
      }
    }
    
    // Fallback to standard heap allocation WITH padding
    is_mirrored_ = buffer_bytes >= DOUBLY_MAPPED_MIN_SIZE;
    const std::size_t total_size = (is_mirrored_ ? 3 * capacity_ : capacity_) + (2 * padding);
    raw_allocation_ = std::allocator_traits<Allocator>::allocate(allocator_, total_size);
    
    // Initialize all elements including padding
    if constexpr (!std::is_trivially_constructible_v<T>) {
      for (std::size_t i = 0; i < total_size; ++i) {
        std::allocator_traits<Allocator>::construct(allocator_, raw_allocation_ + i);
      }
    }
    
    // Adjust buffer to skip initial padding
    buffer_ = raw_allocation_ + padding;
  }

  ~AdaptiveHeapBuffer() {
    if (is_doubly_mapped_) {
      // Destroy elements in doubly mapped buffer up to capacity_
      if constexpr (!std::is_trivially_destructible_v<T>) {
        for (std::size_t i = 0; i < capacity_; ++i) {
          std::allocator_traits<Allocator>::destroy(allocator_, buffer_ + i);
        }
      }
      // vmem_allocation_ destructor will clean up mmap
    } else if (raw_allocation_) {
      // Standard heap buffer cleanup
      const std::size_t total_size = (is_mirrored_ ? 3 * capacity_ : capacity_) + (2 * padding);
      
      // Destroy all elements including padding
      if constexpr (!std::is_trivially_destructible_v<T>) {
        for (std::size_t i = 0; i < total_size; ++i) {
          std::allocator_traits<Allocator>::destroy(allocator_, raw_allocation_ + i);
        }
      }
      std::allocator_traits<Allocator>::deallocate(allocator_, raw_allocation_, total_size);
    }
  }
  
  // Non-Copyable and Non-Movable
  AdaptiveHeapBuffer(const AdaptiveHeapBuffer &lhs) = delete;
  AdaptiveHeapBuffer &operator=(const AdaptiveHeapBuffer &lhs) = delete;
  AdaptiveHeapBuffer(AdaptiveHeapBuffer &&lhs) = delete;
  AdaptiveHeapBuffer &operator=(AdaptiveHeapBuffer &&lhs) = delete;
};

// Memory Allocated on the Stack
template <typename T, std::size_t N, typename Allocator = std::allocator<T>,
          typename = SPSC_Type<T>>
struct StackBuffer {
  // +1 prevents live lock e.g. reader and writer share 1 slot for size 1
  static constexpr std::size_t capacity_{N + 1};
  static constexpr std::size_t padding = ((cacheLineSize - 1) / sizeof(T)) + 1;
  // (2 * padding) is for preventing cache contention between adjacent memory
  std::array<T, capacity_ + (2 * padding)> buffer_;
  bool is_doubly_mapped_ = false;  // Always false for stack buffers
  bool is_mirrored_ = false;

  explicit StackBuffer(const std::size_t capacity,
                       [[maybe_unused]] const Allocator &allocator = Allocator()) {
    assert(capacity == 0 && "Capacity in constructor is ignored for stack allocations");
  }

  ~StackBuffer() = default;
  // Non-Copyable and Non-Movable
  StackBuffer(const StackBuffer &lhs) = delete;
  StackBuffer &operator=(const StackBuffer &lhs) = delete;
  StackBuffer(StackBuffer &&lhs) = delete;
  StackBuffer &operator=(StackBuffer &&lhs) = delete;
};

} // namespace details

template <typename T, std::size_t N = 0,
          typename Allocator = std::allocator<T>,
          typename = details::SPSC_Type<T>,
          typename = details::MAX_STACK_SIZE<T, N>>
class SPSCQueue
    : public std::conditional_t<N == 0, details::AdaptiveHeapBuffer<T, Allocator>,
                                details::StackBuffer<T, N>> {
private:
  using base_type =
      std::conditional_t<N == 0, details::AdaptiveHeapBuffer<T, Allocator>,
                         details::StackBuffer<T, N>>;
  static constexpr bool nothrow_v = 
    std::is_nothrow_constructible_v<T> &&
    ((std::is_nothrow_copy_assignable_v<T> && std::is_copy_assignable_v<T>) ||
     (std::is_nothrow_move_assignable_v<T> && std::is_move_assignable_v<T>));

  struct alignas(details::cacheLineSize) WriterCacheLine {
    std::atomic<std::size_t> writeIndex_{0};
    std::size_t readIndexCache_{0};
    std::atomic<std::size_t> cumulativeWriteCount_{0};
    std::size_t dbfLastWriteIndex_{0};
    bool dbfMirrorPending_{false};
  } writer_;

  struct alignas(details::cacheLineSize) ReaderCacheLine {
    std::atomic<std::size_t> readIndex_{0};
    std::size_t writeIndexCache_{0};
    // Cache capacity for performance
    std::size_t capacityCache_{};
    std::size_t dbfLastReadIndex_{0};
    std::atomic<std::size_t> cumulativeReadCount_{0};
  } reader_;

  // Helper to get buffer pointer with correct offset
  T* get_buffer_ptr() noexcept {
    if constexpr (N == 0) {
      // Heap buffer - padding already handled in buffer pointer
      return base_type::buffer_;
    } else {
      // Stack buffer - need to add padding offset
      return base_type::buffer_.data() + base_type::padding;
    }
  }

  const T* get_buffer_ptr() const noexcept {
    if constexpr (N == 0) {
      // Heap buffer - padding already handled in buffer pointer
      return base_type::buffer_;
    } else {
      // Stack buffer - need to add padding offset
      return base_type::buffer_.data() + base_type::padding;
    }
  }

public:
  explicit SPSCQueue(const std::size_t capacity = 0,
                     const Allocator &allocator = Allocator())
      : base_type(capacity, allocator) {
    reader_.capacityCache_ = base_type::capacity_;
  }

  ~SPSCQueue() = default;
  // Non-Copyable and Non-Movable
  SPSCQueue(const SPSCQueue &lhs) = delete;
  SPSCQueue &operator=(const SPSCQueue &lhs) = delete;
  SPSCQueue(SPSCQueue &&lhs) = delete;
  SPSCQueue &operator=(SPSCQueue &&lhs) = delete;

  // Blocking push - waits for space
  void push(const T &val) noexcept(nothrow_v) {
    const auto writeIndex = writer_.writeIndex_.load(std::memory_order_relaxed);
    const auto nextWriteIndex =
        (writeIndex == base_type::capacity_ - 1) ? 0 : writeIndex + 1;
    while (nextWriteIndex == writer_.readIndexCache_) {
      writer_.readIndexCache_ =
          reader_.readIndex_.load(std::memory_order_acquire);
    }
    write_value(writeIndex, val);
    writer_.writeIndex_.store(nextWriteIndex, std::memory_order_release);
    count_written(1);
  }

  template <typename P,
            typename = std::enable_if_t<std::is_constructible_v<T, P &&>>>
  void push(P &&val) noexcept(std::is_nothrow_constructible_v<T, P &&> &&
    ((std::is_nothrow_copy_assignable_v<T> && std::is_copy_assignable_v<T>) ||
     (std::is_nothrow_move_assignable_v<T> && std::is_move_assignable_v<T>))) {
    const auto writeIndex = writer_.writeIndex_.load(std::memory_order_relaxed);
    const auto nextWriteIndex =
        (writeIndex == base_type::capacity_ - 1) ? 0 : writeIndex + 1;
    while (nextWriteIndex == writer_.readIndexCache_) {
      writer_.readIndexCache_ =
          reader_.readIndex_.load(std::memory_order_acquire);
    }
    write_value(writeIndex, std::forward<P>(val));
    writer_.writeIndex_.store(nextWriteIndex, std::memory_order_release);
    count_written(1);
  }

  [[nodiscard]] bool try_push(const T &val) noexcept(nothrow_v) {
    const auto writeIndex = writer_.writeIndex_.load(std::memory_order_relaxed);
    const auto nextWriteIndex =
        (writeIndex == base_type::capacity_ - 1) ? 0 : writeIndex + 1;
    if (nextWriteIndex == writer_.readIndexCache_) {
      writer_.readIndexCache_ =
          reader_.readIndex_.load(std::memory_order_acquire);
      if (nextWriteIndex == writer_.readIndexCache_) {
        return false;
      }
    }
    write_value(writeIndex, val);
    writer_.writeIndex_.store(nextWriteIndex, std::memory_order_release);
    count_written(1);
    return true;
  }

  template <typename P,
            typename = std::enable_if_t<std::is_constructible_v<T, P &&>>>
  [[nodiscard]] bool
  try_push(P &&val) noexcept(std::is_nothrow_constructible_v<T, P &&> &&
    ((std::is_nothrow_copy_assignable_v<T> && std::is_copy_assignable_v<T>) ||
     (std::is_nothrow_move_assignable_v<T> && std::is_move_assignable_v<T>))) {
    const auto writeIndex = writer_.writeIndex_.load(std::memory_order_relaxed);
    const auto nextWriteIndex =
        (writeIndex == base_type::capacity_ - 1) ? 0 : writeIndex + 1;
    if (nextWriteIndex == writer_.readIndexCache_) {
      writer_.readIndexCache_ =
          reader_.readIndex_.load(std::memory_order_acquire);
      if (nextWriteIndex == writer_.readIndexCache_) {
        return false;
      }
    }
    write_value(writeIndex, std::forward<P>(val));
    writer_.writeIndex_.store(nextWriteIndex, std::memory_order_release);
    count_written(1);
    return true;
  }

  void pop(T &val) noexcept(nothrow_v) {
    const auto readIndex = reader_.readIndex_.load(std::memory_order_relaxed);
    // Loop while waiting for writer to enqueue
    while (readIndex == reader_.writeIndexCache_) {
      reader_.writeIndexCache_ =
          writer_.writeIndex_.load(std::memory_order_acquire);
    }
    val = read_value(readIndex);
    const auto nextReadIndex =
        (readIndex == reader_.capacityCache_ - 1) ? 0 : readIndex + 1;
    reader_.readIndex_.store(nextReadIndex, std::memory_order_release);
    reader_.cumulativeReadCount_.store(
        reader_.cumulativeReadCount_.load(std::memory_order_relaxed) + 1,
        std::memory_order_relaxed);
  }

  [[nodiscard]] bool try_pop(T &val) noexcept(nothrow_v) {
    const auto readIndex = reader_.readIndex_.load(std::memory_order_relaxed);
    // Check writer cache and if actually equal then fail to read
    if (readIndex == reader_.writeIndexCache_) {
      reader_.writeIndexCache_ =
          writer_.writeIndex_.load(std::memory_order_acquire);
      if (readIndex == reader_.writeIndexCache_) {
        return false;
      }
    }
    val = read_value(readIndex);
    const auto nextReadIndex =
        (readIndex == reader_.capacityCache_ - 1) ? 0 : readIndex + 1;
    reader_.readIndex_.store(nextReadIndex, std::memory_order_release);
    reader_.cumulativeReadCount_.store(
        reader_.cumulativeReadCount_.load(std::memory_order_relaxed) + 1,
        std::memory_order_relaxed);
    return true;
  }

  // Drops everything queued. Only when neither side is running.
  void reset() noexcept {
    const auto writeIndex = writer_.writeIndex_.load(std::memory_order_acquire);
    reader_.readIndex_.store(writeIndex, std::memory_order_release);
    reader_.writeIndexCache_ = writeIndex;
    reader_.dbfLastReadIndex_ = writeIndex;
    writer_.readIndexCache_ = writeIndex;
  }

  [[nodiscard]] std::size_t size() const noexcept {
    const auto writeIndex = writer_.writeIndex_.load(std::memory_order_acquire);
    const auto readIndex = reader_.readIndex_.load(std::memory_order_acquire);
    // This method prevents conversion to std::ptrdiff_t (a signed type)
    if (writeIndex >= readIndex) {
      return writeIndex - readIndex;
    }
    return (base_type::capacity_ - readIndex) + writeIndex;
  }

  [[nodiscard]] bool empty() const noexcept {
    return writer_.writeIndex_.load(std::memory_order_acquire) ==
           reader_.readIndex_.load(std::memory_order_acquire);
  }

  [[nodiscard]] std::size_t capacity() const noexcept {
    return base_type::capacity_ - 1;
  }

  [[nodiscard]] std::size_t space() const noexcept {
    return capacity() - size();
  }

  [[nodiscard]] std::size_t producer_thread_cumulative_write_count() const noexcept {
    return writer_.cumulativeWriteCount_.load(std::memory_order_relaxed);
  }

  [[nodiscard]] std::size_t consumer_thread_cumulative_read_count() const noexcept {
    return reader_.cumulativeReadCount_.load(std::memory_order_relaxed);
  }

  // Check if this queue uses doubly-mapped memory
  bool is_doubly_mapped() const noexcept {
    if constexpr (N == 0) {
      return base_type::is_doubly_mapped_;
    }
    return false;
  }

  std::size_t writeN(const T* src, std::size_t count) noexcept(nothrow_v) {
    static_assert(std::is_trivially_copyable_v<T>, 
                  "writeN requires trivially copyable types");
    const auto capacity = base_type::capacity_;
    auto writeIndex     = writer_.writeIndex_.load(std::memory_order_relaxed);

    auto readIndexCache = reader_.readIndex_.load(std::memory_order_acquire);
    writer_.readIndexCache_ = readIndexCache;

    std::size_t space;
    if (readIndexCache > writeIndex) {
      space = readIndexCache - writeIndex - 1;
    } else {
      space = capacity - writeIndex + readIndexCache - 1;
    }

    const std::size_t toWrite = std::min(count, space);
    if (toWrite == 0) return 0;

    const std::size_t firstChunk = std::min(toWrite, capacity - writeIndex);
    T* buffer = get_buffer_ptr();

    std::memcpy(&buffer[writeIndex], src, firstChunk * sizeof(T));

    if (firstChunk < toWrite) {
      std::memcpy(&buffer[0], src + firstChunk, (toWrite - firstChunk) * sizeof(T));
    }

    writer_.writeIndex_.store(advance(writeIndex, toWrite), std::memory_order_release);
    count_written(toWrite);
    return toWrite;
  }

  std::size_t readN(T* dst, std::size_t count) noexcept(nothrow_v) {
    static_assert(std::is_trivially_copyable_v<T>, 
                  "readN requires trivially copyable types");
    const auto capacity = base_type::capacity_;

    auto readIndex  = reader_.readIndex_.load(std::memory_order_relaxed);
    auto writeIndex = writer_.writeIndex_.load(std::memory_order_acquire);
    reader_.writeIndexCache_ = writeIndex;

    std::size_t available;
    if (writeIndex >= readIndex) {
      available = writeIndex - readIndex;
    } else {
      available = capacity - readIndex + writeIndex;
    }

    const std::size_t toRead = std::min(count, available);
    if (toRead == 0) return 0;

    const std::size_t firstChunk = std::min(toRead, capacity - readIndex);
    const T* buffer = get_buffer_ptr();

    std::memcpy(dst, &buffer[readIndex], firstChunk * sizeof(T));

    if (firstChunk < toRead) {
      std::memcpy(dst + firstChunk, &buffer[0], (toRead - firstChunk) * sizeof(T));
    }

    const auto nextReadIndex = advance(readIndex, toRead);
    reader_.readIndex_.store(nextReadIndex, std::memory_order_release);
    reader_.cumulativeReadCount_.store(
        reader_.cumulativeReadCount_.load(std::memory_order_relaxed) + toRead,
        std::memory_order_relaxed);

    return toRead;
  }

  std::size_t peek_write(T*& ptr1, std::size_t& size1, T*& ptr2, std::size_t& size2) noexcept {
    if constexpr (N == 0) {
      writer_.dbfMirrorPending_ = false; // a peek_write span is committed as-is; only write_dbf spans fold
    }
    const auto capacity = base_type::capacity_;
    const auto writeIndex = writer_.writeIndex_.load(std::memory_order_relaxed);
    auto readIndexCache = reader_.readIndex_.load(std::memory_order_acquire);
    writer_.readIndexCache_ = readIndexCache;

    std::size_t space;
    if (readIndexCache > writeIndex) {
      space = readIndexCache - writeIndex - 1;
    } else {
      space = capacity - writeIndex + readIndexCache - 1;
    }

    if (space == 0) {
      ptr1 = nullptr;
      ptr2 = nullptr;
      size1 = 0;
      size2 = 0;
      return 0;
    }

    T* buffer = get_buffer_ptr();

    // First chunk: contiguous to end
    std::size_t first_chunk = (readIndexCache > writeIndex)
        ? space  // contiguous, no wrap
        : std::min(space, capacity - writeIndex);

    ptr1 = &buffer[writeIndex];
    size1 = first_chunk;

    if (readIndexCache <= writeIndex && first_chunk < space) {
      // Wrapped: second chunk exists
      ptr2 = &buffer[0];
      size2 = space - first_chunk;
    } else {
      ptr2 = nullptr;
      size2 = 0;
    }

    return space;
  }


  std::size_t peek_read(const T*& ptr1, std::size_t& size1, const T*& ptr2, std::size_t& size2) noexcept {
    const auto capacity = base_type::capacity_;
    const auto readIndex = reader_.readIndex_.load(std::memory_order_relaxed);

    auto writeIndexCache = writer_.writeIndex_.load(std::memory_order_acquire);
    reader_.writeIndexCache_ = writeIndexCache;

    std::size_t available;
    if (writeIndexCache >= readIndex) {
      available = writeIndexCache - readIndex;
    } else {
      available = capacity - readIndex + writeIndexCache;
    }

    if (available == 0) {
      ptr1 = nullptr;
      ptr2 = nullptr;
      size1 = 0;
      size2 = 0;
      return 0;
    }

    const T* buffer = get_buffer_ptr();

    // First chunk: contiguous
    std::size_t first_chunk = (writeIndexCache >= readIndex)
        ? available   // no wrap
        : std::min(available, capacity - readIndex);

    ptr1 = &buffer[readIndex];
    size1 = first_chunk;

    if (writeIndexCache < readIndex) {
      // Wrapped, so second chunk exists
      ptr2 = &buffer[0];
      size2 = writeIndexCache;
    } else {
      ptr2 = nullptr;
      size2 = 0;
    }

    return available;
  }

  void commit_read(std::size_t count) noexcept {
    const auto readIndex = reader_.readIndex_.load(std::memory_order_relaxed);
    const auto nextReadIndex = advance(readIndex, count);
    // A count taken from size() can pass the cached writer index, which would then
    // look like a wrapped, near-full ring. Pull the cache up: empty, so it refreshes.
    if (count > distance(readIndex, reader_.writeIndexCache_)) {
      reader_.writeIndexCache_ = nextReadIndex;
    }
    reader_.readIndex_.store(nextReadIndex, std::memory_order_release);
    reader_.cumulativeReadCount_.store(
        reader_.cumulativeReadCount_.load(std::memory_order_relaxed) + count,
        std::memory_order_relaxed);
  }

  // Mirror of write_dbf: the size is a lower bound on what is readable, taken from
  // a cached writer index that refreshes only when the bound reaches zero. A short
  // span is not "the producer stopped"; only a returned 0 is authoritative.
  std::pair<const T*, std::size_t> read_dbf() noexcept {
      if constexpr (N == 0) {
          if (base_type::is_doubly_mapped_ || base_type::is_mirrored_) {
              const auto capacity = base_type::capacity_;
              const auto readIndex = reader_.readIndex_.load(std::memory_order_relaxed);

              std::size_t available = (reader_.writeIndexCache_ >= readIndex)
                  ? reader_.writeIndexCache_ - readIndex
                  : capacity - readIndex + reader_.writeIndexCache_;

              if (available == 0 || readIndex == reader_.dbfLastReadIndex_) {
                  reader_.writeIndexCache_ = writer_.writeIndex_.load(std::memory_order_acquire);
                  available = (reader_.writeIndexCache_ >= readIndex)
                      ? reader_.writeIndexCache_ - readIndex
                      : capacity - readIndex + reader_.writeIndexCache_;
              }
              reader_.dbfLastReadIndex_ = readIndex;

              if (available == 0) {
                  return {nullptr, 0};
              }

              const T* ptr = &base_type::buffer_[readIndex];
              if (base_type::is_mirrored_ && readIndex + available > capacity) {
                  T* scratch = base_type::buffer_ + 2 * capacity;
                  std::copy_n(ptr, capacity - readIndex, scratch);
                  std::copy_n(base_type::buffer_, readIndex + available - capacity,
                              scratch + (capacity - readIndex));
                  return {scratch, available};
              }
              return {ptr, available};
          }
          const size_t buffer_bytes = base_type::capacity_ * sizeof(T);
          if (buffer_bytes < details::DOUBLY_MAPPED_MIN_SIZE) {
              assert(false && "read_dbf() requires buffer size >= 4KB. Current buffer too small.");
          } else {
              assert(false && "read_dbf() requires doubly-mapped buffer but allocation failed. Check OS support.");
          }
          return {nullptr, 0};
      }
      assert(false && "read_dbf() not supported for stack-allocated buffers");
      return {nullptr, 0};
  }
  
  void commit_write(std::size_t count) noexcept {
      const auto capacity = base_type::capacity_;
      const auto writeIndex = writer_.writeIndex_.load(std::memory_order_relaxed);
      if constexpr (N == 0) {
          if (writer_.dbfMirrorPending_) {
              writer_.dbfMirrorPending_ = false;
              if (writeIndex + count > capacity) {
                  T* tail = base_type::buffer_ + capacity;
                  std::move(tail, tail + (writeIndex + count - capacity), base_type::buffer_);
              }
          }
      }
      const auto nextWriteIndex = advance(writeIndex, count);
      // Same as commit_read, for a count taken from space(): leave the cache reading full.
      if (count >= distance(writeIndex, writer_.readIndexCache_, capacity)) {
        writer_.readIndexCache_ = advance(nextWriteIndex, 1);
      }
      writer_.writeIndex_.store(nextWriteIndex, std::memory_order_release);
      count_written(count);
  }

  // The size is a lower bound: free space is computed from a cached reader index
  // that is refreshed only once the bound reaches zero, so a short span means "ask
  // again", never "the ring is full". Only a returned 0 is authoritative. A block
  // returns NotEnoughSpace and the scheduler calls back; a boundary writer holding
  // samples from outside the graph must loop, or it drops what the ring had room for.
  std::pair<T*, std::size_t> write_dbf() noexcept {
      if constexpr (N == 0) {
          if (base_type::is_doubly_mapped_ || base_type::is_mirrored_) {
              const auto capacity = base_type::capacity_;
              const auto writeIndex = writer_.writeIndex_.load(std::memory_order_relaxed);

              std::size_t space = (writer_.readIndexCache_ > writeIndex)
                  ? writer_.readIndexCache_ - writeIndex - 1
                  : capacity - writeIndex + writer_.readIndexCache_ - 1;

              if (space == 0 || writeIndex == writer_.dbfLastWriteIndex_) {
                  writer_.readIndexCache_ = reader_.readIndex_.load(std::memory_order_acquire);
                  space = (writer_.readIndexCache_ > writeIndex)
                      ? writer_.readIndexCache_ - writeIndex - 1
                      : capacity - writeIndex + writer_.readIndexCache_ - 1;
              }
              writer_.dbfLastWriteIndex_ = writeIndex;

              if (space == 0) {
                  return {nullptr, 0};
              }

              T* ptr = &base_type::buffer_[writeIndex];
              writer_.dbfMirrorPending_ = base_type::is_mirrored_;
              return {ptr, space};
          }
          const size_t buffer_bytes = base_type::capacity_ * sizeof(T);
          if (buffer_bytes < details::DOUBLY_MAPPED_MIN_SIZE) {
              assert(false && "write_dbf() requires buffer size >= 4KB. Current buffer too small.");
          } else {
              assert(false && "write_dbf() requires doubly-mapped buffer but allocation failed. Check OS support.");
          }
          return {nullptr, 0};
      }
      assert(false && "write_dbf() not supported for stack-allocated buffers");
      return {nullptr, 0};
  }

private:
  // count never exceeds the capacity, so one conditional subtract replaces a
  // division (a library call on cores without a hardware divider).
  std::size_t advance(std::size_t index, std::size_t count) const noexcept {
    const std::size_t next = index + count;
    return next >= base_type::capacity_ ? next - base_type::capacity_ : next;
  }

  // Slots from one index forward to another; when_equal disambiguates empty and full.
  std::size_t distance(std::size_t from, std::size_t to, std::size_t when_equal = 0) const noexcept {
    if (from == to) return when_equal;
    return to > from ? to - from : base_type::capacity_ - from + to;
  }

  // Single writer: a relaxed load and store, not an atomic read-modify-write.
  void count_written(std::size_t count) noexcept {
    writer_.cumulativeWriteCount_.store(
        writer_.cumulativeWriteCount_.load(std::memory_order_relaxed) + count,
        std::memory_order_relaxed);
  }

  // Note: The padding is handled differently for heap vs stack buffers
  template <typename Index>
  T read_value(const Index &readIndex) noexcept(nothrow_v) {
    T* buffer = get_buffer_ptr();
    return std::move(buffer[readIndex]);
  }

  template <typename Index, typename U>
  void write_value(const Index &writeIndex, U &&val) noexcept(nothrow_v) {
    T* buffer = get_buffer_ptr();
    buffer[writeIndex] = std::forward<U>(val);
  }

  template <typename Index, typename... Args>
  typename std::enable_if_t<
    std::is_constructible_v<T, Args && ...> && (sizeof...(Args) > 1), void>
  write_value(const Index &writeIndex, Args &&...args) noexcept(
      std::is_nothrow_constructible_v<T, Args &&...> &&
    ((std::is_nothrow_copy_assignable_v<T> && std::is_copy_assignable_v<T>) ||
     (std::is_nothrow_move_assignable_v<T> && std::is_move_assignable_v<T>))) {
    T* buffer = get_buffer_ptr();
    buffer[writeIndex] = T(std::forward<Args>(args)...);
  }
};

} // namespace dro
#endif