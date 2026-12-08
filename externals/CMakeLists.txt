# Definitions for all external bundled libraries

# Suppress warnings from external libraries
if (MSVC)
    add_compile_options(/W0)
else()
    add_compile_options(-w)
endif()

function(target_disable_warnings target)
    if (MSVC)
        target_compile_options(${target} INTERFACE /W0)
    else()
        target_compile_options(${target} INTERFACE -w)
    endif()
endfunction()

set(CMAKE_MODULE_PATH ${CMAKE_MODULE_PATH} ${PROJECT_SOURCE_DIR}/CMakeModules)
include(DownloadExternals)
include(ExternalProject)

# Boost
if (USE_SYSTEM_BOOST)
    unset(BOOST_ROOT CACHE)
    unset(Boost_INCLUDE_DIR CACHE)
    set(Boost_NO_SYSTEM_PATHS OFF CACHE BOOL "" FORCE)
else()
    message(STATUS "Including vendored Boost library")
    set(BOOST_ROOT "${CMAKE_SOURCE_DIR}/externals/boost" CACHE STRING "")
    set(Boost_INCLUDE_DIR "${CMAKE_SOURCE_DIR}/externals/boost" CACHE STRING "")
    set(Boost_NO_SYSTEM_PATHS ON CACHE BOOL "")
    add_library(boost INTERFACE)
    target_include_directories(boost INTERFACE ${Boost_INCLUDE_DIR})
    target_disable_warnings(boost)

    # Boost::serialization
    file(GLOB boost_serialization_SRC "${CMAKE_SOURCE_DIR}/externals/boost/libs/serialization/src/*.cpp")
    add_library(boost_serialization STATIC ${boost_serialization_SRC})
    target_link_libraries(boost_serialization PUBLIC boost)

    # Boost::iostreams
    set(boost_iostreams_SRC
        ${CMAKE_SOURCE_DIR}/externals/boost/libs/iostreams/src/file_descriptor.cpp
    )
    # Libnx lacks mmap, but it's also not needed
    if (NOT DEKOPON)
        list(APPEND boost_iostreams_SRC
            ${CMAKE_SOURCE_DIR}/externals/boost/libs/iostreams/src/mapped_file.cpp)
    endif()
    add_library(boost_iostreams STATIC ${boost_iostreams_SRC})
    target_link_libraries(boost_iostreams PUBLIC boost)
    # Add additional boost libs here; remember to ALIAS them in the root CMakeLists!
endif()

# Catch2
if (ENABLE_TESTS)
    add_library(catch2 INTERFACE)
    if(USE_SYSTEM_CATCH2)
        find_package(Catch2 3.0.0 REQUIRED)
    else()
        set(CATCH_INSTALL_DOCS OFF CACHE BOOL "")
        set(CATCH_INSTALL_EXTRAS OFF CACHE BOOL "")
        add_subdirectory(catch2 EXCLUDE_FROM_ALL)
    endif()
    target_link_libraries(catch2 INTERFACE Catch2::Catch2WithMain)
    include(Catch)
endif()

# Crypto++
if(USE_SYSTEM_CRYPTOPP)
    find_package(cryptopp REQUIRED)
    add_library(cryptopp INTERFACE)
    target_link_libraries(cryptopp INTERFACE cryptopp::cryptopp)
else()
    set(CRYPTOPP_BUILD_TESTING OFF CACHE BOOL "")
    set(CRYPTOPP_INSTALL OFF CACHE BOOL "")
    add_subdirectory(cryptopp EXCLUDE_FROM_ALL)
    if (DEKOPON)
        # Use arc4random from libnx over the Unix /dev/urandom
        target_compile_definitions(cryptopp PUBLIC OS_RNG_AVAILABLE NONBLOCKING_RNG_AVAILABLE)
        target_compile_definitions(cryptopp PRIVATE USE_FREEBSD_ARC4RANDOM)
        # Switch is hard defined to what it supports in cryptopp
        target_compile_definitions(cryptopp PRIVATE CRYPTOPP_NO_CPU_FEATURE_PROBES)
    endif()
endif()

# dds-ktx
add_library(dds-ktx INTERFACE)
target_include_directories(dds-ktx INTERFACE ./dds-ktx)
target_disable_warnings(dds-ktx)

