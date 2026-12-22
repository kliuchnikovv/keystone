// Message layer: the 8-byte header (SPEC §4.2) and message types (SPEC §4.3).
//
// The header is fixed-size, little-endian, and topology-independent: chip_id
// stays present even on point-to-point links (SPEC Invariant 2). Payload codecs
// live in payload.hpp.
#pragma once

#include <cstddef>
#include <cstdint>

namespace hubproto {

// Message type (header byte 1). SPEC §4.3.
enum class MsgType : std::uint8_t {
  Hello      = 0x01,
  Declare    = 0x02,
  DeclareEnd = 0x03,
  Undeclare  = 0x04,  // both         the entity in the header is gone (no payload): the brain
                         // forgets it, a chip drops what mirrors it (the Matter bridge
                         // uses this when a device leaves the fabric)
  State      = 0x10,
  Command    = 0x20,
  CmdAck     = 0x21,
  Query      = 0x30,
  Heartbeat  = 0x40,
  // Firmware update of a co-processor (see payload.hpp, OTA section).
  OtaBegin    = 0x50,  // brain→chip   size + sha256 of the image
  OtaBeginAck = 0x51,  // chip→brain   accepted / refused, chunk size
  OtaChunk    = 0x52,  // brain→chip   offset + data
  OtaChunkAck = 0x53,  // chip→brain   next expected offset
  OtaEnd      = 0x54,  // brain→chip   all bytes sent: verify + activate
  OtaEndAck   = 0x55,  // chip→brain   verify result (chip reboots after Ok)
  OtaAbort    = 0x56,  // either       drop the transfer
  OtaInfoReq  = 0x57,  // brain→chip   which image are you running? (empty)
  OtaInfo     = 0x58,  // chip→brain   running slot, confirmed?, last OTA'd slot + sha256
  DevOtaBegin  = 0x59,  // brain→chip   size + sha256 of the .ota file
  DevOtaChunk  = 0x5A,  // brain→chip   offset + data
  DevOtaEnd    = 0x5B,  // brain→chip   all bytes sent: verify + register + notify the device
  DevOtaStatus = 0x5C,  // chip→brain   acks the transfer, then reports the device session
  MatterPair   = 0x60,  // brain→chip   the bytes the phone read over Bluetooth
  MatterResult = 0x61,  // chip→brain   how far the commissioning got
  // The Thread operational dataset. The brain has no 802.15.4 radio, so the
  // Matter commissioner borrows the one the co-processor has: it asks for the
  // dataset and hands it to the device over BLE (docs/matter-backlog.md §3).
  ThreadDatasetReq = 0x62,  // brain→chip   "give me your active Thread dataset"
  ThreadDataset    = 0x63,  // chip→brain   the dataset, as Thread TLVs
  // A Matter controller (Apple Home...) asked the hub's bridge to identify a
  // bridged device. The co-processor knows which entity the endpoint mirrors
  // but cannot reach the device; the brain can — Zigbee through the
  // coordinator, Matter through its own commissioner. See payload.hpp.
  Identify = 0x64,  // chip→brain   header.entity_id = the entity; payload = IdentifyTime, seconds
  // The user left the "Find devices" screen (or the hub gives the attempt up):
  // the commissioner has to stop whatever it is doing and switch back to the
  // server image, so Apple Home does not lose the bridge for longer than
  // necessary. The server image ignores the message (there is nothing to stop),
  // the commissioner marks the attempt as over, which triggers the usual
  // 8-second return to the server image (see commissioner_mode.cpp).
  MatterCancel = 0x65,  // brain→chip   empty payload
  // Open a commissioning window so another controller (Apple Home, Google Home, …) can
  // join the hub's Matter fabric directly.  The brain asks for it; the chip opens the
  // window and answers with the device's own setup code and QR payload.
  MatterShare     = 0x66,  // brain→chip   seconds u16 LE (window duration, 1..900) + req_id u32 LE
  MatterShareCode = 0x67,  // chip→brain   expires_in u16 LE + the manual code and the QR payload
  // Bind a remote control straight to the device it operates, so its keys keep
  // working when the hub is down (SPEC §6.1). Zigbee binds a whole
  // (endpoint, cluster), so this is per remote, not per key; the coordinator
  // picks the clusters from the target's own capabilities and never drops its
  // own binding, so presses still reach the hub.
  Bind = 0x68,  // brain→chip   header.entity_id = the remote; payload = op u8 + target u16 LE
};

// Reserved identities (SPEC §4.2).
inline constexpr std::uint8_t  kBrainChipId     = 0x00;
inline constexpr std::uint8_t  kBroadcastChipId = 0xFF;
inline constexpr std::uint16_t kSelfEntityId    = 0x0000;

inline constexpr std::size_t kHeaderSize = 8;

struct Header {
  std::uint8_t  version;     // wire protocol version; see kProtocolVersion
  MsgType       type;
  std::uint8_t  chip_id;     // identity of the OTHER endpoint
  std::uint8_t  boot_id;     // sender's reboot counter
  std::uint16_t seq;         // request/response matching
  std::uint16_t entity_id;   // subject entity (0 = the chip itself)
};

// True if `t` is one of the defined message types.
bool is_known_type(std::uint8_t t) noexcept;

// Serialize `h` into exactly kHeaderSize little-endian bytes.
void encode_header(const Header& h, std::uint8_t out[kHeaderSize]) noexcept;

// Parse kHeaderSize bytes into `out`. Returns false if the type byte is not a
// known MsgType; `version` is stored verbatim for the caller to check.
bool decode_header(const std::uint8_t in[kHeaderSize], Header& out) noexcept;

}  // namespace hubproto
