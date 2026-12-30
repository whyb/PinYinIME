# cmake/arm64x.cmake — combine ARM64 and ARM64EC link inputs into an Arm64X PE.
#
# Microsoft's supported CMake workflow builds the target once for ARM64 with
# /LINKREPROFULLPATHRSP and once for ARM64EC. The ARM64 link-input response
# file is replayed into the ARM64EC link with /machine:arm64x.

function(pinyinime_apply_arm64x target repro_dir)
    set(repro_file "${repro_dir}/${target}.rsp")
    if(NOT EXISTS "${repro_file}")
        message(FATAL_ERROR
            "ARM64X link replay file is missing: ${repro_file}. "
            "Build the ARM64 configuration with PINYINIME_ARM64X_REPRO_DIR first.")
    endif()

    file(STRINGS "${repro_file}" ARM64_OBJS REGEX "obj\"$")
    file(STRINGS "${repro_file}" ARM64_DEF REGEX "def\"$")
    file(STRINGS "${repro_file}" ARM64_LIBS REGEX "lib\"$")

    string(REPLACE "\"" ";" ARM64_OBJS "${ARM64_OBJS}")
    string(REPLACE "\"" ";" ARM64_DEF "${ARM64_DEF}")
    string(REPLACE "\"" ";" ARM64_LIBS "${ARM64_LIBS}")
    if(ARM64_DEF)
        string(REPLACE "/def:" "/defArm64Native:" ARM64_DEF "${ARM64_DEF}")
    endif()

    target_sources(${target} PRIVATE ${ARM64_OBJS})
    target_link_options(${target} PRIVATE
        /machine:arm64x
        ${ARM64_DEF}
        ${ARM64_LIBS}
    )
endfunction()
