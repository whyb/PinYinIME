cmake_minimum_required(VERSION 3.16)

# Single source of truth for every build: repository-root VERSION.
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/VERSION")
file(READ "${CMAKE_SOURCE_DIR}/VERSION" PINYINIME_VERSION_FILE)
string(STRIP "${PINYINIME_VERSION_FILE}" PINYINIME_VERSION_TAG)
if(NOT PINYINIME_VERSION_TAG MATCHES "^v([0-9]+)\.([0-9]+)\.([0-9]+)$")
    message(FATAL_ERROR "VERSION must contain a v-prefixed semantic version, for example v0.0.8")
endif()
set(PINYINIME_VERSION_MAJOR "${CMAKE_MATCH_1}")
set(PINYINIME_VERSION_MINOR "${CMAKE_MATCH_2}")
set(PINYINIME_VERSION_PATCH "${CMAKE_MATCH_3}")
set(PINYINIME_VERSION_NUMERIC "${CMAKE_MATCH_1}.${CMAKE_MATCH_2}.${CMAKE_MATCH_3}")
set(PINYINIME_VERSION_QUAD "${CMAKE_MATCH_1},${CMAKE_MATCH_2},${CMAKE_MATCH_3},0")
set(PINYINIME_DISPLAY_VERSION "${PINYINIME_VERSION_TAG}" CACHE STRING "PinyinIME display version" FORCE)

project(PinyinIME VERSION ${PINYINIME_VERSION_NUMERIC} LANGUAGES CXX)

option(PINYINIME_X86_SUBBUILD
    "Internal: configure only the 32-bit TSF/IMM32 subbuild" OFF)
set(PINYINIME_TSF_OUTPUT_FILE "" CACHE FILEPATH
    "Internal: staged output path for the 32-bit TSF DLL subbuild")
set(PINYINIME_X86_TSF_DLL "" CACHE FILEPATH
    "Optional prebuilt PinyinIMETSF32.dll to package instead of auto-building it")
set(PINYINIME_X86_IMM32_IME "" CACHE FILEPATH
    "Optional prebuilt PinyinIMEIMM32.ime to package instead of auto-building it")
set(PINYINIME_IMM32_OUTPUT_FILE "" CACHE FILEPATH
    "Internal: staged output path for the 32-bit IMM32 IME subbuild")

file(MAKE_DIRECTORY "${CMAKE_BINARY_DIR}/generated")
configure_file(
    "${CMAKE_SOURCE_DIR}/shared/pinyin_version.h.in"
    "${CMAKE_BINARY_DIR}/generated/pinyin_version.h"
    @ONLY
)
configure_file(
    "${CMAKE_SOURCE_DIR}/shared/pinyin_version_numbers.h.in"
    "${CMAKE_BINARY_DIR}/generated/pinyin_version_numbers.h"
    @ONLY
)

# MSVC 静态 CRT (/MT)
if(MSVC)
    cmake_policy(SET CMP0091 NEW)
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(MSVC)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    add_compile_options(/utf-8)
    add_compile_definitions(_UNICODE UNICODE)
endif()

# OpenCC is vendored as a submodule. Build only its static library; runtime
# dictionaries are staged separately by tools/copy_opencc_runtime.py.
if(NOT EXISTS "${CMAKE_SOURCE_DIR}/opencc/CMakeLists.txt")
    message(FATAL_ERROR "OpenCC submodule is missing. Run: git submodule update --init --recursive")
endif()
set(BUILD_SHARED_LIBS OFF CACHE BOOL "Build OpenCC statically" FORCE)
set(OPENCC_ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
set(ENABLE_GTEST OFF CACHE BOOL "" FORCE)
set(ENABLE_BENCHMARK OFF CACHE BOOL "" FORCE)
set(BUILD_DOCUMENTATION OFF CACHE BOOL "" FORCE)
set(BUILD_PYTHON OFF CACHE BOOL "" FORCE)
set(BUILD_OPENCC_JIEBA_PLUGIN OFF CACHE BOOL "" FORCE)
set(OPENCC_DICT_FORMAT "ocd2" CACHE STRING "" FORCE)
set(USE_SYSTEM_MARISA OFF CACHE BOOL "" FORCE)
set(USE_SYSTEM_RAPIDJSON OFF CACHE BOOL "" FORCE)
find_package(Python3 REQUIRED COMPONENTS Interpreter)
add_subdirectory(opencc EXCLUDE_FROM_ALL)

# WhybPinyinDict is vendored as a submodule. Exactly 49 professional TSV
# dictionaries are compiled at install time into immutable ProgramData
# generations. pinyin_typo.tsv is a small runtime correction rule table, not
# a professional dictionary.
if(NOT EXISTS "${CMAKE_SOURCE_DIR}/WhybPinyinDict/README.md")
    message(FATAL_ERROR "WhybPinyinDict submodule is missing. Run: git submodule update --init --recursive")
endif()
set(PINYINIME_TYPO_DICT_SOURCE "${CMAKE_SOURCE_DIR}/WhybPinyinDict/pinyin_typo.tsv")
if(NOT EXISTS "${PINYINIME_TYPO_DICT_SOURCE}")
    message(FATAL_ERROR "WhybPinyinDict pinyin_typo.tsv is missing")
endif()
file(GLOB PINYINIME_PROFESSIONAL_DICT_TSV_FILES CONFIGURE_DEPENDS
    "${CMAKE_SOURCE_DIR}/WhybPinyinDict/*.tsv"
)
list(FILTER PINYINIME_PROFESSIONAL_DICT_TSV_FILES EXCLUDE REGEX "/pinyin_typo[.]tsv$")
list(SORT PINYINIME_PROFESSIONAL_DICT_TSV_FILES)
list(LENGTH PINYINIME_PROFESSIONAL_DICT_TSV_FILES PINYINIME_PROFESSIONAL_DICT_COUNT)
if(NOT PINYINIME_PROFESSIONAL_DICT_COUNT EQUAL 49)
    message(FATAL_ERROR "WhybPinyinDict must contain exactly 49 professional TSV dictionaries (found ${PINYINIME_PROFESSIONAL_DICT_COUNT})")
endif()
set(PINYINIME_PROFESSIONAL_DICT_RESOURCE_FILES
    ${PINYINIME_PROFESSIONAL_DICT_TSV_FILES}
    "${CMAKE_SOURCE_DIR}/WhybPinyinDict/README.md"
    "${CMAKE_SOURCE_DIR}/WhybPinyinDict/LICENSE"
)

# ==================== Shared Headers ====================
set(SHARED_HEADERS
    shared/install_state.h
    shared/dictionary_manifest.h
    shared/mixed_index.h
    shared/mixed_input.h
    shared/pinyin_settings.h
    shared/professional_dictionaries.h
    shared/professional_dictionary_store.h
    shared/whyb_tsv.h
    shared/pinyin_typo_map.h
    shared/tsf_guids.h
    shared/tsf_registration.h
    shared/utf_utils.h
    shared/double_pinyin.h
    shared/double_pinyin_tables_generated.h
    shared/pinyin_syllables.h
    shared/ime_ipc.h
    shared/dpi_helper.h
    shared/system_theme.h
    shared/theme_utils.h
    shared/ui_utils.h
    shared/candidate_renderer.h
    shared/emoji_text_renderer.h
    shared/chinese_punctuation.h
)

# Runtime dictionaries copied to ./cn_dicts next to PinyinIME.exe and
# PinyinIMETSF.dll. These are consumed directly by our parsers and emoji
# renderer.
set(PINYINIME_CN_DICT_RESOURCE_FILES
    "${CMAKE_SOURCE_DIR}/rime-ice/symbols_v.yaml"
    "${CMAKE_SOURCE_DIR}/rime-ice/symbols_caps_v.yaml"
    "${CMAKE_SOURCE_DIR}/rime-ice/opencc/emoji.txt"
    "${CMAKE_SOURCE_DIR}/rime-ice/opencc/others.txt"
    "${CMAKE_SOURCE_DIR}/assets/Twemoji.Mozilla.ttf"
    "${PINYINIME_TYPO_DICT_SOURCE}"
)

# ==================== DLL: PinyinIMETSF.dll ====================
set(DLL_SOURCES
    dll/dll_main.cpp
    dll/text_service.cpp
    dll/candidate_ui_element.cpp
    dll/input_session.cpp
    dll/syllable_graph.cpp
    dll/lattice_decoder.cpp
    dll/incremental_decoder.cpp
    dll/candidate_assembler.cpp
    dll/composition_controller.cpp
    dll/context_model.cpp
    dll/opencc_converter.cpp
    dll/smart_candidate_decorator.cpp
    dll/symbols_v_repository.cpp
    shared/candidate_renderer.cpp
    shared/emoji_text_renderer.cpp
)

set(DLL_HEADERS
    ${SHARED_HEADERS}
    dll/class_factory.h
    dll/text_service.h
    dll/tsf_trace.h
    dll/candidate_ui_element.h
    dll/input_session.h
    dll/candidate_meta.h
    dll/syllable_graph.h
    dll/lattice_decoder.h
    dll/incremental_decoder.h
    dll/candidate_assembler.h
    dll/composition_controller.h
    dll/context_model.h
    dll/pinyin_engine.h
    dll/legacy_evidence.h
    dll/learned_mixed_recall.h
    dll/mixed_pinyin_types.h
    dll/candidate_position.h
    dll/candidate_window.h
    dll/window_class_utils.h
    dll/opencc_converter.h
    dll/smart_candidate_decorator.h
    dll/symbols_v_repository.h
    dll/text_resource_io.h
)

if(CMAKE_SIZEOF_VOID_P EQUAL 4)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
        "${CMAKE_SOURCE_DIR}/dll/PinyinIMETSF.def"
    )
    file(READ "${CMAKE_SOURCE_DIR}/dll/PinyinIMETSF.def" PINYINIME_TSF_DEF_CONTENT)
    string(REPLACE "LIBRARY PinyinIMETSF" "LIBRARY PinyinIMETSF32"
        PINYINIME_TSF_DEF_CONTENT "${PINYINIME_TSF_DEF_CONTENT}")
    set(PINYINIME_TSF_DEF "${CMAKE_BINARY_DIR}/generated/PinyinIMETSF32.def")
    file(WRITE "${PINYINIME_TSF_DEF}" "${PINYINIME_TSF_DEF_CONTENT}")
