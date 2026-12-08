ADD_EXECUTABLE(mcmap cli.cpp parse.cpp)
TARGET_LINK_LIBRARIES(mcmap mcmap_core)

IF (NOT DEBUG_BUILD)
    IF (APPLE)
        # Apple's linker ignores -s; strip the binary after linking instead
        ADD_CUSTOM_COMMAND(TARGET mcmap POST_BUILD
            COMMAND strip $<TARGET_FILE:mcmap>)
    ELSE()
        SET_TARGET_PROPERTIES(mcmap PROPERTIES LINK_FLAGS -s)
    ENDIF()
ENDIF()
