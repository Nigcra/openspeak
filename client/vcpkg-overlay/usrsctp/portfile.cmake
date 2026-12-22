# The port of vcpkg with a newer source: the last release is from 2021, and this library reads what
# the other side of a file transfer sends. Always the commit that the used version of
# libdatachannel brings along, see deps/usrsctp there.
vcpkg_check_linkage(ONLY_STATIC_LIBRARY)

vcpkg_from_github(
    OUT_SOURCE_PATH SOURCE_PATH
    REPO sctplab/usrsctp
    REF 6a768c4618ca2442cfda21064075f84ff94c1863
    SHA512 8b5decbbf7cfba4a92846d0a1d87df87c24c23959a9d56b58eb66bcbe33ea48ef0779e35007a3445c5712ed74ed16cacd450aeca4cc17a31c6d422165b050ead
    HEAD_REF master
    PATCHES
        fix_export.patch
        mingw.diff
        clang-gnu-driver.patch
)

vcpkg_cmake_configure(
    SOURCE_PATH ${SOURCE_PATH}
    OPTIONS
        -Dsctp_werror=OFF
        -Dsctp_build_programs=OFF
)

vcpkg_cmake_install()

file(REMOVE_RECURSE "${CURRENT_PACKAGES_DIR}/debug/include")

configure_file("${SOURCE_PATH}/LICENSE.md" "${CURRENT_PACKAGES_DIR}/share/usrsctp/copyright" COPYONLY)

vcpkg_copy_pdbs()

vcpkg_fixup_pkgconfig()
vcpkg_cmake_config_fixup(PACKAGE_NAME unofficial-${PORT} CONFIG_PATH share/unofficial-${PORT})