else()
    set(PINYINIME_TSF_DEF "${CMAKE_SOURCE_DIR}/dll/PinyinIMETSF.def")
endif()

add_library(PinyinIMETSF SHARED ${DLL_SOURCES} ${DLL_HEADERS} ${PINYINIME_TSF_DEF} dll/PinyinIMETSF.rc)

target_include_directories(PinyinIMETSF PRIVATE
    ${CMAKE_BINARY_DIR}/generated
    ${CMAKE_SOURCE_DIR}/dll
    ${CMAKE_SOURCE_DIR}/shared
    ${CMAKE_SOURCE_DIR}
)

target_link_libraries(PinyinIMETSF PRIVATE
    user32 gdi32 kernel32 imm32 comctl32 shell32
    oleacc ole32 oleaut32 UIAutomationCore
    gdiplus advapi32 d2d1 dwrite windowscodecs
    OpenCC::OpenCC
)

set_target_properties(PinyinIMETSF PROPERTIES
    MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
)

if(CMAKE_SIZEOF_VOID_P EQUAL 4)
    set_target_properties(PinyinIMETSF PROPERTIES
        OUTPUT_NAME "PinyinIMETSF32"
    )
endif()

if(PINYINIME_X86_SUBBUILD)
    if(NOT PINYINIME_TSF_OUTPUT_FILE)
        message(FATAL_ERROR "PINYINIME_TSF_OUTPUT_FILE is required for an x86 subbuild")
    endif()
    get_filename_component(PINYINIME_TSF_OUTPUT_DIR
        "${PINYINIME_TSF_OUTPUT_FILE}" DIRECTORY)
    add_custom_command(TARGET PinyinIMETSF POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory "${PINYINIME_TSF_OUTPUT_DIR}"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "$<TARGET_FILE:PinyinIMETSF>"
            "${PINYINIME_TSF_OUTPUT_FILE}"
        COMMENT "Staging 32-bit PinyinIMETSF32.dll..."
        VERBATIM
    )
else()
    # 复制词库到 DLL 输出目录
    add_custom_command(TARGET PinyinIMETSF POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:PinyinIMETSF>/cn_dicts"
        COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:PinyinIMETSF>/en_dicts"
        COMMAND ${CMAKE_COMMAND} -E copy_directory
            "${CMAKE_SOURCE_DIR}/rime-ice/cn_dicts"
            "$<TARGET_FILE_DIR:PinyinIMETSF>/cn_dicts"
        COMMAND ${CMAKE_COMMAND} -E copy_directory
            "${CMAKE_SOURCE_DIR}/rime-ice/en_dicts"
            "$<TARGET_FILE_DIR:PinyinIMETSF>/en_dicts"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            ${PINYINIME_CN_DICT_RESOURCE_FILES}
            "$<TARGET_FILE_DIR:PinyinIMETSF>/cn_dicts"
        COMMENT "Copying rime-ice dictionaries to DLL output..."
    )
endif()

# ==================== IMM32: PinyinIMEIMM32.ime ====================
# Independent 32-bit traditional IMM32 IME (x86 only). It shares the existing
# PinyinEngine, IPC client, dictionary service and OpenCC runtime, but does not
# link the TSF/COM entry points and is never registered as PinyinIMETSF32.dll.
if(CMAKE_SIZEOF_VOID_P EQUAL 4)
    set(IMM32_SOURCES
        imm32/imm32_exports.cpp
        imm32/imm32_context.cpp
        imm32/imm32_ime.cpp
        imm32/imm32_candidate.cpp
        imm32/imm32_composition.cpp
        imm32/legacy_editor_compat.h
        imm32/legacy_editor_compat.cpp
        dll/input_session.cpp
        dll/syllable_graph.cpp
        dll/lattice_decoder.cpp
        dll/incremental_decoder.cpp
        dll/candidate_assembler.cpp
        dll/composition_controller.cpp
        dll/context_model.cpp
        dll/opencc_converter.cpp
        dll/smart_candidate_decorator.cpp
        dll/symbols_v_repository.cpp
        imm32/PinyinIMEIMM32.rc
        imm32/PinyinIMEIMM32.def
    )
    add_library(PinyinIMEIMM32 SHARED ${IMM32_SOURCES})
    target_include_directories(PinyinIMEIMM32 PRIVATE
        ${CMAKE_BINARY_DIR}/generated
        ${CMAKE_SOURCE_DIR}/imm32
        ${CMAKE_SOURCE_DIR}/dll
        ${CMAKE_SOURCE_DIR}/shared
        ${CMAKE_SOURCE_DIR}
    )
    target_link_libraries(PinyinIMEIMM32 PRIVATE
        imm32 user32 gdi32 kernel32 advapi32 OpenCC::OpenCC
    )
    set_target_properties(PinyinIMEIMM32 PROPERTIES
        MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
        OUTPUT_NAME "PinyinIMEIMM32"
        SUFFIX ".ime"
    )
    if(PINYINIME_X86_SUBBUILD)
        if(NOT PINYINIME_IMM32_OUTPUT_FILE)
            message(FATAL_ERROR "PINYINIME_IMM32_OUTPUT_FILE is required for an x86 subbuild")
        endif()
        get_filename_component(PINYINIME_IMM32_OUTPUT_DIR
            "${PINYINIME_IMM32_OUTPUT_FILE}" DIRECTORY)
        add_custom_command(TARGET PinyinIMEIMM32 POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E make_directory "${PINYINIME_IMM32_OUTPUT_DIR}"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "$<TARGET_FILE:PinyinIMEIMM32>"
                "${PINYINIME_IMM32_OUTPUT_FILE}"
            COMMENT "Staging 32-bit PinyinIMEIMM32.ime..."
            VERBATIM
        )
    endif()
endif()

# ==================== EXE: PinyinIME.exe ====================
set(EXE_SOURCES
    exe/main.cpp
    exe/settings_window.cpp
    exe/PinyinIME.rc
    shared/candidate_renderer.cpp
    shared/emoji_text_renderer.cpp
)

set(EXE_HEADERS
    ${SHARED_HEADERS}
    exe/settings_window.h
    exe/resource.h
    assets/PinyinIME.svg
    assets/PinyinIME.png
    assets/PinyinIME.ico
    exe/PinyinIME.manifest
    exe/maintenance.h
    shared/dictionary_build.h
)

add_executable(PinyinIME WIN32 ${EXE_SOURCES} ${EXE_HEADERS})

target_include_directories(PinyinIME PRIVATE
    ${CMAKE_BINARY_DIR}/generated
    ${CMAKE_SOURCE_DIR}/exe
    ${CMAKE_SOURCE_DIR}/shared
    ${CMAKE_SOURCE_DIR}
)

target_link_libraries(PinyinIME PRIVATE
    user32 gdi32 kernel32 comctl32 shell32 comdlg32
    ole32 oleaut32 gdiplus advapi32 imm32 taskschd d2d1 dwrite windowscodecs
)

set_target_properties(PinyinIME PROPERTIES
    WIN32_EXECUTABLE TRUE
    MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
)

# 复制词库和可选的兼容批处理文件到 EXE 输出目录。
set(PINYINIME_BATCH_FILES)
set(PINYINIME_BATCH_COPY_COMMANDS)
foreach(batch_name register.bat unregister.bat)
    set(batch_path "${CMAKE_SOURCE_DIR}/${batch_name}")
    if(EXISTS "${batch_path}")
        list(APPEND PINYINIME_BATCH_FILES "${batch_path}")
        list(APPEND PINYINIME_BATCH_COPY_COMMANDS
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${batch_path}"
                "$<TARGET_FILE_DIR:PinyinIME>/${batch_name}"
        )
    endif()
endforeach()

add_custom_command(TARGET PinyinIME POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:PinyinIME>/cn_dicts"
    COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:PinyinIME>/en_dicts"
    COMMAND ${CMAKE_COMMAND} -E copy_directory
        "${CMAKE_SOURCE_DIR}/rime-ice/cn_dicts"
        "$<TARGET_FILE_DIR:PinyinIME>/cn_dicts"
    COMMAND ${CMAKE_COMMAND} -E copy_directory
        "${CMAKE_SOURCE_DIR}/rime-ice/en_dicts"
        "$<TARGET_FILE_DIR:PinyinIME>/en_dicts"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        ${PINYINIME_CN_DICT_RESOURCE_FILES}
        "$<TARGET_FILE_DIR:PinyinIME>/cn_dicts"
    COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:PinyinIME>/professional_dicts"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        ${PINYINIME_PROFESSIONAL_DICT_RESOURCE_FILES}
        "$<TARGET_FILE_DIR:PinyinIME>/professional_dicts"
    ${PINYINIME_BATCH_COPY_COMMANDS}
    COMMENT "Copying rime-ice dictionaries and optional batch files to EXE output..."
)

# ==================== Service: PinyinIMEDictService.exe ====================
set(SERVICE_SOURCES
    service/dict_service.cpp
    service/mixed_matcher.cpp
    service/mixed_service.cpp
    service/mixed_ipc.cpp
    service/PinyinIMEDictService.rc
)

set(SERVICE_HEADERS
    ${SHARED_HEADERS}
    shared/unique_handle.h
    shared/dictionary_build.h
    shared/dict_binary.h
    shared/ipc_protocol.h
    service/mixed_matcher.h
    service/mixed_service.h
    service/mixed_ipc.h
    service/service_startup.h
    service/service_log.h
)

add_executable(PinyinIMEDictService ${SERVICE_SOURCES} ${SERVICE_HEADERS})

target_include_directories(PinyinIMEDictService PRIVATE
    ${CMAKE_BINARY_DIR}/generated
    ${CMAKE_SOURCE_DIR}/service
    ${CMAKE_SOURCE_DIR}/shared
    ${CMAKE_SOURCE_DIR}
)

target_link_libraries(PinyinIMEDictService PRIVATE
    user32 kernel32 advapi32
)

set_target_properties(PinyinIMEDictService PROPERTIES
    MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
)