# fmt and Xbyak need to be added before dynarmic
# libfmt
if(USE_SYSTEM_FMT)
    add_library(fmt INTERFACE)
    find_package(fmt REQUIRED)
    target_link_libraries(fmt INTERFACE fmt::fmt)
else()
    option(FMT_INSTALL "" ON)
    add_subdirectory(fmt EXCLUDE_FROM_ALL)
endif()


# Xbyak
if ("x86_64" IN_LIST ARCHITECTURE)
    if(USE_SYSTEM_XBYAK)
        find_package(xbyak REQUIRED)
        add_library(xbyak INTERFACE)
        target_link_libraries(xbyak INTERFACE xbyak::xbyak)
    else()
        add_subdirectory(xbyak EXCLUDE_FROM_ALL)
    endif()
endif()

# Oaknut
if ("arm64" IN_LIST ARCHITECTURE)
    if(USE_SYSTEM_OAKNUT)
        find_package(oaknut REQUIRED)
        add_library(oaknut INTERFACE)
        target_link_libraries(oaknut INTERFACE merry::oaknut)
    else()
        add_subdirectory(oaknut EXCLUDE_FROM_ALL)
    endif()

    if (DEKOPON)
        # Isolate the libnx calls in their own TU and hand them to oaknut through a libnx-free header due to duplicate, differing definitions of u128.
        add_library(oaknut_horizon_jit STATIC
            switch_stubs/oaknut/horizon_jit.cpp
            switch_stubs/oaknut/horizon_jit.h
        )
        target_include_directories(oaknut_horizon_jit PUBLIC switch_stubs)
        if (OUNCE)
            target_link_libraries(oaknut_horizon_jit PRIVATE kaihen)
        endif()
        target_include_directories(oaknut INTERFACE
            $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/switch_stubs>)
        # Since LTO is disabled, we need to propagate the libnx JIT shim to every oaknut consumer
        target_link_libraries(oaknut INTERFACE $<BUILD_INTERFACE:oaknut_horizon_jit>)
    endif()
endif()

# Dynarmic
if ("x86_64" IN_LIST ARCHITECTURE OR "arm64" IN_LIST ARCHITECTURE)
    if(USE_SYSTEM_DYNARMIC)
        find_package(dynarmic REQUIRED)
        add_library(dynarmic INTERFACE)
        target_link_libraries(dynarmic INTERFACE dynarmic::dynarmic)
        # The dynarmic package's cmake files are helpfully completely silent
        # so we have to inform the user of its status ourselves
        if(TARGET dynarmic::dynarmic)
            message(STATUS "Found dynarmic")
        endif()
    else()
        set(DYNARMIC_TESTS OFF CACHE BOOL "")
        set(DYNARMIC_FRONTENDS "A32" CACHE STRING "")
        set(DYNARMIC_USE_PRECOMPILED_HEADERS ${CITRA_USE_PRECOMPILED_HEADERS} CACHE BOOL "")
        add_subdirectory(dynarmic EXCLUDE_FROM_ALL)
    endif()
endif()

# getopt
if (MSVC)
    add_subdirectory(getopt EXCLUDE_FROM_ALL)
endif()

# inih
if(USE_SYSTEM_INIH)
    find_package(inih REQUIRED COMPONENTS inih inir)
    add_library(inih INTERFACE)
    target_link_libraries(inih INTERFACE inih::inih inih::inir)
else()
    add_subdirectory(inih EXCLUDE_FROM_ALL)
endif()

# MicroProfile
add_library(microprofile INTERFACE)
target_include_directories(microprofile INTERFACE ./microprofile)
target_disable_warnings(microprofile)
if (ENABLE_MICROPROFILE)
    target_compile_definitions(microprofile INTERFACE MICROPROFILE_ENABLED=1)
else()
    target_compile_definitions(microprofile INTERFACE MICROPROFILE_ENABLED=0)
endif()

# microtar
add_library(microtar STATIC ./microtar/src/microtar.c)
target_include_directories(microtar PUBLIC ./microtar/src)

