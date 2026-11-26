# ---------------------------------------------------------------------------
# Valkron engine unit tests (GoogleTest)
# ---------------------------------------------------------------------------

set(GTEST_DIR "${CMAKE_SOURCE_DIR}/engine/vendor/googletest")

set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
add_subdirectory("${GTEST_DIR}" gtest)

add_executable(ValkronTests
    SerializeTests.cpp
    EventBusTests.cpp
    FileSystemTests.cpp
    CoreTests.cpp
    TransformNodeTests.cpp
    SceneManagerTests.cpp
    PhysicsTests.cpp
    SignalTests.cpp
    UITests.cpp
    AudioTests.cpp
    LuaTests.cpp
    UITextTests.cpp
    Ed1Tests.cpp
    Ed2Tests.cpp
    Ed3Tests.cpp
    Ed4Tests.cpp
    Ed5Tests.cpp
    Ed6Tests.cpp
    Ed8Tests.cpp
    Ed9Tests.cpp
    UI1Tests.cpp
    UI2Tests.cpp
    UI3Tests.cpp
    UI4Tests.cpp
    UI5Tests.cpp
)
target_compile_features(ValkronTests PRIVATE cxx_std_23)
target_link_libraries(ValkronTests PRIVATE Valkron::Valkron gtest_main)

include(GoogleTest)
gtest_discover_tests(ValkronTests)