# ==================== Tool: dict_compiler.exe ====================
# Standalone offline tool — compiles YAML dicts into dict.bin
# Not shipped to end users; only used during packaging.
set(COMPILER_SOURCES
    service/dict_compiler.cpp
    service/mixed_index_builder.cpp
    service/dict_compiler.rc
)

set(COMPILER_HEADERS
    shared/dict_binary.h
    shared/mixed_index.h
    service/mixed_index_builder.h
)

add_executable(dict_compiler ${COMPILER_SOURCES} ${COMPILER_HEADERS})

target_include_directories(dict_compiler PRIVATE
    ${CMAKE_BINARY_DIR}/generated
    ${CMAKE_SOURCE_DIR}/service
    ${CMAKE_SOURCE_DIR}/shared
    ${CMAKE_SOURCE_DIR}
)

target_link_libraries(dict_compiler PRIVATE
    kernel32
)

set_target_properties(dict_compiler PROPERTIES
    MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
)

add_custom_command(TARGET dict_compiler POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory
        "$<TARGET_FILE_DIR:dict_compiler>/professional_dicts"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        ${PINYINIME_PROFESSIONAL_DICT_RESOURCE_FILES}
        "$<TARGET_FILE_DIR:dict_compiler>/professional_dicts"
    COMMENT "Copying WhybPinyinDict sources next to dict_compiler..."
)

# ==================== Installer / Uninstaller ====================
# Native Win32 bootstrapper. The installer executable receives a self-contained,
# uncompressed payload appended by tools/package_installer.py. This keeps the
# setup independent of Inno/NSIS runtimes and produces the requested exact
# installer.exe / uninstaller.exe binaries.

add_executable(PinyinIMEInstaller WIN32
    installer/installer.cpp
    installer/installer.rc
    installer/installer_resources.h
    installer/installer_theme.h
    installer/installer.manifest
    assets/PinyinIME.ico
)
target_include_directories(PinyinIMEInstaller PRIVATE
    ${CMAKE_BINARY_DIR}/generated
    ${CMAKE_SOURCE_DIR}/installer
    ${CMAKE_SOURCE_DIR}/shared
    ${CMAKE_SOURCE_DIR}
)
target_link_options(PinyinIMEInstaller PRIVATE /MANIFEST:NO)
target_link_libraries(PinyinIMEInstaller PRIVATE
    user32 gdi32 gdiplus kernel32 comctl32 shell32 comdlg32 ole32 oleaut32 advapi32 imm32 taskschd uuid rstrtmgr userenv
)
set_target_properties(PinyinIMEInstaller PROPERTIES
    OUTPUT_NAME "installer_base"
    RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_BINARY_DIR}/installer_base"
    RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_BINARY_DIR}/installer_base"
    WIN32_EXECUTABLE TRUE
    MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
)

add_executable(PinyinIMEUninstaller WIN32
    installer/uninstaller.cpp
    installer/uninstaller.rc
    installer/installer_resources.h
    installer/installer_theme.h
    installer/installer.manifest
    assets/PinyinIME.ico
)
target_include_directories(PinyinIMEUninstaller PRIVATE
    ${CMAKE_BINARY_DIR}/generated
    ${CMAKE_SOURCE_DIR}/installer
    ${CMAKE_SOURCE_DIR}/shared
    ${CMAKE_SOURCE_DIR}
)
target_link_options(PinyinIMEUninstaller PRIVATE /MANIFEST:NO)
target_link_libraries(PinyinIMEUninstaller PRIVATE
    user32 gdi32 gdiplus kernel32 comctl32 shell32 ole32 advapi32 imm32 rstrtmgr userenv
)
set_target_properties(PinyinIMEUninstaller PROPERTIES
    OUTPUT_NAME "uninstaller"
    WIN32_EXECUTABLE TRUE
    MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
)

# Developer-only asInvoker builds for visually checking the installer dialogs
# without UAC. These targets are excluded from ALL and are never packaged.
add_executable(PinyinIMEInstallerUiPreview WIN32
    installer/installer.cpp
    installer/installer.rc
    installer/installer_resources.h
    installer/installer_theme.h
    installer/installer_preview.manifest
    assets/PinyinIME.ico
)
target_compile_definitions(PinyinIMEInstallerUiPreview PRIVATE PINYINIME_UI_PREVIEW)
target_include_directories(PinyinIMEInstallerUiPreview PRIVATE
    ${CMAKE_BINARY_DIR}/generated
    ${CMAKE_SOURCE_DIR}/installer
    ${CMAKE_SOURCE_DIR}/shared
    ${CMAKE_SOURCE_DIR}
)
target_link_options(PinyinIMEInstallerUiPreview PRIVATE /MANIFEST:NO)
target_link_libraries(PinyinIMEInstallerUiPreview PRIVATE
    user32 gdi32 gdiplus kernel32 comctl32 shell32 comdlg32 ole32 oleaut32 advapi32 imm32 taskschd uuid rstrtmgr userenv
)
set_target_properties(PinyinIMEInstallerUiPreview PROPERTIES
    OUTPUT_NAME "installer_ui_preview"
    RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_BINARY_DIR}/ui_preview"
    RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_BINARY_DIR}/ui_preview"
    WIN32_EXECUTABLE TRUE
    EXCLUDE_FROM_ALL TRUE
    MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
)

add_executable(PinyinIMEUninstallerUiPreview WIN32
    installer/uninstaller.cpp
    installer/uninstaller.rc
    installer/installer_resources.h
    installer/installer_theme.h
    installer/installer_preview.manifest
    assets/PinyinIME.ico
)
target_compile_definitions(PinyinIMEUninstallerUiPreview PRIVATE PINYINIME_UI_PREVIEW)
target_include_directories(PinyinIMEUninstallerUiPreview PRIVATE
    ${CMAKE_BINARY_DIR}/generated
    ${CMAKE_SOURCE_DIR}/installer
    ${CMAKE_SOURCE_DIR}/shared
    ${CMAKE_SOURCE_DIR}
)
target_link_options(PinyinIMEUninstallerUiPreview PRIVATE /MANIFEST:NO)
target_link_libraries(PinyinIMEUninstallerUiPreview PRIVATE
    user32 gdi32 gdiplus kernel32 comctl32 shell32 ole32 advapi32 imm32 rstrtmgr userenv
)
set_target_properties(PinyinIMEUninstallerUiPreview PROPERTIES
    OUTPUT_NAME "uninstaller_ui_preview"
    RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_BINARY_DIR}/ui_preview"
    RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_BINARY_DIR}/ui_preview"
    WIN32_EXECUTABLE TRUE
    EXCLUDE_FROM_ALL TRUE
    MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
)

set(PINYINIME_OPENCC_RUNTIME "${CMAKE_BINARY_DIR}/opencc_runtime")
set_source_files_properties(
    "${CMAKE_BINARY_DIR}/opencc/data/CJK_Compatibility_Ideographs.ocd2"
    "${CMAKE_BINARY_DIR}/opencc/data/STCharacters.ocd2"
    "${CMAKE_BINARY_DIR}/opencc/data/STPhrases.ocd2"
    "${CMAKE_BINARY_DIR}/opencc/data/STPhrases_GeneratedFromRegionalPhrases.ocd2"
    "${CMAKE_BINARY_DIR}/opencc/data/TWVariants.ocd2"
    "${CMAKE_BINARY_DIR}/opencc/data/TWVariantsPhrases.ocd2"
    "${CMAKE_BINARY_DIR}/opencc/data/TWPhrases.ocd2"
    "${CMAKE_BINARY_DIR}/opencc/data/HKVariants.ocd2"
    "${CMAKE_BINARY_DIR}/opencc/data/HKVariantsPhrases.ocd2"
)
set(PINYINIME_OPENCC_DICTIONARY_FILES
    "${CMAKE_BINARY_DIR}/opencc/data/CJK_Compatibility_Ideographs.ocd2"
    "${CMAKE_BINARY_DIR}/opencc/data/STCharacters.ocd2"
    "${CMAKE_BINARY_DIR}/opencc/data/STPhrases.ocd2"
    "${CMAKE_BINARY_DIR}/opencc/data/STPhrases_GeneratedFromRegionalPhrases.ocd2"
    "${CMAKE_BINARY_DIR}/opencc/data/TWVariants.ocd2"
    "${CMAKE_BINARY_DIR}/opencc/data/TWVariantsPhrases.ocd2"
    "${CMAKE_BINARY_DIR}/opencc/data/TWPhrases.ocd2"
    "${CMAKE_BINARY_DIR}/opencc/data/HKVariants.ocd2"
    "${CMAKE_BINARY_DIR}/opencc/data/HKVariantsPhrases.ocd2"
)
add_custom_target(opencc_runtime_resources
    SOURCES
        ${CMAKE_SOURCE_DIR}/tools/copy_opencc_runtime.py
        ${CMAKE_SOURCE_DIR}/tools/package_opencc_runtime.py
    COMMAND ${CMAKE_COMMAND} -E rm -rf "${PINYINIME_OPENCC_RUNTIME}"
    COMMAND ${CMAKE_COMMAND} -E echo "Staging OpenCC runtime resources..."
    COMMAND ${Python3_EXECUTABLE} "${CMAKE_SOURCE_DIR}/tools/copy_opencc_runtime.py"
        --config-dir "${CMAKE_SOURCE_DIR}/opencc/data/config"
        --dict-dir "${CMAKE_BINARY_DIR}/opencc/data"
        --output "${PINYINIME_OPENCC_RUNTIME}"
    COMMENT "Staging four OpenCC conversion profiles"
    VERBATIM
)
add_custom_target(opencc_ocd2_dictionaries ALL
    DEPENDS ${PINYINIME_OPENCC_DICTIONARY_FILES}
)
add_dependencies(opencc_ocd2_dictionaries Dictionaries)
add_dependencies(opencc_runtime_resources opencc_ocd2_dictionaries)

set(PINYINIME_CN_DICT_RUNTIME "${CMAKE_BINARY_DIR}/cn_dicts_runtime")
add_custom_target(cn_dict_runtime_resources
    SOURCES ${PINYINIME_CN_DICT_RESOURCE_FILES}
    COMMAND ${CMAKE_COMMAND} -E rm -rf "${PINYINIME_CN_DICT_RUNTIME}"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${PINYINIME_CN_DICT_RUNTIME}"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        ${PINYINIME_CN_DICT_RESOURCE_FILES}
        "${PINYINIME_CN_DICT_RUNTIME}"
    COMMENT "Staging smart-candidate and V-mode dictionaries..."
    VERBATIM
)