# Nihstro
add_library(nihstro-headers INTERFACE)
target_include_directories(nihstro-headers INTERFACE ./nihstro/include)
target_disable_warnings(nihstro-headers)
if (NOT MSVC)
    # TODO: For some reason MSYS2 still applied this warnin even with -w
    target_compile_options(nihstro-headers INTERFACE -Wno-invalid-specialization)
endif()

# Open Source Archives
add_subdirectory(open_source_archives EXCLUDE_FROM_ALL)

# faad2
if(NOT USE_SYSTEM_FAAD)
    add_subdirectory(faad2 EXCLUDE_FROM_ALL)
endif()

# SoundTouch
if(NOT USE_SYSTEM_SOUNDTOUCH)
    set(INTEGER_SAMPLES ON CACHE BOOL "")
    set(SOUNDSTRETCH OFF CACHE BOOL "")
    set(SOUNDTOUCH_DLL OFF CACHE BOOL "")
    add_subdirectory(soundtouch EXCLUDE_FROM_ALL)
    target_compile_definitions(SoundTouch PUBLIC SOUNDTOUCH_INTEGER_SAMPLES)
endif()

# Teakra
set(BUILD_TESTING OFF CACHE BOOL "")
if (USE_SYSTEM_TEAKRA)
    find_package(teakra CONFIG REQUIRED)
    message(STATUS "Using system Teakra")
else()
    message(STATUS "Using bundled Teakra")
    if ("x86_64" IN_LIST ARCHITECTURE)
        set(TEAKRA_ENABLE_JIT ON)
    else()
        set(TEAKRA_ENABLE_JIT OFF)
    endif()
    add_subdirectory(teakra EXCLUDE_FROM_ALL)
endif()

# SDL2
if (ENABLE_SDL2 AND NOT USE_SYSTEM_SDL2)
    add_subdirectory(sdl2 EXCLUDE_FROM_ALL)
endif()

# libusb
if (ENABLE_LIBUSB AND NOT USE_SYSTEM_LIBUSB)
    add_subdirectory(libusb EXCLUDE_FROM_ALL)
    set(LIBUSB_INCLUDE_DIR "" PARENT_SCOPE)
    set(LIBUSB_LIBRARIES usb PARENT_SCOPE)
endif()

# Zstandard
if(USE_SYSTEM_ZSTD)
    find_package(zstd REQUIRED)

    add_library(citra_zstd INTERFACE)

    if(TARGET zstd::libzstd_shared)
        target_link_libraries(citra_zstd INTERFACE zstd::libzstd_shared)
    elseif(TARGET zstd::libzstd_static)
        target_link_libraries(citra_zstd INTERFACE zstd::libzstd_static)
    elseif(TARGET libzstd_static)
        target_link_libraries(citra_zstd INTERFACE libzstd_static)
    else()
        message(FATAL_ERROR "No usable zstd CMake target was found")
    endif()
else()
    # These must be cache values because zstd's own CMake files define options.
    set(ZSTD_LEGACY_SUPPORT OFF CACHE BOOL "" FORCE)
    set(ZSTD_BUILD_PROGRAMS OFF CACHE BOOL "" FORCE)
    set(ZSTD_BUILD_SHARED OFF CACHE BOOL "" FORCE)
    set(ZSTD_BUILD_TESTS OFF CACHE BOOL "" FORCE)
    set(ZSTD_BUILD_CONTRIB OFF CACHE BOOL "" FORCE)

    add_subdirectory(zstd/build/cmake EXCLUDE_FROM_ALL)

    target_include_directories(libzstd_static INTERFACE
        $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/externals/zstd/lib>
        $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/externals/zstd/lib/common>
    )

    add_library(zstd_seekable STATIC
        ${CMAKE_CURRENT_SOURCE_DIR}/zstd/contrib/seekable_format/zstdseek_compress.c
        ${CMAKE_CURRENT_SOURCE_DIR}/zstd/contrib/seekable_format/zstdseek_decompress.c
    )

    target_include_directories(zstd_seekable PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/zstd/contrib/seekable_format
        ${CMAKE_CURRENT_SOURCE_DIR}/zstd/lib/common
    )

    target_link_libraries(zstd_seekable PUBLIC libzstd_static)

    add_library(citra_zstd INTERFACE)
    target_link_libraries(citra_zstd INTERFACE
        libzstd_static
        zstd_seekable
    )
