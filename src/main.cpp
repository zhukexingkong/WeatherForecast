#include "weather.h"

#ifdef _WIN32
#include <windows.h>
#endif

#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

namespace {

struct Config {
    std::string outputPath = "output/weather.md";
    std::string city = "上海浦东";
    double latitude = 31.2215;
    double longitude = 121.5444;
    int days = 7;
};

void printUsage(std::ostream& os) {
    os << "用法: weather [选项]\n"
       << "  --output <file>   Markdown 输出路径（默认 output/weather.md）\n"
       << "  --city <name>     城市名称（默认 上海浦东）\n"
       << "  --lat <deg>       纬度（默认 31.2215）\n"
       << "  --lon <deg>       经度（默认 121.5444）\n"
       << "  --days <n>        预报天数，1-16（默认 7）\n"
       << "  -h, --help        显示帮助\n";
}

bool parseDoubleArg(const std::string& text, double& value) {
    char* end = nullptr;
    double parsed = std::strtod(text.c_str(), &end);
    if (end == text.c_str() || *end != '\0') return false;
    value = parsed;
    return true;
}

bool parseIntArg(const std::string& text, int& value) {
    char* end = nullptr;
    long parsed = std::strtol(text.c_str(), &end, 10);
    if (end == text.c_str() || *end != '\0') return false;
    value = static_cast<int>(parsed);
    return true;
}

std::string beijingTimeNow() {
    std::time_t now = std::time(nullptr);
    std::time_t beijing = now + 8 * 3600;
    std::tm tm {};
#ifdef _WIN32
    gmtime_s(&tm, &beijing);
#else
    gmtime_r(&beijing, &tm);
#endif
    char buffer[32];
    std::strftime(buffer, sizeof(buffer), "%Y-%m-%d %H:%M (UTC+8)", &tm);
    return std::string(buffer);
}

}  // namespace

int main(int argc, char** argv) {
#ifdef _WIN32
    SetConsoleOutputCP(CP_UTF8);
#endif
    Config config;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        auto nextValue = [&](const char* name, std::string& value) -> bool {
            if (i + 1 >= argc) {
                std::cerr << "错误: " << name << " 缺少参数值\n";
                return false;
            }
            value = argv[++i];
            return true;
        };

        if (arg == "-h" || arg == "--help") {
            printUsage(std::cout);
            return 0;
        } else if (arg == "--output") {
            if (!nextValue("--output", config.outputPath)) return 2;
        } else if (arg == "--city") {
            if (!nextValue("--city", config.city)) return 2;
        } else if (arg == "--lat") {
            std::string value;
            if (!nextValue("--lat", value)) return 2;
            if (!parseDoubleArg(value, config.latitude)) {
                std::cerr << "错误: --lat 需要数字，收到: " << value << "\n";
                return 2;
            }
        } else if (arg == "--lon") {
            std::string value;
            if (!nextValue("--lon", value)) return 2;
            if (!parseDoubleArg(value, config.longitude)) {
                std::cerr << "错误: --lon 需要数字，收到: " << value << "\n";
                return 2;
            }
        } else if (arg == "--days") {
            std::string value;
            if (!nextValue("--days", value)) return 2;
            if (!parseIntArg(value, config.days) || config.days < 1 || config.days > 16) {
                std::cerr << "错误: --days 需要 1-16 之间的整数，收到: " << value << "\n";
                return 2;
            }
        } else {
            std::cerr << "错误: 未知参数: " << arg << "\n";
            printUsage(std::cerr);
            return 2;
        }
    }

    std::cout << "正在获取 " << config.city << " 天气预报 ..." << std::endl;

    const std::string path = weather::buildForecastPath(config.latitude, config.longitude, config.days);
    std::string body;
    std::string error;
    if (!weather::httpGet("api.open-meteo.com", path, body, error)) {
        std::cerr << "错误: 获取天气数据失败: " << error << "\n";
        return 1;
    }

    weather::Forecast forecast;
    forecast.location = config.city;
    forecast.latitude = config.latitude;
    forecast.longitude = config.longitude;
    forecast.timezone = "Asia/Shanghai";
    if (!weather::parseForecastCsv(body, forecast, error)) {
        std::cerr << "错误: 解析天气数据失败: " << error << "\n";
        return 1;
    }
    forecast.retrievedAt = beijingTimeNow();

    if (static_cast<int>(forecast.days.size()) < config.days) {
        std::cerr << "警告: 仅获取到 " << forecast.days.size() << " 天数据（请求 "
                  << config.days << " 天）\n";
    }

    const std::string markdown = weather::renderMarkdown(forecast);

    std::error_code ec;
    const std::filesystem::path outputPath(config.outputPath);
    if (outputPath.has_parent_path()) {
        std::filesystem::create_directories(outputPath.parent_path(), ec);
        if (ec) {
            std::cerr << "错误: 无法创建输出目录 " << outputPath.parent_path() << ": " << ec.message() << "\n";
            return 1;
        }
    }

    std::ofstream out(outputPath, std::ios::binary | std::ios::trunc);
    if (!out) {
        std::cerr << "错误: 无法写入文件 " << config.outputPath << "\n";
        return 1;
    }
    out << markdown;
    out.close();
    if (!out) {
        std::cerr << "错误: 写入文件失败 " << config.outputPath << "\n";
        return 1;
    }

    std::cout << "已生成 " << config.outputPath << "，共 " << forecast.days.size() << " 天预报\n";
    return 0;
}
