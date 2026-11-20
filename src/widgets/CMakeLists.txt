IF(Qt6_FOUND)
    SET(CMAKE_AUTOMOC ON)

    # Widgets for the graphical programs to embed
    ADD_LIBRARY(mcmap_widgets STATIC
        topdownview.cpp
        topdownview.h)

    TARGET_LINK_LIBRARIES(mcmap_widgets
        PUBLIC
        Qt6::Widgets
        mcmap_core)
ENDIF()
