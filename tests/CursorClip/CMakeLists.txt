# When the input thread confines the cursor. It builds without the game and never touches the real cursor.
cmake_minimum_required(VERSION 3.21)
project(CursorClipTests LANGUAGES CXX)
enable_testing()
add_executable(CursorClipTests CursorClipTests.cpp)
target_compile_features(CursorClipTests PRIVATE cxx_std_23)
target_compile_definitions(
    CursorClipTests
    PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE
)
target_include_directories(CursorClipTests PRIVATE ../../src)
target_link_libraries(CursorClipTests PRIVATE user32)
add_test(NAME CursorClipTests COMMAND CursorClipTests)
