#include <doctest/doctest.h>

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include "core/event_log.hpp"
#include "core/event_store.hpp"

using namespace core;
using hubproto::Value;

namespace {

// A blob in RAM: what the firmware hands over (a flash partition, an NVS blob).
//
// The store writes the header and then the records as two separate writes,
// and the second one must not land on top of the first — so the blob appends
// what it is given, like a file does.
class MemBlob final : public BlobStore {
 public:
  // An erased flash holds 0xFF, not zeros.
  explicit MemBlob(std::size_t cap) : data_(cap, 0xFF) {}

  std::size_t read(std::size_t offset, std::uint8_t* out, std::size_t len) override {
    if (offset >= data_.size()) return 0;
    const std::size_t n = std::min(len, data_.size() - offset);
    std::memcpy(out, data_.data() + offset, n);
    return n;
  }

  bool write(std::size_t offset, const std::uint8_t* data, std::size_t len) override {
    if (offset + len > data_.size()) return false;
    std::memcpy(data_.data() + offset, data, len);
    if (offset + len > len_) len_ = offset + len;
    return true;
  }

  std::size_t capacity() const override { return data_.size(); }

  // The blob as it is on the "disk": what was written, and nothing after it.
  std::size_t written() const { return len_; }

  std::vector<std::uint8_t> bytes() const {
    return std::vector<std::uint8_t>(data_.begin(), data_.begin() + static_cast<long>(len_));
  }

 private:
  std::vector<std::uint8_t> data_;
  std::size_t len_ = 0;
};

// A blob whose contents never change — what a damaged flash looks like.
class FixedBlob final : public BlobStore {
 public:
  explicit FixedBlob(std::vector<std::uint8_t> d) : data_(std::move(d)) {}

  std::size_t read(std::size_t offset, std::uint8_t* out, std::size_t len) override {
    if (offset >= data_.size()) return 0;
    const std::size_t n = std::min(len, data_.size() - offset);
    std::memcpy(out, data_.data() + offset, n);
    return n;
  }
  bool write(std::size_t, const std::uint8_t*, std::size_t) override { return true; }
  std::size_t capacity() const override { return data_.size(); }

 private:
  std::vector<std::uint8_t> data_;
};

Event make_event(std::uint32_t seq, std::uint32_t t_s, EventKind kind, std::uint16_t entity,
                 std::uint8_t attr, const Value& v) {
  Event e;
  e.seq = seq;
  e.t_s = t_s;
  e.kind = kind;
  e.entity = entity;
  e.attr = attr;
  e.value = v;
  e.has_value = true;
  return e;
}

}  // namespace

// ------------------------------------------------------------------------------------------
// The codec
// ------------------------------------------------------------------------------------------

TEST_CASE("an event survives a round trip through the codec") {
  const Event e = make_event(42, 3600, EventKind::State, 0x0100, 0x01, Value::make_bool(true));

  std::uint8_t buf[evcodec::kRecordSize] = {};
  evcodec::encode(e, buf);

  Event back;
  REQUIRE(evcodec::decode(buf, &back));

  CHECK(back.seq == 42);
  CHECK(back.t_s == 3600);
  CHECK(back.kind == EventKind::State);
  CHECK(back.entity == 0x0100);
  CHECK(back.attr == 0x01);
  CHECK(back.has_value);
  CHECK(back.value.as_bool() == true);
}

TEST_CASE("every value type survives the codec") {
  const Value values[] = {
      Value::make_bool(false),
      Value::make_u8(200),
      Value::make_i16(-1234),
      Value::make_u16(60000),
      Value::make_u32(4000000000u),
      Value::make_enum8(7),
      Value::make_f32(21.5f),
  };

  for (const Value& v : values) {
    const Event e = make_event(1, 2, EventKind::State, 0x0100, 0x10, v);
    std::uint8_t buf[evcodec::kRecordSize] = {};
    evcodec::encode(e, buf);

    Event back;
    REQUIRE(evcodec::decode(buf, &back));
    CHECK(back.value.type == v.type);
    CHECK(back.value == v);
  }
}

TEST_CASE("an event without a value keeps its shape") {
  Event e;
  e.seq = 5;
  e.t_s = 10;
  e.kind = EventKind::Boot;
  e.code = 3;
  e.has_value = false;

  std::uint8_t buf[evcodec::kRecordSize] = {};
  evcodec::encode(e, buf);

  Event back;
  REQUIRE(evcodec::decode(buf, &back));
  CHECK_FALSE(back.has_value);
  CHECK(back.code == 3);
  CHECK(back.kind == EventKind::Boot);
}

