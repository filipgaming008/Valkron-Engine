# ---------------------------------------------------------------------------
# Valkron Sandbox — sample application
# ---------------------------------------------------------------------------

add_executable(Sandbox src/main.cpp)
target_compile_features(Sandbox PRIVATE cxx_std_23)
target_link_libraries(Sandbox PRIVATE Valkron::Valkron)

# ---------------------------------------------------------------------------
# Shader compilation (GLSL -> SPIR-V via glslangValidator).
# Skipped when the Vulkan SDK tool isn't present (CI builds only compile+test
# the engine); the renderer reports a clear error if .spv files are missing.
# ---------------------------------------------------------------------------

find_program(GLSLANG_VALIDATOR glslangValidator)

set(VLK_SHADER_SOURCES triangle.vert triangle.frag post.vert post.frag mesh.vert mesh.frag ui.vert ui.frag)
set(VLK_SPV_OUTPUTS)

if(GLSLANG_VALIDATOR)
    message(STATUS "glslangValidator: ${GLSLANG_VALIDATOR}")
    foreach(SHADER ${VLK_SHADER_SOURCES})
        set(SRC "${CMAKE_SOURCE_DIR}/engine/assets/shaders/${SHADER}")
        set(OUT "${CMAKE_BINARY_DIR}/spv/shaders/${SHADER}.spv")
        add_custom_command(
            OUTPUT "${OUT}"
            COMMAND "${GLSLANG_VALIDATOR}" -V -o "${OUT}" "${SRC}"
            DEPENDS "${SRC}"
            COMMENT "Compiling shader ${SHADER}"
            VERBATIM
        )
        list(APPEND VLK_SPV_OUTPUTS "${OUT}")
    endforeach()
    add_custom_target(VlkShaders ALL DEPENDS ${VLK_SPV_OUTPUTS})
    add_dependencies(Sandbox VlkShaders)
else()
    message(STATUS "glslangValidator not found - shaders will NOT be compiled (install the Vulkan SDK to run the Sandbox)")
endif()

# ---------------------------------------------------------------------------
# Runtime assets (copied next to the executable)
# ---------------------------------------------------------------------------

set(VLK_ASSET_COPY_COMMANDS
    COMMAND ${CMAKE_COMMAND} -E copy_directory_if_different
        "${CMAKE_SOURCE_DIR}/engine/assets" "$<TARGET_FILE_DIR:Sandbox>/assets"
    COMMAND ${CMAKE_COMMAND} -E copy_directory_if_different
        "${CMAKE_SOURCE_DIR}/app/assets" "$<TARGET_FILE_DIR:Sandbox>/assets"
)
if(GLSLANG_VALIDATOR)
    # build/spv only exists when the shaders were compiled above.
    list(APPEND VLK_ASSET_COPY_COMMANDS
        COMMAND ${CMAKE_COMMAND} -E copy_directory_if_different
            "${CMAKE_BINARY_DIR}/spv" "$<TARGET_FILE_DIR:Sandbox>/assets"
    )
endif()
add_custom_command(TARGET Sandbox POST_BUILD
    ${VLK_ASSET_COPY_COMMANDS}
    COMMENT "Copying engine/app assets"
    VERBATIM
)
