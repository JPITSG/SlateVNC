find_program(SLATE_NODE NAMES node REQUIRED)
find_program(SLATE_NPM NAMES npm.cmd npm REQUIRED)
set(viewer "${CMAKE_CURRENT_BINARY_DIR}/viewer")
file(MAKE_DIRECTORY "${viewer}")
foreach(file package.json package-lock.json build.mjs index.html viewer.css viewer.js monitors.js)
  configure_file("web/${file}" "${viewer}/${file}" COPYONLY)
endforeach()
add_custom_command(OUTPUT "${viewer}/installed"
  COMMAND "${SLATE_NPM}" ci --ignore-scripts --include=dev --include=optional --no-audit --no-fund
  COMMAND "${CMAKE_COMMAND}" -E touch installed
  WORKING_DIRECTORY "${viewer}" DEPENDS web/package.json web/package-lock.json VERBATIM)
add_custom_command(OUTPUT "${viewer}/assets.cpp"
  COMMAND "${SLATE_NODE}" build.mjs "${PROJECT_VERSION}"
  WORKING_DIRECTORY "${viewer}"
  DEPENDS "${viewer}/installed" web/build.mjs web/index.html web/viewer.css web/viewer.js web/monitors.js VERSION
  VERBATIM)
target_sources(rfb PRIVATE src/web.cpp "${viewer}/assets.cpp")
