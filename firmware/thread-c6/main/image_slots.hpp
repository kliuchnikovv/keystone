// The two OTA slots of the co-processor and the swap between them.
//
// The co-processor carries two images, one per OTA slot (docs/commissioner-swap.md):
//
//   - the server image (the default): the Matter accessory + bridge, so Apple
//     Home sees the hub; the Border Router and its Wi-Fi backbone;
//   - the commissioner image: the CHIP controller, so the hub can add Matter
//     devices. No bridge, no Border Router, no Wi-Fi.
//
// The brain pushes the commissioner image into the slot that is not running and
// switches the boot partition; when the commissioning is over the chip
// switches back. For that to work, the server image has to *remember* which
// slot it booted from — that is what this file is for, and it is why it is
// compiled into both images (the server writes the note, the commissioner
// reads it).
//
// Nothing here knows about Matter, CHIP or Wi-Fi: it is just the boot slot.
#pragma once

namespace image_slots {

// Which slot this chip booted from (0 or 1), or -1 when there is none.
int current_slot();

// Remember the slot this image booted from, so the other image can come back
// to it. The server image calls this at every boot.
void remember_home_slot();

// The slot to go back to: the one the server image lives in. -1 when nothing
// was recorded.
int home_slot();

// Switch the boot slot and restart.
void switch_to_slot(int slot);

// The commissioning is over: go back to the home (server) image. Does nothing
// when there is no home slot to go back to.
void go_home();

// The OTA slot that is not the running one (0 or 1). Returns -1 when the chip
// does not have two OTA slots (dev builds) or the running partition is not an
// OTA one.
int other_slot();

// Switch to the OTHER slot and restart. The server image calls this when the
// app asks to commission a Matter device — the commissioner lives in the
// other slot. Returns only when there is no other slot to switch to, or when
// esp_ota_set_boot_partition refuses the target (so the caller can report the
// failure instead of waiting for a reboot that never happens).
bool switch_to_other();

}  // namespace image_slots