set(PINYINIME_PROFESSIONAL_DICT_RUNTIME "${CMAKE_BINARY_DIR}/professional_dicts_runtime")
add_custom_target(professional_dict_runtime_resources
    SOURCES ${PINYINIME_PROFESSIONAL_DICT_RESOURCE_FILES}
    COMMAND ${CMAKE_COMMAND} -E rm -rf "${PINYINIME_PROFESSIONAL_DICT_RUNTIME}"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${PINYINIME_PROFESSIONAL_DICT_RUNTIME}"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        ${PINYINIME_PROFESSIONAL_DICT_RESOURCE_FILES}
        "${PINYINIME_PROFESSIONAL_DICT_RUNTIME}"
    COMMENT "Staging WhybPinyinDict professional dictionary sources..."
    VERBATIM
)
if(NOT PINYINIME_X86_SUBBUILD)
    add_dependencies(PinyinIMETSF professional_dict_runtime_resources)
    add_dependencies(PinyinIME professional_dict_runtime_resources)
    add_dependencies(dict_compiler professional_dict_runtime_resources)
endif()

# The installed package is x64 plus a side-by-side 32-bit TSF DLL. With the
# Visual Studio generator the x64 build drives a nested Win32 configure/build
# so the normal package_installer target always contains both DLLs. Advanced
# generators can supply PINYINIME_X86_TSF_DLL manually.
if(CMAKE_SIZEOF_VOID_P EQUAL 8)
    set(PINYINIME_X86_TSF_READY FALSE)
    set(PINYINIME_X86_TSF_STAGE "${CMAKE_BINARY_DIR}/x86_tsf")
    set(PINYINIME_X86_BUILD_DIR "${CMAKE_BINARY_DIR}/x86")

    if(PINYINIME_X86_TSF_DLL AND PINYINIME_X86_IMM32_IME)
        get_filename_component(PINYINIME_X86_TSF_DLL_ABS
            "${PINYINIME_X86_TSF_DLL}" ABSOLUTE)
        get_filename_component(PINYINIME_X86_IMM32_IME_ABS
            "${PINYINIME_X86_IMM32_IME}" ABSOLUTE)
        if(NOT EXISTS "${PINYINIME_X86_TSF_DLL_ABS}")
            message(FATAL_ERROR
                "PINYINIME_X86_TSF_DLL does not exist: ${PINYINIME_X86_TSF_DLL_ABS}")
        endif()
        if(NOT EXISTS "${PINYINIME_X86_IMM32_IME_ABS}")
            message(FATAL_ERROR
                "PINYINIME_X86_IMM32_IME does not exist: ${PINYINIME_X86_IMM32_IME_ABS}")
        endif()
        add_custom_target(PinyinIMETSF32
            COMMAND ${CMAKE_COMMAND} -E echo
                "Using prebuilt 32-bit TSF DLL: ${PINYINIME_X86_TSF_DLL_ABS}"
            COMMAND ${CMAKE_COMMAND} -E echo
                "Using prebuilt 32-bit IMM32 IME: ${PINYINIME_X86_IMM32_IME_ABS}"
            DEPENDS "${PINYINIME_X86_TSF_DLL_ABS}" "${PINYINIME_X86_IMM32_IME_ABS}"
            VERBATIM
        )
        set(PINYINIME_PACKAGED_X86_TSF_DLL "${PINYINIME_X86_TSF_DLL_ABS}")
        set(PINYINIME_PACKAGED_X86_IMM32_IME "${PINYINIME_X86_IMM32_IME_ABS}")
        set(PINYINIME_X86_TSF_READY TRUE)
    elseif(MSVC AND CMAKE_GENERATOR MATCHES "^Visual Studio")
        set(PINYINIME_X86_CONFIGURE_ARGS
            -S "${CMAKE_SOURCE_DIR}"
            -B "${PINYINIME_X86_BUILD_DIR}"
            -G "${CMAKE_GENERATOR}"
            -A Win32
            -DPINYINIME_X86_SUBBUILD=ON
            "-DPINYINIME_TSF_OUTPUT_FILE=${PINYINIME_X86_TSF_STAGE}/$<CONFIG>/PinyinIMETSF32.dll"
            "-DPINYINIME_IMM32_OUTPUT_FILE=${PINYINIME_X86_TSF_STAGE}/$<CONFIG>/PinyinIMEIMM32.ime"
            "-DPython3_EXECUTABLE=${Python3_EXECUTABLE}"
        )
        if(CMAKE_GENERATOR_TOOLSET)
            list(APPEND PINYINIME_X86_CONFIGURE_ARGS
                -T "${CMAKE_GENERATOR_TOOLSET}")
        endif()
        if(CMAKE_GENERATOR_INSTANCE)
            list(APPEND PINYINIME_X86_CONFIGURE_ARGS
                "-DCMAKE_GENERATOR_INSTANCE=${CMAKE_GENERATOR_INSTANCE}")
        endif()
        add_custom_target(PinyinIMETSF32
            COMMAND ${CMAKE_COMMAND} ${PINYINIME_X86_CONFIGURE_ARGS}
            COMMAND ${CMAKE_COMMAND} --build "${PINYINIME_X86_BUILD_DIR}"
                --config $<CONFIG> --target PinyinIMETSF --target PinyinIMEIMM32
            COMMENT "Building 32-bit PinyinIMETSF32.dll and PinyinIMEIMM32.ime (Win32)..."
            VERBATIM
        )
        set(PINYINIME_PACKAGED_X86_TSF_DLL
            "${PINYINIME_X86_TSF_STAGE}/$<CONFIG>/PinyinIMETSF32.dll")
        set(PINYINIME_PACKAGED_X86_IMM32_IME
            "${PINYINIME_X86_TSF_STAGE}/$<CONFIG>/PinyinIMEIMM32.ime")
        set(PINYINIME_X86_TSF_READY TRUE)
    endif()
endif()

if(CMAKE_SIZEOF_VOID_P EQUAL 8 AND PINYINIME_X86_TSF_READY)
    # Local convenience target: stage the exact machine-wide payload, then append it
    # to the installer executable. CI invokes the same script with the tag version.
    set(PINYINIME_LOCAL_STAGE "${CMAKE_BINARY_DIR}/package/PinyinIME")
    set(PINYINIME_LOCAL_INSTALLER "${CMAKE_BINARY_DIR}/Release/installer.exe")
    set(PINYINIME_LOCAL_SETUP "${CMAKE_BINARY_DIR}/package/PinyinIME-Setup-${PINYINIME_DISPLAY_VERSION}.exe")
    add_custom_target(installer_payload
        COMMAND ${CMAKE_COMMAND} -E rm -rf "${CMAKE_BINARY_DIR}/package"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${PINYINIME_LOCAL_STAGE}"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:PinyinIME>" "${PINYINIME_LOCAL_STAGE}/PinyinIME.exe"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:PinyinIMETSF>" "${PINYINIME_LOCAL_STAGE}/PinyinIMETSF.dll"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${PINYINIME_PACKAGED_X86_TSF_DLL}" "${PINYINIME_LOCAL_STAGE}/PinyinIMETSF32.dll"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${PINYINIME_PACKAGED_X86_IMM32_IME}" "${PINYINIME_LOCAL_STAGE}/PinyinIMEIMM32.ime"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:PinyinIMEDictService>" "${PINYINIME_LOCAL_STAGE}/PinyinIMEDictService.exe"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:dict_compiler>" "${PINYINIME_LOCAL_STAGE}/dict_compiler.exe"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:PinyinIMEUninstaller>" "${PINYINIME_LOCAL_STAGE}/uninstaller.exe"
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_SOURCE_DIR}/rime-ice/cn_dicts" "${PINYINIME_LOCAL_STAGE}/cn_dicts"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different ${PINYINIME_CN_DICT_RESOURCE_FILES} "${PINYINIME_LOCAL_STAGE}/cn_dicts"
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_SOURCE_DIR}/rime-ice/en_dicts" "${PINYINIME_LOCAL_STAGE}/en_dicts"
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${PINYINIME_PROFESSIONAL_DICT_RUNTIME}" "${PINYINIME_LOCAL_STAGE}/professional_dicts"
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${PINYINIME_OPENCC_RUNTIME}" "${PINYINIME_LOCAL_STAGE}/opencc"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/LICENSE" "${PINYINIME_LOCAL_STAGE}/LICENSE"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/assets/TWEMOJI_LICENSE.md" "${PINYINIME_LOCAL_STAGE}/TWEMOJI_LICENSE.md"
        DEPENDS PinyinIME PinyinIMETSF PinyinIMETSF32 PinyinIMEDictService dict_compiler PinyinIMEUninstaller opencc_runtime_resources professional_dict_runtime_resources
        COMMENT "Staging PinyinIME installer payload..."
        VERBATIM
    )
    add_custom_target(package_installer ALL
        COMMAND python "${CMAKE_SOURCE_DIR}/tools/package_installer.py"
            --base "$<TARGET_FILE:PinyinIMEInstaller>"
            --stage "${PINYINIME_LOCAL_STAGE}"
            --output "${PINYINIME_LOCAL_INSTALLER}"
            --version "${PINYINIME_DISPLAY_VERSION}"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_BINARY_DIR}/package"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${PINYINIME_LOCAL_INSTALLER}" "${PINYINIME_LOCAL_SETUP}"
        DEPENDS PinyinIMEInstaller installer_payload
        COMMENT "Appending payload to PinyinIME installer..."
        VERBATIM
    )
elseif(CMAKE_SIZEOF_VOID_P EQUAL 8)
    add_custom_target(package_installer
        COMMAND ${CMAKE_COMMAND} -E echo
            "ERROR: x64 packaging requires the 32-bit TSF DLL and IMM32 IME. Use a Visual Studio generator or pass -DPINYINIME_X86_TSF_DLL=<path> and -DPINYINIME_X86_IMM32_IME=<path>."
        COMMAND cmd /c exit 1
        VERBATIM
    )
endif()

