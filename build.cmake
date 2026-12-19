# Run with cmake -P build.cmake from any working directory.
cmake_minimum_required(VERSION 3.24)
set(root "${CMAKE_CURRENT_LIST_DIR}")
set(out "${root}/build/windows-x64")
if(CMAKE_HOST_WIN32)
  set(platform -A x64)
else()
  set(platform -G Ninja "-DCMAKE_TOOLCHAIN_FILE=${root}/cmake/mingw64.cmake")
endif()
execute_process(
  COMMAND "${CMAKE_COMMAND}" -S "${root}" -B "${out}" ${platform}
          -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF -DSLATE_UI_TEST=OFF
  COMMAND_ERROR_IS_FATAL ANY)
execute_process(
  COMMAND "${CMAKE_COMMAND}" --build "${out}" --config Release --target dist
  COMMAND_ERROR_IS_FATAL ANY)
