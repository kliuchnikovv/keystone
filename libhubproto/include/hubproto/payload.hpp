// Payload layer: capability model (SPEC §6) and payload codecs (SPEC §5).
//
// The model is Matter-cluster-shaped (SPEC Invariant 4): one descriptor feeds
// both the internal registry and the outward Matter bridge. All multi-byte
// integers are little-endian.
//
// Scope note: DECLARE is self-describing and fully decodable here. STATE and
// COMMAND carry raw value bytes whose length depends on each attribute's
// value_type, which is NOT on the wire — the caller (holding the registry)
// supplies it. Those codecs are added in a later step.
#pragma once

#include <cstddef>
#include <cstdint>

namespace hubproto {

// Device type (DECLARE byte 2). Maps 1:1 to a Matter Device Type. SPEC §6.1.
enum class DeviceType : std::uint8_t {
  Light     = 0x01,
  Sensor    = 0x02,
  Switch    = 0x03,
  Cover     = 0x04,
  Lock      = 0x05,
  Climate   = 0x06,
  Occupancy = 0x07,
  Contact   = 0x08,
  Button    = 0x09,
  // The co-processor itself, as a first-class entity (entity_id = its chip_id): its
  // telemetry (uptime, heap, link counters) reaches the brain as ordinary
  // STATE updates. Not a Matter accessory — the bridge skips it.
  Chip      = 0x0A,
  // A phone that reports where its owner is (hubproto::attr::kHome). Not a radio
  // device and not a Matter accessory: the brain makes it an entity so a rule can
  // watch it like any other device.
  Phone     = 0x0B,
};

// Value encoding of an attribute (SPEC §6.2).
enum class ValueType : std::uint8_t {
  Bool    = 0x01,  // 1 byte 0/1
  U8      = 0x02,  // 1 byte
  I16     = 0x03,  // 2 bytes LE
  U16     = 0x04,  // 2 bytes LE
  F32     = 0x05,  // 4 bytes IEEE754
  XyColor = 0x06,  // 4 bytes: u16 x, u16 y
  Enum8   = 0x07,  // 1 byte
  U32     = 0x08,  // 4 bytes LE — e.g. cumulative energy in Wh
};

// Attribute flags (DECLARE, per-attribute byte 2). SPEC §5.
inline constexpr std::uint8_t kFlagReadable   = 0x01;
inline constexpr std::uint8_t kFlagWritable   = 0x02;
inline constexpr std::uint8_t kFlagReportable = 0x04;

// The wire size of a DECLARE: entity_id(2) + device_type(1) + attr_count(1),
// then three bytes per attribute (attr_id, value_type, flags).
//
// The encoder needs exactly `kDeclareFixed + count * kDeclareAttrBytes` bytes.
// A caller that sizes its buffer by hand must use these constants: a buffer
// one byte short makes `encode_declare` fail, and the DECLARE is then lost
// without a word.
inline constexpr std::size_t kDeclareFixed    = 4;
inline constexpr std::size_t kDeclareAttrBytes = 3;

// A DECLARE may carry the entity's name after the attributes: a length byte
// and the name itself (up to `kDeclareNameMax` bytes). It is optional — a
// DECLARE without it is still a valid DECLARE — and an older reader ignores
// the tail, so the two ends can be updated one at a time.
//
// The name is what a Matter controller shows for a bridged device, and it is
// how the hub tells the co-processor what the device is called (the Matter
// bridge puts it into the Bridged Device Basic Information cluster).
inline constexpr std::size_t kDeclareNameMax = 31;  // the registry's name limit

/** The buffer size a DECLARE with `count` attributes needs. */
inline constexpr std::size_t declare_size(std::size_t count) noexcept {
  return kDeclareFixed + count * kDeclareAttrBytes;
}

/** The buffer size a DECLARE with `count` attributes and a name needs. */
inline constexpr std::size_t declare_size_with_name(std::size_t count, std::size_t name_len) noexcept {
  return kDeclareFixed + count * kDeclareAttrBytes + (name_len > 0 ? name_len + 1 : 0);
}

// CMD_ACK status (SPEC §5).
enum class CmdAckStatus : std::uint8_t {
  Ok          = 0,
  Fail        = 1,
  Unreachable = 2,
  Unsupported = 3,
};

// One attribute descriptor inside a DECLARE.
struct AttrDecl {
  std::uint8_t attr_id;
  ValueType    value_type;
  std::uint8_t flags;
};

struct EncodeResult {
  bool ok;
  std::size_t len;
};

// Wire size in bytes of a value of type `vt`. Returns 0 for an unrecognized type.
std::size_t value_size(ValueType vt) noexcept;

// ---- DECLARE (SPEC §5) ----------------------------------------------------
// Layout: entity_id(u16) device_type(u8) attr_count(u8) then count x
//         { attr_id(u8) value_type(u8) flags(u8) } and, optionally, the
//         entity's name: name_len(u8) then the name bytes.

// Encode a DECLARE payload for `count` attributes into `out` (capacity `cap`).
// `name` may be null (or empty): the DECLARE then carries no name.
EncodeResult encode_declare(std::uint16_t entity_id, DeviceType device_type,
                            const AttrDecl* attrs, std::uint8_t count,
                            const char* name, std::uint8_t* out, std::size_t cap) noexcept;

// Zero-copy view over a decoded DECLARE payload. `attrs` points into the input
// buffer, which must outlive the view.
struct DeclareView {
  std::uint16_t entity_id;
  DeviceType    device_type;
  std::uint8_t  attr_count;
  const std::uint8_t* attrs;  // count x 3 bytes
  // The entity's name, or nullptr when the DECLARE carried none. It points
  // into the input buffer and is *not* zero-terminated — use `name_len`.
  const char* name;
  std::uint8_t  name_len;
};

// Parse a DECLARE payload. Returns false if truncated or an attribute carries an
// unrecognized value_type.
bool decode_declare(const std::uint8_t* in, std::size_t len, DeclareView& out) noexcept;

// Read the i-th attribute of a decoded DECLARE (i < view.attr_count).
AttrDecl declare_attr_at(const DeclareView& view, std::uint8_t index) noexcept;

// ---- Value ----------------------------------------------------------------
// A single typed attribute value. `raw` holds the exact little-endian wire
// bytes (SPEC §6.2), so on-wire (de)serialization is a copy and the accessors
// reinterpret. POD, fits any value (max 4 bytes), no allocation.
struct Value {
  ValueType    type;
  std::uint8_t len;      // == value_size(type)
  std::uint8_t raw[4];

