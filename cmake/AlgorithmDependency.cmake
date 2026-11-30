include_guard(GLOBAL)
include(FetchContent)
if(NOT TARGET Lidar::Algorithm)
    FetchContent_Declare(lidar_algorithm
        GIT_REPOSITORY https://github.com/Lateef-ZHOU/Algorithm.git
        GIT_TAG b87fcf325694b054116154526a0eb714e7041803)
    FetchContent_MakeAvailable(lidar_algorithm)
endif()
