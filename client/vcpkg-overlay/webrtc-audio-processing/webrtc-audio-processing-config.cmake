include(CMakeFindDependencyMacro)
find_dependency(absl CONFIG)
find_dependency(Threads)

if(NOT TARGET webrtc-audio-processing::webrtc-audio-processing)
    get_filename_component(_wap_root "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)
    find_library(_wap_release webrtc-audio-processing-2 PATHS "${_wap_root}/lib" NO_DEFAULT_PATH NO_CACHE REQUIRED)
    find_library(_wap_debug webrtc-audio-processing-2 PATHS "${_wap_root}/debug/lib" NO_DEFAULT_PATH NO_CACHE)
    add_library(webrtc-audio-processing::webrtc-audio-processing STATIC IMPORTED)
    set_target_properties(webrtc-audio-processing::webrtc-audio-processing PROPERTIES
        IMPORTED_LOCATION "${_wap_release}"
        INTERFACE_INCLUDE_DIRECTORIES
            "${_wap_root}/include;${_wap_root}/include/webrtc-audio-processing-2"
        INTERFACE_COMPILE_FEATURES cxx_std_17)
    if(_wap_debug)
        set_target_properties(webrtc-audio-processing::webrtc-audio-processing PROPERTIES
            IMPORTED_LOCATION_DEBUG "${_wap_debug}")
    endif()
    target_link_libraries(webrtc-audio-processing::webrtc-audio-processing INTERFACE
        absl::base absl::flags absl::strings absl::numeric_representation absl::synchronization
        Threads::Threads)
    if(WIN32)
        target_compile_definitions(webrtc-audio-processing::webrtc-audio-processing INTERFACE WEBRTC_WIN)
        target_link_libraries(webrtc-audio-processing::webrtc-audio-processing INTERFACE winmm)
    else()
        target_compile_definitions(webrtc-audio-processing::webrtc-audio-processing INTERFACE WEBRTC_POSIX)
        if(NOT APPLE)
            target_compile_definitions(webrtc-audio-processing::webrtc-audio-processing INTERFACE WEBRTC_LINUX)
        endif()
    endif()
endif()
