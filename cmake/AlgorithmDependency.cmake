include_guard(GLOBAL)
include(FetchContent)
if(NOT TARGET Lidar::Algorithm)
    FetchContent_Declare(lidar_algorithm
        GIT_REPOSITORY https://github.com/Lateef-ZHOU/Algorithm.git
        GIT_TAG c18f74ee78ac4fd153a36dfc762e1c0c47671094)
    FetchContent_MakeAvailable(lidar_algorithm)
endif()
