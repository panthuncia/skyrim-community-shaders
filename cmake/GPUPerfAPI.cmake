# GPUPerfAPI's headers (AMD, MIT licence), downloaded from the release tag and pinned by hash. A file that is already in the
# build folder is used again, so only the first configure needs the network. CS_GPA_INCLUDE_DIR names a local copy (the folder
# that holds gpu_performance_api/) for builds without network access.
set(_gpa_version 4.4.1.3)
set(_gpa_url "https://raw.githubusercontent.com/GPUOpen-Tools/gpu_performance_api/v${_gpa_version}/include/gpu_performance_api")
set(_gpa_headers
    gpu_perf_api.h=000b6871100ad4861606f19ddc49bc9743e7556ed82be413cdebfa320c4bd68a
    gpu_perf_api_counters.h=58694100cfa96f74c09b8eb2e2ec361bf932ab0e02e1abc3a686686729c9dc1e
    gpu_perf_api_function_types.h=a769d82f2689ea5ce6d5594ca8a479f287480df40bbd6713cca72c26778af589
    gpu_perf_api_functions.h=a45b2694fc872111fe562287f3b8a3ff45d1d7f8093d2c8f04dd70ed6dd01682
    gpu_perf_api_interface_loader.h=10d5cf58d08b92aa772e8254b8c5de6c26720336959933cc90a6845a7352aa27
    gpu_perf_api_stub.h=021cb00e7b0aa2290d48413f0ace67afb513b0aca9ef5a072bc09a3fbde3a407
    gpu_perf_api_types.h=67137a76e04f2cf754a1af170b7597b58163afbd374c2b9689c9a7f0bb53345b
    gpu_perf_api_vk.h=2f4d02d79ed44ed751d38dc4b44ad102741b5b83519fe7fa8bf2b3e2b39c9947
)
set(CS_GPA_INCLUDE_DIR "" CACHE PATH "A local copy of GPUPerfAPI ${_gpa_version}'s include folder (else its headers are downloaded)")
set(GPA_INCLUDE_DIR "${CS_GPA_INCLUDE_DIR}")
if(NOT GPA_INCLUDE_DIR)
    set(GPA_INCLUDE_DIR "${CMAKE_BINARY_DIR}/_deps/gpuperfapi-${_gpa_version}/include")
    foreach(_gpa_entry IN LISTS _gpa_headers)
        string(REPLACE "=" ";" _gpa_entry "${_gpa_entry}")
        list(GET _gpa_entry 0 _gpa_name)
        list(GET _gpa_entry 1 _gpa_sha256)
        set(_gpa_file "${GPA_INCLUDE_DIR}/gpu_performance_api/${_gpa_name}")
        set(_gpa_actual "")
        if(EXISTS "${_gpa_file}")
            file(SHA256 "${_gpa_file}" _gpa_actual)
        endif()
        if(NOT _gpa_actual STREQUAL _gpa_sha256)
            file(DOWNLOAD "${_gpa_url}/${_gpa_name}" "${_gpa_file}" STATUS _gpa_status)
            list(GET _gpa_status 0 _gpa_code)
            if(_gpa_code EQUAL 0)
                file(SHA256 "${_gpa_file}" _gpa_actual)
            endif()
            if(NOT _gpa_code EQUAL 0 OR NOT _gpa_actual STREQUAL _gpa_sha256)
                file(REMOVE "${_gpa_file}")
                message(FATAL_ERROR "Could not download GPUPerfAPI ${_gpa_version}'s ${_gpa_name} (${_gpa_status}). "
                                    "Set CS_GPA_INCLUDE_DIR to a local copy of its include folder.")
            endif()
        endif()
    endforeach()
endif()
