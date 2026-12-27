# FILES oussi: a file manager for the Xbox 360 (xsdk). Build with xsdk's toolchain file:
#   cmake -S app/filemanager -B build/files -G Ninja -DCMAKE_TOOLCHAIN_FILE=<xsdk>/cmake/xsdk.cmake
# -DUI_CLASSIC=ON builds the text-only look, which needs no shaders.
cmake_minimum_required(VERSION 3.25)
project(FILES_oussi C)

option(UI_CLASSIC "The text-only look: no shaders, no pictures" OFF)
# The update client over HTTPS: needs mbedtls-xenon, built first. Give its folder with -DMBEDTLS_DIR=<folder>.
option(UPDATE_TLS "Build the update client over HTTPS (needs mbedtls-xenon)" OFF)

set(CORE_SOURCES
    main.c
    fileops.c
    zipcore.c
    zipwrite.c
    lzma.c
    sevenzip.c
    crypto.c
    player.c
    stream_audio.c
    iso9660.c
    fontcff.c
    ftpd.c
    userfont.c
    tar_x.c
    gzip_x.c
    music.c
    wallpaper.c
    png.c
    gif.c
    picture.c
    update_http.c
    net_http.c
    update.c)

add_executable(FILES_oussi ${CORE_SOURCES})
set_target_properties(FILES_oussi PROPERTIES C_STANDARD 17 C_EXTENSIONS ON)
target_compile_options(FILES_oussi PRIVATE -Wall -Wextra -Wno-error)
target_compile_definitions(FILES_oussi PRIVATE PLAYER_XSDK)

if(UI_CLASSIC)
	target_compile_definitions(FILES_oussi PRIVATE UI_CLASSIC)
	set(XEX_NAME "FILES oussi classic")
else()
	# The glass look: the drawing module and its shaders (writes FILES_oussi_shaders.h, with ui_vert and ui_frag).
	target_sources(FILES_oussi PRIVATE ui2d.c)
	xsdk_add_shaders(FILES_oussi ui.vert ui.frag)
	set(XEX_NAME "FILES oussi")
endif()
if(UPDATE_TLS)
	if(NOT MBEDTLS_DIR)
		message(FATAL_ERROR "UPDATE_TLS needs -DMBEDTLS_DIR=<the mbedtls-xenon install folder>")
	endif()
	target_sources(FILES_oussi PRIVATE update_tls.c)
	target_compile_definitions(FILES_oussi PRIVATE UPDATE_TLS)
	target_include_directories(FILES_oussi PRIVATE ${MBEDTLS_DIR}/include)
	target_link_libraries(FILES_oussi PRIVATE
		${MBEDTLS_DIR}/lib/libmbedtls.a
		${MBEDTLS_DIR}/lib/libmbedx509.a
		${MBEDTLS_DIR}/lib/libmbedcrypto.a)
endif()
# H.264 decoding (OpenH264, built by the workflow): on only when both paths are given.
set(OPENH264_LIB "" CACHE FILEPATH "Path to libopenh264dec.a (built for the Xbox 360)")
set(OPENH264_INC "" CACHE PATH "Folder with codec_api.h, codec_app_def.h and codec_def.h")
if(OPENH264_LIB AND OPENH264_INC)
	target_sources(FILES_oussi PRIVATE h264dec.c video_play.c yuv2rgb.c hls_playlist.c ts_demux.c)
	target_include_directories(FILES_oussi PRIVATE ${OPENH264_INC} ${CMAKE_CURRENT_SOURCE_DIR})
	target_compile_definitions(FILES_oussi PRIVATE H264_ENABLED)
	target_link_libraries(FILES_oussi PRIVATE ${OPENH264_LIB} stdc++)
endif()
# FFmpeg (video decoding of H.264 High and MPEG-TS): on when FFMPEG_DIR holds include/ and lib/ (built by the workflow).
set(FFMPEG_DIR "" CACHE PATH "Folder with include/ and lib/ of the Xbox FFmpeg build")
if(FFMPEG_DIR)
	target_sources(FILES_oussi PRIVATE lavc_dec.c ffmpeg_shim.c prefetch.c)
	target_include_directories(FILES_oussi PRIVATE ${FFMPEG_DIR}/include)
	target_compile_definitions(FILES_oussi PRIVATE FFMPEG_ENABLED)
	target_link_libraries(FILES_oussi PRIVATE
		${FFMPEG_DIR}/lib/libavformat.a
		${FFMPEG_DIR}/lib/libavcodec.a
		${FFMPEG_DIR}/lib/libavutil.a
		${FFMPEG_DIR}/lib/libswresample.a)
endif()
xsdk_add_xex(FILES_oussi NAME "${XEX_NAME}")
