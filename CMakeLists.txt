# test_Clipforge: the eight Clipforge test suites.
# The program lives in a SIBLING repository (src_Clipforge); the documentation in another sibling
# (doc_Clipforge). Nothing is nested; override the paths with the cache variables.
#
#   git -C ../src_Clipforge submodule update --init        (src_VkCanvasLbLaw, --recursive for its src_VulkanFontEngine; GUI only)
#   cmake -S test_Clipforge -B build -G Ninja && cmake --build build && ctest --test-dir build
#   (add -DCLIPFORGE_RECORDER_DIR=/path/to/src_AudioRecorder to also build the built-in engine and the GUI)
cmake_minimum_required(VERSION 3.22)
project(clipforge_tests LANGUAGES C CXX)

set(CF_SRC_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../src_Clipforge" CACHE PATH
    "Path of the Clipforge repository (src_Clipforge)")
set(CF_DOC_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../doc_Clipforge" CACHE PATH
    "Path of the Clipforge documentation repository (doc_Clipforge)")
get_filename_component(CF_SRC_DIR "${CF_SRC_DIR}" ABSOLUTE BASE_DIR "${CMAKE_BINARY_DIR}")
get_filename_component(CF_DOC_DIR "${CF_DOC_DIR}" ABSOLUTE BASE_DIR "${CMAKE_BINARY_DIR}")
if(NOT EXISTS "${CF_SRC_DIR}/CMakeLists.txt" OR NOT EXISTS "${CF_SRC_DIR}/core")
  message(FATAL_ERROR
    "test_Clipforge: the program (src_Clipforge) was not found at '${CF_SRC_DIR}'.\n"
    "Clone/place src_Clipforge next to test_Clipforge, or pass -DCF_SRC_DIR=/path/to/src_Clipforge.")
endif()
if(NOT EXISTS "${CF_DOC_DIR}/manual")
  message(WARNING "test_Clipforge: doc_Clipforge not found at '${CF_DOC_DIR}' (the tests do not need it).")
endif()

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Debug CACHE STRING "Build type" FORCE)
endif()

# The program is built as a subproject: cf_core, cf_engine, cf_app, cf_analyze, clipforge-stub-engine,
# clipforge and (with the recorder + framework present) clipforge-gui. It sets CMAKE_CXX_STANDARD 17.
add_subdirectory("${CF_SRC_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/program")

# Developer tools (moved out of src_Clipforge): the command line, the stub engine and the analyzer.
add_executable(cf_analyze tools/cf_analyze.cc)
target_link_libraries(cf_analyze PRIVATE cf_core)

add_executable(clipforge_stub_engine tools/stub_engine.cc)
target_link_libraries(clipforge_stub_engine PRIVATE cf_engine)
set_target_properties(clipforge_stub_engine PROPERTIES OUTPUT_NAME clipforge-stub-engine)

add_executable(clipforge tools/clipforge_cli.cc)
target_link_libraries(clipforge PRIVATE cf_engine)
if(NOT CF_INSTALL_DATA_DIR)
    set(CF_INSTALL_DATA_DIR "${CF_SRC_DIR}")
endif()
target_compile_definitions(clipforge PRIVATE CF_DATA_DIR="${CF_INSTALL_DATA_DIR}")
install(TARGETS clipforge clipforge_stub_engine cf_analyze RUNTIME DESTINATION bin)
set(TESTS_DIR "${CMAKE_CURRENT_SOURCE_DIR}/tests")
set(CF_DATA "${CF_SRC_DIR}")   # profiles/ and templates/ ship with src_Clipforge

enable_testing()

add_executable(core_test ${TESTS_DIR}/core_test.cc)
target_link_libraries(core_test PRIVATE cf_core)
add_test(NAME core_test COMMAND core_test)
add_test(NAME ffmpeg_crosscheck COMMAND ${TESTS_DIR}/ffmpeg_crosscheck.sh $<TARGET_FILE:cf_analyze> ${CMAKE_BINARY_DIR}/xcheck)

add_executable(template_test ${TESTS_DIR}/template_test.cc)
target_link_libraries(template_test PRIVATE cf_core)
target_compile_definitions(template_test PRIVATE CF_DATA_DIR="${CF_DATA}" CF_TEST_TMP="${CMAKE_BINARY_DIR}/test_tmp")
add_test(NAME template_test COMMAND template_test)

add_executable(engine_test ${TESTS_DIR}/engine_test.cc)
target_link_libraries(engine_test PRIVATE cf_engine)
add_dependencies(engine_test clipforge_stub_engine)
target_compile_definitions(engine_test PRIVATE CF_DATA_DIR="${CF_DATA}" CF_TEST_TMP="${CMAKE_BINARY_DIR}/test_tmp"
    CF_STUB_ENGINE="$<TARGET_FILE:clipforge_stub_engine>")
add_test(NAME engine_test COMMAND engine_test)

add_executable(cf_align_test ${TESTS_DIR}/align_test.cc)
target_link_libraries(cf_align_test PRIVATE cf_engine)
add_dependencies(cf_align_test clipforge_stub_engine)
target_compile_definitions(cf_align_test PRIVATE CF_DATA_DIR="${CF_DATA}" CF_TEST_TMP="${CMAKE_BINARY_DIR}/test_tmp"
    CF_STUB_ENGINE="$<TARGET_FILE:clipforge_stub_engine>")
add_test(NAME cf_align_test COMMAND cf_align_test)

add_executable(watch_test ${TESTS_DIR}/watch_test.cc)
target_link_libraries(watch_test PRIVATE cf_engine)
target_compile_definitions(watch_test PRIVATE CF_DATA_DIR="${CF_DATA}" CF_TEST_TMP="${CMAKE_BINARY_DIR}/test_tmp")
add_test(NAME watch_test COMMAND watch_test)

add_executable(manifest_test ${TESTS_DIR}/manifest_test.cc)
target_link_libraries(manifest_test PRIVATE cf_engine)
add_dependencies(manifest_test clipforge_stub_engine)
target_compile_definitions(manifest_test PRIVATE CF_DATA_DIR="${CF_DATA}" CF_TEST_TMP="${CMAKE_BINARY_DIR}/test_tmp"
    CF_STUB_ENGINE="$<TARGET_FILE:clipforge_stub_engine>")
add_test(NAME manifest_test COMMAND manifest_test)

add_executable(model_test ${TESTS_DIR}/model_test.cc)
target_link_libraries(model_test PRIVATE cf_app)
add_dependencies(model_test clipforge_stub_engine)
target_compile_definitions(model_test PRIVATE CF_DATA_DIR="${CF_DATA}" CF_TEST_TMP="${CMAKE_BINARY_DIR}/test_tmp"
    CF_STUB_ENGINE="$<TARGET_FILE:clipforge_stub_engine>")
add_test(NAME model_test COMMAND model_test)
