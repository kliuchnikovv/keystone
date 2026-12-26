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
// ESP-IDF's hardware AES-GCM refuses a null buffer outright ("No input
// supplied"), even for a zero-length one, while the software mbedTLS accepts
// it. A Noise handshake seals an EMPTY payload on its last step, so without
// this every handshake would fail on the chip and pass on the host.
const std::uint8_t* never_null(const std::uint8_t* p) {
  static const std::uint8_t kNothing = 0;
  return (p != nullptr) ? p : &kNothing;
}

std::uint8_t* never_null_out(std::uint8_t* p) {
  static std::uint8_t kNothing = 0;
  return (p != nullptr) ? p : &kNothing;
}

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
                                   never_null(ad), ad_len, never_null(plain),
                                   never_null_out(out), kTagSize,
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
    ok = mbedtls_gcm_auth_decrypt(&ctx, ct_len, iv, sizeof(iv), never_null(ad), ad_len,
                                  sealed + ct_len, kTagSize, never_null(sealed),
                                  never_null_out(out)) == 0;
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

  // HKDF (RFC 5869) written out over HMAC rather than mbedtls_hkdf: ESP-IDF
  // builds mbedTLS with MBEDTLS_HKDF_C off, and turning it on would mean an
  // sdkconfig edit in every firmware app that ever links core. HMAC-SHA256 is
  // always there. RFC 5869 test case 3 is what says this is right.
  const mbedtls_md_info_t* md = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
  if (md == nullptr) return false;

  // Extract. An absent salt is a string of HashLen zeros, as the RFC says.
  static const std::uint8_t kZeroSalt[32] = {};
  const std::uint8_t* use_salt = (salt_len > 0) ? salt : kZeroSalt;
  const std::size_t use_salt_len = (salt_len > 0) ? salt_len : sizeof(kZeroSalt);

  std::uint8_t prk[32];
  bool ok = mbedtls_md_hmac(md, use_salt, use_salt_len, ikm, ikm_len, prk) == 0;

  // Expand with an empty info: T(1) = HMAC(prk, 0x01),
  // T(2) = HMAC(prk, T(1) || 0x02). Those two are Noise's pair of outputs.
  std::uint8_t t1[32], t2[32];
  if (ok) {
    const std::uint8_t one = 0x01;
    ok = mbedtls_md_hmac(md, prk, sizeof(prk), &one, 1, t1) == 0;
  }
  if (ok) {
    mbedtls_md_context_t ctx;
    mbedtls_md_init(&ctx);
    const std::uint8_t two = 0x02;
    ok = mbedtls_md_setup(&ctx, md, 1) == 0 &&
         mbedtls_md_hmac_starts(&ctx, prk, sizeof(prk)) == 0 &&
         mbedtls_md_hmac_update(&ctx, t1, sizeof(t1)) == 0 &&
         mbedtls_md_hmac_update(&ctx, &two, 1) == 0 &&
         mbedtls_md_hmac_finish(&ctx, t2) == 0;
    mbedtls_md_free(&ctx);
  }
  if (ok) {
    std::memcpy(out1, t1, 32);
    std::memcpy(out2, t2, 32);
  }
  mbedtls_platform_zeroize(t1, sizeof(t1));
  mbedtls_platform_zeroize(t2, sizeof(t2));
  mbedtls_platform_zeroize(prk, sizeof(prk));
  return ok;
}

}  // namespace core::crypto
