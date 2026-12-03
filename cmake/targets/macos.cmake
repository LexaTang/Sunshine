# macos specific target definitions

if (SUNSHINE_BUILD_HOMEBREW)
    target_link_options(sunshine PRIVATE LINKER:-sectcreate,__TEXT,__info_plist,${APPLE_PLIST_FILE})
else()
    # .app build
    set_target_properties(sunshine PROPERTIES
            OUTPUT_NAME "${CMAKE_PROJECT_NAME}"
            MACOSX_BUNDLE_BUNDLE_NAME "${CMAKE_PROJECT_NAME}"
            MACOSX_BUNDLE_GUI_IDENTIFIER "${PROJECT_FQDN}"
            MACOSX_BUNDLE_INFO_PLIST "${APPLE_PLIST_FILE}"
            MACOSX_BUNDLE_ICON_FILE "sunshine.icns"
            MACOSX_BUNDLE_SHORT_VERSION_STRING "${PROJECT_VERSION}"
            MACOSX_BUNDLE_BUNDLE_VERSION "${PROJECT_VERSION}")

    add_executable(sunshine-touch-helper MACOSX_BUNDLE
            "${PROJECT_SOURCE_DIR}/src/platform/macos/touch_helper.mm")
    set_target_properties(sunshine-touch-helper PROPERTIES
            MACOSX_BUNDLE_INFO_PLIST "${PROJECT_SOURCE_DIR}/src_assets/macos/build/TouchInfo.plist.in"
            MACOSX_BUNDLE_GUI_IDENTIFIER "${PROJECT_FQDN}.touch"
            MACOSX_BUNDLE_SHORT_VERSION_STRING "${PROJECT_VERSION}"
            MACOSX_BUNDLE_BUNDLE_VERSION "${PROJECT_VERSION}"
            OBJCXX_STANDARD 23
            OBJCXX_STANDARD_REQUIRED ON)
    target_compile_definitions(sunshine-touch-helper PRIVATE SUNSHINE_TOUCH_HOST_ID="${PROJECT_FQDN}")
    target_compile_options(sunshine-touch-helper PRIVATE -fobjc-arc -Wall -Wextra)
    if(BUILD_WERROR)
        target_compile_options(sunshine-touch-helper PRIVATE -Werror)
    endif()
    target_link_libraries(sunshine-touch-helper PRIVATE
            ${APP_SERVICES_LIBRARY} ${FOUNDATION_LIBRARY} ${IOKIT_LIBRARY} ${SECURITY_LIBRARY})
    add_dependencies(sunshine sunshine-touch-helper)

    add_custom_target(sunshine-touch-bundle ALL
            COMMENT "Copying the touch helper to the Sunshine bundle"
            COMMAND "${CMAKE_COMMAND}" -E make_directory "$<TARGET_BUNDLE_CONTENT_DIR:sunshine>/Helpers"
            COMMAND "${CMAKE_COMMAND}" -E copy_directory "$<TARGET_BUNDLE_DIR:sunshine-touch-helper>"
                    "$<TARGET_BUNDLE_CONTENT_DIR:sunshine>/Helpers/SunshineTouch.app"
            DEPENDS sunshine sunshine-touch-helper
            VERBATIM)

    # Populate bundle resources in the build tree for local runs.
    set(_bundle_resources_dir "$<TARGET_FILE_DIR:sunshine>/../Resources")
    add_custom_command(TARGET sunshine POST_BUILD
            COMMENT "Copying bundle resources to build tree"
            COMMAND "${CMAKE_COMMAND}" -E make_directory "${_bundle_resources_dir}"
            COMMAND "${CMAKE_COMMAND}" -E copy_directory "${CMAKE_BINARY_DIR}/assets" "${_bundle_resources_dir}/assets"
            COMMAND "${CMAKE_COMMAND}" -E copy_if_different
                    "${PROJECT_SOURCE_DIR}/src_assets/macos/build/sunshine.icns"
                    "${_bundle_resources_dir}/sunshine.icns"
            VERBATIM)
endif()

# Tell linker to dynamically load these symbols at runtime, in case they're unavailable:
target_link_options(sunshine PRIVATE -Wl,-U,_CGPreflightScreenCaptureAccess -Wl,-U,_CGRequestScreenCaptureAccess)
