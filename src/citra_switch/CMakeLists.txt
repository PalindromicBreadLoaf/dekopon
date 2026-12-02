# The replacement __libnx_exception_entry is hand-written AArch64.
# And yes, this took as long as you'd expect it to.
enable_language(ASM)

# Dekopon frontend
add_executable(citra_switch
    amiibo_convert.cpp
    amiibo_convert.h
    amiibo_reader.cpp
    amiibo_reader.h
    amiibo_session.cpp
    amiibo_session.h
    applets/swkbd.cpp
    applets/swkbd.h
    applets/swkbd_horizon.cpp
    applets/swkbd_horizon.h
    camera/image_decode.cpp
    camera/image_decode.h
    camera/still_image_camera.cpp
    camera/still_image_camera.h
    citra_switch.cpp
    config.cpp
    config.h
    emu_window.cpp
    emu_window.h
    emulation.cpp
    harfbuzz_stubs.cpp
    # The exception entry stub must be a strong symbol in the executable itself so the linker picks
    # it over libnx's weak __libnx_exception_entry.
    horizon_exception.cpp
    horizon_exception_entry.S
    horizon_exception_entry.h
    horizon_sampler.cpp
    horizon_sampler.h
    horizon_sys_stubs.cpp
    input.cpp
    input.h
    menu.cpp
    menu.h
    menu_data.cpp
    menu_data.h
    overlay_menu.cpp
    overlay_menu.h
    rail_icons.h
    save_manager.cpp
    save_manager.h
    settings_menu.cpp
    settings_menu.h
    settings_registry.cpp
    settings_registry.h
    updater.cpp
    updater.h
    usb_storage.cpp
    usb_storage.h
)

if (NOT ENABLE_VULKAN)
    target_sources(citra_switch PRIVATE horizon_libc_compat.cpp)
endif()

# oaknut_horizon_jit is pulled in transitively via oaknut
target_link_libraries(citra_switch PRIVATE citra_core citra_common inih usbhsfs)

if (ENABLE_LSFG)
    target_link_libraries(citra_switch PRIVATE vulkan-headers)
endif()

# The launcher draws with a libnx software framebuffer and renders text with FreeType
find_path(SWITCH_FREETYPE_INCLUDE_DIR ft2build.h PATH_SUFFIXES freetype2 REQUIRED)
find_library(SWITCH_FREETYPE freetype REQUIRED)
find_library(SWITCH_PNG png REQUIRED)
find_library(SWITCH_BZ2 bz2 REQUIRED)
find_library(SWITCH_ZLIB z REQUIRED)
find_path(SWITCH_CURL_INCLUDE_DIR curl/curl.h REQUIRED)
find_library(SWITCH_CURL curl REQUIRED)
target_include_directories(citra_switch PRIVATE ${SWITCH_FREETYPE_INCLUDE_DIR})
target_include_directories(citra_switch PRIVATE ${SWITCH_CURL_INCLUDE_DIR})
target_compile_definitions(citra_switch PRIVATE CURL_STATICLIB DEKOPON_VERSION="${DEKOPON_VERSION}")
# Order matters for the static newlib link: freetype -> png -> bz2 -> z.
target_link_libraries(citra_switch PRIVATE
    ${SWITCH_FREETYPE} ${SWITCH_PNG} ${SWITCH_BZ2} ${SWITCH_ZLIB}
    ${SWITCH_CURL} ${SWITCH_ZLIB} json-headers cryptopp)

find_path(SWITCH_JPEG_INCLUDE_DIR jpeglib.h REQUIRED)
find_library(SWITCH_JPEG jpeg REQUIRED)
target_include_directories(citra_switch PRIVATE ${SWITCH_JPEG_INCLUDE_DIR})
target_link_libraries(citra_switch PRIVATE ${SWITCH_JPEG})

# The GLES bring-up path pulls the switch-mesa EGL/GLES driver.
if (ENABLE_OPENGL)
    # EGL provided by switch-mesa
    find_path(SWITCH_GL_INCLUDE_DIR EGL/egl.h REQUIRED)
    find_library(SWITCH_EGL EGL REQUIRED)
    find_library(SWITCH_GLESV2 GLESv2 REQUIRED)
    find_library(SWITCH_GLAPI glapi REQUIRED)
    find_library(SWITCH_DRM_NOUVEAU drm_nouveau REQUIRED)

    target_include_directories(citra_switch PRIVATE ${SWITCH_GL_INCLUDE_DIR})
    # Prepend our externals/glad so the GLES2 loader is found
    target_include_directories(citra_switch BEFORE PRIVATE
        $<TARGET_PROPERTY:glad,INTERFACE_INCLUDE_DIRECTORIES>)
    target_link_libraries(citra_switch PRIVATE glad
        ${SWITCH_EGL} ${SWITCH_GLESV2} ${SWITCH_GLAPI} ${SWITCH_DRM_NOUVEAU})
