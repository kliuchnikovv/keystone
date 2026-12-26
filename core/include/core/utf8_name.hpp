// Copying a name into a fixed buffer, cut at a character boundary.
//
// A name is bytes, and a person's name is UTF-8: cutting it at an arbitrary
// byte leaves half a character, which a reader shows as a replacement box or
// refuses outright. Every place in the hub that stores a name in a fixed
// buffer needs the same rule, so it lives here, on its own, depending on
// nothing — the alternative was an include cycle between the Matter identity
// and the list of devices, which have nothing to do with each other.
#ifndef CORE_UTF8_NAME_HPP
#define CORE_UTF8_NAME_HPP

#include <cstddef>

namespace core {

// The name a person gave the device. The hub's names are up to 31 characters
// (the registry's limit) and the Matter `NodeLabel` allows 32, so it fits — but
// the string has to be cut at a character boundary, and a UTF-8 continuation
// byte must not be left at the end.
//
// Returns the number of characters written (not counting the terminating NUL).
inline std::size_t copy_utf8_truncated(const char* name, char* out, std::size_t cap) noexcept {
  if (out == nullptr || cap == 0) return 0;
  out[0] = '\0';
  if (name == nullptr || name[0] == '\0') return 0;

  std::size_t len = 0;
  while (len < cap - 1 && name[len] != '\0') ++len;
  // Do not cut in the middle of a UTF-8 sequence. The copy ends at `len`, and
  // the character that ends there is complete only if all of its bytes are
  // inside the copy. Find where that character starts: the last bytes of a
  // multi-byte character are continuation bytes (10xxxxxx), and the byte
  // before them is its lead byte.
  if (len > 0) {
    // Walk back over the continuation bytes to the lead byte of the last
    // character; the character is complete only if its lead byte is inside
    // the copy as well.
    std::size_t last_start = len;
    while (last_start > 0 &&
           (static_cast<unsigned char>(name[last_start - 1]) & 0xC0) == 0x80) {
      --last_start;
    }
    if (last_start == 0) {
      // Only continuation bytes: not a character at all.
      len = 0;
    } else {
      const unsigned char lead = static_cast<unsigned char>(name[last_start - 1]);
      std::size_t width = 1;
      if ((lead & 0xE0) == 0xC0) {
        width = 2;
      } else if ((lead & 0xF0) == 0xE0) {
        width = 3;
      } else if ((lead & 0xF8) == 0xF0) {
        width = 4;
      }
      // The character occupies name[last_start - 1 .. last_start - 1 + width).
      // It is inside the copy only if it ends at or before `len`.
      if (last_start - 1 + width > len) len = last_start - 1;  // cut it whole
    }
  }
  for (std::size_t i = 0; i < len; ++i) out[i] = name[i];
  out[len] = '\0';
  return len;
}


}  // namespace core

#endif  // CORE_UTF8_NAME_HPP
