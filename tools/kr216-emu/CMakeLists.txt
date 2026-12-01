# The presenter is a front-end dependency: `kr216_present` wraps it for the emulator and for
# the host test that drives a headless session, while `kr216_core` stays free of a window
# backend. Without KR216_DISPLAY the library is not built and main.cpp compiles the
# display options out (see the KR216_HAS_PRESENTER definition below).
if(KR216_DISPLAY)
    add_library(kr216_present STATIC display_session.cpp)
    target_link_libraries(kr216_present PUBLIC krc::presenter)
    target_include_directories(kr216_present PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
endif()

add_executable(kr216_emu main.cpp)
target_link_libraries(kr216_emu PRIVATE kr216_core)
if(KR216_DISPLAY)
    target_link_libraries(kr216_emu PRIVATE kr216_present)
    target_compile_definitions(kr216_emu PRIVATE KR216_HAS_PRESENTER=1)
endif()
set_target_properties(kr216_emu PROPERTIES OUTPUT_NAME kr216)
