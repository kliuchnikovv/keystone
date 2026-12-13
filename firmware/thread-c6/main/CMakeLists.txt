# Thread network co-processor main component.
# OpenThread as a Border Router (SRP server + DNS-SD + border routing), a Wi-Fi
# STA as the backbone, mDNS reflecting SRP onto Wi-Fi, the UART link to the
# brain and the OTA sink — always.
#
# When ESP_MATTER_PATH is set, esp-matter is linked in as well so the chip can
# serve as a Matter accessory + bridge (docs/matter-backlog.md § 10, F2). The
# matter_entry / bridge code lives in its own translation units so a build
# without esp-matter is still a working Thread host.
#
# Two images of this app, one per OTA slot (docs/commissioner-swap.md):
#   - the server image (the default): the Matter accessory + bridge, so Apple
#     Home sees the hub.
#   - the commissioner image (KS_COMMISSIONER=1): the CHIP controller, so the
#     hub can add Matter devices. The brain pushes this image into the other
#     slot and the chip boots into it when a device has to be added; afterwards
#     it switches back to the server image.
set(KS_SRCS "main.cpp" "status_led.cpp" "image_slots.cpp" "pending_commission.cpp")
set(KS_REQUIRES core esp_uart_link esp_ota_sink hubproto nvs_boot_id
                nvs_flash esp_timer esp_netif esp_event
                openthread vfs console
                # The boot-time crypto self-test: SHA-256, HMAC, PBKDF2 and
                # P-256 against known answers (firmware/crypto_selftest).
                crypto_selftest)
set(KS_PRIV_INCLUDES "")
if(DEFINED ENV{ESP_MATTER_PATH})
    # The commissioner image replaces the server: it links the CHIP controller
    # instead, and the app_bridge (the server's side) has no place there.
    if(NOT DEFINED ENV{KS_COMMISSIONER})
        list(APPEND KS_REQUIRES esp_matter esp_matter_bridge app_bridge
             # The controller: the server image also needs to talk to Matter
             # devices that this hub commissioned (through its commissioner
             # image, which saved them to NVS before swapping back here). The
             # controller code is what opens a CASE session to each, subscribes
             # to its clusters, and publishes the reports as STATE on the bus.
             # The commissioner image's own code (commissioner.cpp) that does
             # this is linked only when KS_COMMISSIONER is defined; here we
             # link the controller library so the server image can do the
             # same subscription work.
             esp_matter_controller)
        list(APPEND KS_SRCS "matter_accessory.cpp" "matter_bridge.cpp" "keystone_bridged_device.cpp"
             # matter_subscriber: keep chip 0x03 (the Matter pseudo-chip) alive
             # after the commissioner image hands control back here. It reads
             # the node table the commissioner persisted (NVS namespace
             # "matter"), announces chip 0x03 to the brain and (re-)declares
             # the saved entities, so the app does not see every commissioned
             # Matter device as "offline".
             "matter_subscriber.cpp"
             # matter_subscription: the live values. The commissioner image
             # subscribes to the device it just commissioned, but it swaps back
             # here as soon as the attempt is over — and with it goes the
             # subscription, so the readings stop at whatever they were when
             # the commissioning ended (the app shows "0" instead of the
             # temperature). This module subscribes to the saved nodes again,
             # this time by the operational address the commissioner saved, and
             # publishes the reports as STATE.
             "matter_subscription.cpp")
        # The controller's public headers live in its core/ directory, and the
        # subscribe command's in commands/ — neither is on the include path by
        # default. matter_subscription.cpp uses both.
        list(APPEND KS_PRIV_INCLUDES
             "${ESP_MATTER_PATH}/components/esp_matter_controller/core"
             "${ESP_MATTER_PATH}/components/esp_matter_controller/commands"
             # The CHIP platform headers: the controller's public header does
             # not pull them in, but the CASE session and the address resolver
             # live there.
             "${ESP_MATTER_PATH}/connectedhomeip/connectedhomeip/src/include"
             "${ESP_MATTER_PATH}/connectedhomeip/connectedhomeip/src/platform"
             "${ESP_MATTER_PATH}/connectedhomeip/connectedhomeip/src/lib/dnssd")
    endif()
    # The bridge needs esp-matter's own headers and the integration header of
    # the Electrical Energy Measurement cluster (NotifyCumulativeEnergyMeasured).
    list(APPEND KS_PRIV_INCLUDES
         "${ESP_MATTER_PATH}/examples/common/utils"
         "${ESP_MATTER_PATH}/components/esp_matter"
         "${ESP_MATTER_PATH}/components/esp_matter/data_model/private"
         "${ESP_MATTER_PATH}/components/esp_matter/data_model_provider/clusters/electrical_energy_measurement")
