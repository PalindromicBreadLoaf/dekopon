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
    banner/banner_audio.cpp
    banner/banner_audio.h
    banner/banner_cgfx.cpp
    banner/banner_draw.cpp
    banner/banner_draw.h
    banner/banner_file.cpp
    banner/banner_file.h
    banner/banner_loader.cpp
    banner/banner_loader.h
    banner/banner_renderer.cpp
    banner/banner_renderer.h
    banner/banner_scene.cpp
    banner/banner_scene.h
    banner/banner_spin.cpp
    banner/banner_spin.h
    banner/banner_view.cpp
    banner/banner_view.h
    battery_state.cpp
    camera/image_decode.cpp
    camera/image_decode.h
    camera/still_image_camera.cpp
    camera/still_image_camera.h
    citra_switch.cpp
    config.cpp
    config.h
    covers.cpp
    covers.h
    custom_layouts.cpp
    custom_layouts.h
    emu_window.cpp
    emu_window.h
    emulation.cpp
    bench.cpp
    bench.h
    horizon_heap.cpp
    horizon_heap.h
    horizon_sampler.cpp
    horizon_sampler.h
    horizon_sys_stubs.cpp
    input.cpp
    input.h
    layout_editor.cpp
    layout_editor.h
    menu_data.cpp
    menu_data.h
    module_check.cpp
    module_check.h
    overlay_menu.cpp
    overlay_menu.h
    release_notes.cpp
    release_notes.h
    save_manager.cpp
    save_manager.h
    settings_menu.cpp
    settings_menu.h
    settings_registry.cpp
    settings_registry.h
    shell/shell.cpp
    shell/shell.h
    shell/shell_common.cpp
    shell/shell_common.h
    shell/shell_file_picker.cpp
    shell/shell_file_picker.h
    shell/shell_library.cpp
    shell/shell_library.h
    shell/shell_release_notes.cpp
    shell/shell_release_notes.h
    shell/shell_settings.cpp
    shell/shell_settings.h
    shell/shell_snow.cpp
    shell/shell_snow.h
    shell/shell_tools.cpp
    shell/shell_tools.h
)

target_link_options(citra_switch PRIVATE -Wl,--wrap=abort)

target_sources(citra_switch PRIVATE horizon_libc_compat.cpp)

# oaknut_horizon_jit is pulled in transitively via oaknut
target_link_libraries(citra_switch PRIVATE citra_core citra_common inih oaknut borealis deko3d)

if (OUNCE)
    target_sources(citra_switch PRIVATE
        joycon_mouse.cpp
        joycon_mouse.h
        ounce_libc_compat.cpp
        usb_storage_stub.cpp)
else()
    target_sources(citra_switch PRIVATE
        horizon_exception.cpp
        horizon_exception_entry.S
        horizon_exception_entry.h
        usb_storage.cpp
        usb_storage.h)
    target_link_libraries(citra_switch PRIVATE usbhsfs uamrt_dnro)
endif()

if (ENABLE_LSFG_VK)
    target_link_libraries(citra_switch PRIVATE vulkan-headers)
endif()

find_library(SWITCH_PNG png REQUIRED)
find_library(SWITCH_ZLIB z REQUIRED)
find_path(SWITCH_CURL_INCLUDE_DIR curl/curl.h REQUIRED)
find_library(SWITCH_CURL curl REQUIRED)
target_include_directories(citra_switch PRIVATE ${SWITCH_CURL_INCLUDE_DIR})
target_compile_definitions(citra_switch PRIVATE CURL_STATICLIB DEKOPON_VERSION="${DEKOPON_VERSION}")

target_link_libraries(citra_switch PRIVATE
    ${SWITCH_PNG} ${SWITCH_ZLIB} ${SWITCH_CURL} ${SWITCH_ZLIB} json-headers)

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

# S1 Vulkan
if (ENABLE_VULKAN AND NOT OUNCE)
    target_link_libraries(citra_switch PRIVATE nxvk)
endif()

nx_generate_nacp(OUTPUT dekopon.nacp
    NAME "Dekopon"
    AUTHOR "Azahar Team \& PalindromicBreadLoaf"
    VERSION "${DEKOPON_VERSION}"
)

set(DK_ROMFS_DIR "${CMAKE_CURRENT_BINARY_DIR}/romfs")
set(DK_ROMFS_STAMP "${CMAKE_CURRENT_BINARY_DIR}/romfs_borealis.stamp")
file(MAKE_DIRECTORY "${DK_ROMFS_DIR}")
add_custom_command(OUTPUT "${DK_ROMFS_STAMP}"
    COMMAND "${CMAKE_COMMAND}" -E copy_directory "${BOREALIS_ROMFS_DIR}" "${DK_ROMFS_DIR}"
    COMMAND "${CMAKE_COMMAND}" -E touch "${DK_ROMFS_STAMP}"
    DEPENDS ${BOREALIS_ROMFS_FILES} borealis_romfs_files
    COMMENT "Staging borealis romfs"
    VERBATIM)
set(DK_ROMFS_FILES "${DK_ROMFS_STAMP}")

