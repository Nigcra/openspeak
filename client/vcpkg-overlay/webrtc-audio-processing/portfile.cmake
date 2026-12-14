vcpkg_check_linkage(ONLY_STATIC_LIBRARY)

vcpkg_from_gitlab(
    GITLAB_URL https://gitlab.freedesktop.org
    OUT_SOURCE_PATH SOURCE_PATH
    REPO pulseaudio/webrtc-audio-processing
    REF "v${VERSION}"
    SHA512 6851bf40b62a8f642eaa5e3e108a8331f43c0d6eb5e6d351e3252d6869066c991bd9eca6ba3a7f762bdb44251a253da05cf15a76fc1c55ca815f5a4e39cf5d4a
    HEAD_REF master
)

# Newer Abseil versions no longer have this library, and nothing here needs it.
vcpkg_replace_string("${SOURCE_PATH}/meson.build" "  dependency('absl_bad_optional_access'),\n" "")
vcpkg_replace_string("${SOURCE_PATH}/meson.build" "subdir('examples')" "")

# GCC needs this include, other compilers get it by chance.
vcpkg_replace_string("${SOURCE_PATH}/webrtc/rtc_base/trace_event.h" "#include <string>" "#include <cstdint>\n#include <string>")

# absl::Nullable<X> and absl::Nonnull<X> were mere annotations for X. Newer Abseil
# versions dropped them.
file(GLOB_RECURSE sources "${SOURCE_PATH}/webrtc/*.h" "${SOURCE_PATH}/webrtc/*.cc")
foreach(source IN LISTS sources)
    file(READ "${source}" content)
    string(REGEX REPLACE "absl::(Nullable|Nonnull)<(([^<>]|<([^<>]|<[^<>]*>)*>)*)>" "\\2" replaced "${content}")
    if(NOT replaced STREQUAL content)
        file(WRITE "${source}" "${replaced}")
    endif()
endforeach()

vcpkg_configure_meson(
    SOURCE_PATH "${SOURCE_PATH}"
    OPTIONS
        -Dcpp_std=c++20  # MSVC accepts the designated initializers only in this mode
)
vcpkg_install_meson()
vcpkg_fixup_pkgconfig()
vcpkg_copy_pdbs()

file(INSTALL "${CURRENT_PORT_DIR}/webrtc-audio-processing-config.cmake"
    DESTINATION "${CURRENT_PACKAGES_DIR}/share/${PORT}")
file(REMOVE_RECURSE "${CURRENT_PACKAGES_DIR}/debug/include")
vcpkg_install_copyright(FILE_LIST "${SOURCE_PATH}/COPYING")