endif()

# The commissioner image: the CHIP controller instead of the Matter server.
if(DEFINED ENV{KS_COMMISSIONER})
    list(APPEND KS_REQUIRES esp_matter_controller)
    # commissioner_mode.cpp is the glue between the CHIP controller and the
    # co-processor's ordinary life, so it needs the controller's headers —
    # which the server image does not link at all (there the Matter server and
    # the bridge are in charge). The OTA-slot bookkeeping that BOTH images need
    # lives in image_slots.cpp, which is in the base list above.
    list(APPEND KS_SRCS "commissioner.cpp" "commissioner_mode.cpp" "matter_paa.cpp")
    # The controller's public headers live in its core/ directory, and the
    # pairing command's in commands/ — neither is on the include path by
    # default.
    list(APPEND KS_PRIV_INCLUDES
         "${ESP_MATTER_PATH}/components/esp_matter"
         "${ESP_MATTER_PATH}/components/esp_matter/data_model/private"
         "${ESP_MATTER_PATH}/components/esp_matter_controller/core"
         "${ESP_MATTER_PATH}/components/esp_matter_controller/commands"
         # The commissioner's own mode brings the CHIP stack up by hand (see
         # commissioner_mode.cpp: mode_start), because esp_matter::start() would
         # also start a Thread stack of its own and this image runs its own
         # OpenThread. So the CHIP platform headers are needed here — the
         # controller's public header does not pull them in.
         "${ESP_MATTER_PATH}/connectedhomeip/connectedhomeip/src/include"
         "${ESP_MATTER_PATH}/connectedhomeip/connectedhomeip/src/platform"
         # The mDNS resolver's own header: the commissioner starts it by hand
         # (src/app/server/Server.cpp does it for the Matter *server*, and this
         # image has no Matter server), because without it the resolver has no
         # listening UDP endpoint and the query for the device's operational
         # address goes nowhere.
         "${ESP_MATTER_PATH}/connectedhomeip/connectedhomeip/src/lib/dnssd")
else()
    # The server image: the Border Router and its Wi-Fi backbone. The Wi-Fi
    # stack is ~0.7 MB of the image (net80211 + mesh + pp + wpa_supplicant),
    # so it is left out of the commissioner's build entirely — there the
    # commissioner is an ordinary node of the Thread network and needs no
    # backbone. The link to the brain is the UART in both images.
    #
    # esp_coex is the Wi-Fi/802.15.4 coexistence arbiter: the C6 has ONE
    # radio for both, so the server image has to tell the arbiter about the
    # 802.15.4 radio before the Thread role comes up.
    list(APPEND KS_REQUIRES esp_wifi esp_coex)
    # The mDNS component: the responder that publishes the reflected SRP
    # records onto the LAN. The diagnostic (mdns_probe.cpp) also reads the
    # component's private headers — the service list and the responder's
    # state are not reachable through the public API, and they are exactly
    # what has to be seen to tell "the responder is down" from "the device
    # never registered".
    list(APPEND KS_REQUIRES mdns)
    list(APPEND KS_SRCS "mdns_probe.cpp")
    # The mDNS component's private headers (the service list, the responder's
    # state). idf_component_get_property() cannot be used here: it is called
    # while the requirements are being computed, and the component is not
    # registered yet. The path is the component's own directory, which the
    # component manager resolves from the managed_components folder.
    list(APPEND KS_PRIV_INCLUDES
         "${CMAKE_CURRENT_LIST_DIR}/../managed_components/espressif__mdns/private_include")
endif()

idf_component_register(SRCS ${KS_SRCS}
                       INCLUDE_DIRS "."
                       PRIV_INCLUDE_DIRS ${KS_PRIV_INCLUDES}
                       REQUIRES ${KS_REQUIRES})

if(DEFINED ENV{ESP_MATTER_PATH})
    target_compile_options(${COMPONENT_LIB} PRIVATE "-DCHIP_HAVE_CONFIG_H")
endif()

if(DEFINED ENV{KS_COMMISSIONER})
    target_compile_definitions(${COMPONENT_LIB} PRIVATE "KS_COMMISSIONER=1")
endif()
