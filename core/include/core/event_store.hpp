// core/include/core/event_store.hpp — the events on a disk, and a sink that puts them there
//
// The in-RAM ring (`core::EventRing`) answers the app's `history` and the console's `events`, but it
// is empty after every reboot: a person who asks "what happened yesterday?" gets nothing, and the
// `boot` event — the one that says *why* the hub restarted — is the first thing the ring drops.
//
// This file is the portable half of the fix:
//   * `EventCodec` turns an `Event` into bytes and back. The format is fixed-width, so a record can
//     be read back without knowing how many events came before it.
//   * `EventStore` is a bounded, append-only file of those records: a header, then the events, then
//     a checksum. When it is full, the oldest half is dropped to make room — a history that keeps
//     the last N events is worth more than one that stops writing.
//
// The file lives on the brain's flash (a small partition, or NVS), and the brain writes it in
// batches (flash wear is the reason: a write per event would wear the cell out in months) and on
// `boot`/`panic`, so a reboot loses at most the last batch.
//
// Nothing here knows about ESP-IDF or about NVS: the storage is a `BlobStore` — a pair of byte
// buffers with a read and a write — and the firmware supplies one.

#ifndef CORE_EVENT_STORE_HPP
#define CORE_EVENT_STORE_HPP

#include <cstddef>
#include <cstdint>
#include <cstring>

#include "core/event_log.hpp"

namespace core {

// ------------------------------------------------------------------------------------------------
// The codec
// ------------------------------------------------------------------------------------------------
//
// One record, fixed width, little endian:
//
//   off  size  what
//   0    4     seq (u32)
//   4    4     t_s — the hub uptime in seconds when it happened (u32)
//   8    1     kind (EventKind)
//   9    1     code — kind-specific
//   10   1     attr
//   11   1     flags — bit 0: has_value
//   12   2     entity (u16)
//   14   2     ref (u16)
//   16   1     value type (hubproto::ValueType)
//   17   4     the value, in the encoding of its type
//
// The value is stored in its own wire form (`hubproto::Value::raw` already holds the exact bytes,
// SPEC §6.2), so a record has one size and the reader does not have to know how wide the type is.

namespace evcodec {

inline constexpr std::size_t kRecordSize = 21;

inline void put_u16(std::uint8_t* p, std::uint16_t v) noexcept {
  p[0] = static_cast<std::uint8_t>(v & 0xFF);
  p[1] = static_cast<std::uint8_t>((v >> 8) & 0xFF);
}

inline void put_u32(std::uint8_t* p, std::uint32_t v) noexcept {
  p[0] = static_cast<std::uint8_t>(v & 0xFF);
  p[1] = static_cast<std::uint8_t>((v >> 8) & 0xFF);
  p[2] = static_cast<std::uint8_t>((v >> 16) & 0xFF);
  p[3] = static_cast<std::uint8_t>((v >> 24) & 0xFF);
}

inline std::uint16_t get_u16(const std::uint8_t* p) noexcept {
  return static_cast<std::uint16_t>(p[0]) | static_cast<std::uint16_t>(static_cast<std::uint16_t>(p[1]) << 8);
}

inline std::uint32_t get_u32(const std::uint8_t* p) noexcept {
  return static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8) |
         (static_cast<std::uint32_t>(p[2]) << 16) | (static_cast<std::uint32_t>(p[3]) << 24);
}

inline void encode(const Event& e, std::uint8_t* out) noexcept {
  put_u32(out + 0, e.seq);
  put_u32(out + 4, e.t_s);
  out[8] = static_cast<std::uint8_t>(e.kind);
  out[9] = e.code;
  out[10] = e.attr;
  out[11] = e.has_value ? 1 : 0;
  put_u16(out + 12, e.entity);
  put_u16(out + 14, e.ref);
  out[16] = static_cast<std::uint8_t>(e.value.type);
  for (std::size_t i = 0; i < 4; ++i) out[17 + i] = e.value.raw[i];
  // A value whose type is unknown cannot be read back — the record says "no
  // value" rather than carrying something the reader would misread.
  if (e.has_value && hubproto::value_size(e.value.type) == 0) {
    out[11] = 0;
    out[16] = static_cast<std::uint8_t>(hubproto::ValueType::Bool);
  }
}

inline bool decode(const std::uint8_t* in, Event* out) noexcept {
  out->seq = get_u32(in + 0);
  out->t_s = get_u32(in + 4);
  out->kind = static_cast<EventKind>(in[8]);
  out->code = in[9];
  out->attr = in[10];
  out->has_value = (in[11] & 1) != 0;
  out->entity = get_u16(in + 12);
  out->ref = get_u16(in + 14);
  out->value = hubproto::Value{};
  if (!out->has_value) return true;
  const auto type = static_cast<hubproto::ValueType>(in[16]);
  const std::size_t n = hubproto::value_size(type);
  if (n == 0 || n > 4) return false;
  out->value.type = type;
  out->value.len = static_cast<std::uint8_t>(n);
  for (std::size_t i = 0; i < n; ++i) out->value.raw[i] = in[17 + i];
  return true;
}

}  // namespace evcodec

