# SPDX-License-Identifier: MIT
install(TARGETS sbp sbp-gui RUNTIME DESTINATION .)
# Ship only the distribution assets. A checkout can also contain user presets,
# newly rendered images and machine-specific detection caches.
install(FILES assets/envmaps/studio_equirect.png assets/envmaps/brown_photostudio_06_1k.hdr
    DESTINATION assets/envmaps)
install(FILES presets/studio-soft.json presets/catalogue-flat.json presets/polyhaven-preview.json
    DESTINATION Presets)
set(sbp_sample_dir examples/plank_flooring_04/textures)
foreach(map IN ITEMS ao_1k.jpg arm_1k.jpg diff_1k.jpg disp_1k.png nor_gl_1k.exr rough_1k.exr)
    install(FILES "${sbp_sample_dir}/plank_flooring_04_${map}" DESTINATION "${sbp_sample_dir}")
endforeach()
install(FILES "${PROJECT_SOURCE_DIR}/LICENSE" "${PROJECT_SOURCE_DIR}/THIRD_PARTY_NOTICES.md"
    DESTINATION .)
install(FILES "${PROJECT_SOURCE_DIR}/docs/PORTABLE.md" DESTINATION . RENAME START_HERE.md)
install(FILES "${PROJECT_SOURCE_DIR}/third_party/imgui/LICENSE.txt"
    DESTINATION licenses RENAME imgui.txt)
install(FILES "${PROJECT_SOURCE_DIR}/third_party/libwebp/LICENSE"
    DESTINATION licenses RENAME libwebp.txt)
install(FILES "${PROJECT_SOURCE_DIR}/third_party/miniz/LICENSE"
    DESTINATION licenses RENAME miniz.txt)
# These vendored single-header copies carry their complete notices inline.
install(FILES "${PROJECT_SOURCE_DIR}/third_party/nlohmann/json.hpp"
    "${PROJECT_SOURCE_DIR}/third_party/stb/stb_image.h"
    "${PROJECT_SOURCE_DIR}/third_party/stb/stb_image_write.h"
    "${PROJECT_SOURCE_DIR}/third_party/tinyexr/tinyexr.h"
    DESTINATION licenses)

set(CPACK_GENERATOR ZIP)
set(CPACK_PACKAGE_DIRECTORY "${PROJECT_SOURCE_DIR}/out/packages")
set(CPACK_POST_BUILD_SCRIPTS "${CMAKE_CURRENT_LIST_DIR}/VerifyPortable.cmake")
set(CPACK_INCLUDE_TOPLEVEL_DIRECTORY ON)
if(APPLE)
    if(CMAKE_OSX_ARCHITECTURES STREQUAL "arm64;x86_64" OR CMAKE_OSX_ARCHITECTURES STREQUAL "x86_64;arm64")
        set(sbp_package_platform "macos-universal")
    elseif(CMAKE_OSX_ARCHITECTURES)
        set(sbp_package_platform "macos-${CMAKE_OSX_ARCHITECTURES}")
    else()
        set(sbp_package_platform "macos-${CMAKE_SYSTEM_PROCESSOR}")
    endif()
else()
    string(TOLOWER "${CMAKE_CXX_COMPILER_ARCHITECTURE_ID}" sbp_package_arch)
    set(sbp_package_platform "windows-${sbp_package_arch}")
endif()
set(CPACK_PACKAGE_FILE_NAME "${PROJECT_NAME}-${PROJECT_VERSION}-${sbp_package_platform}")
include(CPack)
