cmake_minimum_required(VERSION 3.10)
project(WeatherForecast LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release)
endif()

add_executable(weather
    src/main.cpp
    src/weather.cpp
)

target_include_directories(weather PRIVATE src)

if(WIN32)
    # Windows 使用系统自带的 WinHTTP/SChannel，无需 OpenSSL
    target_link_libraries(weather PRIVATE winhttp)
else()
    find_package(OpenSSL REQUIRED)
    target_link_libraries(weather PRIVATE OpenSSL::SSL OpenSSL::Crypto)
endif()

if(MSVC)
    target_compile_options(weather PRIVATE /W4 /utf-8)
else()
    target_compile_options(weather PRIVATE -Wall -Wextra)
endif()
