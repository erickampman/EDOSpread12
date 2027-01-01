cmake_minimum_required(VERSION 3.21)

# macOS: 26 or later, Apple Silicon only. Set before project();
# ignored on other platforms. Both are cache variables, so -D overrides them.
set(CMAKE_OSX_DEPLOYMENT_TARGET 26.0 CACHE STRING "macOS 26 or later")
set(CMAKE_OSX_ARCHITECTURES arm64 CACHE STRING "Apple Silicon only")
project(EDOSpread12 VERSION 0.9.6 LANGUAGES C CXX)   # C for DPF's pugl and NanoVG sources
if(APPLE)
    enable_language(OBJCXX)   # DPF's DistrhoUI_macOS.mm and uw-ui's BackingScale_mac.mm
endif()

# The core is linked into the .clap, a shared module (M2), so it must be position-independent.
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# --- uw-core (git submodule): uw::ump and uw::clap-notes, no CLAP host, JACK or ALSA ---------
# EDOSPREAD12_UW_CORE_DIR points at another uw-core clone (e.g. ../uw-core) to build
# against a change that isn't pushed and pinned yet.
set(EDOSPREAD12_UW_CORE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/external/uw-core" CACHE PATH "uw-core source")
# The version the editor's header shows: project(VERSION) with `git describe` added
# (uw-core's cmake/UwVersion.cmake), so a dev build differs from a release built on its tag.
# EDOSPREAD12_VERSION_STRING stays the plain number, for the CLAP descriptor.
include("${EDOSPREAD12_UW_CORE_DIR}/cmake/UwVersion.cmake")
uw_version_string(EDOSPREAD12_VERSION_DISPLAY "${PROJECT_VERSION}")
message(STATUS "${PROJECT_NAME} version (shown): ${EDOSPREAD12_VERSION_DISPLAY}")
# Only the editor's file gets it, so a commit (which configures again) rebuilds that file alone.
set_property(SOURCE src/UI/EDOSpread12UI.cpp APPEND PROPERTY COMPILE_DEFINITIONS EDOSPREAD12_VERSION_DISPLAY="${EDOSPREAD12_VERSION_DISPLAY}")
set(UW_CORE_UMP_ONLY ON CACHE BOOL "" FORCE)
set(UW_CORE_TESTS OFF CACHE BOOL "" FORCE)
# uw::clap-notes (ClapNoteRemap, the CLAP note dialect) builds against EDOSpread12's own CLAP SDK.
set(UW_CORE_CLAP_INCLUDE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/external/clap/include" CACHE PATH "" FORCE)
add_subdirectory(${EDOSPREAD12_UW_CORE_DIR} uw-core)

# --- uw-ui (git submodule): the editor's widgets, header-only --------------------------------
# EDOSPREAD12_UW_UI_DIR points at another uw-ui clone, as EDOSPREAD12_UW_CORE_DIR does. Its README has
# the knobs' settings (UW_UI_KNOBS and so on); this uses the defaults.
set(EDOSPREAD12_UW_UI_DIR "${CMAKE_CURRENT_SOURCE_DIR}/external/uw-ui" CACHE PATH "uw-ui source")
add_subdirectory("${EDOSPREAD12_UW_UI_DIR}" "${CMAKE_BINARY_DIR}/uw-ui" EXCLUDE_FROM_ALL)

# --- core: EDOSpread12's rules over uw::ump, no CLAP ------------------------------------------
add_library(edospread12_core STATIC src/SpreadCore.cpp src/MpeSpread.cpp src/EdoFacts.cpp)
target_include_directories(edospread12_core PUBLIC src)
target_link_libraries(edospread12_core PUBLIC uw::ump)
set_target_properties(edospread12_core PROPERTIES CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang|AppleClang")
    target_compile_options(edospread12_core PRIVATE -Wall -Wextra -Wconversion)
endif()

# --- DPF, only for the editor (src/UI) --------------------------------------------------------
# UIExporter + NanoVG + pugl, as NoteGran uses it: the CLAP entry point stays ours. dgl-opengl is
# what dpf_add_plugin() would make; SHARED_RESOURCES embeds DGL's DejaVu Sans.
add_subdirectory(external/dpf)
dpf__add_dgl_opengl(TRUE FALSE FALSE)
target_compile_options(dgl-opengl PRIVATE -w)   # vendored: its warnings aren't ours
# EDOSpread12's own namespace, as every DPF user's: on macOS pugl names its Objective-C classes
# after it, so two DPF plugins with the default ("DGL") in one host would collide.
target_compile_definitions(dgl-opengl PUBLIC DGL_NAMESPACE=EDOSpread12DGL)

# resources/* compiled in as bytes with DPF's res2c.py: the logo, read with NanoVG at run time, and
# help.md, which the editor's Help button shows in a window of its own (uw-core's HelpWindow).
#
# help.html (for the web; not embedded) is generated from help.md (beside it) by pandoc with the Unlikelyware products' shared
# template, and committed; after editing help.md, run from here:
#   pandoc -f commonmark_x-smart -t html5 \
#     --template ../../Dev-Audio/Shared/Help/help-template.html \
#     --metadata pagetitle=help-EDOSpread12 resources/help.md -o resources/help.html
# (the template, in Dev-Audio beside Dev-MIDI, inlines its help.css).
find_package(Python3 REQUIRED COMPONENTS Interpreter)
set(EDOSPREAD12_RESOURCES_CPP "${CMAKE_BINARY_DIR}/generated/EmbeddedResources.cpp")
file(GLOB EDOSPREAD12_RESOURCE_FILES CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/resources/*.png"
    "${CMAKE_SOURCE_DIR}/resources/help.md")
add_custom_command(
    OUTPUT "${CMAKE_BINARY_DIR}/generated/EmbeddedResources.hpp" "${EDOSPREAD12_RESOURCES_CPP}"
    COMMAND ${CMAKE_COMMAND} -E rm -rf "${CMAKE_BINARY_DIR}/generated/resources"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_BINARY_DIR}/generated/resources"
    COMMAND ${CMAKE_COMMAND} -E copy ${EDOSPREAD12_RESOURCE_FILES} "${CMAKE_BINARY_DIR}/generated/resources"
    COMMAND ${Python3_EXECUTABLE} "${DPF_ROOT_DIR}/utils/res2c.py"
            EmbeddedResources "${CMAKE_BINARY_DIR}/generated/resources" "${CMAKE_BINARY_DIR}/generated"
    DEPENDS ${EDOSPREAD12_RESOURCE_FILES} "${DPF_ROOT_DIR}/utils/res2c.py"
    COMMENT "Embedding resources/* as compiled-in data")

# --- the .clap ---------------------------------------------------------------------------------
# Hidden visibility, so clap_entry (CLAP_EXPORT in plugin.cpp) is the only exported symbol and two
# plugins with different uw-core pins can't bind to each other's copies.
function(edospread12_add_plugin_sources TARGET_NAME)
    target_sources(${TARGET_NAME} PRIVATE src/plugin.cpp src/UI/EDOSpread12UI.cpp "${EDOSPREAD12_RESOURCES_CPP}"
        "${DPF_ROOT_DIR}/distrho/src/DistrhoUI.cpp" "${DPF_ROOT_DIR}/distrho/src/DistrhoUtils.cpp")
    target_include_directories(${TARGET_NAME} PRIVATE external/clap/include src src/UI
        "${CMAKE_BINARY_DIR}/generated" "${DPF_ROOT_DIR}/distrho")
    target_link_libraries(${TARGET_NAME} PRIVATE edospread12_core uw::clap-notes uw::ui dgl-opengl)
    target_compile_definitions(${TARGET_NAME} PRIVATE EDOSPREAD12_VERSION_STRING="${PROJECT_VERSION}"
        DISTRHO_PLUGIN_TARGET_CLAP DISTRHO_IS_STANDALONE=0)
    dpf__add_plugin_specific_ui_sources(${TARGET_NAME} FALSE)   # macOS: DistrhoUI_macOS.mm
    set_target_properties(${TARGET_NAME} PROPERTIES CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang|AppleClang")
        set_source_files_properties(src/plugin.cpp TARGET_DIRECTORY ${TARGET_NAME}
            PROPERTIES COMPILE_OPTIONS "-Wall;-Wextra;$<$<CXX_COMPILER_ID:GNU>:-Wno-cpp>")
        # DGL's headers aren't pedantic, and clap-wrapper builds its targets with -Wpedantic
        # -Werror, so the editor's sources and DPF's turn pedantic off again (as in Retune).
        set_source_files_properties(src/UI/EDOSpread12UI.cpp TARGET_DIRECTORY ${TARGET_NAME}
            PROPERTIES COMPILE_OPTIONS "-Wall;-Wextra;-Wno-pedantic;$<$<CXX_COMPILER_ID:GNU>:-Wno-cpp>")
        set_source_files_properties("${DPF_ROOT_DIR}/distrho/src/DistrhoUI.cpp"
            "${DPF_ROOT_DIR}/distrho/src/DistrhoUtils.cpp" "${DPF_ROOT_DIR}/distrho/DistrhoUI_macOS.mm"
            TARGET_DIRECTORY ${TARGET_NAME}
            PROPERTIES COMPILE_OPTIONS "-Wno-pedantic;$<$<CXX_COMPILER_ID:GNU>:-Wno-cpp>")
    endif()
endfunction()

add_library(EDOSpread12 MODULE)
edospread12_add_plugin_sources(EDOSpread12)
# DGL's libraries keep default visibility, so the linker is told too: clap_entry is the .clap's only
# export (another plugin's DPF or uw-core in the same host can't bind to ours). Not for the AUv2,
# whose wrapper exports its own entry point.
if(APPLE)
    target_link_options(EDOSpread12 PRIVATE "LINKER:-exported_symbol,_clap_entry")
elseif(UNIX)
    file(WRITE "${CMAKE_BINARY_DIR}/generated/exports.map" "{ global: clap_entry; local: *; };\n")
    target_link_options(EDOSpread12 PRIVATE "LINKER:--version-script=${CMAKE_BINARY_DIR}/generated/exports.map")
endif()

if(APPLE)
    set_target_properties(EDOSpread12 PROPERTIES
        BUNDLE TRUE
        BUNDLE_EXTENSION "clap"
        MACOSX_BUNDLE_INFO_PLIST "${CMAKE_SOURCE_DIR}/cmake/clap-Info.plist.in"
        MACOSX_BUNDLE_GUI_IDENTIFIER "com.unlikelyware.edospread12"
        MACOSX_BUNDLE_BUNDLE_NAME "EDOSpread12"
        MACOSX_BUNDLE_BUNDLE_VERSION "${PROJECT_VERSION}"
        MACOSX_BUNDLE_SHORT_VERSION_STRING "${PROJECT_VERSION}")
    set(EDOSPREAD12_CLAP_DIR "$ENV{HOME}/Library/Audio/Plug-Ins/CLAP")
    set(EDOSPREAD12_CLAP_ARTIFACT "$<TARGET_BUNDLE_DIR:EDOSpread12>")
else()
    set_target_properties(EDOSpread12 PROPERTIES PREFIX "" SUFFIX ".clap")
    set(EDOSPREAD12_CLAP_DIR "$ENV{HOME}/.clap")
    set(EDOSPREAD12_CLAP_ARTIFACT "$<TARGET_FILE:EDOSpread12>")
endif()

# A separate target, as in the synths, so an ordinary build never writes outside the build tree.
add_custom_target(install-clap
    COMMAND ${CMAKE_COMMAND} -E make_directory "${EDOSPREAD12_CLAP_DIR}"
    COMMAND ${CMAKE_COMMAND} -E rm -rf "${EDOSPREAD12_CLAP_DIR}/EDOSpread12.clap"
    COMMAND ${CMAKE_COMMAND} -E create_symlink "${EDOSPREAD12_CLAP_ARTIFACT}" "${EDOSPREAD12_CLAP_DIR}/EDOSpread12.clap"
    DEPENDS EDOSpread12
    VERBATIM
    COMMENT "Symlinking EDOSpread12.clap into ${EDOSPREAD12_CLAP_DIR}")

# --- AUv2 via clap-wrapper (macOS) -------------------------------------------------------------
# The same plugin, wrapped as a MIDI effect ("aumi", Logic's MIDI FX slot). clap-wrapper is
# erickampman/clap-wrapper's unlikelyware branch: v0.16.0 (Retune's) plus an AUv2 that keeps a
# MIDI 2.0 plugin's output whole, so Pitch 7.9 reaches the next plugin in Logic (src/plugin.cpp).
option(EDOSPREAD12_BUILD_AUV2 "Build EDOSpread12.component (AUv2 MIDI effect) via clap-wrapper (macOS)" ${APPLE})
if(EDOSPREAD12_BUILD_AUV2 AND NOT APPLE)
    message(FATAL_ERROR "EDOSPREAD12_BUILD_AUV2 is macOS-only. Reconfigure with -DEDOSPREAD12_BUILD_AUV2=OFF.")
endif()
if(EDOSPREAD12_BUILD_AUV2)
    enable_language(OBJC)   # the wrapper's Objective-C sources
    set(CLAP_SDK_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/external/clap" CACHE PATH "" FORCE)
    # clap-wrapper fetches Apple's AudioUnitSDK itself unless AUDIOUNIT_SDK_ROOT names a copy.
    if(NOT AUDIOUNIT_SDK_ROOT)
        set(CLAP_WRAPPER_DOWNLOAD_DEPENDENCIES ON)
    endif()
    add_subdirectory(external/clap-wrapper EXCLUDE_FROM_ALL)

    add_library(EDOSpread12_auv2 MODULE)
    edospread12_add_plugin_sources(EDOSpread12_auv2)
    # "Es12" under Unlikelyware's "nLKL".
    target_add_auv2_wrapper(
        TARGET EDOSpread12_auv2
        OUTPUT_NAME "EDOSpread12"
        BUNDLE_IDENTIFIER "com.unlikelyware.edospread12.auv2"
        BUNDLE_VERSION "${PROJECT_VERSION}"
        MANUFACTURER_NAME "Unlikelyware"
        MANUFACTURER_CODE "nLKL"
        SUBTYPE_CODE "Es12"
        INSTRUMENT_TYPE "aumi")

    # Copied, not symlinked, as in Retune and the synths.
    set(EDOSPREAD12_AUV2_DIR "$ENV{HOME}/Library/Audio/Plug-Ins/Components")
    add_custom_target(install-auv2
        COMMAND ${CMAKE_COMMAND} -E make_directory "${EDOSPREAD12_AUV2_DIR}"
        COMMAND ${CMAKE_COMMAND} -E rm -rf "${EDOSPREAD12_AUV2_DIR}/EDOSpread12.component"
        COMMAND ${CMAKE_COMMAND} -E copy_directory
                "$<TARGET_BUNDLE_DIR:EDOSpread12_auv2>" "${EDOSPREAD12_AUV2_DIR}/EDOSpread12.component"
        DEPENDS EDOSpread12_auv2
        VERBATIM
        COMMENT "Copying EDOSpread12.component into ${EDOSPREAD12_AUV2_DIR}")
endif()

# --- tools/preview_editor.mm: the editor in a window of its own, no DAW (macOS) ----------------
if(APPLE)
    # A small app bundle, so the window is an ordinary app's (screenshots, accessibility).
    add_executable(preview-editor MACOSX_BUNDLE tools/preview_editor.mm)
    set_target_properties(preview-editor PROPERTIES
        OUTPUT_NAME "EDOSpread12 Preview"
        MACOSX_BUNDLE_GUI_IDENTIFIER "com.unlikelyware.edospread12.preview"
        MACOSX_BUNDLE_BUNDLE_NAME "EDOSpread12 Preview")
    target_include_directories(preview-editor PRIVATE external/clap/include)
    target_compile_options(preview-editor PRIVATE -fobjc-arc)
    target_link_libraries(preview-editor PRIVATE "-framework Cocoa")
    add_dependencies(preview-editor EDOSpread12)
endif()

# --- tests -------------------------------------------------------------------------------------
include(CTest)
if(BUILD_TESTING)
    add_executable(edospread12-core-tests test/SpreadCoreTests.cpp)
    target_link_libraries(edospread12-core-tests PRIVATE edospread12_core uw::clap-notes)
    add_test(NAME edospread12-core COMMAND edospread12-core-tests)

    # Drives the built .clap over the CLAP C API: no DAW, no GUI.
    add_executable(edospread12-clap-tests test/ClapTests.cpp)
    target_include_directories(edospread12-clap-tests PRIVATE external/clap/include)
    target_link_libraries(edospread12-clap-tests PRIVATE uw::ump ${CMAKE_DL_LIBS})
    add_dependencies(edospread12-clap-tests EDOSpread12)
    add_test(NAME edospread12-clap COMMAND edospread12-clap-tests "${EDOSPREAD12_CLAP_ARTIFACT}")
endif()
