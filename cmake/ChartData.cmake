include_guard(GLOBAL)
include(FetchContent)
add_library(LidarFamilyChartData INTERFACE)
if(TARGET Lidar::ChartData)
    target_link_libraries(LidarFamilyChartData INTERFACE Lidar::ChartData)
else()
    # This is the data-only pin, not the legacy QML module pin. The chart
    # data uses Algorithm arrays and no longer defines a second AxisMapping.
    # Do not configure the root, which would bring in UICore and Qt Quick.
    # Use our own content name so a subsequent UI consumer can still add ChartCore.
    if(FETCHCONTENT_SOURCE_DIR_LIDAR_CHARTCORE AND NOT FETCHCONTENT_SOURCE_DIR_LIDAR_FAMILY_CHARTDATA)
        set(FETCHCONTENT_SOURCE_DIR_LIDAR_FAMILY_CHARTDATA "${FETCHCONTENT_SOURCE_DIR_LIDAR_CHARTCORE}")
    endif()
    FetchContent_Declare(lidar_family_chartdata
        GIT_REPOSITORY https://github.com/Lateef-ZHOU/ChartCore.git
        GIT_TAG b3e1f7f0e5c525ba2111465128a3c63cec039ef6
        SOURCE_SUBDIR include)
    FetchContent_MakeAvailable(lidar_family_chartdata)
    set(headers "${lidar_family_chartdata_SOURCE_DIR}/include")
    if(NOT EXISTS "${headers}/DataArrays.h")
        message(FATAL_ERROR "FamilyCore requires ChartCore's include/DataArrays.h")
    endif()
    target_include_directories(LidarFamilyChartData INTERFACE "${headers}")
    target_link_libraries(LidarFamilyChartData INTERFACE Lidar::FamilyModels)
    target_compile_features(LidarFamilyChartData INTERFACE cxx_std_20)
endif()
