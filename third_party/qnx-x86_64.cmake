# CMake toolchain for the QNX 8.0 SDP (x86_64) with qcc. Used to build third-party libraries (ggml) from source.
set(CMAKE_SYSTEM_NAME QNX)
set(CMAKE_SYSTEM_PROCESSOR x86_64)
set(CMAKE_C_COMPILER qcc)
set(CMAKE_CXX_COMPILER qcc)
set(CMAKE_C_FLAGS_INIT "-Vgcc_ntox86_64")
set(CMAKE_CXX_FLAGS_INIT "-Vgcc_ntox86_64_gpp")
set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)
