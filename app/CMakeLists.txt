# ---------------------------------------------------------------------------
# Valkron Sandbox — sample application
# ---------------------------------------------------------------------------

add_executable(Sandbox src/main.cpp)
target_compile_features(Sandbox PRIVATE cxx_std_23)
target_link_libraries(Sandbox PRIVATE Valkron::Valkron)

# ---------------------------------------------------------------------------
# Shader compilation (GLSL -> SPIR-V via glslangValidator)
# ---------------------------------------------------------------------------

find_program(GLSLANG_VALIDATOR glslangValidator REQUIRED)
message(STATUS "glslangValidator: ${GLSLANG_VALIDATOR}")

set(VLK_SHADER_SOURCES triangle.vert triangle.frag)
set(VLK_SPV_OUTPUTS)

foreach(SHADER ${VLK_SHADER_SOURCES})
    set(SRC "${CMAKE_SOURCE_DIR}/engine/assets/shaders/${SHADER}")
    get_filename_component(NAME "${SHADER}" NAME_WLE)
    set(OUT "${CMAKE_BINARY_DIR}/spv/shaders/${NAME}.spv")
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

# ---------------------------------------------------------------------------
# Runtime assets (copied next to the executable)
# ---------------------------------------------------------------------------

add_custom_command(TARGET Sandbox POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory_if_different
        "${CMAKE_SOURCE_DIR}/engine/assets" "$<TARGET_FILE_DIR:Sandbox>/assets"
    COMMAND ${CMAKE_COMMAND} -E copy_directory_if_different
        "${CMAKE_SOURCE_DIR}/app/assets" "$<TARGET_FILE_DIR:Sandbox>/assets"
    COMMAND ${CMAKE_COMMAND} -E copy_directory_if_different
        "${CMAKE_BINARY_DIR}/spv" "$<TARGET_FILE_DIR:Sandbox>/assets"
    COMMENT "Copying engine/app assets"
    VERBATIM
)
