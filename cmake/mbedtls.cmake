# Provides mbedTLS for the host build.
#
# The firmware gets mbedTLS from ESP-IDF; the host build needs its own copy so
# that core/src/crypto_mbedtls.cpp — the ONE implementation of the crypto seam —
# is the code the host tests actually execute. A separate "test backend" would
# let the host tests pass while the code on the chip was wrong, which is the
# failure this arrangement exists to prevent (design doc §11).
#
# Order of preference:
#   1) An mbedTLS already installed on the system (find_package).
#   2) FetchContent from GitHub (network on first configure; cached afterwards).

find_package(MbedTLS QUIET)

if(NOT MbedTLS_FOUND)
  include(FetchContent)
  # Everything we do not need, off: we want libmbedcrypto, not their test suite.
  set(ENABLE_PROGRAMS      OFF CACHE BOOL "" FORCE)
  set(ENABLE_TESTING       OFF CACHE BOOL "" FORCE)
  set(MBEDTLS_FATAL_WARNINGS OFF CACHE BOOL "" FORCE)  # their -Werror is not ours
  FetchContent_Declare(MbedTLS
    GIT_REPOSITORY https://github.com/Mbed-TLS/mbedtls.git
    GIT_TAG        v3.6.2
    GIT_SHALLOW    TRUE
    GIT_SUBMODULES_RECURSE TRUE)
  FetchContent_MakeAvailable(MbedTLS)
endif()
