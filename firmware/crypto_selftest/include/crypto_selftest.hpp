#pragma once

// A boot-time check of the crypto primitives that Matter depends on.
//
// Why: on the ESP32-C6 the *hardware* P-256 accelerator computes wrong
// results (MBEDTLS_HARDWARE_ECC=y, the default). The symptom is nasty — the
// Matter PASE handshake reaches PAKE2 and then fails with "Failed to verify
// peer's MAC. This can happen when setup code is incorrect", which points at
// the setup code and not at the accelerator. The brain-s3 has no ECC
// accelerator at all (its P-256 is always software), so the two boards differ
// in exactly one SoC capability.
//
// SHA-256, HMAC and PBKDF2 are checked too: they pass on the C6, and that is
// the point — it is what makes the P-256 the only suspect left.
//
// The answers are known values (NIST/RFC test vectors and the standard P-256
// generator's 2G and 3G), computed independently.

namespace keystone {

// Runs the checks and logs one line per primitive. Returns true when every
// primitive produced the expected answer.
bool crypto_self_test(const char* tag);

}  // namespace keystone
