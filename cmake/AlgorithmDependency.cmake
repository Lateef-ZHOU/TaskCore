include_guard(GLOBAL)
include(FetchContent)
if(NOT TARGET Lidar::Algorithm)
    FetchContent_Declare(lidar_algorithm
        GIT_REPOSITORY https://github.com/Lateef-ZHOU/Algorithm.git
        GIT_TAG 538107b0dd682407c66a055a55748c4649dcc797)
    FetchContent_MakeAvailable(lidar_algorithm)
endif()
