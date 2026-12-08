cmake_minimum_required(VERSION 3.22)
project(robot_console LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)

find_package(ament_cmake REQUIRED)
find_package(nav_msgs REQUIRED)
find_package(rclcpp REQUIRED)
find_package(robot_console_core REQUIRED)
find_package(robot_interfaces REQUIRED)
find_package(robot_interfaces_business REQUIRED)
find_package(robot_interfaces_fleet REQUIRED)
find_package(robot_interfaces_mission REQUIRED)
find_package(std_msgs REQUIRED)
find_package(std_srvs REQUIRED)
find_package(Qt6 6.4 REQUIRED COMPONENTS Core Gui Widgets)

add_library(robot_console_bridge STATIC
  include/robot_console/request_tracker.hpp
  include/robot_console/ros_conversions.hpp
  include/robot_console/ros_bridge.hpp
  src/request_tracker.cpp
  src/ros_conversions.cpp
  src/ros_bridge.cpp
  include/robot_console/ros_operations.hpp
  src/ros_operations.cpp
)
target_include_directories(robot_console_bridge PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>)
target_link_libraries(robot_console_bridge PUBLIC robot_console_core::robot_console_core Qt6::Core)
ament_target_dependencies(robot_console_bridge PUBLIC
  nav_msgs rclcpp robot_interfaces robot_interfaces_business robot_interfaces_fleet robot_interfaces_mission std_msgs std_srvs)
target_compile_options(robot_console_bridge PRIVATE -Wall -Wextra)

add_executable(robot_console src/main.cpp)
target_link_libraries(robot_console PRIVATE robot_console_bridge Qt6::Widgets)

install(TARGETS robot_console RUNTIME DESTINATION lib/${PROJECT_NAME})
install(PROGRAMS scripts/install_desktop_entry DESTINATION lib/${PROJECT_NAME})

if(BUILD_TESTING)
  find_package(ament_cmake_gtest REQUIRED)
  find_package(Qt6 REQUIRED COMPONENTS Test)
  # console_ops_acceptance 是依赖活 ROS/仿真栈的 QtTest 整栈验收二进制，不注册进 ament_add_gtest / CTest；
  # 由阶段 7 scripts/run_console_ops.sh 与 scripts/run_console_alarm.sh 编排驱动。
  add_executable(console_ops_acceptance test/console_ops_acceptance.cpp)
  target_link_libraries(console_ops_acceptance PRIVATE robot_console_bridge Qt6::Test)
  install(TARGETS console_ops_acceptance RUNTIME DESTINATION lib/${PROJECT_NAME})
  ament_add_gtest(test_ros_operations test/test_ros_operations.cpp
    APPEND_ENV QT_QPA_PLATFORM=offscreen)
  target_link_libraries(test_ros_operations robot_console_bridge Qt6::Test)
  ament_add_gtest(test_ros_conversions test/test_ros_conversions.cpp)
  target_link_libraries(test_ros_conversions robot_console_bridge)
  ament_add_gtest(pose_snapshot_exchange_test test/pose_snapshot_exchange_test.cpp
    APPEND_ENV QT_QPA_PLATFORM=offscreen ROS_AUTOMATIC_DISCOVERY_RANGE=LOCALHOST
    TIMEOUT 60)
  target_link_libraries(pose_snapshot_exchange_test robot_console_bridge Qt6::Test)
  ament_add_gtest(test_request_tracker test/test_request_tracker.cpp)
  target_link_libraries(test_request_tracker robot_console_bridge)
endif()

ament_package()
