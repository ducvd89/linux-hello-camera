# Fingerprint through fprintd on the system D-Bus (sd-bus from libsystemd).
pkg_check_modules(LIBSYSTEMD REQUIRED IMPORTED_TARGET libsystemd)

add_library(lhc_fingerprint STATIC fprintd.cc)
target_include_directories(lhc_fingerprint PUBLIC ${CMAKE_SOURCE_DIR})
target_link_libraries(lhc_fingerprint PUBLIC PkgConfig::LIBSYSTEMD spdlog::spdlog_header_only)