# Compile deko3d shaders to DKSH and pack them into the romfs.
if (ENABLE_DEKO3D)
    if (OUNCE)
        find_program(UAM_EXE NAMES uam2 HINTS "${DEVKITPRO}/tools/bin" NO_CMAKE_FIND_ROOT_PATH REQUIRED)
    else()
        find_program(UAMRT_EXE NAMES uamrt HINTS "${UAMRT_ROOT}/build/source"
                     NO_CMAKE_FIND_ROOT_PATH REQUIRED)
        find_program(GLSLANG_EXE NAMES glslangValidator glslang NO_CMAKE_FIND_ROOT_PATH REQUIRED)
    endif()

    set(DK_SHADER_SRC_DIR "${CMAKE_SOURCE_DIR}/src/video_core/renderer_deko3d/shaders")
    set(DK_ROMFS_SHADER_DIR "${DK_ROMFS_DIR}/shaders")
    file(MAKE_DIRECTORY "${DK_ROMFS_SHADER_DIR}")

    set(DK_DKSH_FILES "")
    # Compile one glsl shader to dksh.
    function(dk_add_shader NAME STAGE)
        set(_source_dir "${DK_SHADER_SRC_DIR}")
        if (ARGC GREATER 2)
            set(_source_dir "${ARGV2}")
        endif()
        set(_source "${_source_dir}/${NAME}.glsl")
        set(_dksh "${DK_ROMFS_SHADER_DIR}/${NAME}.dksh")
        if (OUNCE)
            add_custom_command(
                OUTPUT "${_dksh}"
                COMMAND "${UAM_EXE}" -s ${STAGE} -o "${_dksh}" "${_source}"
                DEPENDS "${_source}" "${UAM_EXE}"
                COMMENT "uam2 ${STAGE}: ${NAME}.glsl -> ${NAME}.dksh"
                VERBATIM
            )
        else()
            set(_spv "${CMAKE_CURRENT_BINARY_DIR}/${NAME}.spv")
            add_custom_command(
                OUTPUT "${_dksh}"
                COMMAND "${GLSLANG_EXE}" -V --target-env vulkan1.0 -S ${STAGE}
                    -Dgl_VertexID=gl_VertexIndex -Dgl_InstanceID=gl_InstanceIndex
                    -o "${_spv}" "${_source}"
                COMMAND "${UAMRT_EXE}" -s ${STAGE} -o "${_dksh}" "${_spv}"
                DEPENDS "${_source}" "${UAMRT_EXE}"
                COMMENT "uamrt ${STAGE}: ${NAME}.glsl -> ${NAME}.dksh"
                VERBATIM
            )
        endif()
        set(DK_DKSH_FILES ${DK_DKSH_FILES} "${_dksh}" PARENT_SCOPE)
    endfunction()

    dk_add_shader(present_vsh vert)
    dk_add_shader(present_fsh frag)
    dk_add_shader(present_anaglyph_fsh frag)
    dk_add_shader(present_interlaced_fsh frag)
    dk_add_shader(overlay_vsh vert)
    dk_add_shader(overlay_fsh frag)
    dk_add_shader(ubershader_vsh vert)
    dk_add_shader(ubershader_fsh frag)
    dk_add_shader(banner_vsh vert "${CMAKE_CURRENT_SOURCE_DIR}/banner/shaders")
    dk_add_shader(banner_fsh frag "${CMAKE_CURRENT_SOURCE_DIR}/banner/shaders")
    dk_add_shader(banner_blit_vsh vert "${CMAKE_CURRENT_SOURCE_DIR}/banner/shaders")
    dk_add_shader(banner_blit_fsh frag "${CMAKE_CURRENT_SOURCE_DIR}/banner/shaders")

    list(APPEND DK_ROMFS_FILES ${DK_DKSH_FILES})
endif()

add_custom_target(dekopon_romfs_files DEPENDS ${DK_ROMFS_FILES})
dkp_add_asset_target(dekopon_romfs "${DK_ROMFS_DIR}")
add_dependencies(dekopon_romfs dekopon_romfs_files)
set_property(TARGET dekopon_romfs APPEND PROPERTY DKP_ASSET_FILES ${DK_ROMFS_FILES})

nx_create_nro(citra_switch
    OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/dekopon.nro"
    NACP "${CMAKE_CURRENT_BINARY_DIR}/dekopon.nacp"
    ICON "${CMAKE_CURRENT_SOURCE_DIR}/icon.jpg"
    ROMFS dekopon_romfs
)

if (OUNCE)
    set(_hpak_platform switch2)
    get_filename_component(_deko3d_lib_name "${DEKOPON_DEKO3D_LIBRARY}" NAME)
    if (_deko3d_lib_name MATCHES "drako3dd")
        set(_deko3d_debug ON)
    else()
        set(_deko3d_debug OFF)
    endif()
else()
    set(_hpak_platform switch1)
    set(_deko3d_debug OFF)
endif()
add_custom_command(TARGET citra_switch_nro POST_BUILD
    COMMAND "${CMAKE_COMMAND}" -DPLATFORM=${_hpak_platform} -DVERSION=${DEKOPON_VERSION}
            -DDEKO3D_DEBUG=${_deko3d_debug}
            -DVULKAN=${ENABLE_VULKAN}
            -DICON=${CMAKE_CURRENT_SOURCE_DIR}/icon.jpg
            -DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/hpak
            -P "${CMAKE_SOURCE_DIR}/CMakeModules/HpakPackage.cmake"
    COMMENT "Writing hpak package metadata"
    VERBATIM)
