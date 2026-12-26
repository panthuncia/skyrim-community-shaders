include_guard(GLOBAL)
# The interface that CS's executor has (src/RenderGraph/Async/Executor.h): OMS's PoolScheduler over SSETaskSchedulingFramework's API. It
# needs neither the game's PCH nor a provider, so code that only names the executor's classes builds with it alone, in tests too.
include(
    ${CMAKE_CURRENT_LIST_DIR}/../extern/ORGModuleServices/cmake/AsyncScheduler.cmake
)
include(
    ${CMAKE_CURRENT_LIST_DIR}/../extern/SSETaskSchedulingFramework/cmake/TSFInterface.cmake
)
add_library(FrameExecutor INTERFACE)
target_include_directories(
    FrameExecutor
    INTERFACE ${CMAKE_CURRENT_LIST_DIR}/../src
)
target_link_libraries(
    FrameExecutor
    INTERFACE ORGModuleServices::AsyncScheduler tsf::interface
)
