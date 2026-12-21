# The hub's TLS identity comes from scripts/gen-hub-cert.sh (hub_identity.cpp, not in git).
# Without it the firmware still builds and serves the app protocol over plain ws:// only
# (development); with it, wss:// is served.
set(KS_SRCS main.cpp ota_job.cpp device_ota_job.cpp app_server.cpp relay_client.cpp status_led.cpp ble_setup.cpp)
set(KS_DEFS "")
if(EXISTS "${CMAKE_CURRENT_LIST_DIR}/hub_identity.cpp")
  list(APPEND KS_SRCS hub_identity.cpp)
  list(APPEND KS_DEFS KEYSTONE_HAVE_TLS=1)
endif()

set(KS_REQUIRES core esp_uart_link hubproto esp_timer esp_http_client esp_http_server esp_https_server esp-tls mdns esp_websocket_client
                # PlatformIO adds the components of the headers a source includes; with
                # plain idf.py they have to be named here.
                esp_wifi esp_event esp_netif console esp_app_format nvs_flash driver bt)

# Plugin runtime (Plan 1b): the engine + manager live in wasm_host, the
# interpreter in the vendored `wamr` component. Set KS_NO_PLUGINS=1 in the env
# to leave both OUT of the image (frees ~9 KB of internal DRAM — the engine's
# static tare — and ~2 KB of RAM-reserved WAMR heap). It is a way out for a
# board with very little RAM; the N16R8 has plenty now that the hub does not
# carry Matter.
if(DEFINED ENV{KS_NO_PLUGINS} AND NOT "$ENV{KS_NO_PLUGINS}" STREQUAL "0")
  list(APPEND KS_DEFS KEYSTONE_NO_PLUGINS=1)
else()
  list(APPEND KS_REQUIRES wasm_host)
endif()

# One-off debug image for the BOOT button: timestamped GPIO0 edge logger with live LED feedback.
# Set KS_BOOT_DEBUG=1 to turn on; leave unset for normal builds.
if(DEFINED ENV{KS_BOOT_DEBUG} AND NOT "$ENV{KS_BOOT_DEBUG}" STREQUAL "0")
  list(APPEND KS_DEFS KS_BOOT_DEBUG=1)
endif()

# The hub does NOT carry Matter: no CHIP stack, no commissioner, no bridge.
# The Matter co-processor (chip 0x03) holds the commissioner and the fabric; the
# brain only speaks hubproto with it — it forwards the app's commissioning
# request (MatterPair) and keeps the last state it reports (MatterResult).
# That is what gives the plugins (WAMR) the internal DRAM they need.
# See docs/commissioner-swap.md and docs/matter-backlog.md §10.

idf_component_register(SRCS ${KS_SRCS}
                       INCLUDE_DIRS "."
                       REQUIRES ${KS_REQUIRES})

if(KS_DEFS)
  target_compile_definitions(${COMPONENT_LIB} PRIVATE ${KS_DEFS})
endif()
