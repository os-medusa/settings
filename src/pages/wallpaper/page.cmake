find_package(CutefishClients REQUIRED COMPONENTS appearance)
find_package(PkgConfig REQUIRED)
pkg_check_modules(SettingsWallpaper REQUIRED IMPORTED_TARGET icu-i18n icu-uc)
target_link_libraries(settings-core PUBLIC Cutefish::AppearanceClient PkgConfig::SettingsWallpaper)

# The small descriptor reader is installed by cutefish-core. Use the same
# validation and metadata in Settings and in the compositor.
find_path(MEDUSA_HEIC_INCLUDE_DIR medusa/wallpaper/heic_asset.h)
if(NOT MEDUSA_HEIC_INCLUDE_DIR)
    message(FATAL_ERROR "Install the cutefish-core HEIC headers or set MEDUSA_HEIC_INCLUDE_DIR.")
endif()
target_include_directories(settings-ui PUBLIC "${MEDUSA_HEIC_INCLUDE_DIR}")
set(MEDUSA_HEIC_IMPORTER "${CMAKE_INSTALL_FULL_BINDIR}/medusa-wallpaper-import-heic" CACHE FILEPATH "Native HEIC importer")
target_compile_definitions(settings-ui PRIVATE MEDUSA_HEIC_IMPORTER="${MEDUSA_HEIC_IMPORTER}")