endif()

# ENet
if(USE_SYSTEM_ENET)
    find_package(libenet REQUIRED)
    add_library(enet INTERFACE)
    target_link_libraries(enet INTERFACE libenet::libenet)
else()
    add_subdirectory(enet EXCLUDE_FROM_ALL)
    target_include_directories(enet INTERFACE ./enet/include)
endif()

# Cubeb
if (ENABLE_CUBEB)
    if(USE_SYSTEM_CUBEB)
        find_package(cubeb REQUIRED)
        add_library(cubeb INTERFACE)
        target_link_libraries(cubeb INTERFACE cubeb::cubeb)
        if(TARGET cubeb::cubeb)
            message(STATUS "Found system cubeb")
        endif()
    else()
        set(BUILD_TESTS OFF CACHE BOOL "")
        set(BUILD_TOOLS OFF CACHE BOOL "")
        set(BUNDLE_SPEEX ON CACHE BOOL "")
        add_subdirectory(cubeb EXCLUDE_FROM_ALL)
    endif()
endif()

# DiscordRPC
if (ENABLE_DISCORD_RPC)
    # rapidjson used by discord-rpc is old and doesn't correctly detect endianness for some platforms.
    include(TestBigEndian)
    test_big_endian(RAPIDJSON_BIG_ENDIAN)
    if(RAPIDJSON_BIG_ENDIAN)
        add_compile_definitions(RAPIDJSON_ENDIAN=1)
    else()
        add_compile_definitions(RAPIDJSON_ENDIAN=0)
    endif()

    # Apply a dummy CLANG_FORMAT_SUFFIX to disable discord-rpc's unnecessary automatic clang-format.
    set(CLANG_FORMAT_SUFFIX "dummy")

    add_subdirectory(discord-rpc EXCLUDE_FROM_ALL)
    target_include_directories(discord-rpc INTERFACE ./discord-rpc/include)
endif()

# LibRetro
if (ENABLE_LIBRETRO)
  add_library(libretro INTERFACE)
  target_include_directories(libretro INTERFACE ./libretro-common/libretro-common/include)
  if (ANDROID)
    add_subdirectory(libretro-common EXCLUDE_FROM_ALL)
  endif()
endif()

# JSON
add_library(json-headers INTERFACE)
if (USE_SYSTEM_JSON)
    find_package(nlohmann_json REQUIRED)
    target_link_libraries(json-headers INTERFACE nlohmann_json::nlohmann_json)
    get_target_property(NLOHMANN_PREFIX nlohmann_json::nlohmann_json INTERFACE_INCLUDE_DIRECTORIES)
    # The nlohmann-json3 package expects "#include <nlohmann/json.hpp>"
    # Citra uses "#include <json.hpp>" so we have to add this manually
    target_include_directories(json-headers SYSTEM INTERFACE "${NLOHMANN_PREFIX}/nlohmann")
else()
    target_include_directories(json-headers INTERFACE ./json)
    target_disable_warnings(json-headers)
endif()

