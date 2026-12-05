#include "crypto_selftest.hpp"

#include <cstring>

#include <esp_log.h>
#include <mbedtls/bignum.h>
#include <mbedtls/ecp.h>
#include <mbedtls/md.h>
#include <mbedtls/sha256.h>

namespace keystone {
namespace {

// SHA-256("abc")
constexpr const char* kSha256Abc = "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad";
// PBKDF2-HMAC-SHA256("password", "salt", 1000, 32)
constexpr const char* kPbkdf2 = "632c2812e46d4604102ba7618e9d6d7d2f8128f6266b4a03264d2a0460b7dcb3";
// HMAC-SHA256("key", "The quick brown fox jumps over the lazy dog")
constexpr const char* kHmac = "f7bc83f430538424b13298e6aa6fb143ef4d59a14946175997479dbc2d1a3cd8";
// 2G and 3G of the standard P-256 generator, uncompressed.
constexpr const char* k2G = "047cf27b188d034f7e8a52380304b51ac3c08969e277f21b35a60b48fc47669978"
                            "07775510db8ed040293d9ac69f7430dbba7dade63ce982299e04b79d227873d1";
constexpr const char* k3G = "045ecbe4d1a6330a44c8f7ef951d4bf165e6c6b721efada985fb41661bc6e7fd6c"
                            "8734640c4998ff7e374b06ce1a64a2ecd82ab036384fb83d9a79b127a27d5032";
// 10G = 5 * 2G — a scalar times a point that is NOT the generator. This is
// the shape of an ECDH/SPAKE2P operation, and it is the case the generator
// only test does not cover.
constexpr const char* k10G = "04cef66d6b2a3a993e591214d1ea223fb545ca6c471c48306e4c36069404c5723"
                             "f878662a229aaae906e123cdd9d3b4c10590ded29fe751eeeca34bbaa44af0773";
// 21G = 3*2G + 5*3G — a muladd of two *computed* points.
constexpr const char* k21G = "043250fcf686637c7b2e4ac86eb473bca53a582139f42b1523fd76364e67399e834"
                             "2e7c342667d359397b3090d1d7eb88c897cd3c33b566a8215de24a071d48c09";

void hex(const unsigned char* bytes, std::size_t len, char* out, std::size_t out_len) {
    static const char* kDigits = "0123456789abcdef";
    std::size_t o = 0;
    for (std::size_t i = 0; i < len && o + 2 < out_len; ++i) {
        out[o++] = kDigits[bytes[i] >> 4];
        out[o++] = kDigits[bytes[i] & 0x0F];
    }
    out[o] = '\0';
}

// mbedtls_ecp_mul needs an RNG (it uses it for blinding); the value does not
// matter for a known-answer test.
int fake_rng(void* /*ctx*/, unsigned char* out, std::size_t len) {
    std::memset(out, 0x5A, len);
    return 0;
}

// PBKDF2-HMAC-SHA256 on the raw SHA-256 primitive. The generic MD API is not
// always available in these builds, so the HMAC is built here.
bool pbkdf2_sha256(const unsigned char* password, std::size_t password_len,
                    const unsigned char* salt, std::size_t salt_len, uint32_t iterations,
                    unsigned char* out, std::size_t out_len) {
    unsigned char k[64] = {};
    unsigned char ipad[64];
    unsigned char opad[64];
    unsigned char inner[32];
    unsigned char u[32];
    unsigned char acc[32];

    if (password_len > sizeof(k)) {
        mbedtls_sha256_context sha;
        mbedtls_sha256_init(&sha);
        mbedtls_sha256_starts(&sha, 0);
        mbedtls_sha256_update(&sha, password, password_len);
        mbedtls_sha256_finish(&sha, k);
        mbedtls_sha256_free(&sha);
        std::memset(k + 32, 0, sizeof(k) - 32);
    } else {
        std::memcpy(k, password, password_len);
    }
    for (std::size_t i = 0; i < sizeof(k); ++i) {
        ipad[i] = k[i] ^ 0x36;
        opad[i] = k[i] ^ 0x5C;
    }

    auto hmac = [&](const unsigned char* a, std::size_t a_len, const unsigned char* b, std::size_t b_len,
                    unsigned char* out32) {
        mbedtls_sha256_context sha;
        mbedtls_sha256_init(&sha);
        mbedtls_sha256_starts(&sha, 0);
        mbedtls_sha256_update(&sha, ipad, sizeof(ipad));
        mbedtls_sha256_update(&sha, a, a_len);
        if (b_len > 0) mbedtls_sha256_update(&sha, b, b_len);
        mbedtls_sha256_finish(&sha, inner);
        mbedtls_sha256_free(&sha);

        mbedtls_sha256_init(&sha);
        mbedtls_sha256_starts(&sha, 0);
        mbedtls_sha256_update(&sha, opad, sizeof(opad));
        mbedtls_sha256_update(&sha, inner, sizeof(inner));
        mbedtls_sha256_finish(&sha, out32);
        mbedtls_sha256_free(&sha);
    };

    std::size_t done = 0;
    uint32_t block = 1;
    while (done < out_len) {
        const unsigned char counter[4] = { static_cast<unsigned char>(block >> 24),
                                           static_cast<unsigned char>(block >> 16),
                                           static_cast<unsigned char>(block >> 8),
                                           static_cast<unsigned char>(block) };
        hmac(salt, salt_len, counter, sizeof(counter), u);
        std::memcpy(acc, u, sizeof(acc));
        for (uint32_t i = 1; i < iterations; ++i) {
            hmac(u, sizeof(u), nullptr, 0, u);
            for (std::size_t k2 = 0; k2 < sizeof(acc); ++k2) acc[k2] ^= u[k2];
        }
        const std::size_t take = (out_len - done < sizeof(acc)) ? (out_len - done) : sizeof(acc);
        std::memcpy(out + done, acc, take);
        done += take;
        ++block;
    }
    return true;
}

}  // namespace

bool crypto_self_test(const char* tag) {
    bool all_ok = true;
    char text[160];  // a P-256 point is 65 bytes → 130 hex characters

    // --- SHA-256 ---
    {
        unsigned char digest[32];
        mbedtls_sha256_context sha;
        mbedtls_sha256_init(&sha);
        mbedtls_sha256_starts(&sha, 0);
        mbedtls_sha256_update(&sha, reinterpret_cast<const unsigned char*>("abc"), 3);
        mbedtls_sha256_finish(&sha, digest);
        mbedtls_sha256_free(&sha);
        hex(digest, sizeof(digest), text, sizeof(text));
        const bool ok = std::strcmp(text, kSha256Abc) == 0;
        all_ok = all_ok && ok;
        ESP_LOGI(tag, "sha256(\"abc\") = %s -> %s", text, ok ? "OK" : "WRONG");
    }

    // --- PBKDF2-HMAC-SHA256 ---
    {
        unsigned char dk[32];
        pbkdf2_sha256(reinterpret_cast<const unsigned char*>("password"), 8,
                      reinterpret_cast<const unsigned char*>("salt"), 4, 1000, dk, sizeof(dk));
        hex(dk, sizeof(dk), text, sizeof(text));
        const bool ok = std::strcmp(text, kPbkdf2) == 0;
        all_ok = all_ok && ok;
        ESP_LOGI(tag, "pbkdf2(\"password\",\"salt\",1000) = %s -> %s", text, ok ? "OK" : "WRONG");
    }

    // --- HMAC-SHA256 through the generic MD API (what CHIP's classic crypto
    //     PAL uses for its PBKDF2) ---
    {
        const mbedtls_md_info_t* info = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
        if (info == nullptr) {
            ESP_LOGW(tag, "mbedtls_md_info_from_type(SHA256) -> NULL (no MD API)");
        } else {
            mbedtls_md_context_t ctx;
            mbedtls_md_init(&ctx);
            const int setup = mbedtls_md_setup(&ctx, info, 1);
            if (setup != 0) {
                ESP_LOGW(tag, "mbedtls_md_setup(hmac) -> %d", setup);
            } else {
                unsigned char mac[32];
                const char* key = "key";
                const char* msg = "The quick brown fox jumps over the lazy dog";
                mbedtls_md_hmac_starts(&ctx, reinterpret_cast<const unsigned char*>(key), 3);
                mbedtls_md_hmac_update(&ctx, reinterpret_cast<const unsigned char*>(msg), std::strlen(msg));
                mbedtls_md_hmac_finish(&ctx, mac);
                hex(mac, sizeof(mac), text, sizeof(text));
                const bool ok = std::strcmp(text, kHmac) == 0;
                all_ok = all_ok && ok;
                ESP_LOGI(tag, "mbedtls_md hmac-sha256 = %s -> %s", text, ok ? "OK" : "WRONG");
                mbedtls_md_free(&ctx);
            }
        }
    }

    // --- P-256: the primitive SPAKE2P (and the PASE MAC) is built on ---
    {
        mbedtls_ecp_group grp;
        mbedtls_ecp_point two_g;
        mbedtls_ecp_point three_g;
        mbedtls_ecp_point result;
        mbedtls_mpi n;
        mbedtls_mpi one;
        mbedtls_ecp_group_init(&grp);
        mbedtls_ecp_point_init(&two_g);
        mbedtls_ecp_point_init(&three_g);
        mbedtls_ecp_point_init(&result);
        mbedtls_mpi_init(&n);
        mbedtls_mpi_init(&one);

        const int load = mbedtls_ecp_group_load(&grp, MBEDTLS_ECP_DP_SECP256R1);
        if (load != 0) {
            ESP_LOGE(tag, "mbedtls_ecp_group_load failed: %d", load);
            all_ok = false;
        } else {
            unsigned char point[65];
            std::size_t olen = 0;

            mbedtls_mpi_lset(&n, 2);
            const int mul = mbedtls_ecp_mul(&grp, &two_g, &n, &grp.G, fake_rng, nullptr);
            mbedtls_ecp_point_write_binary(&grp, &two_g, MBEDTLS_ECP_PF_UNCOMPRESSED, &olen, point, sizeof(point));
            hex(point, olen, text, sizeof(text));
            const bool ok2 = (mul == 0) && std::strcmp(text, k2G) == 0;
            all_ok = all_ok && ok2;
            ESP_LOGI(tag, "p256 2G [%d] = %s -> %s", mul, text, ok2 ? "OK" : "WRONG");

            // 3G = 1*G + 1*2G, through the add path.
            mbedtls_mpi_lset(&one, 1);
            const int muladd = mbedtls_ecp_muladd(&grp, &three_g, &one, &grp.G, &one, &two_g);
            olen = 0;
            mbedtls_ecp_point_write_binary(&grp, &three_g, MBEDTLS_ECP_PF_UNCOMPRESSED, &olen, point, sizeof(point));
            hex(point, olen, text, sizeof(text));
            const bool ok3 = (muladd == 0) && std::strcmp(text, k3G) == 0;
            all_ok = all_ok && ok3;
            ESP_LOGI(tag, "p256 3G (muladd) [%d] = %s -> %s", muladd, text, ok3 ? "OK" : "WRONG");

            // 10G = 5 * 2G — a scalar times a point that is NOT the generator.
            // This is the shape of the ECDH in a CASE session and of SPAKE2P's
            // own point multiplication, so it is the case that matters for
            // Matter on a chip with an ECC accelerator.
            mbedtls_mpi_lset(&n, 5);
            const int mul10 = mbedtls_ecp_mul(&grp, &result, &n, &two_g, fake_rng, nullptr);
            olen = 0;
            mbedtls_ecp_point_write_binary(&grp, &result, MBEDTLS_ECP_PF_UNCOMPRESSED, &olen, point, sizeof(point));
            hex(point, olen, text, sizeof(text));
            const bool ok10 = (mul10 == 0) && std::strcmp(text, k10G) == 0;
            all_ok = all_ok && ok10;
            ESP_LOGI(tag, "p256 10G (5 * 2G) [%d] = %s -> %s", mul10, text, ok10 ? "OK" : "WRONG");

            // 21G = 3*2G + 5*3G — a muladd of two computed points.
            mbedtls_mpi_lset(&n, 3);
            mbedtls_mpi five;
            mbedtls_mpi_init(&five);
            mbedtls_mpi_lset(&five, 5);
            const int muladd21 = mbedtls_ecp_muladd(&grp, &result, &n, &two_g, &five, &three_g);
            olen = 0;
            mbedtls_ecp_point_write_binary(&grp, &result, MBEDTLS_ECP_PF_UNCOMPRESSED, &olen, point, sizeof(point));
            hex(point, olen, text, sizeof(text));
            const bool ok21 = (muladd21 == 0) && std::strcmp(text, k21G) == 0;
            all_ok = all_ok && ok21;
            ESP_LOGI(tag, "p256 21G (3*2G + 5*3G) [%d] = %s -> %s", muladd21, text, ok21 ? "OK" : "WRONG");
            mbedtls_mpi_free(&five);
        }
        mbedtls_mpi_free(&one);
        mbedtls_mpi_free(&n);
        mbedtls_ecp_point_free(&two_g);
        mbedtls_ecp_point_free(&three_g);
        mbedtls_ecp_point_free(&result);
        mbedtls_ecp_group_free(&grp);
    }

    if (!all_ok) {
        ESP_LOGE(tag, "the crypto self-test FAILED — Matter (PASE, CASE, attestation) will not work");
    }
    return all_ok;
}

}  // namespace keystone
