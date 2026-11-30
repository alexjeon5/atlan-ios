# SPDX-License-Identifier: GPL-2.0-or-later
enable_language(OBJCXX)
set(CMAKE_OBJCXX_STANDARD 20)
set(CMAKE_OBJCXX_STANDARD_REQUIRED ON)
set(CMAKE_OBJCXX_EXTENSIONS OFF)
# The launcher screens are the Atlan app's own UI (adapter side, docs/engine-adapter.md).
set(ATLAN_LAUNCHER_SOURCES
  ../../adapters/atlan/ios/launcher_kit.mm
  ../../adapters/atlan/ios/launcher_settings.mm
  ../../adapters/atlan/ios/launcher_style.mm
  ../../adapters/atlan/ios/launcher_verified.mm
  ../../adapters/atlan/ios/launcher_view_controller.mm)
# The design's fonts (OFL-1.1, adapters/atlan/ios/fonts/README.md), copied into the app and listed in UIAppFonts.
set(ATLAN_LAUNCHER_FONTS
  ../../adapters/atlan/ios/fonts/Barlow-Regular.ttf
  ../../adapters/atlan/ios/fonts/Barlow-Medium.ttf
  ../../adapters/atlan/ios/fonts/Barlow-SemiBold.ttf
  ../../adapters/atlan/ios/fonts/NotoSansKR-Hangul.ttf)
# A build that carries the user's own files (a local Mac or a private repository's CI; never a public artifact):
# -DATLAN_IOS_APP_FILES=FOLDER copies FOLDER's native.sig and input.cfg into the app, which uses them in place of
# the ones in Documents, and its icon PNGs (the names tools/inject_app_icon.py lists) with the Info.plist keys for them.
set(ATLAN_IOS_APP_FILES "" CACHE PATH "Folder with native.sig, input.cfg and icon PNGs to build into the app")
set(ATLAN_APP_FILES)
set(ATLAN_IOS_ICON_PLIST "")
if(ATLAN_IOS_APP_FILES)
  foreach(name native.sig input.cfg)
    if(EXISTS "${ATLAN_IOS_APP_FILES}/${name}")
      list(APPEND ATLAN_APP_FILES "${ATLAN_IOS_APP_FILES}/${name}")
    endif()
  endforeach()
  set(icons AppIcon60x60@2x.png AppIcon60x60@3x.png AppIcon76x76~ipad.png AppIcon76x76@2x~ipad.png AppIcon83.5x83.5@2x~ipad.png)
  set(have_icons TRUE)
  foreach(name ${icons})
    if(NOT EXISTS "${ATLAN_IOS_APP_FILES}/${name}")
      set(have_icons FALSE)
    endif()
  endforeach()
  if(have_icons)
    set(ATLAN_APP_ICONS)
    foreach(name ${icons})
      list(APPEND ATLAN_APP_ICONS "${ATLAN_IOS_APP_FILES}/${name}")
    endforeach()
    set(ATLAN_IOS_ICON_PLIST "  <key>CFBundleIcons</key><dict><key>CFBundlePrimaryIcon</key><dict><key>CFBundleIconFiles</key><array><string>AppIcon60x60</string></array><key>UIPrerenderedIcon</key><false/></dict></dict>
  <key>CFBundleIcons~ipad</key><dict><key>CFBundlePrimaryIcon</key><dict><key>CFBundleIconFiles</key><array><string>AppIcon60x60</string><string>AppIcon76x76</string><string>AppIcon83.5x83.5</string></array><key>UIPrerenderedIcon</key><false/></dict></dict>
")
  endif()
  message(STATUS "iOS app files built in: ${ATLAN_APP_FILES} ${ATLAN_APP_ICONS}")
endif()
add_executable(AtlanRuntime MACOSX_BUNDLE main.mm ${ATLAN_LAUNCHER_SOURCES} ${ATLAN_LAUNCHER_FONTS} ${ATLAN_APP_FILES} ../apple/metal_gl_backend.mm ../apple/apple_network.mm)
target_include_directories(AtlanRuntime PRIVATE ../apple)
target_link_libraries(AtlanRuntime PRIVATE atlan_adapter atlan_apple_audio "-framework UIKit" "-framework CoreGraphics" "-framework CoreText" "-framework Metal" "-framework QuartzCore" "-framework Foundation" "-framework UniformTypeIdentifiers" "-framework CoreLocation" "-framework Network")
target_compile_options(AtlanRuntime PRIVATE -fobjc-arc -Wall -Wextra -Werror)
set_target_properties(AtlanRuntime PROPERTIES
  MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_SOURCE_DIR}/Info.plist.in"
  MACOSX_BUNDLE_GUI_IDENTIFIER "com.hanggok.atlan"
  MACOSX_BUNDLE_BUNDLE_NAME "Atlan"
  MACOSX_BUNDLE_BUNDLE_VERSION "1"
  MACOSX_BUNDLE_SHORT_VERSION_STRING "${PROJECT_VERSION}"
  XCODE_ATTRIBUTE_TARGETED_DEVICE_FAMILY "1,2"
  RESOURCE "${ATLAN_LAUNCHER_FONTS};${ATLAN_APP_FILES}")
if(ATLAN_APP_ICONS)
  # Copied as they are: as resources Xcode would merge the @2x and @3x PNGs into one TIFF, which is no iOS icon.
  add_custom_command(TARGET AtlanRuntime POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy ${ATLAN_APP_ICONS} $<TARGET_BUNDLE_DIR:AtlanRuntime>)
endif()