# OpenSSL
if (DEKOPON)
    # LibreSSL built for Horizon.
    set(HAVE_ARC4RANDOM_BUF 1 CACHE INTERNAL "newlib provides arc4random_buf")
    set(HAVE_ARC4RANDOM_UNIFORM 1 CACHE INTERNAL "newlib provides arc4random_uniform")
    set(HAVE_ENDIAN_H 1 CACHE INTERNAL "libressl_horizon provides endian.h")

    set(LIBRESSL_SKIP_INSTALL ON CACHE BOOL "")
    set(OPENSSLDIR "/switch/dekopon/ssl")
    add_subdirectory(libressl EXCLUDE_FROM_ALL)

    target_sources(crypto_obj PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/libressl/crypto/crypto_lock.c"
        "${CMAKE_CURRENT_SOURCE_DIR}/libressl_horizon/ui_horizon.c")

    foreach(lssl_target crypto_obj ssl_obj)
        target_include_directories(${lssl_target} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/libressl_horizon")
        target_compile_definitions(${lssl_target} PRIVATE _GNU_SOURCE SSIZE_MAX=__LONG_MAX__ HAVE_INET_NTOP)
        target_disable_warnings(${lssl_target})
    endforeach()

    target_include_directories(ssl INTERFACE ./libressl/include)
    target_disable_warnings(ssl)
    get_directory_property(OPENSSL_LIBRARIES
        DIRECTORY libressl
        DEFINITION OPENSSL_LIBS)
elseif (USE_SYSTEM_OPENSSL)
    find_package(OpenSSL 1.1)
    set(OPENSSL_LIBRARIES OpenSSL::SSL OpenSSL::Crypto)
else()
    # LibreSSL
    set(LIBRESSL_SKIP_INSTALL ON CACHE BOOL "")
    set(OPENSSLDIR "/etc/ssl/")
    add_subdirectory(libressl EXCLUDE_FROM_ALL)
    target_include_directories(ssl INTERFACE ./libressl/include)
    target_disable_warnings(ssl)
    target_compile_definitions(ssl PRIVATE -DHAVE_INET_NTOP)
    get_directory_property(OPENSSL_LIBRARIES
        DIRECTORY libressl
        DEFINITION OPENSSL_LIBS)
endif()

# httplib
add_library(httplib INTERFACE)
if(USE_SYSTEM_CPP_HTTPLIB)
    find_package(CppHttp 0.14.1)
    # Detect if system cpphttplib is a shared library
    # this breaks building as Citra relies on functions that are moved
    # into the shared object.
    get_target_property(HTTP_LIBS httplib::httplib INTERFACE_LINK_LIBRARIES)
    if(HTTP_LIBS)
        message(WARNING "Shared cpp-http (${HTTP_LIBS}) not supported. Falling back to bundled...")
        target_include_directories(httplib INTERFACE ./httplib)
        target_disable_warnings(httplib)
    else()
        if(CppHttp_FOUND)
            target_link_libraries(httplib INTERFACE httplib::httplib)
        else()
            message(STATUS "Cpp-httplib not found or not suitable version! Falling back to bundled...")
            target_include_directories(httplib INTERFACE ./httplib)
            target_disable_warnings(httplib)
            endif()
    endif()
else()
    target_include_directories(httplib INTERFACE ./httplib)
    target_disable_warnings(httplib)
endif()
target_compile_options(httplib INTERFACE -DCPPHTTPLIB_OPENSSL_SUPPORT)
target_link_libraries(httplib INTERFACE ${OPENSSL_LIBRARIES})

if (UNIX AND NOT APPLE)
    add_subdirectory(gamemode EXCLUDE_FROM_ALL)
endif()

# cpp-jwt
if (ENABLE_WEB_SERVICE)
    if (USE_SYSTEM_CPP_JWT)
        find_package(cpp-jwt REQUIRED)
        add_library(cpp-jwt INTERFACE)
        target_link_libraries(cpp-jwt INTERFACE cpp-jwt::cpp-jwt)
    else()
        add_library(cpp-jwt INTERFACE)
        target_include_directories(cpp-jwt INTERFACE ./cpp-jwt/include)
        target_disable_warnings(cpp-jwt)
        target_compile_definitions(cpp-jwt INTERFACE CPP_JWT_USE_VENDORED_NLOHMANN_JSON)
    endif()
endif()

# lodepng
if(USE_SYSTEM_LODEPNG)
    add_library(lodepng INTERFACE)
    find_package(lodepng REQUIRED)
    target_link_libraries(lodepng INTERFACE lodepng::lodepng)
else()
    add_subdirectory(lodepng EXCLUDE_FROM_ALL)
endif()

# (xperia64): Only use libyuv on Android b/c of build issues on Windows and mandatory JPEG
if(ANDROID)
    # libyuv
    add_subdirectory(libyuv EXCLUDE_FROM_ALL)
    target_include_directories(yuv INTERFACE ./libyuv/include)
endif()

# OpenAL Soft
if (ENABLE_OPENAL)
    if(USE_SYSTEM_OPENAL)
        add_library(OpenAL INTERFACE)
        find_package(OpenAL REQUIRED)
        target_link_libraries(OpenAL INTERFACE OpenAL::OpenAL)
    else()
        if (BSD STREQUAL "OpenBSD")
            set(ALSOFT_BACKEND_SOLARIS OFF CACHE BOOL "")
        endif()
        set(ALSOFT_EMBED_HRTF_DATA ON CACHE BOOL "")
        set(ALSOFT_EXAMPLES OFF CACHE BOOL "")
        set(ALSOFT_INSTALL OFF CACHE BOOL "")
        set(ALSOFT_INSTALL_CONFIG OFF CACHE BOOL "")
        set(ALSOFT_INSTALL_HRTF_DATA OFF CACHE BOOL "")
        set(ALSOFT_INSTALL_AMBDEC_PRESETS OFF CACHE BOOL "")
        set(ALSOFT_UTILS OFF CACHE BOOL "")
        set(LIBTYPE "STATIC" CACHE STRING "")
        add_subdirectory(openal-soft EXCLUDE_FROM_ALL)
    endif()
endif()

# OpenGL dependencies
if (ENABLE_OPENGL)
    # Glad
    add_subdirectory(glad EXCLUDE_FROM_ALL)
endif()

# Vulkan dependencies
if (ENABLE_VULKAN OR OUNCE)
    # spirv-headers
    if(USE_SYSTEM_SPIRV_HEADERS)
        find_package(SPIRV-Headers REQUIRED)
        if(TARGET SPIRV-Headers::SPIRV-Headers)
            message(STATUS "Found SPIRV headers")
            get_target_property(SPIRV-Headers_SOURCE_DIR SPIRV-Headers::SPIRV-Headers INTERFACE_INCLUDE_DIRECTORIES)
            set(SPIRV-Headers_SOURCE_DIR "${SPIRV-Headers_SOURCE_DIR}/../") # Not sure why this is necessary
        endif()
    else()
        set(SPIRV-Headers_SOURCE_DIR "${CMAKE_SOURCE_DIR}/externals/spirv-headers")
        add_subdirectory(spirv-headers EXCLUDE_FROM_ALL)
    endif()

    # spirv-tools
    if(USE_SYSTEM_SPIRV_TOOLS)
        find_package(SPIRV-Tools REQUIRED)
        set(ALLOW_EXTERNAL_SPIRV_TOOLS ON)
    else()
        set(SPIRV_SKIP_EXECUTABLES ON)
        add_subdirectory(spirv-tools EXCLUDE_FROM_ALL)
    endif()

    # glslang
    if(USE_SYSTEM_GLSLANG)
        find_package(glslang REQUIRED)
        add_library(glslang INTERFACE)
        add_library(SPIRV INTERFACE)
        target_link_libraries(glslang INTERFACE glslang::glslang)
        target_link_libraries(SPIRV INTERFACE glslang::SPIRV)
        # System include path is different from submodule include path
        get_target_property(GLSLANG_PREFIX glslang::SPIRV INTERFACE_INCLUDE_DIRECTORIES)
        target_include_directories(SPIRV SYSTEM INTERFACE "${GLSLANG_PREFIX}/glslang")
    else()
        set(SKIP_GLSLANG_INSTALL ON CACHE BOOL "")
        set(ENABLE_GLSLANG_BINARIES OFF CACHE BOOL "")
        set(ENABLE_SPVREMAPPER OFF CACHE BOOL "")
        set(ENABLE_CTEST OFF CACHE BOOL "")
        set(ENABLE_HLSL OFF CACHE BOOL "")
        set(BUILD_EXTERNAL OFF CACHE BOOL "")
        add_subdirectory(glslang EXCLUDE_FROM_ALL)
    endif()

    # sirit
    add_subdirectory(sirit EXCLUDE_FROM_ALL)

    # VMA
    if(USE_SYSTEM_VMA)
        add_library(vma INTERFACE)
        find_package(VulkanMemoryAllocator REQUIRED)
        if(TARGET GPUOpen::VulkanMemoryAllocator)
            message(STATUS "Found VulkanMemoryAllocator")
            target_link_libraries(vma INTERFACE GPUOpen::VulkanMemoryAllocator)
        endif()
    else()
        add_library(vma INTERFACE)
        target_include_directories(vma INTERFACE ./vma/include)
        target_disable_warnings(vma)
    endif()

    # vulkan-headers
    add_library(vulkan-headers INTERFACE)
    if(USE_SYSTEM_VULKAN_HEADERS)
        find_package(Vulkan REQUIRED)
        if(TARGET Vulkan::Headers)
            message(STATUS "Found Vulkan headers")
            target_link_libraries(vulkan-headers INTERFACE Vulkan::Headers)
        endif()
    else()
        target_include_directories(vulkan-headers INTERFACE ./vulkan-headers/include)
        target_disable_warnings(vulkan-headers)
        if (BSD STREQUAL "NetBSD")
            # There may be a better way to do this with
            # find_package(X11), but I couldn't get
            # CMake to do it, so we're depending on
            # the x11-links package and assuming the
            # prefix location. -OS
            target_include_directories(vulkan-headers INTERFACE
                /usr/pkg/share/x11-links/include)
        elseif (BSD STREQUAL "OpenBSD")
            # This is fine to hardcode because it'll never change
            target_include_directories(vulkan-headers INTERFACE
                /usr/X11R6/include)
        endif()
    endif()

    # adrenotools
    if (ANDROID AND "arm64" IN_LIST ARCHITECTURE)
        add_subdirectory(libadrenotools EXCLUDE_FROM_ALL)
    endif()
endif()

# libusbhsfs for USB mass storage; usb:hs is unavailable on Switch 2.
if (DEKOPON AND NOT OUNCE)
    add_subdirectory(libusbhsfs EXCLUDE_FROM_ALL)
endif()

# borealis draws the launcher with deko3d regardless of game renderer.
if (DEKOPON)
    if (OUNCE)
        include(Drako3D)
    endif()
    add_subdirectory(borealis EXCLUDE_FROM_ALL)
    set(BOREALIS_ROMFS_DIR "${BOREALIS_ROMFS_DIR}" PARENT_SCOPE)
    set(BOREALIS_ROMFS_FILES ${BOREALIS_ROMFS_FILES} PARENT_SCOPE)
endif()

# NXVK  is consumed as a set of prebuilt static archives rather than an add_subdirectory.
if (DEKOPON AND ENABLE_VULKAN AND NOT OUNCE)
    set(NXVK_ROOT "${CMAKE_SOURCE_DIR}/externals/nxvk" CACHE PATH
        "Root of the NXVK checkout that holds the prebuilt driver archives")

    # Archives live under <root>/switch/build/cross.
    set(_nxvk_root "${NXVK_ROOT}")
    if (NOT EXISTS "${_nxvk_root}/switch/build/cross/src/nouveau/vulkan/libnvk.a")
        set(_nxvk_root "${CMAKE_SOURCE_DIR}/../nxvk")
    endif()
    set(_nxvk_cross "${_nxvk_root}/switch/build/cross")

    if (NOT EXISTS "${_nxvk_cross}/src/nouveau/vulkan/libnvk.a")
        message(FATAL_ERROR
            "NXVK driver archives not found. Build NXVK (its switch/docker + "
            "meson flow) then set -DNXVK_ROOT=/path/to/nxvk. Looked under "
            "${NXVK_ROOT}/switch/build/cross and ${CMAKE_SOURCE_DIR}/../nxvk/switch/build/cross")
    endif()
    message(STATUS "Using NXVK driver archives from ${_nxvk_cross}")

    if (DEFINED ENV{DEVKITPRO})
        set(_dkp "$ENV{DEVKITPRO}")
    else()
        set(_dkp "${DEVKITPRO}")
    endif()

    set(_nvk_driver "${_nxvk_cross}/src/nouveau/vulkan/libnvk.a")
    set(_nvk_support
        "${_nxvk_cross}/src/util/libmesa_util.a"
        "${_nxvk_cross}/src/util/libmesa_util_simd.a"
        "${_nxvk_cross}/src/util/blake3/libblake3.a"
        "${_nxvk_cross}/src/c11/impl/libmesa_util_c11.a"
        "${_nxvk_cross}/src/nouveau/compiler/libnak.a"
        "${_nxvk_cross}/src/nouveau/compiler/libnak_rs.a"
        "${_nxvk_cross}/src/compiler/rust/libcompiler_c_helpers.a"
        "${_nxvk_cross}/src/nouveau/headers/libnvidia_headers_c.a"
        "${_nxvk_cross}/src/nouveau/nil/libnil.a"
        "${_nxvk_cross}/src/nouveau/nil/liblibnil_format_table.a"
        "${_nxvk_cross}/src/compiler/nir/libnir.a"
        "${_nxvk_cross}/src/compiler/libcompiler.a"
        "${_nxvk_cross}/src/nouveau/mme/libnouveau_mme.a"
        "${_nxvk_cross}/src/nouveau/winsys/libnouveau_ws.a"
        "${_nxvk_cross}/src/vulkan/util/libvulkan_util.a"
        "${_nxvk_cross}/src/compiler/spirv/libvtn.a"
        "${_nxvk_cross}/src/util/libxmlconfig.a"
        "${_dkp}/portlibs/switch/lib/libz.a"
        "${_dkp}/portlibs/switch/lib/libexpat.a"
    )

    add_library(nxvk_compat OBJECT "${_nxvk_root}/switch/smoke/nvk_compat.c")
    target_include_directories(nxvk_compat PRIVATE "${_dkp}/libnx/include")
    target_compile_definitions(nxvk_compat PRIVATE
        __SWITCH__ _GNU_SOURCE _DEFAULT_SOURCE)
    target_disable_warnings(nxvk_compat)

    add_library(nxvk INTERFACE)
    # Keep Mesa's vendored headers off the include path.
    target_sources(nxvk INTERFACE $<TARGET_OBJECTS:nxvk_compat>)
    target_link_options(nxvk INTERFACE
        "-Wl,-u,vk_icdGetInstanceProcAddr"
        "-Wl,--gc-sections"
        "-Wl,--whole-archive" "${_nvk_driver}" "-Wl,--no-whole-archive"
        "-Wl,--start-group"
        ${_nvk_support}
        "-lnx" "-lc" "-lm" "-lstdc++" "-pthread"
        "-Wl,--end-group"
    )
endif()

if (ENABLE_LSFG_VK)
    set(_lsfg "${CMAKE_CURRENT_SOURCE_DIR}/lsfg-vk")
    set(_lsfg_src "")
    foreach(_dir
            lsfg-vk-common/src/helpers
            lsfg-vk-common/src/vulkan
            lsfg-vk-backend/src
            lsfg-vk-backend/src/extraction
            lsfg-vk-backend/src/helpers
            lsfg-vk-backend/src/shaderchains)
        file(GLOB _dir_src "${_lsfg}/${_dir}/*.cpp")
        list(APPEND _lsfg_src ${_dir_src})
    endforeach()

    add_library(lsfg-vk STATIC ${_lsfg_src})
    target_include_directories(lsfg-vk
        PUBLIC
            "${_lsfg}/lsfg-vk-common/include"
            "${_lsfg}/lsfg-vk-backend/include"
        PRIVATE
            "${_lsfg}/lsfg-vk-backend/src")
    target_link_libraries(lsfg-vk PUBLIC vulkan-headers)
    target_compile_features(lsfg-vk PRIVATE cxx_std_20)
    target_disable_warnings(lsfg-vk)
endif()

if(NOT USE_SYSTEM_XXHASH)
    set(XXHASH_BUILD_XXHSUM OFF)
    add_subdirectory(xxHash/cmake_unofficial EXCLUDE_FROM_ALL)
    target_compile_definitions(xxhash PRIVATE XXH_FORCE_MEMORY_ACCESS=2)
    if(CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64")
        target_compile_definitions(xxhash PRIVATE XXH_VECTOR=XXH_SSE2)
        message(STATUS "Enabling SSE2 for xxHash")
    elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "aarch64|ARM64|armv8")
        target_compile_definitions(xxhash PRIVATE XXH_VECTOR=XXH_NEON)
        message(STATUS "Enabling NEON for xxHash")
    else()
        target_compile_definitions(xxhash PRIVATE XXH_VECTOR=XXH_SCALAR)
        message(STATUS "Disabling SIMD for xxHash")
    endif()
endif()