endif()

# Vulkan supported provided by the NXVK project
if (ENABLE_VULKAN)
    target_link_libraries(citra_switch PRIVATE nxvk)
endif()

nx_generate_nacp(OUTPUT dekopon.nacp
    NAME "Dekopon"
    AUTHOR "Azahar Team \& PalindromicBreadLoaf"
    VERSION "${DEKOPON_VERSION}"
)

# Compile deko3d shaders with uam and pack them into the romfs.
if (ENABLE_DEKO3D)
    # This is scuffed but will be replaced with libuamrt whenever I get around
    # to finishing that
    find_program(MESON_EXE NAMES meson REQUIRED)
    find_program(NINJA_EXE NAMES ninja REQUIRED)
    set(UAM_HOST_DIR "${CMAKE_BINARY_DIR}/uam-host")
    set(UAM_EXE "${UAM_HOST_DIR}/uam")
    include(ExternalProject)
    ExternalProject_Add(uam_host
        SOURCE_DIR "${UAM_ROOT}"
        BINARY_DIR "${UAM_HOST_DIR}"
        CONFIGURE_COMMAND ${CMAKE_COMMAND} -E env --unset=CC --unset=CXX --unset=CFLAGS
            --unset=CXXFLAGS --unset=LDFLAGS
            "${MESON_EXE}" setup "${UAM_HOST_DIR}" "${UAM_ROOT}" --buildtype=release
        BUILD_COMMAND "${NINJA_EXE}" -C "${UAM_HOST_DIR}"
        BUILD_ALWAYS ON
        BUILD_BYPRODUCTS "${UAM_EXE}"
        INSTALL_COMMAND "")

    set(DK_SHADER_SRC_DIR "${CMAKE_SOURCE_DIR}/src/video_core/renderer_deko3d/shaders")
    set(DK_ROMFS_DIR "${CMAKE_CURRENT_BINARY_DIR}/romfs")
    set(DK_ROMFS_SHADER_DIR "${DK_ROMFS_DIR}/shaders")
    file(MAKE_DIRECTORY "${DK_ROMFS_SHADER_DIR}")

    set(DK_DKSH_FILES "")
    # Compile one glsl shader to dksh.
    function(dk_add_shader NAME STAGE)
        add_custom_command(
            OUTPUT "${DK_ROMFS_SHADER_DIR}/${NAME}.dksh"
            COMMAND "${UAM_EXE}" -s ${STAGE}
                -o "${DK_ROMFS_SHADER_DIR}/${NAME}.dksh" "${DK_SHADER_SRC_DIR}/${NAME}.glsl"
            DEPENDS "${DK_SHADER_SRC_DIR}/${NAME}.glsl" uam_host "${UAM_EXE}"
            COMMENT "uam ${STAGE}: ${NAME}.glsl -> ${NAME}.dksh"
            VERBATIM
        )
        set(DK_DKSH_FILES ${DK_DKSH_FILES} "${DK_ROMFS_SHADER_DIR}/${NAME}.dksh" PARENT_SCOPE)
    endfunction()

    dk_add_shader(present_vsh vert)
    dk_add_shader(present_fsh frag)
    dk_add_shader(overlay_vsh vert)
    dk_add_shader(overlay_fsh frag)
    dk_add_shader(ubershader_vsh vert)
    dk_add_shader(ubershader_fsh frag)

    add_custom_target(dekopon_shaders DEPENDS ${DK_DKSH_FILES})
    dkp_add_asset_target(dekopon_romfs "${DK_ROMFS_DIR}")
    add_dependencies(dekopon_romfs dekopon_shaders)
    set_property(TARGET dekopon_romfs APPEND PROPERTY DKP_ASSET_FILES ${DK_DKSH_FILES})

    nx_create_nro(citra_switch
        OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/dekopon.nro"
        NACP "${CMAKE_CURRENT_BINARY_DIR}/dekopon.nacp"
        ICON "${CMAKE_CURRENT_SOURCE_DIR}/icon.jpg"
        ROMFS dekopon_romfs
    )
else()
    nx_create_nro(citra_switch
        OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/dekopon.nro"
        NACP "${CMAKE_CURRENT_BINARY_DIR}/dekopon.nacp"
        ICON "${CMAKE_CURRENT_SOURCE_DIR}/icon.jpg"
    )
endif()