TEST_CASE("the codec's records are a fixed size") {
  // A fixed size is what lets the store find the n-th record without reading
  // the ones before it.
  std::uint8_t a[evcodec::kRecordSize] = {};
  std::uint8_t b[evcodec::kRecordSize] = {};
  const Event small = make_event(1, 1, EventKind::Boot, 0, 0, Value::make_bool(true));
  const Event big = make_event(2, 2, EventKind::State, 0x0100, 0x12, Value::make_u32(0xFFFFFFFFu));
  evcodec::encode(small, a);
  evcodec::encode(big, b);
  CHECK(evcodec::kRecordSize == 21);
}

// ------------------------------------------------------------------------------------------
// The store
// ------------------------------------------------------------------------------------------

TEST_CASE("a store keeps the events it was given") {
  MemBlob blob(4096);
  EventStore<32> store(&blob);

  for (std::uint32_t i = 1; i <= 5; ++i) {
    store.append(make_event(i, i * 10, EventKind::State, 0x0100, 0x01, Value::make_bool(true)));
  }
  REQUIRE(store.flush());

  CHECK(store.size() == 5);
  CHECK(store.oldest_seq() == 1);
  CHECK(store.newest_seq() == 5);
}

// A blob that behaves like a flash partition: a write erases the sector it
// lands in first. This is what caught the store writing the header and the
// records as two writes — the second one erased the header.
class FlashLikeBlob final : public BlobStore {
 public:
  FlashLikeBlob(std::size_t cap, std::size_t sector) : data_(cap, 0xFF), sector_(sector) {}

  std::size_t read(std::size_t offset, std::uint8_t* out, std::size_t len) override {
    if (offset >= data_.size()) return 0;
    const std::size_t n = std::min(len, data_.size() - offset);
    std::memcpy(out, data_.data() + offset, n);
    return n;
  }

  bool write(std::size_t offset, const std::uint8_t* data, std::size_t len) override {
    if (offset + len > data_.size()) return false;
    // Erase the sectors the write touches.
    const std::size_t first = offset / sector_;
    const std::size_t last = (offset + len - 1) / sector_;
    for (std::size_t s = first; s <= last; ++s) {
      const std::size_t start = s * sector_;
      const std::size_t n = std::min(sector_, data_.size() - start);
      std::memset(data_.data() + start, 0xFF, n);
    }
    std::memcpy(data_.data() + offset, data, len);
    return true;
  }

  std::size_t capacity() const override { return data_.size(); }

  std::vector<std::uint8_t> bytes() const {
    return std::vector<std::uint8_t>(data_.begin(), data_.end());
  }

 private:
  std::vector<std::uint8_t> data_;
  std::size_t sector_;
};

TEST_CASE("a store writes the header and the records in one go") {
  // The flash erases a sector before writing into it, so the header and the
  // records must not be two separate writes: the second would erase the
  // first. The store that gets this wrong writes a file with no header, and
  // the next boot reads nothing.
  FlashLikeBlob blob(8192, 4096);
  EventStore<32> store(&blob);

  store.append(make_event(1, 10, EventKind::Boot, 0, 0, Value::make_u8(1)));
  store.append(make_event(2, 20, EventKind::Command, 0x0100, 0x01, Value::make_bool(false)));
  REQUIRE(store.flush());

  // The magic must be there.
  const std::vector<std::uint8_t> raw = blob.bytes();
  CHECK(raw[0] == 'K');
  CHECK(raw[1] == 'E');
  CHECK(raw[2] == 'V');
  CHECK(raw[3] == 'T');

  // And the file must read back.
  EventStore<32> back(&blob);
  REQUIRE(back.load());
  CHECK(back.size() == 2);
  CHECK(back.oldest_seq() == 1);
  CHECK(back.newest_seq() == 2);
}

