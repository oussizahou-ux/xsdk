# FILES oussi updater: its own program. Built with mbedtls-xenon (MBEDTLS_DIR).
cmake_minimum_required(VERSION 3.25)
project(FILES_oussi_updater C)

if(NOT MBEDTLS_DIR)
  message(FATAL_ERROR "the updater needs -DMBEDTLS_DIR=<mbedtls-xenon install folder>")
endif()

set(FM ${CMAKE_CURRENT_SOURCE_DIR}/../filemanager)
add_executable(FILES_oussi_updater
    main.c
    ${FM}/update.c
    ${FM}/update_http.c
    ${FM}/update_tls.c
    ${FM}/crypto.c
    ${FM}/fileops.c
    ${FM}/zipcore.c
    ${FM}/zipwrite.c
    ${FM}/lzma.c
    ${FM}/sevenzip.c)
set_target_properties(FILES_oussi_updater PROPERTIES C_STANDARD 17 C_EXTENSIONS ON)
target_compile_definitions(FILES_oussi_updater PRIVATE UPDATE_TLS)
target_include_directories(FILES_oussi_updater PRIVATE ${FM} ${CMAKE_CURRENT_SOURCE_DIR}/../../core ${MBEDTLS_DIR}/include)
target_link_libraries(FILES_oussi_updater PRIVATE
    ${MBEDTLS_DIR}/lib/libmbedtls.a
    ${MBEDTLS_DIR}/lib/libmbedx509.a
    ${MBEDTLS_DIR}/lib/libmbedcrypto.a)
xsdk_add_xex(FILES_oussi_updater NAME "FILES oussi updater")
