// The crypto seam on mbedTLS. See core/include/core/crypto.hpp for why this is
// the only implementation.
//
// MBEDTLS_ALLOW_PRIVATE_ACCESS: X25519 needs the raw coordinates of an
// mbedtls_ecp_point. mbedTLS 3.x marks the struct's members private and offers
// this macro as the supported way in; ESP-IDF's own code does the same.
#define MBEDTLS_ALLOW_PRIVATE_ACCESS

#include "core/crypto.hpp"

#include <cstring>
#include <mutex>

#include <mbedtls/ctr_drbg.h>
#include <mbedtls/ecp.h>
#include <mbedtls/entropy.h>
#include <mbedtls/gcm.h>
#include <mbedtls/hkdf.h>
#include <mbedtls/md.h>
#include <mbedtls/platform_util.h>

namespace core::crypto {
namespace {

// One deterministic random bit generator for the process, seeded on first use.
// Seeding touches the entropy pool, which is not cheap and not reentrant, so it
// happens exactly once; every later caller shares the context under the lock.
std::mutex g_rng_lock;
bool g_rng_ready = false;
mbedtls_entropy_context g_entropy;
mbedtls_ctr_drbg_context g_drbg;

// Call with g_rng_lock held.
bool rng_ready_locked() {
  if (g_rng_ready) return true;
  mbedtls_entropy_init(&g_entropy);
  mbedtls_ctr_drbg_init(&g_drbg);
  static const unsigned char kLabel[] = "keystone crypto seam";
  if (mbedtls_ctr_drbg_seed(&g_drbg, mbedtls_entropy_func, &g_entropy, kLabel,
                            sizeof(kLabel) - 1) != 0) {
    mbedtls_ctr_drbg_free(&g_drbg);
    mbedtls_entropy_free(&g_entropy);
    return false;
  }
  g_rng_ready = true;
  return true;
}

// The f_rng callback mbedTLS wants. Takes the lock itself, so it must never be
// called from code already holding it.
int rng_cb(void* /*ctx*/, unsigned char* out, std::size_t len) {
  std::lock_guard<std::mutex> guard(g_rng_lock);
  if (!rng_ready_locked()) return MBEDTLS_ERR_CTR_DRBG_ENTROPY_SOURCE_FAILED;
  return mbedtls_ctr_drbg_random(&g_drbg, out, len);
}

// RFC 7748: the low three bits go, the top bit goes, the next-to-top bit stays.
void clamp(std::uint8_t s[32]) {
  s[0] = static_cast<std::uint8_t>(s[0] & 248);
  s[31] = static_cast<std::uint8_t>(s[31] & 127);
  s[31] = static_cast<std::uint8_t>(s[31] | 64);
}

// Noise, section 12.3: for AESGCM the 96-bit nonce is 32 bits of zeros
// followed by n BIG-endian. (ChaChaPoly is the little-endian one; mixing them
// up is invisible at n = 0 and wrong from n = 1 on.)
void noise_nonce(std::uint64_t counter, std::uint8_t iv[12]) {
  std::memset(iv, 0, 4);
  for (int i = 0; i < 8; ++i) {
    iv[4 + i] = static_cast<std::uint8_t>((counter >> (8 * (7 - i))) & 0xff);
  }
}

}  // namespace

bool random_bytes(std::uint8_t* out, std::size_t len) {
  if (len == 0) return true;
  if (out == nullptr) return false;
  std::lock_guard<std::mutex> guard(g_rng_lock);
  if (!rng_ready_locked()) return false;
  return mbedtls_ctr_drbg_random(&g_drbg, out, len) == 0;
}

bool x25519_dh(const X25519Key& priv, const X25519Key& peer_pub, X25519Key& out) {
  mbedtls_ecp_group grp;
  mbedtls_mpi d;
  mbedtls_ecp_point q, r;
  mbedtls_ecp_group_init(&grp);
  mbedtls_mpi_init(&d);
  mbedtls_ecp_point_init(&q);
  mbedtls_ecp_point_init(&r);

  bool ok = false;
  do {
    if (mbedtls_ecp_group_load(&grp, MBEDTLS_ECP_DP_CURVE25519) != 0) break;

    std::uint8_t scalar[32];
    std::memcpy(scalar, priv.b, 32);
    clamp(scalar);
    if (mbedtls_mpi_read_binary_le(&d, scalar, 32) != 0) break;

    // RFC 7748 says to ignore the most significant bit of the u-coordinate.
    std::uint8_t u[32];
    std::memcpy(u, peer_pub.b, 32);
    u[31] = static_cast<std::uint8_t>(u[31] & 127);
    if (mbedtls_mpi_read_binary_le(&q.X, u, 32) != 0) break;
    if (mbedtls_mpi_lset(&q.Z, 1) != 0) break;

    if (mbedtls_ecp_mul(&grp, &r, &d, &q, rng_cb, nullptr) != 0) break;
    if (mbedtls_mpi_write_binary_le(&r.X, out.b, 32) != 0) break;
    ok = true;
  } while (false);

  mbedtls_ecp_point_free(&r);
  mbedtls_ecp_point_free(&q);
  mbedtls_mpi_free(&d);
  mbedtls_ecp_group_free(&grp);
  return ok;
}

bool x25519_keypair(X25519Key& priv, X25519Key& pub) {
  if (!random_bytes(priv.b, 32)) return false;
  clamp(priv.b);
  // The public key is the scalar applied to the base point, u = 9.
  X25519Key base{};
  base.b[0] = 9;
  return x25519_dh(priv, base, pub);
}

bool aead_seal(const std::uint8_t key[32], std::uint64_t nonce,
               const std::uint8_t* ad, std::size_t ad_len,
               const std::uint8_t* plain, std::size_t plain_len,
               std::uint8_t* out, std::size_t out_cap, std::size_t& out_len) {
  out_len = 0;
  if (out_cap < plain_len + kTagSize) return false;

  std::uint8_t iv[12];
  noise_nonce(nonce, iv);

  mbedtls_gcm_context ctx;
  mbedtls_gcm_init(&ctx);
  bool ok = false;
  if (mbedtls_gcm_setkey(&ctx, MBEDTLS_CIPHER_ID_AES, key, 256) == 0) {
    ok = mbedtls_gcm_crypt_and_tag(&ctx, MBEDTLS_GCM_ENCRYPT, plain_len, iv, sizeof(iv),
                                   ad, ad_len, plain, out, kTagSize,
                                   out + plain_len) == 0;
  }
  mbedtls_gcm_free(&ctx);
  if (ok) out_len = plain_len + kTagSize;
  return ok;
}

bool aead_open(const std::uint8_t key[32], std::uint64_t nonce,
               const std::uint8_t* ad, std::size_t ad_len,
               const std::uint8_t* sealed, std::size_t sealed_len,
               std::uint8_t* out, std::size_t out_cap, std::size_t& out_len) {
  out_len = 0;
  if (sealed_len < kTagSize) return false;
  const std::size_t ct_len = sealed_len - kTagSize;
  if (out_cap < ct_len) return false;

  std::uint8_t iv[12];
  noise_nonce(nonce, iv);

  mbedtls_gcm_context ctx;
  mbedtls_gcm_init(&ctx);
  bool ok = false;
  if (mbedtls_gcm_setkey(&ctx, MBEDTLS_CIPHER_ID_AES, key, 256) == 0) {
    ok = mbedtls_gcm_auth_decrypt(&ctx, ct_len, iv, sizeof(iv), ad, ad_len,
                                  sealed + ct_len, kTagSize, sealed, out) == 0;
  }
  mbedtls_gcm_free(&ctx);
  if (!ok) {
    // A failed tag means the plaintext is not plaintext. Do not leave it behind
    // for a caller that ignored the return value.
    if (ct_len > 0) std::memset(out, 0, ct_len);
    return false;
  }
  out_len = ct_len;
  return true;
}

bool hkdf_sha256(const std::uint8_t* salt, std::size_t salt_len,
                 const std::uint8_t* ikm, std::size_t ikm_len,
                 std::uint8_t out1[32], std::uint8_t out2[32]) {
  std::memset(out1, 0, 32);
  std::memset(out2, 0, 32);

  const mbedtls_md_info_t* md = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
  if (md == nullptr) return false;

  std::uint8_t prk[32];
  bool ok = mbedtls_hkdf_extract(md, salt, salt_len, ikm, ikm_len, prk) == 0;

  // Expanding 64 bytes with an empty info gives T(1) || T(2), which is exactly
  // Noise's pair of outputs.
  std::uint8_t okm[64];
  if (ok) {
    ok = mbedtls_hkdf_expand(md, prk, sizeof(prk), nullptr, 0, okm, sizeof(okm)) == 0;
  }
  if (ok) {
    std::memcpy(out1, okm, 32);
    std::memcpy(out2, okm + 32, 32);
  }
  mbedtls_platform_zeroize(okm, sizeof(okm));
  mbedtls_platform_zeroize(prk, sizeof(prk));
  return ok;
}

}  // namespace core::crypto