TEST_CASE("a store survives a reboot") {
  MemBlob blob(4096);
  {
    EventStore<32> store(&blob);
    store.append(make_event(1, 10, EventKind::Boot, 0, 0, Value::make_u8(1)));
    store.append(make_event(2, 20, EventKind::Command, 0x0100, 0x01, Value::make_bool(false)));
    REQUIRE(store.flush());
  }

  // A new store over the same blob: this is the hub after a restart.
  EventStore<32> store(&blob);
  REQUIRE(store.load());
  CHECK(store.size() == 2);
  CHECK(store.oldest_seq() == 1);
  CHECK(store.newest_seq() == 2);

  Event page[8] = {};
  REQUIRE(store.read_oldest_first(page, 8) == 2);
  CHECK(page[0].kind == EventKind::Boot);
  CHECK(page[1].kind == EventKind::Command);
  CHECK(page[1].value.as_bool() == false);
}

TEST_CASE("a store drops the oldest events when it is full") {
  MemBlob blob(4096);
  EventStore<4> store(&blob);

  for (std::uint32_t i = 1; i <= 6; ++i) {
    store.append(make_event(i, i, EventKind::State, 0x0100, 0x01, Value::make_bool(true)));
  }
  CHECK(store.size() == 4);
  CHECK(store.oldest_seq() == 3);
  CHECK(store.newest_seq() == 6);
}

TEST_CASE("a store that was flushed and reloaded still drops the oldest") {
  MemBlob blob(4096);
  {
    EventStore<4> store(&blob);
    for (std::uint32_t i = 1; i <= 6; ++i) {
      store.append(make_event(i, i, EventKind::State, 0x0100, 0x01, Value::make_bool(true)));
    }
    REQUIRE(store.flush());
  }

  EventStore<4> store(&blob);
  REQUIRE(store.load());
  CHECK(store.size() == 4);
  CHECK(store.oldest_seq() == 3);

  store.append(make_event(7, 7, EventKind::State, 0x0100, 0x01, Value::make_bool(true)));
  REQUIRE(store.flush());

  EventStore<4> again(&blob);
  REQUIRE(again.load());
  CHECK(again.oldest_seq() == 4);
  CHECK(again.newest_seq() == 7);
}

TEST_CASE("a store reads the newest first, strictly older than `before`") {
  MemBlob blob(4096);
  EventStore<32> store(&blob);
  for (std::uint32_t i = 1; i <= 10; ++i) {
    store.append(make_event(i, i, EventKind::State, 0x0100, 0x01, Value::make_bool(true)));
  }

  Event page[4] = {};
  REQUIRE(store.read(0, 3, page) == 3);
  CHECK(page[0].seq == 10);  // newest first
  CHECK(page[2].seq == 8);

  REQUIRE(store.read(8, 3, page) == 3);
  CHECK(page[0].seq == 7);  // strictly older than 8
  CHECK(page[2].seq == 5);
}

TEST_CASE("a damaged blob is not read as a history") {
  MemBlob blob(4096);
  {
    EventStore<32> store(&blob);
    store.append(make_event(1, 1, EventKind::Boot, 0, 0, Value::make_u8(1)));
    REQUIRE(store.flush());
  }

  // Corrupt the magic: the store must not read the rest as events.
  std::vector<std::uint8_t> broken = blob.bytes();
  broken[0] ^= 0xFF;

  FixedBlob bad(broken);
  EventStore<32> store(&bad);
  CHECK_FALSE(store.load());
  CHECK(store.size() == 0);
}

TEST_CASE("a store that does not fit the blob refuses to write") {
  MemBlob blob(30);  // the header alone is 20 bytes; a record is 21
  EventStore<32> store(&blob);
  store.append(make_event(1, 1, EventKind::Boot, 0, 0, Value::make_u8(1)));
  CHECK_FALSE(store.flush());
}

TEST_CASE("a store that is empty writes an empty history") {
  MemBlob blob(4096);
  EventStore<32> store(&blob);
  REQUIRE(store.flush());

  EventStore<32> back(&blob);
  REQUIRE(back.load());
  CHECK(back.size() == 0);
}

// ------------------------------------------------------------------------------------------
// The sink
// ------------------------------------------------------------------------------------------

TEST_CASE("the sink keeps the events and writes them on a flush") {
  MemBlob blob(4096);
  PersistentEventSink<32> sink(&blob);

  sink.emit(make_event(1, 10, EventKind::Boot, 0, 0, Value::make_u8(1)));
  sink.emit(make_event(2, 20, EventKind::Command, 0x0100, 0x01, Value::make_bool(true)));
  CHECK(sink.size() == 2);
  CHECK(sink.dirty());

  // Nothing is written before the flush — the flash wears out, so the writes
  // are batched.
  CHECK(blob.written() == 0);

  REQUIRE(sink.flush());
  CHECK(blob.written() > 0);
  CHECK_FALSE(sink.dirty());

  // A flush with nothing to write is not a failure.
  CHECK(sink.flush());
}