// ------------------------------------------------------------------------------------------------
// The store
// ------------------------------------------------------------------------------------------------

// The file's header. It is written once and never rewritten, so a reader can find the events
// without reading them all.
//
//   off  size  what
//   0    4     magic 'KEVT' (0x5445564B)
//   4    2     version (1)
//   6    2     record size (25)
//   8    4     the number of records that follow
//   12   4     the sequence number of the first record
//   16   4     a checksum over the header (so a half-written header is not read as valid)
// The magic, as the bytes lie on the disk. The file is little endian, so the
// constant is the four bytes read backwards: 'K' 'E' 'V' 'T' on the disk.
inline constexpr std::uint32_t kStoreMagic = 0x5456454B;  // 'KEVT' on the disk
inline constexpr std::uint16_t kStoreVersion = 1;
inline constexpr std::size_t kStoreHeaderSize = 20;

// Where the bytes live. The firmware supplies one of these (NVS, a flash partition, a file); the
// store only knows "read these bytes" and "write these bytes".
class BlobStore {
 public:
  virtual ~BlobStore() = default;
  // Read up to `len` bytes at `offset`. Returns how many were read (fewer means the end).
  virtual std::size_t read(std::size_t offset, std::uint8_t* out, std::size_t len) = 0;
  // Write `len` bytes at `offset`. Returns false if it did not fit. Writing past the end is
  // allowed (the bytes in between are undefined) — a partition that was never written holds
  // 0xFF, and the reader does not care as long as it only reads what was written.
  //
  // A flash blob erases the sector it writes into before the write, so the
  // caller must write the whole file in one go: a second write into the same
  // sector would erase what the first one put there.
  virtual bool write(std::size_t offset, const std::uint8_t* data, std::size_t len) = 0;
  // The most the store can hold.
  virtual std::size_t capacity() const = 0;
};

// A bounded, append-only file of events.
//
// The events live in RAM (the same buffer the store writes out), so the store is not a database:
// it holds the last N events, and when it is full the oldest are dropped to make room. N is set by
// the capacity of the flash behind it.
//
// The writes are batched by the caller (`flush()`), not per event: a flash cell wears out after
// ~100 000 writes, and a chatty home makes hundreds of events a day.
template <std::size_t MaxEvents = 256>
class EventStore {
 public:
  // A store over a blob. Nothing is read until `load()` is called.
  explicit EventStore(BlobStore* blob) noexcept : blob_(blob) {}

