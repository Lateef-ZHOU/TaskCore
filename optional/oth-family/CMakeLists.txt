# 其他设备族仅使用 DeviceCore 的传输、身份与族契约。
if(NOT TARGET Lidar::OthFamily)
    add_library(LidarOthFamily INTERFACE)
    add_library(Lidar::OthFamily ALIAS LidarOthFamily)
    target_include_directories(LidarOthFamily INTERFACE "${CMAKE_CURRENT_LIST_DIR}/../../include")
    target_link_libraries(LidarOthFamily INTERFACE Lidar::DeviceCore)
endif()