add_executable(test_opencc_conversion
    test/test_opencc_conversion.cpp
    dll/opencc_converter.cpp
    dll/opencc_converter.h
    dll/smart_candidate_decorator.cpp
    dll/smart_candidate_decorator.h
    dll/text_resource_io.h
    shared/pinyin_settings.h
    shared/utf_utils.h
    shared/runtime_paths.h
)
target_include_directories(test_opencc_conversion PRIVATE
    ${CMAKE_SOURCE_DIR}/dll
    ${CMAKE_SOURCE_DIR}/shared
    ${CMAKE_SOURCE_DIR}
)
target_link_libraries(test_opencc_conversion PRIVATE OpenCC::OpenCC kernel32)
set_target_properties(test_opencc_conversion PROPERTIES
    MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/Release/test"
    RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_BINARY_DIR}/Debug/test"
)
add_dependencies(test_opencc_conversion opencc_runtime_resources cn_dict_runtime_resources)

# V-mode YAML parser, exact key lookup, pagination and commit behavior tests.
add_executable(test_symbols_v
    test/test_symbols_v.cpp
    dll/symbols_v_repository.cpp
    dll/symbols_v_repository.h
    dll/smart_candidate_decorator.cpp
    dll/smart_candidate_decorator.h
    dll/text_resource_io.h
    dll/input_session.cpp
    dll/syllable_graph.cpp
    dll/lattice_decoder.cpp
    dll/incremental_decoder.cpp
    dll/candidate_assembler.cpp
    dll/composition_controller.cpp
    dll/context_model.cpp
    dll/candidate_meta.h
    dll/syllable_graph.h
    dll/lattice_decoder.h
    dll/incremental_decoder.h
    dll/candidate_assembler.h
    dll/composition_controller.h
    dll/context_model.h
    shared/pinyin_syllables.h
    shared/double_pinyin.h
    shared/double_pinyin_tables_generated.h
)
target_include_directories(test_symbols_v PRIVATE
    ${CMAKE_SOURCE_DIR}/test
    ${CMAKE_SOURCE_DIR}/dll
    ${CMAKE_SOURCE_DIR}/shared
    ${CMAKE_SOURCE_DIR}
)
set_target_properties(test_symbols_v PROPERTIES
    MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/Release/test"
    RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_BINARY_DIR}/Debug/test"
)
add_dependencies(test_symbols_v cn_dict_runtime_resources)

# ==================== Tests ====================
# Test dict service (isolated IPC names, no conflict with production)
add_executable(test_service
    test/test_service.cpp
    service/mixed_matcher.cpp
    service/mixed_service.cpp
    service/mixed_ipc.cpp
    ${SHARED_HEADERS}
    shared/dict_binary.h
    shared/ipc_protocol.h
    shared/unique_handle.h
    shared/runtime_paths.h
    shared/professional_dictionary_store.h
    service/mixed_matcher.h
    service/mixed_service.h
    service/mixed_ipc.h
)

target_include_directories(test_service PRIVATE
    ${CMAKE_SOURCE_DIR}/test
    ${CMAKE_SOURCE_DIR}/service
    ${CMAKE_SOURCE_DIR}/shared
    ${CMAKE_SOURCE_DIR}
)

target_link_libraries(test_service PRIVATE
    user32 kernel32 advapi32
)

# Kill stale test_service before linking (avoids file-lock errors)
add_custom_command(TARGET test_service PRE_LINK
    COMMAND cmd /c "taskkill /F /IM test_service.exe 2>nul & exit 0"
    COMMAND ${CMAKE_COMMAND} -E sleep 1
    COMMENT "Killing stale test_service.exe before linking..."
    VERBATIM
)

# Copy dict.bin to test output for test_service
add_custom_command(TARGET test_service POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:test_service>"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "$<TARGET_FILE_DIR:PinyinIMEDictService>/dict.bin"
        "$<TARGET_FILE_DIR:test_service>/dict.bin"
    COMMENT "Copying dict.bin to test output..."
)

set_target_properties(test_service PROPERTIES
    MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/Release/test"
    RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_BINARY_DIR}/Debug/test"
)

# Test-only build of the real dict_service.cpp with isolated IPC namespace tags.
# Production PinyinIMEDictService.exe does not define PINYINIME_SERVICE_TESTING.
add_executable(test_real_dict_service
    ${SERVICE_SOURCES}
    ${SERVICE_HEADERS}
)

target_include_directories(test_real_dict_service PRIVATE
    ${CMAKE_BINARY_DIR}/generated
    ${CMAKE_SOURCE_DIR}/service
    ${CMAKE_SOURCE_DIR}/shared
    ${CMAKE_SOURCE_DIR}
)

target_compile_definitions(test_real_dict_service PRIVATE PINYINIME_SERVICE_TESTING)
target_link_libraries(test_real_dict_service PRIVATE user32 kernel32 advapi32)

set_target_properties(test_real_dict_service PROPERTIES
    MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/Release/test"
    RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_BINARY_DIR}/Debug/test"
)

add_executable(test_service_lifecycle
    test/test_service_lifecycle.cpp
    shared/dictionary_build.h
    shared/dictionary_manifest.h
    shared/install_state.h
    shared/ime_ipc.h
    shared/ipc_protocol.h
    shared/runtime_paths.h
    dll/ipc_client.h
    dll/mixed_pinyin_types.h
)

target_include_directories(test_service_lifecycle PRIVATE
    ${CMAKE_BINARY_DIR}/generated
    ${CMAKE_SOURCE_DIR}/test
    ${CMAKE_SOURCE_DIR}/service
    ${CMAKE_SOURCE_DIR}/shared
    ${CMAKE_SOURCE_DIR}
)

target_link_libraries(test_service_lifecycle PRIVATE user32 kernel32 advapi32)
add_dependencies(test_service_lifecycle test_real_dict_service)

set_target_properties(test_service_lifecycle PROPERTIES
    MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/Release/test"
    RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_BINARY_DIR}/Debug/test"
)
# Test IPC client (simulates typing, prints candidates)
add_executable(test_client
    test/test_client.cpp
    ${SHARED_HEADERS}
    shared/ipc_protocol.h
    shared/unique_handle.h
)

target_include_directories(test_client PRIVATE
    ${CMAKE_SOURCE_DIR}/test
    ${CMAKE_SOURCE_DIR}/shared
    ${CMAKE_SOURCE_DIR}
)

target_link_libraries(test_client PRIVATE
    user32 kernel32 advapi32
)

set_target_properties(test_client PROPERTIES
    MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/Release/test"
    RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_BINARY_DIR}/Debug/test"
)

# Quick partial-pinyin verification tool
add_executable(test_partial
    test/test_partial.cpp
    ${SHARED_HEADERS}
    shared/dict_binary.h
)

target_include_directories(test_partial PRIVATE
    ${CMAKE_SOURCE_DIR}/test
    ${CMAKE_SOURCE_DIR}/shared
    ${CMAKE_SOURCE_DIR}
)

target_link_libraries(test_partial PRIVATE kernel32)

set_target_properties(test_partial PROPERTIES
    MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/Release/test"
    RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_BINARY_DIR}/Debug/test"
)

# Double-pinyin mapping and decoder tests
add_executable(test_double_pinyin
    test/test_double_pinyin.cpp
    dll/input_session.cpp
    dll/syllable_graph.cpp
    dll/lattice_decoder.cpp
    dll/incremental_decoder.cpp
    dll/candidate_assembler.cpp
    dll/composition_controller.cpp
    dll/context_model.cpp
    dll/candidate_meta.h
    dll/syllable_graph.h
    dll/lattice_decoder.h
    dll/incremental_decoder.h
    dll/candidate_assembler.h
    dll/composition_controller.h
    dll/context_model.h
    dll/symbols_v_repository.cpp
    dll/symbols_v_repository.h
    dll/smart_candidate_decorator.cpp
    dll/smart_candidate_decorator.h
    dll/text_resource_io.h
    shared/double_pinyin.h
    shared/double_pinyin_tables_generated.h
    shared/pinyin_syllables.h
)

target_include_directories(test_double_pinyin PRIVATE
    ${CMAKE_SOURCE_DIR}/test
    ${CMAKE_SOURCE_DIR}/shared
    ${CMAKE_SOURCE_DIR}
)

set_target_properties(test_double_pinyin PROPERTIES
    MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/Release/test"
    RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_BINARY_DIR}/Debug/test"
)

# Automatic pinyin typo correction rule parser/expander
add_executable(test_pinyin_typo
    test/test_pinyin_typo.cpp
    shared/whyb_tsv.h
    shared/pinyin_typo_map.h
    shared/pinyin_syllables.h
)

target_include_directories(test_pinyin_typo PRIVATE
    ${CMAKE_SOURCE_DIR}/shared
    ${CMAKE_SOURCE_DIR}
)
target_compile_definitions(test_pinyin_typo PRIVATE
    PINYINIME_TYPO_TSV_PATH="${PINYINIME_TYPO_DICT_SOURCE}"
)
set_target_properties(test_pinyin_typo PROPERTIES
    MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/Release/test"
    RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_BINARY_DIR}/Debug/test"
)

# InputSession raw/cursor/explicit-boundary/display-projection tests
add_executable(test_input_session
    test/test_input_session.cpp
    dll/input_session.cpp
    dll/input_session.h
    shared/pinyin_syllables.h
    shared/double_pinyin.h
    shared/double_pinyin_tables_generated.h
)

target_include_directories(test_input_session PRIVATE
    ${CMAKE_SOURCE_DIR}/test
    ${CMAKE_SOURCE_DIR}/dll
    ${CMAKE_SOURCE_DIR}/shared
    ${CMAKE_SOURCE_DIR}
)

set_target_properties(test_input_session PROPERTIES
    MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/Release/test"
    RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_BINARY_DIR}/Debug/test"
)

# Syllable graph, lattice decoder and prefix candidate assembly tests
add_executable(test_lattice_decoder
    test/test_lattice_decoder.cpp
    dll/input_session.cpp
    dll/syllable_graph.cpp
    dll/lattice_decoder.cpp
    dll/candidate_assembler.cpp
    dll/composition_controller.cpp
    dll/context_model.cpp
    dll/candidate_meta.h
    dll/syllable_graph.h
    dll/lattice_decoder.h
    dll/candidate_assembler.h
    dll/composition_controller.h
    dll/context_model.h
    shared/pinyin_syllables.h
)

