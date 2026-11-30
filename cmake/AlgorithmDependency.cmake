include_guard(GLOBAL)
include(FetchContent)
if(NOT TARGET Lidar::Algorithm)
    FetchContent_Declare(lidar_algorithm
        GIT_REPOSITORY https://github.com/Lateef-ZHOU/Algorithm.git
        GIT_TAG d50e21734b75669d0aaac0d1dcc1ba69a064d7b3)
    FetchContent_MakeAvailable(lidar_algorithm)
endif()
