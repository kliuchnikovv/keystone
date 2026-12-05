# The boot-time crypto self-test.
#
# It uses the legacy mbedTLS SHA-256 API (mbedtls/sha256.h). IDF 6.x moved
# SHA into tf-psa-crypto and dropped that public header, so on IDF 6 the
# component compiles to nothing — the test is for the Matter builds (IDF 5.5,
# the esp-matter image), and the apps that use IDF 6 (the brain) do not run
# any Matter crypto.
if(IDF_VERSION_MAJOR GREATER_EQUAL 6)
  idf_component_register(SRCS "" INCLUDE_DIRS "include")
else()
  idf_component_register(SRCS crypto_selftest.cpp
                         INCLUDE_DIRS "include"
                         REQUIRES mbedtls)
endif()
