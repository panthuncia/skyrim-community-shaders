cmake_minimum_required(VERSION 3.21)
project(DclfCpuTests LANGUAGES CXX)
enable_testing()
# The tests assert in every configuration.
foreach(
    flags
    CMAKE_CXX_FLAGS_RELEASE
    CMAKE_CXX_FLAGS_RELWITHDEBINFO
    CMAKE_CXX_FLAGS_MINSIZEREL
)
    string(REGEX REPLACE "[/-]DNDEBUG" "" ${flags} "${${flags}}")
endforeach()
# From a build's vcpkg tree: configure with
# -DCMAKE_PREFIX_PATH=<build>/vcpkg_installed/x64-windows-static-md-release.
find_package(unordered_dense CONFIG REQUIRED)
find_package(fmt CONFIG REQUIRED)
function(dclf_test name source)
    add_executable(${name} ${source})
    target_compile_features(${name} PRIVATE cxx_std_20)
    target_include_directories(
        ${name}
        PRIVATE
            ../../src
            ../../extern/ORGModuleServices/include
            ../../extern/OpenRenderGraph/include
    )
    target_link_libraries(${name} PRIVATE unordered_dense::unordered_dense)
    add_test(NAME ${name} COMMAND ${name})
endfunction()
# The scheduler's tests are OMS's (extern/ORGModuleServices/tests/Async/TbbSchedulerTests.cpp) and SSETaskSchedulingFramework's.
# What a water draw comes to in each frame, against GetRenderPasses.
dclf_test(DclfWaterPassesTests WaterPassesTests.cpp)
# What the log says about a call that is refused in every frame.
dclf_test(RefusalLogTests RefusalLogTests.cpp)
# The claimed water a wading mask gets stamps from.
dclf_test(DclfWadingStampsTests WadingStampsTests.cpp)
dclf_test(DclfPortalProgramModelTests PortalProgramModelTests.cpp)
dclf_test(DclfPortalBytecodeTests PortalBytecodeTests.cpp)
dclf_test(DclfStreamingPolicyTests StreamingPolicyTests.cpp)
dclf_test(DclfCppExceptionTests CppExceptionTests.cpp)
# A skin's one index list, against the engine's rule for each of its partitions.
dclf_test(DclfSkinIndicesTests SkinIndicesTests.cpp)
# A graph program's own defines and the common ones, at each of its builds.
dclf_test(DclfCommonDefinesTests CommonDefinesTests.cpp)
dclf_test(DclfOwnerValuesTests OwnerValuesTests.cpp)
# A setting read on one thread while another adopts a new value.
dclf_test(AdoptedSettingCellTests AdoptedSettingCellTests.cpp)
# The scene tree: every order of a small engine's messages, against the engine and against the plain scene that checks it in the game.
dclf_test(DclfSceneTreeTests SceneTreeTests.cpp)
# The write hooks' values: every order of a small engine's threads.
dclf_test(DclfSceneWritesTests SceneWritesTests.cpp)
# The object records with the repeats left out, against every one of them sent.
dclf_test(DclfObjectRecordsTests ObjectRecordsTests.cpp)
# What the write hooks share without a lock.
dclf_test(DclfHookStateTests HookStateTests.cpp)
dclf_test(DclfSceneStepsTests SceneStepsTests.cpp)
dclf_test(DclfLeasedPlaceTests LeasedPlaceTests.cpp)
dclf_test(DclfMovedBuffersTests MovedBuffersTests.cpp)
# When the largest tables grow and shrink.
dclf_test(DclfTableSizesTests TableSizesTests.cpp)
dclf_test(DclfSharedCountTests SharedCountTests.cpp)
dclf_test(DclfLoadedCaptureTests LoadedCaptureTests.cpp)
dclf_test(DclfHiddenSweepTests HiddenSweepTests.cpp)
dclf_test(DclfMapHideTests MapHideTests.cpp)
# The geometries compared after another plugin released a mesh.
dclf_test(DclfMeshHoldersTests MeshHoldersTests.cpp)
dclf_test(DclfArmedRegionsTests ArmedRegionsTests.cpp)
# The names of who keeps an old scene version.
dclf_test(VersionHoldsTests VersionHoldsTests.cpp)
dclf_test(LightAttachGateTests LightAttachGateTests.cpp)
# The events of a snapshot nobody adopted, and the mailbox whose values hold changes.
dclf_test(SnapshotEventsTests SnapshotEventsTests.cpp)
dclf_test(LatestSlotTests LatestSlotTests.cpp)
# A purged cell's block, freed once no loader task can hold it.
dclf_test(DeferredFreesTests DeferredFreesTests.cpp)
# The kept texture transforms, against a read of every entry.
dclf_test(DclfTexcoordFollowTests TexcoordFollowTests.cpp)
dclf_test(DclfPushStackTests PushStackTests.cpp)
# A plugin that goes on storing into the materials it gave.
dclf_test(DclfFollowedWritesTests FollowedWritesTests.cpp)
dclf_test(DclfIndexContentsTests IndexContentsTests.cpp)
# The two source rewrites of the pulled builds: what they make, and what they refuse.
dclf_test(DclfSourceRewriteTests SourceRewriteTests.cpp)
target_sources(
    DclfSourceRewriteTests
    PRIVATE
        ../../src/SceneRenderer/Gpu/Pipelines/FrameSource.cpp
        ../../src/SceneRenderer/Gpu/Pipelines/PulledSource.cpp
)
# When a stage's build key asks for a build.
dclf_test(BuildKeyTests BuildKeyTests.cpp)
# The three slots a writer and a reader hand over without waiting.
dclf_test(TripleSlotsTests TripleSlotsTests.cpp)
dclf_test(DclfChangeOrderTests ChangeOrderTests.cpp)
# The distance fade of decals.
dclf_test(DclfLodFadeTests LodFadeTests.cpp)
dclf_test(DclfLodEndsTests LodEndsTests.cpp)
# The fade update's port against the shader's own text, built as C++: its inout and out parameters become references, and its includes go.
set(_fade_shader "")
foreach(
    _file
    "package/Shaders/SceneRenderer/FadeRows.hlsli"
    "package/Shaders/SceneRenderer/FadeRoots.hlsli"
    "features/Drawcall Limit Fix/Shaders/DrawcallLimitFix/Features/Fades/FadeUpdate.hlsli"
)
    set(_path "${CMAKE_CURRENT_SOURCE_DIR}/../../${_file}")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_path}")
    file(READ "${_path}" _text)
    string(REGEX REPLACE "#include[^\n]*" "" _text "${_text}")
    string(
        REGEX REPLACE
        "([(,] ?)(inout|out) ([A-Za-z0-9_]+) "
        "\\1\\3& "
        _text
        "${_text}"
    )
    string(APPEND _fade_shader "${_text}\n")