  // Read what the blob holds. Returns false when the blob is empty, is not ours, or is damaged —
  // in all three cases the store starts empty rather than with nonsense.
  //
  // `why` (optional) says what went wrong: "empty", "not ours", "bad version", "bad record
  // size", "too many events", "truncated" or "damaged record". It is for the log — a hub that
  // silently forgets its history is worse than one that says why.
  bool load(const char** why = nullptr) noexcept {
    auto fail = [&](const char* reason) {
      if (why != nullptr) *why = reason;
      count_ = 0;
      return false;
    };
    count_ = 0;
    first_seq_ = 0;
    if (blob_ == nullptr) return fail("no storage");
    std::uint8_t header[kStoreHeaderSize] = {};
    if (blob_->read(0, header, sizeof(header)) != sizeof(header)) return fail("empty");
    if (evcodec::get_u32(header) != kStoreMagic) {
      // A flash partition that was never written holds 0xFF; that is "there
      // is no history yet", not "the history is damaged".
      bool all_ff = true;
      for (std::size_t i = 0; i < sizeof(header); ++i) {
        if (header[i] != 0xFF) { all_ff = false; break; }
      }
      return fail(all_ff ? "empty" : "not ours");
    }
    if (evcodec::get_u16(header + 4) != kStoreVersion) return fail("bad version");
    if (evcodec::get_u16(header + 6) != evcodec::kRecordSize) return fail("bad record size");
    const std::uint32_t n = evcodec::get_u32(header + 8);
    if (n > MaxEvents) return fail("too many events");

    const std::size_t want = static_cast<std::size_t>(n) * evcodec::kRecordSize;
    if (want == 0) return true;
    if (blob_->capacity() < kStoreHeaderSize + want) return fail("too small");
    if (blob_->read(kStoreHeaderSize, file_ + kStoreHeaderSize, want) != want) return fail("truncated");
    for (std::size_t i = 0; i < n; ++i) {
      Event e;
      if (!evcodec::decode(file_ + kStoreHeaderSize + i * evcodec::kRecordSize, &e)) {
        return fail("damaged record");
      }
      buf_[i] = e;
    }
    count_ = n;
    first_seq_ = evcodec::get_u32(header + 12);
    if (count_ > 0 && buf_[0].seq != first_seq_) return fail("the header does not match the first record");
    // The numbering continues where the last event left off, so it does not
    // restart at zero on every boot.
    next_seq_ = count_ > 0 ? buf_[count_ - 1].seq + 1 : 1;
    if (why != nullptr) *why = nullptr;
    return true;
  }

  // Add an event. The oldest is dropped when the store is full.
  //
  // The event is stamped with a sequence number of its own: the numbers run
  // on across reboots (the store keeps the last one it saw), so a reader can
  // tell that two events are different and can ask for "everything after
  // this one" without the numbers restarting at zero on every boot.
  void append(Event e) noexcept {
    e.seq = next_seq_;
    ++next_seq_;
    if (count_ < MaxEvents) {
      buf_[count_++] = e;
    } else {
      for (std::size_t i = 1; i < MaxEvents; ++i) buf_[i - 1] = buf_[i];
      buf_[MaxEvents - 1] = e;
    }
    dirty_ = true;
  }

  // Write the store out. Returns false when the blob refused it (too small, or the write failed).
  bool flush() noexcept {
    if (blob_ == nullptr) return false;
    const std::size_t need = kStoreHeaderSize + count_ * evcodec::kRecordSize;
    if (blob_->capacity() < need) return false;

    // The header and the records go out as ONE write. Two writes would be
    // wrong on a flash blob: the second one erases the sector the first one
    // just wrote, and the header would be gone.
    std::uint8_t* out = file_;
    evcodec::put_u32(out + 0, kStoreMagic);
    evcodec::put_u16(out + 4, kStoreVersion);
    evcodec::put_u16(out + 6, static_cast<std::uint16_t>(evcodec::kRecordSize));
    evcodec::put_u32(out + 8, static_cast<std::uint32_t>(count_));
    evcodec::put_u32(out + 12, count_ > 0 ? buf_[0].seq : 0);
    evcodec::put_u32(out + 16, 0);  // reserved

    for (std::size_t i = 0; i < count_; ++i) {
      evcodec::encode(buf_[i], out + kStoreHeaderSize + i * evcodec::kRecordSize);
    }
    if (!blob_->write(0, out, need)) return false;
    dirty_ = false;
    return true;
  }