target_include_directories(test_lattice_decoder PRIVATE
    ${CMAKE_SOURCE_DIR}/test
    ${CMAKE_SOURCE_DIR}/dll
    ${CMAKE_SOURCE_DIR}/shared
    ${CMAKE_SOURCE_DIR}
)

set_target_properties(test_lattice_decoder PROPERTIES
    MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/Release/test"
    RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_BINARY_DIR}/Debug/test"
)

# Incremental decoder equivalence and cross-boundary long-word tests
add_executable(test_incremental_decoder
    test/test_incremental_decoder.cpp
    dll/incremental_decoder.cpp
    dll/syllable_graph.cpp
    dll/lattice_decoder.cpp
    dll/candidate_assembler.cpp
    dll/incremental_decoder.h
    dll/syllable_graph.h
    dll/lattice_decoder.h
    dll/candidate_assembler.h
    dll/candidate_meta.h
    shared/pinyin_syllables.h
)

target_include_directories(test_incremental_decoder PRIVATE
    ${CMAKE_SOURCE_DIR}/test
    ${CMAKE_SOURCE_DIR}/dll
    ${CMAKE_SOURCE_DIR}/shared
    ${CMAKE_SOURCE_DIR}
)

set_target_properties(test_incremental_decoder PROPERTIES
    MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/Release/test"
    RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_BINARY_DIR}/Debug/test"
)

# Partial commit controller, confirmed context and lightweight reranking tests
add_executable(test_partial_commit
    test/test_partial_commit.cpp
    dll/input_session.cpp
    dll/composition_controller.cpp
    dll/context_model.cpp
    dll/input_session.h
    dll/candidate_meta.h
    dll/composition_controller.h
    dll/context_model.h
    shared/pinyin_syllables.h
    shared/double_pinyin.h
    shared/double_pinyin_tables_generated.h
)

target_include_directories(test_partial_commit PRIVATE
    ${CMAKE_SOURCE_DIR}/test
    ${CMAKE_SOURCE_DIR}/dll
    ${CMAKE_SOURCE_DIR}/shared
    ${CMAKE_SOURCE_DIR}
)

set_target_properties(test_partial_commit PROPERTIES
    MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/Release/test"
    RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_BINARY_DIR}/Debug/test"
)

# TSF activation must never wait for a cold dictionary service.
add_executable(test_dict_client_nonblocking
    test/test_dict_client_nonblocking.cpp
    dll/dict_client.h
    dll/ipc_client.h
    shared/unique_handle.h
    shared/ipc_protocol.h
    shared/ime_ipc.h
)

target_include_directories(test_dict_client_nonblocking PRIVATE
    ${CMAKE_SOURCE_DIR}/test
    ${CMAKE_SOURCE_DIR}/dll
    ${CMAKE_SOURCE_DIR}/shared
    ${CMAKE_SOURCE_DIR}
)

target_link_libraries(test_dict_client_nonblocking PRIVATE kernel32)

set_target_properties(test_dict_client_nonblocking PROPERTIES
    MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/Release/test"
    RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_BINARY_DIR}/Debug/test"
)

# Unified candidate policy: generation, ranking, quota, incremental stability
# and real-dictionary integration intentionally live in one executable.
add_executable(test_candidate_policy
    test/test_candidate_policy.cpp
    dll/input_session.cpp
    dll/syllable_graph.cpp
    dll/lattice_decoder.cpp
    dll/incremental_decoder.cpp
    dll/candidate_assembler.cpp
    dll/context_model.cpp
    dll/input_session.h
    dll/candidate_meta.h
    dll/syllable_graph.h
    dll/lattice_decoder.h
    dll/incremental_decoder.h
    dll/candidate_assembler.h
    dll/context_model.h
    shared/double_pinyin.h
    shared/double_pinyin_tables_generated.h
    shared/pinyin_syllables.h
    shared/dict_binary.h
)

target_include_directories(test_candidate_policy PRIVATE
    ${CMAKE_SOURCE_DIR}/test
    ${CMAKE_SOURCE_DIR}/dll
    ${CMAKE_SOURCE_DIR}/shared
    ${CMAKE_SOURCE_DIR}
)

target_link_libraries(test_candidate_policy PRIVATE kernel32)

set_target_properties(test_candidate_policy PROPERTIES
    MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/Release/test"
    RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_BINARY_DIR}/Debug/test"
)

add_dependencies(test_candidate_policy PinyinIMEDictService)
add_custom_command(TARGET test_candidate_policy POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "$<TARGET_FILE_DIR:PinyinIMEDictService>/dict.bin"
        "$<TARGET_FILE_DIR:test_candidate_policy>/dict.bin"
    COMMENT "Copying dict.bin for candidate policy test..."
)

# Real-dictionary partial/full commit and pending-suffix integration.
add_executable(test_composition_dict
    test/test_composition_dict.cpp
    dll/input_session.cpp
    dll/syllable_graph.cpp
    dll/lattice_decoder.cpp
    dll/candidate_assembler.cpp
    dll/composition_controller.cpp
    dll/context_model.cpp
    dll/input_session.h
    dll/candidate_meta.h
    dll/syllable_graph.h
    dll/lattice_decoder.h
    dll/candidate_assembler.h
    dll/composition_controller.h
    dll/context_model.h
    shared/double_pinyin.h
    shared/double_pinyin_tables_generated.h
    shared/pinyin_syllables.h
    shared/dict_binary.h
)

target_include_directories(test_composition_dict PRIVATE
    ${CMAKE_SOURCE_DIR}/test
    ${CMAKE_SOURCE_DIR}/dll
    ${CMAKE_SOURCE_DIR}/shared
    ${CMAKE_SOURCE_DIR}
)

target_link_libraries(test_composition_dict PRIVATE kernel32)

set_target_properties(test_composition_dict PROPERTIES
    MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/Release/test"
    RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_BINARY_DIR}/Debug/test"
)

add_dependencies(test_composition_dict PinyinIMEDictService)
add_custom_command(TARGET test_composition_dict POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "$<TARGET_FILE_DIR:PinyinIMEDictService>/dict.bin"
        "$<TARGET_FILE_DIR:test_composition_dict>/dict.bin"
    COMMENT "Copying dict.bin for composition integration test..."
)

# Double-pinyin decoder + dictionary integration test
add_executable(test_double_pinyin_dict
    test/test_double_pinyin_dict.cpp
    shared/double_pinyin.h
    shared/double_pinyin_tables_generated.h
    shared/dict_binary.h
    shared/dictionary_build.h
)

target_include_directories(test_double_pinyin_dict PRIVATE
    ${CMAKE_SOURCE_DIR}/test
    ${CMAKE_SOURCE_DIR}/shared
    ${CMAKE_SOURCE_DIR}
)

target_link_libraries(test_double_pinyin_dict PRIVATE kernel32)

set_target_properties(test_double_pinyin_dict PROPERTIES
    MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/Release/test"
    RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_BINARY_DIR}/Debug/test"
)

add_dependencies(test_double_pinyin_dict PinyinIMEDictService)
add_custom_command(TARGET test_double_pinyin_dict POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "$<TARGET_FILE_DIR:PinyinIMEDictService>/dict.bin"
        "$<TARGET_FILE_DIR:test_double_pinyin_dict>/dict.bin"
    COMMENT "Copying dict.bin for double-pinyin dictionary test..."
)
# Generic dictionary composition test
add_executable(test_compose
    test/test_compose.cpp
    shared/dict_binary.h
)

target_include_directories(test_compose PRIVATE
    ${CMAKE_SOURCE_DIR}/test
    ${CMAKE_SOURCE_DIR}/shared
    ${CMAKE_SOURCE_DIR}
)

target_link_libraries(test_compose PRIVATE kernel32)

set_target_properties(test_compose PROPERTIES
    MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/Release/test"
    RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_BINARY_DIR}/Debug/test"
)

add_dependencies(test_compose PinyinIMEDictService)
add_custom_command(TARGET test_compose POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "$<TARGET_FILE_DIR:PinyinIMEDictService>/dict.bin"
        "$<TARGET_FILE_DIR:test_compose>/dict.bin"
    COMMENT "Copying dict.bin for composition test..."
)

add_executable(test_mixed_perf
    test/perf_mixed_ipc.cpp
    shared/dict_binary.h
    shared/ipc_protocol.h
    shared/unique_handle.h
)
target_include_directories(test_mixed_perf PRIVATE
    ${CMAKE_SOURCE_DIR}/test
    ${CMAKE_SOURCE_DIR}/shared
    ${CMAKE_SOURCE_DIR}
)
target_link_libraries(test_mixed_perf PRIVATE kernel32)
set_target_properties(test_mixed_perf PROPERTIES
    MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/Release/test"
    RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_BINARY_DIR}/Debug/test"
)

# User dictionary normalization, learning, persistence and partial-commit test
add_executable(test_user_dict
    test/test_user_dict.cpp
    dll/input_session.cpp
    dll/syllable_graph.cpp
    dll/lattice_decoder.cpp
    dll/incremental_decoder.cpp
    dll/candidate_assembler.cpp
    dll/composition_controller.cpp
    dll/context_model.cpp
    dll/candidate_meta.h
    dll/syllable_graph.h
    dll/lattice_decoder.h
    dll/incremental_decoder.h
    dll/candidate_assembler.h
    dll/composition_controller.h
    dll/context_model.h
    dll/symbols_v_repository.cpp
    dll/symbols_v_repository.h
    dll/smart_candidate_decorator.cpp
    dll/smart_candidate_decorator.h
    dll/text_resource_io.h
    dll/pinyin_engine.h
    dll/dict_client.h
    dll/ipc_client.h
    dll/opencc_converter.h
    ${SHARED_HEADERS}
)

target_include_directories(test_user_dict PRIVATE
    ${CMAKE_SOURCE_DIR}/test
    ${CMAKE_SOURCE_DIR}/dll
    ${CMAKE_SOURCE_DIR}/shared
    ${CMAKE_SOURCE_DIR}
)

target_link_libraries(test_user_dict PRIVATE kernel32 user32)

set_target_properties(test_user_dict PROPERTIES
    MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/Release/test"
    RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_BINARY_DIR}/Debug/test"
)

