#ifndef WEATHER_FORECAST_WEATHER_H_
#define WEATHER_FORECAST_WEATHER_H_

#include <string>
#include <vector>

namespace weather {

// 单日天气预报。
struct DayForecast {
    std::string date;          // YYYY-MM-DD
    int weatherCode = -1;      // WMO 天气代码
    double tempMax = 0.0;      // 最高气温，摄氏度
    double tempMin = 0.0;      // 最低气温，摄氏度
    double precipProb = 0.0;   // 最大降水概率，百分比
    bool hasPrecipProb = false;
    double windMax = 0.0;      // 最大风速，km/h
    bool hasWindMax = false;
};

// 多日天气预报。
struct Forecast {
    std::string location;        // 显示名称，例如 "上海浦东"
    double latitude = 0.0;
    double longitude = 0.0;
    std::string timezone;        // 例如 "Asia/Shanghai"
    std::string retrievedAt;     // 生成时间（展示用）
    std::vector<DayForecast> days;
};

// 构造 Open-Meteo 逐日预报请求路径（含查询参数）。
std::string buildForecastPath(double latitude, double longitude, int days);

// 通过 HTTPS 发起 GET 请求，成功时 body 为响应正文。
bool httpGet(const std::string& host, const std::string& path, std::string& body, std::string& error);

// 解析 Open-Meteo 的 CSV 格式逐日预报响应。
bool parseForecastCsv(const std::string& csv, Forecast& out, std::string& error);

// WMO 天气代码 -> emoji 图示。
std::string weatherIcon(int wmoCode);

// WMO 天气代码 -> 中文天气描述。
std::string weatherDescription(int wmoCode);

// YYYY-MM-DD -> 中文星期（如 "周一"），非法日期返回空串。
std::string weekdayCn(const std::string& date);

// 将预报渲染为 Markdown 表格。
std::string renderMarkdown(const Forecast& forecast);

}  // namespace weather

#endif  // WEATHER_FORECAST_WEATHER_H_