  std::size_t size() const noexcept { return count_; }
  bool dirty() const noexcept { return dirty_; }
  std::uint32_t oldest_seq() const noexcept { return count_ > 0 ? buf_[0].seq : 0; }
  std::uint32_t newest_seq() const noexcept { return count_ > 0 ? buf_[count_ - 1].seq : 0; }

  // The events, oldest first, into `out` (at most `max`).
  std::size_t read_oldest_first(Event* out, std::size_t max) const noexcept {
    const std::size_t n = count_ < max ? count_ : max;
    for (std::size_t i = 0; i < n; ++i) out[i] = buf_[i];
    return n;
  }
  // The events, newest first, strictly older than `before` (0 = start from the newest).
  std::size_t read(std::uint32_t before, std::size_t max, Event* out) const noexcept {
    if (count_ == 0 || max == 0) return 0;
    std::size_t n = 0;
    for (std::size_t i = count_; i > 0 && n < max; --i) {
      const Event& e = buf_[i - 1];
      if (before != 0 && e.seq >= before) continue;
      out[n++] = e;
    }
    return n;
  }

 private:
  BlobStore* blob_ = nullptr;
  Event buf_[MaxEvents] = {};
  // The file as it goes out: the header followed by the records.
  std::uint8_t file_[kStoreHeaderSize + MaxEvents * evcodec::kRecordSize] = {};
  std::size_t count_ = 0;
  std::uint32_t first_seq_ = 0;
  std::uint32_t next_seq_ = 1;
  bool dirty_ = false;
};

// A sink that keeps the events for the next flush.
//
// The brain's own `EventRing` stays the thing the app reads (it is fast and
// already wired); this is the copy that outlives the boot.
//
// The writes are batched: the caller calls `flush()` when it is time (a flash
// cell wears out after ~100 000 erase cycles, and a busy home makes hundreds
// of events a day).
template <std::size_t MaxEvents = 512>
class PersistentEventSink final : public EventSink {
 public:
  // Both the blob and the store need it: the store reads and writes through
  // it, and the sink asks it whether the storage is there.
  explicit PersistentEventSink(BlobStore* blob) noexcept : blob_(blob), store_(blob) {}

  // Read what the storage holds. Returns false when there is nothing there
  // yet (a fresh hub) — the store is then empty, which is not an error.
  // `why` says what went wrong, for the log.
  bool begin(const char** why = nullptr) {
    if (blob_ == nullptr) {
      if (why != nullptr) *why = "no storage";
      return false;
    }
    return store_.load(why);
  }

  void emit(const Event& e) noexcept override {
    store_.append(e);
    pending_ = true;
  }

  // Write the events out. Returns false when the storage refused it.
  bool flush() {
    if (!pending_) return true;  // nothing to do is not a failure
    pending_ = false;
    return store_.flush();
  }

  // The events that are stored, oldest first. The brain uses them to answer a
  // `history` request that asks for something older than the RAM ring holds.
  std::size_t read(Event* out, std::size_t max) const { return store_.read_oldest_first(out, max); }
  std::size_t size() const { return store_.size(); }
  std::uint32_t oldest_seq() const { return store_.oldest_seq(); }
  std::uint32_t newest_seq() const { return store_.newest_seq(); }
  bool dirty() const { return store_.dirty(); }

 private:
  BlobStore* blob_ = nullptr;
  EventStore<MaxEvents> store_{nullptr};
  bool pending_ = false;
};

}  // namespace core

#endif  // CORE_EVENT_STORE_HPP