# Dictionary compiler policy regression: four-character phrases must survive.
add_executable(test_dictionary_compile_policy
    test/test_dictionary_compile_policy.cpp
    shared/dict_binary.h
    shared/dictionary_build.h
)

target_include_directories(test_dictionary_compile_policy PRIVATE
    ${CMAKE_SOURCE_DIR}/test
    ${CMAKE_SOURCE_DIR}/shared
    ${CMAKE_SOURCE_DIR}
)

target_link_libraries(test_dictionary_compile_policy PRIVATE kernel32)

set_target_properties(test_dictionary_compile_policy PROPERTIES
    MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/Release/test"
    RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_BINARY_DIR}/Debug/test"
)

add_dependencies(test_dictionary_compile_policy dict_compiler)
add_custom_command(TARGET test_dictionary_compile_policy POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "$<TARGET_FILE:dict_compiler>"
        "$<TARGET_FILE_DIR:test_dictionary_compile_policy>/dict_compiler.exe"
    COMMENT "Copying dict_compiler for policy test..."
)

# Mixed-pinyin sidecar format, builder, bounds and corruption regression.
add_executable(test_mixed_index
    test/test_mixed_index.cpp
    shared/mixed_index.h
    shared/dict_binary.h
    shared/dictionary_build.h
    shared/dictionary_manifest.h
    shared/pinyin_syllables.h
)

target_include_directories(test_mixed_index PRIVATE
    ${CMAKE_SOURCE_DIR}/test
    ${CMAKE_SOURCE_DIR}/shared
    ${CMAKE_SOURCE_DIR}
)

target_link_libraries(test_mixed_index PRIVATE kernel32 psapi)

set_target_properties(test_mixed_index PROPERTIES
    MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/Release/test"
    RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_BINARY_DIR}/Debug/test"
)

add_dependencies(test_mixed_index dict_compiler)
add_custom_command(TARGET test_mixed_index POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "$<TARGET_FILE:dict_compiler>"
        "$<TARGET_FILE_DIR:test_mixed_index>/dict_compiler.exe"
    COMMENT "Copying dict_compiler for mixed-index test..."
)

# T2 mixed matcher and mode-3 IPC integration/performance test.
add_executable(test_mixed_ipc
    test/test_mixed_ipc.cpp
    service/mixed_matcher.cpp
    service/mixed_matcher.h
    service/mixed_service.cpp
    service/mixed_service.h
    service/mixed_ipc.cpp
    service/mixed_ipc.h
    shared/mixed_index.h
    shared/mixed_input.h
    shared/ipc_protocol.h
    shared/dict_binary.h
    shared/unique_handle.h
)

target_include_directories(test_mixed_ipc PRIVATE
    ${CMAKE_SOURCE_DIR}/test
    ${CMAKE_SOURCE_DIR}/service
    ${CMAKE_SOURCE_DIR}/shared
    ${CMAKE_SOURCE_DIR}
)

target_link_libraries(test_mixed_ipc PRIVATE kernel32 advapi32 user32)

set_target_properties(test_mixed_ipc PROPERTIES
    MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/Release/test"
    RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_BINARY_DIR}/Debug/test"
)

add_dependencies(test_mixed_ipc dict_compiler test_service)
add_custom_command(TARGET test_mixed_ipc POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "$<TARGET_FILE:dict_compiler>"
        "$<TARGET_FILE_DIR:test_mixed_ipc>/dict_compiler.exe"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "$<TARGET_FILE:test_service>"
        "$<TARGET_FILE_DIR:test_mixed_ipc>/test_service.exe"
    COMMENT "Copying tools for mixed IPC test..."
)

# T3 DLL mixed-pinyin gating, cache, capability and timeout integration tests.
add_executable(test_mixed_pinyin
    test/test_mixed_pinyin.cpp
    dll/input_session.cpp
    dll/syllable_graph.cpp
    dll/lattice_decoder.cpp
    dll/incremental_decoder.cpp
    dll/candidate_assembler.cpp
    dll/composition_controller.cpp
    dll/context_model.cpp
    dll/candidate_meta.h
    dll/syllable_graph.h
    dll/lattice_decoder.h
    dll/incremental_decoder.h
    dll/candidate_assembler.h
    dll/composition_controller.h
    dll/context_model.h
    dll/symbols_v_repository.cpp
    dll/symbols_v_repository.h
    dll/smart_candidate_decorator.cpp
    dll/smart_candidate_decorator.h
    dll/text_resource_io.h
    dll/legacy_evidence.h
    dll/learned_mixed_recall.h
    dll/mixed_pinyin_types.h
    dll/dict_client.h
    dll/ipc_client.h
    shared/double_pinyin.h
    shared/double_pinyin_tables_generated.h
    shared/pinyin_syllables.h
    shared/mixed_input.h
    shared/ipc_protocol.h
    shared/unique_handle.h
)

target_include_directories(test_mixed_pinyin PRIVATE
    ${CMAKE_SOURCE_DIR}/test
    ${CMAKE_SOURCE_DIR}/shared
    ${CMAKE_SOURCE_DIR}
)

target_link_libraries(test_mixed_pinyin PRIVATE kernel32)
target_compile_definitions(test_mixed_pinyin PRIVATE
    PINYINIME_TYPO_TSV_PATH="${PINYINIME_TYPO_DICT_SOURCE}"
)

set_target_properties(test_mixed_pinyin PROPERTIES
    MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/Release/test"
    RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_BINARY_DIR}/Debug/test"
)

add_dependencies(test_mixed_pinyin dict_compiler test_service)
add_custom_command(TARGET test_mixed_pinyin POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "$<TARGET_FILE:dict_compiler>"
        "$<TARGET_FILE_DIR:test_mixed_pinyin>/dict_compiler.exe"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "$<TARGET_FILE:test_service>"
        "$<TARGET_FILE_DIR:test_mixed_pinyin>/test_service.exe"
    COMMENT "Copying tools for mixed-pinyin DLL test..."
)

# T6 mixed-pinyin recall and production Service/IPC performance benchmark
add_executable(test_mixed_t6
    test/test_mixed_t6.cpp
    service/mixed_matcher.cpp
    dll/input_session.cpp
    dll/syllable_graph.cpp
    dll/lattice_decoder.cpp
    dll/incremental_decoder.cpp
    dll/candidate_assembler.cpp
    dll/composition_controller.cpp
    dll/context_model.cpp
    dll/candidate_meta.h
    dll/syllable_graph.h
    dll/lattice_decoder.h
    dll/incremental_decoder.h
    dll/candidate_assembler.h
    dll/composition_controller.h
    dll/context_model.h
    dll/symbols_v_repository.cpp
    dll/symbols_v_repository.h
    dll/smart_candidate_decorator.cpp
    dll/smart_candidate_decorator.h
    dll/text_resource_io.h
    dll/legacy_evidence.h
    dll/learned_mixed_recall.h
    dll/mixed_pinyin_types.h
    dll/dict_client.h
    dll/ipc_client.h
    service/mixed_matcher.h
    shared/double_pinyin.h
    shared/double_pinyin_tables_generated.h
    shared/pinyin_syllables.h
    shared/mixed_input.h
    shared/mixed_index.h
    shared/dict_binary.h
    shared/ipc_protocol.h
    shared/unique_handle.h
)

target_include_directories(test_mixed_t6 PRIVATE
    ${CMAKE_SOURCE_DIR}/test
    ${CMAKE_SOURCE_DIR}/service
    ${CMAKE_SOURCE_DIR}/shared
    ${CMAKE_SOURCE_DIR}
)

target_link_libraries(test_mixed_t6 PRIVATE kernel32 psapi)

set_target_properties(test_mixed_t6 PROPERTIES
    MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/Release/test"
    RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_BINARY_DIR}/Debug/test"
)

add_dependencies(test_mixed_t6 dict_compiler test_service)
add_custom_command(TARGET test_mixed_t6 POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "$<TARGET_FILE:dict_compiler>"
        "$<TARGET_FILE_DIR:test_mixed_t6>/dict_compiler.exe"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "$<TARGET_FILE:test_service>"
        "$<TARGET_FILE_DIR:test_mixed_t6>/test_service.exe"
    COMMENT "Copying tools for T6 mixed-pinyin benchmark..."
)

# WhybPinyinDict compiler + runtime mask test
add_executable(test_professional_dictionaries
    test/test_professional_dictionaries.cpp
    shared/professional_dictionaries.h
    shared/professional_dictionary_store.h
    shared/dict_binary.h
    shared/unique_handle.h
    shared/runtime_paths.h
    shared/ipc_protocol.h
    shared/ime_ipc.h
)
target_include_directories(test_professional_dictionaries PRIVATE
    ${CMAKE_SOURCE_DIR}/test
    ${CMAKE_SOURCE_DIR}/shared
    ${CMAKE_SOURCE_DIR}
)
target_link_libraries(test_professional_dictionaries PRIVATE kernel32)
add_dependencies(test_professional_dictionaries dict_compiler professional_dict_runtime_resources)
set_target_properties(test_professional_dictionaries PROPERTIES
    MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/Release/test"
    RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_BINARY_DIR}/Debug/test"
)

# Settings compatibility and persistence test
add_executable(test_pinyin_settings
    test/test_pinyin_settings.cpp
    shared/pinyin_settings.h
    shared/double_pinyin.h
    shared/double_pinyin_tables_generated.h
    shared/utf_utils.h
)

target_include_directories(test_pinyin_settings PRIVATE
    ${CMAKE_SOURCE_DIR}/test
    ${CMAKE_SOURCE_DIR}/shared
    ${CMAKE_SOURCE_DIR}
)

target_link_libraries(test_pinyin_settings PRIVATE kernel32)

set_target_properties(test_pinyin_settings PROPERTIES
    MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/Release/test"
    RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_BINARY_DIR}/Debug/test"
)

# Candidate palette and derived desktop UI theme test
add_executable(test_theme
    test/test_theme.cpp
    shared/theme_utils.h
    shared/system_theme.h
    shared/ui_utils.h
    shared/pinyin_settings.h
)

target_include_directories(test_theme PRIVATE
    ${CMAKE_SOURCE_DIR}/test
    ${CMAKE_SOURCE_DIR}/shared
    ${CMAKE_SOURCE_DIR}
)