endforeach()
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/shaders/FadeUpdateShader.h" "${_fade_shader}")
dclf_test(DclfFadeUpdateTests FadeUpdateTests.cpp)
target_sources(
    DclfFadeUpdateTests
    PRIVATE
        ../../src/Features/DrawcallLimitFix/Features/Fades/FadeUpdate.cpp
)
target_include_directories(
    DclfFadeUpdateTests
    PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/shaders"
)
# The lights a full point light table keeps.
dclf_test(DclfNearestLightsTests NearestLightsTests.cpp)
dclf_test(CameraAnglesTests CameraAnglesTests.cpp)
# When a late recording starts: arrivals against a frame that is let go.
dclf_test(DclfRecordLatchTests RecordLatchTests.cpp)
# Which of an epoch's recordings a frame submits.
dclf_test(DclfRecordingIndexTests RecordingIndexTests.cpp)
# What late look turns the drawn camera by.
dclf_test(LookMathTests LookMathTests.cpp)
dclf_test(DueMenuTests DueMenuTests.cpp)
# The UI command stream's records: arguments and payloads come back as recorded.
dclf_test(UiCommandTests UiCommandTests.cpp)
# The image space steps' keys, and the order of the water displacement's passes.
dclf_test(StepVariantsTests StepVariantsTests.cpp)
dclf_test(DisplacementSlotsTests DisplacementSlotsTests.cpp)
dclf_test(HistoryResetTests HistoryResetTests.cpp)
dclf_test(SlotParityTests SlotParityTests.cpp)
# How the render thread is made to stand, with several threads that ask.
dclf_test(ParkGateTests ParkGateTests.cpp)
# A presentation clock fed with even, late, skipped and missing samples.
dclf_test(ClockSourceTests ClockSourceTests.cpp)
# The input thread's value, read while it is written.
dclf_test(SeqlockTests SeqlockTests.cpp)
dclf_test(UpscalerMemoryTests UpscalerMemoryTests.cpp)
# When the readers of the cloud occlusion may use it.
dclf_test(CloudCaptureWindowTests CloudCaptureWindowTests.cpp)
if(WIN32)
    # Which files an Effects11 preset may name.
    dclf_test(PresetPathTests PresetPathTests.cpp)
    # The scene mirror's source itself, over stand-ins for the engine's names.
    dclf_test(DclfSceneMirrorTests SceneMirrorTests.cpp)
    target_include_directories(DclfSceneMirrorTests BEFORE PRIVATE Stubs)
    target_compile_definitions(DclfSceneMirrorTests PRIVATE NOMINMAX)
    target_link_libraries(DclfSceneMirrorTests PRIVATE fmt::fmt-header-only)
    # The presentation blend's kernels, each instruction set the CPU has against the scalar reference. With "time" it times them too.
    include(../../cmake/BlendKernels.cmake)
    include(../../extern/ORGModuleServices/cmake/SphereCull.cmake)
    dclf_test(DclfBlendKernelTests BlendKernelTests.cpp)
    target_sources(
        DclfBlendKernelTests
        PRIVATE
            ${_cs_blend_kernels}/Reference.cpp
            ${_cs_blend_kernels}/KernelsSse.cpp
            ${_cs_blend_kernels}/KernelsAvx.cpp
            ${_cs_blend_kernels}/KernelsAvx512.cpp
    )
    target_link_libraries(
        DclfBlendKernelTests
        PRIVATE ORGModuleServices::SphereCull
    )
    # The CPU cull's wide kernels, each instruction set the CPU has against the scalar form.
    include(../../cmake/CullKernels.cmake)
    dclf_test(DclfCullKernelsTests CullKernelsTests.cpp)
    # The portal programs' forms on the CPU against each other: the reference, the walk of one bound and the batch at every kernel.
    dclf_test(DclfPortalProgramsCpuTests PortalProgramsCpuTests.cpp)
    target_sources(
        DclfPortalProgramsCpuTests
        PRIVATE
            ../../src/Features/DrawcallLimitFix/Features/Portals/PortalProgramsCpu.cpp
    )
    foreach(target DclfCullKernelsTests DclfPortalProgramsCpuTests)
        target_sources(
            ${target}
            PRIVATE
                ${_cs_cull_kernels}/CullAvx2.cpp
                ${_cs_cull_kernels}/CullAvx512.cpp
        )
        target_link_libraries(
            ${target}
            PRIVATE ORGModuleServices::SphereCull
        )
    endforeach()
endif()
