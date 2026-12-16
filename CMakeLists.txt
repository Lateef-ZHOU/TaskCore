cmake_minimum_required(VERSION 3.28)
project(LidarFamilyCore LANGUAGES CXX)
add_subdirectory(models)
find_package(OpenMP REQUIRED)
find_package(Qt6 6.8.3 REQUIRED COMPONENTS Core)
option(FAMILYCORE_WITH_PCAP_FORMS "Build optional Pcap connection-form adapters" OFF)
if(FAMILYCORE_WITH_PCAP_FORMS)
    set(HANDLECORE_WITH_PCAP ON)
endif()
include(cmake/Dependencies.cmake)
if(NOT TARGET Lidar::DeviceCore OR NOT TARGET Lidar::Algorithm)
    message(FATAL_ERROR "FamilyCore requires Lidar::DeviceCore and Lidar::Algorithm")
endif()
add_subdirectory(optional/oth-family)
add_library(LidarFamilyCore STATIC
    include/GMBFamily/GMBDevice.h)
set_target_properties(LidarFamilyCore PROPERTIES AUTOMOC ON)
qt_extract_metatypes(LidarFamilyCore)
if(MSVC)
    target_compile_options(LidarFamilyCore PRIVATE /W4)
endif()
add_library(Lidar::FamilyCore ALIAS LidarFamilyCore)
target_include_directories(LidarFamilyCore PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
# AcqSaver 是公开模板。只取 RapidJSON 头文件，FamilyModels 独立入口无需加载它。
include(FetchContent)
FetchContent_Declare(lidar_rapidjson
    URL https://codeload.github.com/Tencent/rapidjson/tar.gz/refs/tags/v1.1.0
    URL_HASH SHA256=bf7ced29704a1e696fbccf2a2b4ea068e7774fa37f6d7dd4039d0787f8bed98e
    SOURCE_SUBDIR include)
FetchContent_MakeAvailable(lidar_rapidjson)
target_include_directories(LidarFamilyCore SYSTEM PUBLIC "${lidar_rapidjson_SOURCE_DIR}/include")
configure_file("${lidar_rapidjson_SOURCE_DIR}/license.txt" "${CMAKE_BINARY_DIR}/licenses/RapidJSON.txt" COPYONLY)
target_link_libraries(LidarFamilyCore PUBLIC Lidar::OthFamily Lidar::FamilyModels OpenMP::OpenMP_CXX Boost::circular_buffer)

option(FAMILYCORE_WITH_TASK_SUPPORT "Build the optional acquisition-task business base" OFF)
option(FAMILYCORE_WITH_QML "Build optional family controls and task reference pages" OFF)
if(FAMILYCORE_WITH_QML)
    # Only the optional QML module needs the full chart and UI modules.
    find_package(Qt6 6.11.2 REQUIRED COMPONENTS Quick Qml GuiPrivate ShaderTools)
    include(FetchContent)
    if(NOT TARGET Lidar::UICore)
        FetchContent_Declare(lidar_uicore
            GIT_REPOSITORY https://github.com/Lateef-ZHOU/UICore.git
            GIT_TAG 3a855fdcfd12b33e8d7d1079090380f1c09183fc)
        FetchContent_MakeAvailable(lidar_uicore)
    endif()
    if(NOT TARGET Lidar::ChartCore)
        FetchContent_Declare(lidar_chartcore
            GIT_REPOSITORY https://github.com/Lateef-ZHOU/ChartCore.git
            GIT_TAG acdd5ba48f3c3747dbd8e0ff4849ed3558ca4941)
        FetchContent_MakeAvailable(lidar_chartcore)
    endif()
endif()

if(FAMILYCORE_WITH_TASK_SUPPORT OR FAMILYCORE_WITH_QML)
    include(cmake/ChartData.cmake)
    add_subdirectory(optional/task-support)
endif()
if(FAMILYCORE_WITH_QML)
    add_subdirectory(optional/qml)
endif()

if(FAMILYCORE_WITH_PCAP_FORMS)
    add_subdirectory(optional/pcap-forms)
endif()

# 作为依赖时不接管宿主的测试开关。
if(PROJECT_IS_TOP_LEVEL)
    include(CTest)
    if(BUILD_TESTING)
        add_subdirectory(tests)
    endif()
endif()