target_link_libraries(test_theme PRIVATE kernel32 user32 gdi32 gdiplus)

set_target_properties(test_theme PROPERTIES
    MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/Release/test"
    RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_BINARY_DIR}/Debug/test"
)

# Pending installation state persistence and file fingerprint test
add_executable(test_install_state
    test/test_install_state.cpp
    shared/install_state.h
)

target_include_directories(test_install_state PRIVATE
    ${CMAKE_SOURCE_DIR}/shared
    ${CMAKE_SOURCE_DIR}
)

target_link_libraries(test_install_state PRIVATE kernel32 shell32)

set_target_properties(test_install_state PROPERTIES
    MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/Release/test"
    RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_BINARY_DIR}/Debug/test"
)

add_executable(test_service_log
    test/test_service_log.cpp
    service/service_log.h
    shared/runtime_paths.h
)

target_include_directories(test_service_log PRIVATE
    ${CMAKE_SOURCE_DIR}/service
    ${CMAKE_SOURCE_DIR}/shared
    ${CMAKE_SOURCE_DIR}
)

target_link_libraries(test_service_log PRIVATE kernel32)

set_target_properties(test_service_log PROPERTIES
    MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/Release/test"
    RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_BINARY_DIR}/Debug/test"
)
# Chinese punctuation key mapping and quote-pair state regression
add_executable(test_chinese_punctuation
    test/test_chinese_punctuation.cpp
    shared/chinese_punctuation.h
)

target_include_directories(test_chinese_punctuation PRIVATE
    ${CMAKE_SOURCE_DIR}/test
    ${CMAKE_SOURCE_DIR}/shared
    ${CMAKE_SOURCE_DIR}
)

set_target_properties(test_chinese_punctuation PROPERTIES
    MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/Release/test"
    RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_BINARY_DIR}/Debug/test"
)

# TSF COM module-lifetime regression: a live text service must pin the DLL.
add_executable(test_tsf_dll_lifetime
    test/test_tsf_dll_lifetime.cpp
    shared/tsf_guids.h
)

target_include_directories(test_tsf_dll_lifetime PRIVATE
    ${CMAKE_SOURCE_DIR}/shared
    ${CMAKE_SOURCE_DIR}
)

target_link_libraries(test_tsf_dll_lifetime PRIVATE kernel32 ole32)

add_dependencies(test_tsf_dll_lifetime PinyinIMETSF)
add_custom_command(TARGET test_tsf_dll_lifetime POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "$<TARGET_FILE:PinyinIMETSF>"
        "$<TARGET_FILE_DIR:test_tsf_dll_lifetime>/PinyinIMETSF.dll"
    COMMENT "Copying PinyinIMETSF.dll for COM lifetime test..."
)

set_target_properties(test_tsf_dll_lifetime PROPERTIES
    MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/Release/test"
    RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_BINARY_DIR}/Debug/test"
)

if(CMAKE_SIZEOF_VOID_P EQUAL 4)
    # Standalone IMM32 test host: loads PinyinIMEIMM32.ime, creates real HIMC
    # objects and an EDIT control, drives ImeProcessKey/ImeToAsciiEx, and
    # validates standard Windows composition/candidate/result data.
    add_executable(test_imm32_ime test/test_imm32_ime.cpp)
    target_link_libraries(test_imm32_ime PRIVATE imm32 user32)
    add_dependencies(test_imm32_ime PinyinIMEIMM32)
    add_custom_command(TARGET test_imm32_ime POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "$<TARGET_FILE:PinyinIMEIMM32>"
            "$<TARGET_FILE_DIR:test_imm32_ime>/PinyinIMEIMM32.ime"
        COMMENT "Copying PinyinIMEIMM32.ime for standalone IMM32 test..."
    )
    set_target_properties(test_imm32_ime PROPERTIES
        MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/Release/test"
        RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_BINARY_DIR}/Debug/test"
    )
endif()

# Candidate window class registration must be undone with its window.
add_executable(test_window_class_lifetime
    test/test_window_class_lifetime.cpp
    dll/window_class_utils.h
    dll/candidate_window.h
    dll/input_session.cpp
    dll/syllable_graph.cpp
    dll/lattice_decoder.cpp
    dll/incremental_decoder.cpp
    dll/candidate_assembler.cpp
    dll/composition_controller.cpp
    dll/context_model.cpp
    dll/smart_candidate_decorator.cpp
    dll/symbols_v_repository.cpp
    shared/candidate_renderer.cpp
    shared/emoji_text_renderer.cpp
)

target_include_directories(test_window_class_lifetime PRIVATE
    ${CMAKE_SOURCE_DIR}/dll
    ${CMAKE_SOURCE_DIR}/shared
    ${CMAKE_SOURCE_DIR}
)

target_link_libraries(test_window_class_lifetime PRIVATE
    user32 gdi32 kernel32 oleacc ole32 oleaut32 uiautomationcore
    gdiplus advapi32 d2d1 dwrite windowscodecs shell32
)

set_target_properties(test_window_class_lifetime PROPERTIES
    MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/Release/test"
    RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_BINARY_DIR}/Debug/test"
)

# Candidate-window coordinate validation and last-known-good anchor regression.
add_executable(test_candidate_position
    test/test_candidate_position.cpp
    dll/candidate_position.h
)

target_include_directories(test_candidate_position PRIVATE
    ${CMAKE_SOURCE_DIR}/dll
    ${CMAKE_SOURCE_DIR}/shared
    ${CMAKE_SOURCE_DIR}
)

target_link_libraries(test_candidate_position PRIVATE user32 kernel32)

set_target_properties(test_candidate_position PROPERTIES
    MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/Release/test"
    RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_BINARY_DIR}/Debug/test"
)

# TSF ITfCandidateListUIElement snapshot/reference-lifetime regression.
add_executable(test_candidate_ui_element
    test/test_candidate_ui_element.cpp
    dll/candidate_ui_element.cpp
    dll/candidate_ui_element.h
)

target_include_directories(test_candidate_ui_element PRIVATE
    ${CMAKE_SOURCE_DIR}/dll
    ${CMAKE_SOURCE_DIR}/shared
    ${CMAKE_SOURCE_DIR}
)

target_link_libraries(test_candidate_ui_element PRIVATE
    ole32 oleaut32 user32
)

set_target_properties(test_candidate_ui_element PROPERTIES
    MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/Release/test"
    RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_BINARY_DIR}/Debug/test"
)


# Exhaustive TSV-driven prefix candidate smoke test using real PinyinEngine services
add_executable(test_prefix_tsv
    test/test_prefix_tsv.cpp
    dll/input_session.cpp
    dll/syllable_graph.cpp
    dll/lattice_decoder.cpp
    dll/incremental_decoder.cpp
    dll/candidate_assembler.cpp
    dll/composition_controller.cpp
    dll/context_model.cpp
    dll/symbols_v_repository.cpp
    dll/smart_candidate_decorator.cpp
    dll/text_resource_io.h
    dll/candidate_meta.h
    dll/syllable_graph.h
    dll/lattice_decoder.h
    dll/incremental_decoder.h
    dll/candidate_assembler.h
    dll/composition_controller.h
    dll/context_model.h
    dll/dict_client.h
    dll/ipc_client.h
    shared/double_pinyin.h
    shared/double_pinyin_tables_generated.h
    shared/pinyin_syllables.h
    shared/ipc_protocol.h
    shared/ime_ipc.h
    shared/pinyin_settings.h
)

target_include_directories(test_prefix_tsv PRIVATE
    ${CMAKE_SOURCE_DIR}/test
    ${CMAKE_SOURCE_DIR}/dll
    ${CMAKE_SOURCE_DIR}/shared
    ${CMAKE_SOURCE_DIR}
)

target_link_libraries(test_prefix_tsv PRIVATE kernel32)
add_dependencies(test_prefix_tsv test_real_dict_service)

set_target_properties(test_prefix_tsv PROPERTIES
    MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/Release/test"
    RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_BINARY_DIR}/Debug/test"
)
# ==================== 安装 ====================
install(TARGETS PinyinIMETSF PinyinIME PinyinIMEDictService dict_compiler PinyinIMEUninstaller
    RUNTIME DESTINATION .
    LIBRARY DESTINATION .
)

install(DIRECTORY ${CMAKE_SOURCE_DIR}/rime-ice/cn_dicts/
    DESTINATION cn_dicts
    FILES_MATCHING PATTERN "*.dict.yaml"
)

install(FILES ${PINYINIME_CN_DICT_RESOURCE_FILES} DESTINATION cn_dicts)
install(FILES ${PINYINIME_PROFESSIONAL_DICT_RESOURCE_FILES} DESTINATION professional_dicts)

install(FILES ${CMAKE_SOURCE_DIR}/assets/TWEMOJI_LICENSE.md DESTINATION .)

install(DIRECTORY ${CMAKE_SOURCE_DIR}/rime-ice/en_dicts/
    DESTINATION en_dicts
    FILES_MATCHING PATTERN "*.dict.yaml" PATTERN "*.txt"
)

if(PINYINIME_BATCH_FILES)
    install(FILES ${PINYINIME_BATCH_FILES} DESTINATION .)
endif()

# ==================== 输出信息 ====================
message(STATUS "PinyinIME — 三层分立架构 (DLL + Service + EXE)")
if(CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(STATUS "  DLL:  PinyinIMETSF.dll + PinyinIMETSF32.dll (x64 + x86 TSF COM 文本服务, IPC 客户端)")
message(STATUS "  IME:  PinyinIMEIMM32.ime      (独立 x86 传统 IMM32 输入法)")
else()
    message(STATUS "  DLL:  PinyinIMETSF32.dll      (x86 TSF COM 文本服务, IPC 客户端)")
endif()
message(STATUS "  EXE:  PinyinIME.exe           (设置 + TSF注册/注销 + 服务管理)")
message(STATUS "  SVC:  PinyinIMEDictService.exe (词库编译 + 词库加载 + IPC 服务)")
message(STATUS "  TOOL: dict_compiler.exe       (离线编译词库, 由 Service 调用)")
message(STATUS "  C++17, 静态 CRT (/MT)")
message(STATUS "  cmake -B build && cmake --build build --config Release")