  static Value make_bool(bool v) noexcept;
  static Value make_u8(std::uint8_t v) noexcept;
  static Value make_i16(std::int16_t v) noexcept;
  static Value make_u16(std::uint16_t v) noexcept;
  static Value make_u32(std::uint32_t v) noexcept;
  static Value make_f32(float v) noexcept;
  static Value make_xy(std::uint16_t x, std::uint16_t y) noexcept;
  static Value make_enum8(std::uint8_t v) noexcept;

  bool          as_bool() const noexcept;
  std::uint8_t  as_u8() const noexcept;
  std::int16_t  as_i16() const noexcept;
  std::uint16_t as_u16() const noexcept;
  std::uint32_t as_u32() const noexcept;
  float         as_f32() const noexcept;
  void          as_xy(std::uint16_t& x, std::uint16_t& y) const noexcept;
  std::uint8_t  as_enum8() const noexcept;
};

// Two values are equal iff same type, same length, and equal wire bytes.
bool operator==(const Value& a, const Value& b) noexcept;
inline bool operator!=(const Value& a, const Value& b) noexcept { return !(a == b); }

// Interpret [in, in+value_size(vt)) as a Value of type `vt`. Returns false if
// `vt` is unknown or fewer than value_size(vt) bytes are available.
bool read_value(const std::uint8_t* in, std::size_t len, ValueType vt,
                Value& out) noexcept;

// ---- COMMAND (SPEC §5) ----------------------------------------------------
// Layout: entity_id(u16) attr_id(u8) then value bytes per value_type.
struct Command {
  std::uint16_t entity_id;
  std::uint8_t  attr_id;
  Value         value;
};

EncodeResult encode_command(const Command& cmd, std::uint8_t* out,
                            std::size_t cap) noexcept;

// Decode a COMMAND. `vt` is the attribute's value_type, resolved by the caller
// from the registry (it is not on the wire).
bool decode_command(const std::uint8_t* in, std::size_t len, ValueType vt,
                    Command& out) noexcept;

// ---- CMD_ACK (SPEC §5) ----------------------------------------------------
EncodeResult encode_cmd_ack(CmdAckStatus status, std::uint8_t* out,
                            std::size_t cap) noexcept;
bool decode_cmd_ack(const std::uint8_t* in, std::size_t len,
                    CmdAckStatus& out) noexcept;

// ---- STATE (SPEC §5) ------------------------------------------------------
// Layout: entity_id(u16) attr_count(u8) then count x { attr_id(u8) value bytes }.
struct StateEntry {
  std::uint8_t attr_id;
  Value        value;
};

EncodeResult encode_state(std::uint16_t entity_id, const StateEntry* entries,
                          std::uint8_t count, std::uint8_t* out,
                          std::size_t cap) noexcept;

// Pull-parser for a STATE payload. Value types are not on the wire, so the
// caller peeks the next attr_id, resolves its value_type from the registry,
// then consumes the value. `valid` goes false on truncation or a bad type;
// check it after the loop.
struct StateReader {
  const std::uint8_t* p;
  const std::uint8_t* end;
  std::uint16_t entity_id;
  std::uint8_t  remaining;
  bool          valid;
};

StateReader state_reader(const std::uint8_t* in, std::size_t len) noexcept;

// If another entry remains, sets `attr_id` to it (without consuming) and returns
// true. Returns false at a clean end; sets reader.valid=false on truncation.
bool state_next_attr(StateReader& reader, std::uint8_t& attr_id) noexcept;

// Consume the next entry's attr_id + value, interpreting the value as `vt`.
// Returns false (and clears reader.valid) on a bad type or truncation.
bool state_consume(StateReader& reader, ValueType vt, Value& out) noexcept;

// ---- Chip self entity (device_type=Chip, entity_id 0x0000) ----------------
// Every co-processor declares one self entity and periodically reports its
// health as a single STATE. attr_id semantics are scoped to device_type (SPEC
// §5), so these ids don't clash with a light's on_off(0x01) etc. The brain gets
// chip health through the ordinary registry/STATE plumbing — no new message.
namespace chip_attr {
inline constexpr std::uint8_t kUptimeS   = 0x70;  // u32 seconds since boot
inline constexpr std::uint8_t kHeapFree  = 0x71;  // u32 bytes of free heap
inline constexpr std::uint8_t kBootId    = 0x72;  // u8  reboot counter (NVS)
inline constexpr std::uint8_t kRxFrames  = 0x73;  // u32 frames received from the brain
inline constexpr std::uint8_t kTxFrames  = 0x74;  // u32 frames sent to the brain
inline constexpr std::uint8_t kCrcErrors = 0x75;  // u16 frames dropped (bad CRC/COBS)
// The Thread role of the chip and the number of devices in our Thread network.
// Only the Thread co-processor has them; the other chips report kNoThreadRole.
// The role follows OpenThread's otDeviceRole: 0 disabled, 1 detached, 2 child,
// 3 router, 4 leader.
inline constexpr std::uint8_t kThreadRole   = 0x76;  // u8  Thread role (0xff = none)
inline constexpr std::uint8_t kThreadKids   = 0x77;  // u8  children in our Thread network
inline constexpr std::uint8_t kNoThreadRole = 0xff;  // "this chip has no Thread stack"
}  // namespace chip_attr

// Canonical telemetry carried by the self entity.
struct ChipSelf {
  std::uint32_t uptime_s;
  std::uint32_t heap_free;
  std::uint8_t  boot_id;
  std::uint32_t rx_frames;
  std::uint32_t tx_frames;
  std::uint16_t crc_errors;
  std::uint8_t  thread_role;      // chip_attr::kThreadRole
  std::uint8_t  thread_children;  // chip_attr::kThreadKids
};

// Encode the self entity's DECLARE (device_type=Chip, eight attrs).
EncodeResult encode_chip_self_declare(std::uint16_t self_entity_id, std::uint8_t* out,
                                      std::size_t cap) noexcept;

// Encode a STATE update for the self entity carrying all six attributes at once.
EncodeResult encode_chip_self_state(std::uint16_t self_entity_id, const ChipSelf& s,
                                    std::uint8_t* out, std::size_t cap) noexcept;

// ---- OTA (firmware update of a co-processor) ------------------------------
// Stop-and-wait transfer driven by the brain. The header `seq` of each request
// is echoed in its ack; `entity_id` is 0 (the message is about the chip).
//
//   OTA_BEGIN                        : total_size(u32) sha256[32]
//   OTA_BEGIN_ACK                    : status(u8) chunk_size(u16)
//   OTA_CHUNK                        : offset(u32) data[1..kOtaMaxChunk]
//   OTA_CHUNK_ACK                    : status(u8) next_offset(u32)
//   OTA_END                          : (empty)
//   OTA_END_ACK                      : status(u8)
//   OTA_ABORT                        : (empty)
//
// The chip writes a chunk only at its `next_offset`. A chunk it already has (the
// brain resent it because the ack was lost) is confirmed with Ok and not written
// again; a chunk that skips ahead gets BadOffset + the offset the chip expects.
// A resent END after the image was accepted is confirmed with Ok as well.

inline constexpr std::size_t kOtaSha256Size = 32;
inline constexpr std::size_t kOtaChunkHeader = 4;                 // offset(u32)
inline constexpr std::size_t kOtaMaxChunk = 240;                  // data bytes
static_assert(kOtaChunkHeader + kOtaMaxChunk <= 255, "must fit one frame (kMaxPayloadSize)");

enum class OtaStatus : std::uint8_t {
  Ok         = 0,
  Busy       = 1,  // another transfer is in progress
  TooLarge   = 2,  // image does not fit the inactive slot
  BadState   = 3,  // message not valid in the current state
  BadOffset  = 4,  // chunk is not at next_offset (next_offset tells where)
  WriteFail  = 5,  // flash write failed
  VerifyFail = 6,  // size / sha256 / image validation failed
  Unsupported = 7, // this chip cannot be updated over the link
};

struct OtaBegin {
  std::uint32_t total_size;
  std::uint8_t  sha256[kOtaSha256Size];
};
EncodeResult encode_ota_begin(const OtaBegin& in, std::uint8_t* out,
                              std::size_t cap) noexcept;
bool decode_ota_begin(const std::uint8_t* in, std::size_t len, OtaBegin& out) noexcept;

struct OtaBeginAck {
  OtaStatus     status;
  std::uint16_t chunk_size;  // data bytes per chunk the chip wants (<= kOtaMaxChunk)
};
EncodeResult encode_ota_begin_ack(const OtaBeginAck& in, std::uint8_t* out,
                                  std::size_t cap) noexcept;
bool decode_ota_begin_ack(const std::uint8_t* in, std::size_t len,
                          OtaBeginAck& out) noexcept;

// Zero-copy view of a decoded OTA_CHUNK; `data` points into the input buffer.
struct OtaChunkView {
  std::uint32_t       offset;
  const std::uint8_t* data;
  std::size_t         len;
};
EncodeResult encode_ota_chunk(std::uint32_t offset, const std::uint8_t* data,
                              std::size_t data_len, std::uint8_t* out,
                              std::size_t cap) noexcept;
bool decode_ota_chunk(const std::uint8_t* in, std::size_t len,
                      OtaChunkView& out) noexcept;

struct OtaChunkAck {
  OtaStatus     status;
  std::uint32_t next_offset;  // the byte the chip wants next
};
EncodeResult encode_ota_chunk_ack(const OtaChunkAck& in, std::uint8_t* out,
                                  std::size_t cap) noexcept;
bool decode_ota_chunk_ack(const std::uint8_t* in, std::size_t len,
                          OtaChunkAck& out) noexcept;

EncodeResult encode_ota_end_ack(OtaStatus status, std::uint8_t* out,
                                std::size_t cap) noexcept;
bool decode_ota_end_ack(const std::uint8_t* in, std::size_t len,
                        OtaStatus& out) noexcept;

// ---- OTA verification (did the new image stay?) -----------------------------
//   OTA_INFO_REQ : (empty)
//   OTA_INFO     : running_slot(u8) flags(u8) last_ota_slot(u8) last_ota_sha256[32]
// The chip remembers the slot and sha256 of the last image it accepted over OTA.
// After the reboot the brain asks: if the chip runs that slot, the new image
// stayed; if not, the bootloader rolled it back. Slot 0xFF = unknown / none.
inline constexpr std::uint8_t kOtaSlotUnknown = 0xFF;
inline constexpr std::uint8_t kOtaInfoFlagConfirmed = 0x01;  // running image is not pending verify
inline constexpr std::size_t  kOtaInfoSize = 3 + kOtaSha256Size;

struct OtaInfo {
  std::uint8_t running_slot;
  bool         confirmed;
  std::uint8_t last_ota_slot;
  std::uint8_t last_ota_sha256[kOtaSha256Size];
};
EncodeResult encode_ota_info(const OtaInfo& in, std::uint8_t* out, std::size_t cap) noexcept;
bool decode_ota_info(const std::uint8_t* in, std::size_t len, OtaInfo& out) noexcept;

// ---- Device OTA (the firmware of a Zigbee device, via the coordinator) ---------

inline constexpr std::size_t kDevOtaSha256Size = 32;
inline constexpr std::size_t kDevOtaChunkHeader = 4;
inline constexpr std::size_t kDevOtaMaxChunk = 240;
static_assert(kDevOtaChunkHeader + kDevOtaMaxChunk <= 255,
              "must fit one frame (kMaxPayloadSize)");

enum class DevOtaPhase : std::uint8_t {
  Idle         = 0,
  Receiving    = 1,
  Verifying    = 2,
  Notifying    = 3,
  Transferring = 4,
  Done         = 5,
  Failed       = 6,
};

enum class DevOtaStatus : std::uint8_t {
  Ok          = 0,
  Busy        = 1,
  TooLarge    = 2,
  BadChecksum = 3,
  BadFormat   = 4,
  Unsupported = 5,
  Timeout     = 6,
  Mismatch    = 7,
  Aborted     = 8,
};

struct DevOtaBegin {
  std::uint32_t total_size;
  std::uint8_t  sha256[kDevOtaSha256Size];
};
EncodeResult encode_dev_ota_begin(const DevOtaBegin& in, std::uint8_t* out,
                                   std::size_t cap) noexcept;
bool decode_dev_ota_begin(const std::uint8_t* in, std::size_t len, DevOtaBegin& out) noexcept;

struct DevOtaChunkView {
  std::uint32_t       offset;
  const std::uint8_t* data;
  std::size_t         len;
};
EncodeResult encode_dev_ota_chunk(std::uint32_t offset, const std::uint8_t* data,
                                   std::size_t data_len, std::uint8_t* out,
                                   std::size_t cap) noexcept;
bool decode_dev_ota_chunk(const std::uint8_t* in, std::size_t len,
                           DevOtaChunkView& out) noexcept;

struct DevOtaStatusMsg {
  DevOtaPhase  phase = DevOtaPhase::Idle;
  DevOtaStatus status = DevOtaStatus::Ok;
  std::uint8_t percent = 0;
  std::uint32_t next_offset = 0;
};
EncodeResult encode_dev_ota_status(const DevOtaStatusMsg& in, std::uint8_t* out,
                                    std::size_t cap) noexcept;
bool decode_dev_ota_status(const std::uint8_t* in, std::size_t len,
                            DevOtaStatusMsg& out) noexcept;

// ---- Matter commissioning (the hub adds a Matter device to the home) ----------

// The chip ids of the hub.
//
// They live here, in the shared protocol layer, because both halves of the
// Matter path have to agree on them: the brain routes a MatterPair to the
// Matter chip and accepts its progress reports from exactly that id, and the
// co-processor sends its reports under it. A report that carries the wrong id
// is dropped without a word — the app then sits on "Looking for the device…"
// until the brain's own three-minute deadline expires.
inline constexpr std::uint8_t kChipIdZigbee = 0x01;  // the Zigbee coordinator
inline constexpr std::uint8_t kChipIdThread = 0x02;  // the Thread co-processor
// The Matter pseudo-chip: the Matter devices the hub itself commissioned.
// It has no UART of its own — it lives on the Thread co-processor, which runs
// the commissioner that holds the nodes in its fabric.
inline constexpr std::uint8_t kChipIdMatter = 0x03;

// The Matter pseudo-chip's boot id.
//
// The core uses the boot_id as its resync primitive: a frame whose boot_id
// differs from the one the chip was registered with clears that chip's
// entities and asks it to declare again.
//
// The pseudo-chip has no real boot counter — it is the same co-processor
// wearing another hat — so it uses a constant. What matters is that EVERY
// frame it sends carries the SAME value: a report that says "boot 0" next to
// a HELLO that says "boot 1" makes the core wipe the entities that were just
// declared, and the device vanishes from the app right after it appeared.
inline constexpr std::uint8_t kMatterBootId = 1;

inline constexpr std::uint8_t kMatterKindService      = 0;
inline constexpr std::uint8_t kMatterKindManufacturer = 1;
inline constexpr std::uint8_t kMatterKindQr           = 2;
inline constexpr std::size_t  kMatterMaxPayload       = 64;
inline constexpr std::size_t  kMatterPairHeader       = 2;
static_assert(kMatterPairHeader + kMatterMaxPayload <= 255, "must fit one frame (kMaxPayloadSize)");

enum class MatterState : std::uint8_t {
  Idle          = 0,
  Scanning      = 1,
  Commissioning = 2,
  Adding        = 3,
  Done          = 4,
  Failed        = 5,
};

enum class MatterCode : std::uint8_t {
  Ok          = 0,
  NoDevice    = 1,
  BadPayload  = 2,
  NoSetupHash = 3,
  Busy        = 4,
  Unsupported = 5,
  Timeout     = 6,
  Failed      = 7,
};

struct MatterPairView {
  std::uint8_t       kind;
  const std::uint8_t* bytes;
  std::size_t         len;
};
EncodeResult encode_matter_pair(std::uint8_t kind, const std::uint8_t* bytes,
                                std::size_t len, std::uint8_t* out,
                                std::size_t cap) noexcept;
bool decode_matter_pair(const std::uint8_t* in, std::size_t len,
                        MatterPairView& out) noexcept;

struct MatterResult {
  MatterState   state;
  MatterCode    code;
  std::uint16_t entity_id;
};
EncodeResult encode_matter_result(const MatterResult& in, std::uint8_t* out,
                                  std::size_t cap) noexcept;
bool decode_matter_result(const std::uint8_t* in, std::size_t len,
                           MatterResult& out) noexcept;

// ---- The Thread operational dataset -----------------------------------------
// The brain has no 802.15.4 radio, so the Matter commissioner has no Thread
// network of its own to hand to a device. The co-processor does have a radio
// and a formed network, so it sends its active operational dataset (Thread
// TLVs, the same bytes CHIP's SetThreadOperationalDataset expects) over the
// hub link. 254 bytes is the Thread maximum for a dataset and the size of
// CHIP's own buffer.
inline constexpr std::size_t kThreadDatasetMax = 254;

struct ThreadDatasetView {
  const std::uint8_t* bytes;
  std::size_t         len;
};
EncodeResult encode_thread_dataset(const std::uint8_t* bytes, std::size_t len,
                                    std::uint8_t* out, std::size_t cap) noexcept;
bool decode_thread_dataset(const std::uint8_t* in, std::size_t len,
                           ThreadDatasetView& out) noexcept;

// ---- Identify ---------------------------------------------------------------
// A Matter controller (Apple Home, ...) asked the hub's Matter bridge to make a
// bridged device noticeable — the "Identify" action in its UI. The co-processor
// knows *which* hub entity the endpoint mirrors but not how to reach it: a
// Zigbee device is identified by the coordinator, a Matter device by the brain's
// own commissioner. So the request travels to the brain, which routes it by the
// entity's owner (the high byte of the entity id, the same rule COMMAND
// forwarding uses).
//
// The payload is the IdentifyTime the controller asked for, in seconds (Matter's
// maximum is 65535). Zero is refused: a controller stops an identify with a new
// Identify command, not with a separate message type.
inline constexpr std::size_t   kIdentifyPayloadSize = 2;
inline constexpr std::uint16_t kIdentifyMaxSeconds = 65535;

EncodeResult encode_identify(std::uint16_t seconds, std::uint8_t* out,
                             std::size_t cap) noexcept;
bool decode_identify(const std::uint8_t* in, std::size_t len,
                     std::uint16_t& seconds) noexcept;

// ---- BIND (SPEC §6.1) -------------------------------------------------------
// Ask the coordinator to bind a remote control straight to the device it
// operates — the remote then switches that device itself, with no hub in the
// path, which is the point: a hub that is down, rebooting or mid-OTA must not
// leave the lights unswitchable.
//
// The remote is header.entity_id (as Identify does); the payload says what to do
// and to which device. Entity 0 is refused in both directions: there is no
// device 0, and "stop being bound" is BindOp::Unbind, not a bind to nothing.
//
// A remote can also be bound to a *group* of devices, which is the same promise for a room
// full of lamps: one key, every lamp, no hub in the path. The radio does that with a group
// address, so the payload carries both the group's id (the hub's, 1..255 — the chip derives
// the radio's group address from it) and the members, because the coordinator does not know
// what a group is: it has to put each member in the radio's group before the remote's
// binding can reach them, and take them out again when the binding goes.
//
// Two shapes, told apart by length:
//   a device: op u8 | target u16 LE                                      (3 bytes)
//   a group:  op u8 | 0xFFFD u16 LE | group u8 | count u8 | members u16 LE[count]
// 0xFFFD (core::kGroupTarget) is the reserved "this is a group" target; it is not an entity,
// so no device binding can be mistaken for a group one.
enum class BindOp : std::uint8_t { Bind = 0, Unbind = 1 };
inline constexpr std::size_t kBindSize = 3;  // op u8, target_entity u16 LE
inline constexpr std::uint16_t kBindGroupTarget = 0xFFFD;
inline constexpr std::size_t kBindGroupHeader = 5;  // op u8, 0xFFFD u16 LE, group u8, count u8
inline constexpr std::size_t kBindGroupMaxMembers = 8;
inline constexpr std::size_t kBindGroupMaxSize = kBindGroupHeader + kBindGroupMaxMembers * 2;

EncodeResult encode_bind(BindOp op, std::uint16_t target, std::uint8_t* out,
                         std::size_t cap) noexcept;
bool decode_bind(const std::uint8_t* in, std::size_t len, BindOp& op,
                 std::uint16_t& target) noexcept;

/** The group shape. `members` must hold 1..8 entity ids, none of them 0. */
EncodeResult encode_bind_group(BindOp op, std::uint8_t group, const std::uint16_t* members,
                               std::size_t count, std::uint8_t* out, std::size_t cap) noexcept;
/** Reads the group shape. `members` must have room for `kBindGroupMaxMembers`. False when the
 *  payload is the device shape or malformed — call `decode_bind` for the device shape. */
bool decode_bind_group(const std::uint8_t* in, std::size_t len, BindOp& op, std::uint8_t& group,
                       std::uint16_t* members, std::size_t& count) noexcept;
/** True when this payload is a group binding (so the caller knows which decoder to use). */
bool bind_is_group(const std::uint8_t* in, std::size_t len) noexcept;

// ---- MatterShare / MatterShareCode ------------------------------------------
// Open a commissioning window so another controller (Apple Home, Google Home, …)
// can join the hub's Matter fabric directly.
//
// MatterShare (brain→chip): the window duration in seconds (1..900) and a
// request id (u32 LE) that ties the chip's answer to this request.  The id is
// not a bus sequence number: the chip answers on its own schedule (it has to
// ask CHIP for the onboarding payload first), and the brain has to be able to
// tell "the code for the window I opened" from "the code for an earlier one".
//
// MatterShareCode (chip→brain): the answer — the time remaining (seconds),
// the manual pairing code ("3497-0112-332": 10 digits with two dashes) and the
// QR payload ("MT:…" — what a controller scans).  Both are the *device's own*:
// the accessory runs on the esp-matter test DAC (vendor 0xFFF1, product 0x8000,
// discriminator 3840, PIN 20202021), so the manual code is the well-known
// 3497-0112-332, but the chip reads it from CHIP rather than the brain guessing.
//
// Layout: expires_in u16 LE | req_id u32 LE | code_len u8 | code[code_len] | qr_len u16 LE | qr[qr_len].
// The id is echoed back so the brain can tell the answer to its own request
// from the answer to an earlier one.
// The code is bounded (it is 11 digits plus dashes); the QR payload is not — it
// carries a base38 blob plus an optional TLV — so it is length-prefixed.
inline constexpr std::size_t   kMatterSharePayloadSize = 6;    // seconds u16 LE + req_id u32 LE
inline constexpr std::uint16_t kMatterShareMinSeconds  = 1;
inline constexpr std::uint16_t kMatterShareMaxSeconds  = 900;
// The test DAC manual pairing code (10 digits, hyphen-separated: "XXXX-YYYY-ZZZ").
inline constexpr const char*   kMatterShareTestCode    = "3497-0112-332";
// The manual code, at most that many characters (the '\0' is not counted —
// the code is length-prefixed on the wire).
inline constexpr std::size_t   kMatterShareCodeMaxLen  = 15;   // room for a longer code
// A QR payload: "MT:" + base38 of 11 bytes = 21 characters, plus room for a TLV.
// The whole frame has to fit one bus frame (255 bytes of payload), so the QR
// payload gets what is left after the header and the manual code.
inline constexpr std::size_t   kMatterShareQrMaxLen    = 200;
// MatterShareCode: expires_in u16 | req_id u32 | code_len u8 | code | qr_len u16 | qr
inline constexpr std::size_t   kMatterShareCodePayloadMax =
    2 + 4 + 1 + kMatterShareCodeMaxLen + 2 + kMatterShareQrMaxLen;
static_assert(kMatterShareCodePayloadMax <= 255, "must fit one frame (kMaxPayloadSize)");

EncodeResult encode_matter_share(std::uint16_t seconds, std::uint32_t req_id,
                                 std::uint8_t* out, std::size_t cap) noexcept;
bool decode_matter_share(const std::uint8_t* in, std::size_t len,
                         std::uint16_t& seconds_out, std::uint32_t& req_id_out) noexcept;

struct MatterShareCodeView {
  std::uint16_t expires_in;  // seconds remaining in the window
  std::uint32_t req_id;      // the request this answer belongs to
  const char*   code;        // null-terminated; points into the frame
  std::size_t   code_len;    // its length, without the '\0'
  const char*   qr;          // the "MT:…" payload, empty when the chip sent none
  std::size_t   qr_len;
};
EncodeResult encode_matter_share_code(std::uint16_t expires_in, std::uint32_t req_id,
                                      const char* code, const char* qr,
                                      std::uint8_t* out, std::size_t cap) noexcept;
bool decode_matter_share_code(const std::uint8_t* in, std::size_t len,
                              MatterShareCodeView& out) noexcept;

// ---- chip meta --------------------------------------------------------------
// A chip-meta COMMAND: the operations a hub asks of a co-processor *about a
// device*, not about the chip itself — "open the network for joining", "drop
// this device", "make this device blink". The console's `pair`/`unpair`/
// `identify` and the app's "Remove device" all travel this way.
//
// It is a COMMAND whose entity_id is the chip itself (0) and whose body is
// {0, 0, attr(u8), arg_lo(u8), arg_hi(u8)} — the two zero bytes are the
// entity id of the body, so a chip-meta COMMAND is told apart from a command
// for a real entity by them being zero.
//
// The attr values are the same in both directions (the brain sends them, the
// co-processor reads them):
//   0x01 pair     — open the network for joining, arg = seconds
//   0x02 unpair   — drop the device, arg = the entity id
//   0x03 identify — make the device blink, arg = the entity id
inline constexpr std::size_t   kChipMetaPayloadSize = 5;
inline constexpr std::uint8_t  kChipMetaPair     = 0x01;
inline constexpr std::uint8_t  kChipMetaUnpair   = 0x02;
inline constexpr std::uint8_t  kChipMetaIdentify = 0x03;

EncodeResult encode_chip_meta(std::uint8_t attr, std::uint16_t arg, std::uint8_t* out,
                               std::size_t cap) noexcept;

// Is this COMMAND a chip-meta one? `entity_id` is the header's, `payload` the
// body's first bytes. A body that is too short is not a chip-meta command.
bool is_chip_meta(std::uint16_t entity_id, const std::uint8_t* payload,
                  std::size_t len) noexcept;

bool decode_chip_meta(const std::uint8_t* in, std::size_t len, std::uint8_t& attr,
                      std::uint16_t& arg) noexcept;

}  // namespace hubproto
