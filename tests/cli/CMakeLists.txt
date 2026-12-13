if(OUSIA_BUILD_CLI)
    add_test(NAME ousia_cli_smoke
        COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/smoke.sh" $<TARGET_FILE:ousia-cli>)
endif()
