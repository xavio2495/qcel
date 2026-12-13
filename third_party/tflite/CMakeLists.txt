# Wrapper that builds TFLite (pinned, from third_party/fetch.sh tflite) and the qcel delegate, its host test and its guest check
# against TFLite's own targets. Used by third_party/build-tflite.sh.
cmake_minimum_required(VERSION 3.16)
project(qcel_tflite C CXX)

set(QCEL_ROOT "${CMAKE_CURRENT_LIST_DIR}/../.." CACHE PATH "repository root")
set(TENSORFLOW_SOURCE_DIR "" CACHE PATH "pinned TensorFlow source tree")
if(NOT TENSORFLOW_SOURCE_DIR)
  message(FATAL_ERROR "set TENSORFLOW_SOURCE_DIR (third_party/fetch.sh tflite prints it)")
endif()

# QNX: strict -std= hides POSIX names the dependencies use (realpath, stat), QNX has no <endian.h> (a shim stands in; x86_64 is
# little-endian), and farmhash must be told the byte order.
if(CMAKE_SYSTEM_NAME STREQUAL "QNX")
  add_compile_definitions(_QNX_SOURCE)
  include_directories(SYSTEM "${QCEL_ROOT}/third_party/shim")
  add_link_options(-lang-c++) # qcc links the C++ runtime only when told the program is C++
endif()
add_compile_definitions(FARMHASH_LITTLE_ENDIAN=1)

set(TFLITE_ENABLE_XNNPACK OFF CACHE BOOL "" FORCE)
set(TFLITE_ENABLE_NNAPI OFF CACHE BOOL "" FORCE)
set(TFLITE_ENABLE_GPU OFF CACHE BOOL "" FORCE)
set(TFLITE_KERNEL_TEST OFF CACHE BOOL "" FORCE)
set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
add_subdirectory("${TENSORFLOW_SOURCE_DIR}/tensorflow/lite" "${CMAKE_BINARY_DIR}/tflite")

add_library(qcel_tflite STATIC
  "${QCEL_ROOT}/lib/tflite/qcel_tflite.cc"
  "${TENSORFLOW_SOURCE_DIR}/tensorflow/lite/delegates/utils/simple_delegate.cc")
target_link_libraries(qcel_tflite PUBLIC tensorflow-lite)

if(NOT CMAKE_SYSTEM_NAME STREQUAL "QNX")
  add_executable(test_tflite "${QCEL_ROOT}/tests/host/test_tflite.cc")
  target_link_libraries(test_tflite PRIVATE qcel_tflite)
else()
  # libqcel is C; the guest check links it as an object
  add_library(qcel_client STATIC "${QCEL_ROOT}/lib/libqcel.c" "${QCEL_ROOT}/lib/qcel_gemm_qnx.cpp")
  add_executable(n1_tflite "${QCEL_ROOT}/tests/target/n1_tflite.cc" "${QCEL_ROOT}/lib/tflite/cpuinfo_qnx.c")
  target_link_libraries(n1_tflite PRIVATE cpuinfo)
  target_link_libraries(n1_tflite PRIVATE qcel_tflite qcel_client socket)
endif()
