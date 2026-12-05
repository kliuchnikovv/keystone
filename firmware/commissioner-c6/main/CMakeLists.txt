# Stage 0: just enough to bring up esp_matter + the CHIP controller, log
# heap before/after. matter_paa.cpp is lifted straight from brain-s3.
set(KS_SRCS main.cpp matter_paa.cpp)
set(KS_REQUIRES nvs_flash esp_timer console vfs
                esp_matter esp_matter_controller
                # The boot-time crypto self-test (SHA-256 / HMAC / PBKDF2 / P-256
                # against known answers) — see firmware/components/crypto_selftest.
                crypto_selftest)

idf_component_register(SRCS ${KS_SRCS}
                       INCLUDE_DIRS "."
                       REQUIRES ${KS_REQUIRES})

target_compile_options(${COMPONENT_LIB} PRIVATE "-DCHIP_HAVE_CONFIG_H")