TEST_CASE("the store numbers the events and the numbers run on across a reboot") {
  MemBlob blob(4096);
  {
    EventStore<32> store(&blob);
    store.append(make_event(0, 10, EventKind::Boot, 0, 0, Value::make_u8(1)));
    store.append(make_event(0, 20, EventKind::Command, 0x0100, 0x01, Value::make_bool(true)));
    REQUIRE(store.flush());
    // The store stamps the events itself, so the caller's number is ignored.
    CHECK(store.oldest_seq() == 1);
    CHECK(store.newest_seq() == 2);
  }

  // A new store over the same blob: the numbering continues.
  EventStore<32> store(&blob);
  REQUIRE(store.load());
  CHECK(store.oldest_seq() == 1);
  CHECK(store.newest_seq() == 2);

  store.append(make_event(0, 30, EventKind::Chip, 0, 0, Value::make_u8(2)));
  CHECK(store.newest_seq() == 3);
  REQUIRE(store.flush());

  EventStore<32> again(&blob);
  REQUIRE(again.load());
  CHECK(again.oldest_seq() == 1);
  CHECK(again.newest_seq() == 3);
}

TEST_CASE("the sink survives a reboot") {
  MemBlob blob(4096);
  {
    PersistentEventSink<32> sink(&blob);
    // An empty flash is not an error — the hub simply has no history yet.
    sink.begin();
    sink.emit(make_event(1, 10, EventKind::Boot, 0, 0, Value::make_u8(1)));
    REQUIRE(sink.flush());
  }

  PersistentEventSink<32> sink(&blob);
  const char* why = nullptr;
  REQUIRE(sink.begin(&why));
  CHECK(sink.size() == 1);
  CHECK(sink.oldest_seq() == 1);

  sink.emit(make_event(2, 20, EventKind::Chip, 0, 0, Value::make_u8(2)));
  REQUIRE(sink.flush());

  PersistentEventSink<32> again(&blob);
  REQUIRE(again.begin());
  CHECK(again.size() == 2);
}

TEST_CASE("the sink says why it could not read the storage") {
  MemBlob blob(4096);
  PersistentEventSink<32> sink(&blob);
  const char* why = nullptr;
  CHECK_FALSE(sink.begin(&why));
  REQUIRE(why != nullptr);
  // An erased flash holds no history — that is not a failure, but the hub
  // says so.
  CHECK(std::string(why) == "empty");
}

TEST_CASE("the sink says when there is no storage at all") {
  PersistentEventSink<32> sink(nullptr);
  const char* why = nullptr;
  CHECK_FALSE(sink.begin(&why));
  REQUIRE(why != nullptr);
  CHECK(std::string(why) == "no storage");
}

TEST_CASE("the sink reports a damaged storage") {
  MemBlob blob(4096);
  {
    EventStore<32> store(&blob);
    store.append(make_event(1, 1, EventKind::Boot, 0, 0, Value::make_u8(1)));
    REQUIRE(store.flush());
  }

  // A blob whose magic is broken.
  std::vector<std::uint8_t> broken = blob.bytes();
  broken[0] ^= 0xFF;
  FixedBlob bad(broken);

  PersistentEventSink<32> sink(&bad);
  const char* why = nullptr;
  CHECK_FALSE(sink.begin(&why));
  REQUIRE(why != nullptr);
  CHECK(std::string(why) == "not ours");
}

TEST_CASE("the sink reads the events back for the history") {
  MemBlob blob(4096);
  PersistentEventSink<32> sink(&blob);
  sink.begin();
  for (std::uint32_t i = 1; i <= 5; ++i) {
    sink.emit(make_event(i, i, EventKind::State, 0x0100, 0x01, Value::make_bool(true)));
  }
  REQUIRE(sink.flush());

  Event page[8] = {};
  REQUIRE(sink.read(page, 8) == 5);
  CHECK(page[0].seq == 1);  // oldest first
  CHECK(page[4].seq == 5);
}
