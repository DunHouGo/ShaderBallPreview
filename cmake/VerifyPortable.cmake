# SPDX-License-Identifier: MIT
# CPack runs this hook on the ZIP it is about to copy to the output directory.
cmake_minimum_required(VERSION 3.25)
list(GET CPACK_PACKAGE_FILES 0 archive)
get_filename_component(staging "${archive}" DIRECTORY)
string(RANDOM LENGTH 8 run_id)
set(work "${staging}/verify-${run_id}")
set(root "${work}/${CPACK_PACKAGE_FILE_NAME}")
file(ARCHIVE_EXTRACT INPUT "${archive}" DESTINATION "${work}")

if(WIN32)
    set(suffix ".exe")
endif()
foreach(item IN ITEMS sbp${suffix} sbp-gui${suffix} START_HERE.md LICENSE THIRD_PARTY_NOTICES.md
        licenses/imgui.txt licenses/libwebp.txt licenses/miniz.txt licenses/json.hpp
        licenses/stb_image.h licenses/stb_image_write.h licenses/tinyexr.h
        Presets/studio-soft.json Presets/catalogue-flat.json Presets/polyhaven-preview.json
        assets/envmaps/studio_equirect.png assets/envmaps/brown_photostudio_06_1k.hdr)
    file(SIZE "${root}/${item}" size)
    if(size EQUAL 0)
        message(FATAL_ERROR "Empty portable package file: ${item}")
    endif()
endforeach()

file(GLOB textures "${root}/examples/plank_flooring_04/textures/*")
list(LENGTH textures texture_count)
if(NOT texture_count EQUAL 6)
    message(FATAL_ERROR "Expected six sample textures, found ${texture_count}")
endif()

set(cli "${root}/sbp${suffix}")
execute_process(COMMAND "${cli}" version --json WORKING_DIRECTORY "${work}"
    OUTPUT_VARIABLE info COMMAND_ERROR_IS_FATAL ANY TIMEOUT 15)
string(JSON version GET "${info}" version)
if(NOT version STREQUAL CPACK_PACKAGE_VERSION)
    message(FATAL_ERROR "CLI version ${version} differs from ZIP version ${CPACK_PACKAGE_VERSION}")
endif()

# Avoid the checkout's working-directory presets and any user overrides.
set(ENV{HOME} "${work}")
set(ENV{APPDATA} "${work}")
execute_process(
    COMMAND "${cli}" render "${root}/examples/plank_flooring_04" --no-cache --backend cpu
            --preset "Studio soft" --envmap "${root}/assets/envmaps/studio_equirect.png"
            --width 128 --height 128 --spp 4 --out preview.png --json
    WORKING_DIRECTORY "${work}" OUTPUT_VARIABLE result COMMAND_ERROR_IS_FATAL ANY TIMEOUT 60)
string(JSON backend GET "${result}" stats backend)
string(JSON material GET "${result}" set name)
string(JSON warnings GET "${result}" stats warnings)
string(JSON warning_count LENGTH "${warnings}")
if(NOT warning_count EQUAL 3 OR
   NOT warnings MATCHES "texture-unreadable: plank_flooring_04_nor_gl_1k[.]exr" OR
   NOT warnings MATCHES "texture-unreadable: plank_flooring_04_rough_1k[.]exr" OR
   NOT warnings MATCHES "normal-map-missing")
    message(FATAL_ERROR "Unexpected DWAA fallback for the portable sample: ${warnings}")
endif()
file(READ "${work}/preview.png" header LIMIT 24 HEX)
# PNG signature, IHDR and 128 x 128 in big-endian order.
if(NOT backend STREQUAL "cpu" OR NOT material STREQUAL "plank_flooring_04" OR
   NOT header STREQUAL "89504e470d0a1a0a0000000d494844520000008000000080")
    message(FATAL_ERROR "Unexpected portable render: ${result}")
endif()
message(STATUS "Verified ${CPACK_PACKAGE_FILE_NAME}.zip: CLI ${version}, ${material}, ${backend} 128x128")
