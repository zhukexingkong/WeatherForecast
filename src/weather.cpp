#include "weather.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX  // 避免 windows.h 的 min/max 宏干扰 std::max
#endif
#include <windows.h>
#include <winhttp.h>
#else
#include <openssl/err.h>
#include <openssl/ssl.h>

#include <netdb.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/types.h>
#include <unistd.h>
#endif

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <iomanip>
#include <sstream>
#include <string>
#include <vector>

namespace weather {
namespace {

std::string trim(const std::string& s) {
    const char* ws = " \t\r\n";
    size_t begin = s.find_first_not_of(ws);
    if (begin == std::string::npos) return "";
    size_t end = s.find_last_not_of(ws);
    return s.substr(begin, end - begin + 1);
}

#ifndef _WIN32
std::string toLower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}
#endif

bool parseDoubleValue(const std::string& s, double& out) {
    std::string t = trim(s);
    if (t.empty()) return false;
    char* end = nullptr;
    double value = std::strtod(t.c_str(), &end);
    if (end == t.c_str() || *end != '\0' || !std::isfinite(value)) return false;
    out = value;
    return true;
}

bool parseIntValue(const std::string& s, int& out) {
    std::string t = trim(s);
    if (t.empty()) return false;
    char* end = nullptr;
    long value = std::strtol(t.c_str(), &end, 10);
    if (end == t.c_str() || *end != '\0') return false;
    out = static_cast<int>(value);
    return true;
}

bool parseDateParts(const std::string& date, int& year, int& month, int& day) {
    if (date.size() != 10 || date[4] != '-' || date[7] != '-') return false;
    for (size_t i = 0; i < date.size(); ++i) {
        if (i == 4 || i == 7) continue;
        if (date[i] < '0' || date[i] > '9') return false;
    }
    year = std::atoi(date.substr(0, 4).c_str());
    month = std::atoi(date.substr(5, 2).c_str());
    day = std::atoi(date.substr(8, 2).c_str());
    if (year < 1900 || month < 1 || month > 12) return false;
    static const int kDaysInMonth[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    int maxDay = kDaysInMonth[month - 1];
    if (month == 2 && ((year % 4 == 0 && year % 100 != 0) || year % 400 == 0)) maxDay = 29;
    return day >= 1 && day <= maxDay;
}

// 公历日期 -> 自 1970-01-01 起的天数（Howard Hinnant 的 days_from_civil）。
int daysFromCivil(int y, unsigned m, unsigned d) {
    y -= m <= 2;
    const int era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = static_cast<unsigned>(y - era * 400);
    const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + static_cast<int>(doe) - 719468;
}

std::string formatNumber(double value, int precision) {
    if (std::fabs(value) < 0.5 * std::pow(10.0, -precision)) value = 0.0;
    std::ostringstream out;
    out << std::fixed << std::setprecision(precision) << value;
    return out.str();
}

std::vector<std::string> splitCsvLine(const std::string& line) {
    std::vector<std::string> fields;
    std::string current;
    for (char c : line) {
        if (c == ',') {
            fields.push_back(current);
            current.clear();
        } else if (c != '\r') {
            current.push_back(c);
        }
    }
    fields.push_back(current);
    return fields;
}

#ifndef _WIN32
bool decodeChunked(const std::string& input, std::string& output, std::string& error) {
    output.clear();
    size_t pos = 0;
    for (;;) {
        size_t lineEnd = input.find("\r\n", pos);
        if (lineEnd == std::string::npos) {
            error = "chunked 响应格式错误";
            return false;
        }
        std::string sizeText = input.substr(pos, lineEnd - pos);
        size_t semicolon = sizeText.find(';');
        if (semicolon != std::string::npos) sizeText = sizeText.substr(0, semicolon);
        sizeText = trim(sizeText);
        if (sizeText.empty()) {
            error = "chunked 响应缺少块长度";
            return false;
        }
        char* end = nullptr;
        unsigned long chunkSize = std::strtoul(sizeText.c_str(), &end, 16);
        if (end == sizeText.c_str() || *end != '\0') {
            error = "chunked 响应块长度无效: " + sizeText;
            return false;
        }
        pos = lineEnd + 2;
        if (chunkSize == 0) return true;
        if (pos + chunkSize > input.size()) {
            error = "chunked 响应数据不完整";
            return false;
        }
        output.append(input, pos, chunkSize);
        pos += chunkSize;
        if (input.compare(pos, 2, "\r\n") != 0) {
            error = "chunked 响应块结尾无效";
            return false;
        }
        pos += 2;
    }
}

bool parseHttpResponse(const std::string& raw, std::string& body, std::string& error) {
    size_t headerEnd = raw.find("\r\n\r\n");
    if (headerEnd == std::string::npos) {
        error = "HTTP 响应格式无效";
        return false;
    }
    std::string head = raw.substr(0, headerEnd);
    size_t firstLineEnd = head.find("\r\n");
    std::string statusLine = head.substr(0, firstLineEnd);
    std::istringstream statusStream(statusLine);
    std::string version;
    int statusCode = 0;
    statusStream >> version >> statusCode;
    if (statusCode != 200) {
        error = "HTTP 请求失败: " + statusLine;
        return false;
    }
    std::string payload = raw.substr(headerEnd + 4);
    if (toLower(head).find("transfer-encoding: chunked") != std::string::npos) {
        return decodeChunked(payload, body, error);
    }
    body = payload;
    return true;
}

std::string describeSslError(const std::string& prefix, int sslError) {
    unsigned long code = ERR_get_error();
    if (code != 0) {
        char buffer[256];
        ERR_error_string_n(code, buffer, sizeof(buffer));
        return prefix + ": " + buffer;
    }
    return prefix + " (SSL error " + std::to_string(sslError) + ")";
}

bool openTcpConnection(const std::string& host, const std::string& port, int& fd, std::string& error) {
    struct addrinfo hints {};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;

    struct addrinfo* result = nullptr;
    int rc = getaddrinfo(host.c_str(), port.c_str(), &hints, &result);
    if (rc != 0) {
        error = std::string("域名解析失败: ") + gai_strerror(rc);
        return false;
    }

    int sock = -1;
    for (struct addrinfo* entry = result; entry != nullptr; entry = entry->ai_next) {
        sock = socket(entry->ai_family, entry->ai_socktype, entry->ai_protocol);
        if (sock < 0) continue;
        struct timeval timeout {};
        timeout.tv_sec = 15;
        timeout.tv_usec = 0;
        setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
        setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
        if (connect(sock, entry->ai_addr, entry->ai_addrlen) == 0) break;
        close(sock);
        sock = -1;
    }
    freeaddrinfo(result);

    if (sock < 0) {
        error = "无法连接到 " + host + ":" + port;
        return false;
    }
    fd = sock;
    return true;
}

bool readAll(SSL* ssl, std::string& output, std::string& error) {
    char buffer[8192];
    for (;;) {
        int n = SSL_read(ssl, buffer, sizeof(buffer));
        if (n > 0) {
            output.append(buffer, static_cast<size_t>(n));
            continue;
        }
        int sslError = SSL_get_error(ssl, n);
        if (sslError == SSL_ERROR_ZERO_RETURN) return true;
        if (sslError == SSL_ERROR_SYSCALL && n == 0) return true;
        error = describeSslError("读取响应失败", sslError);
        return false;
    }
}
#endif  // !_WIN32

}  // namespace

std::string buildForecastPath(double latitude, double longitude, int days) {
    std::ostringstream path;
    path << "/v1/forecast?latitude=" << std::fixed << std::setprecision(4) << latitude
         << "&longitude=" << std::fixed << std::setprecision(4) << longitude
         << "&daily=weather_code,temperature_2m_max,temperature_2m_min,"
            "precipitation_probability_max,wind_speed_10m_max"
         << "&timezone=Asia%2FShanghai"
         << "&forecast_days=" << days
         << "&format=csv";
    return path.str();
}

#ifdef _WIN32

namespace {

std::wstring utf8ToWide(const std::string& text) {
    if (text.empty()) return std::wstring();
    int len = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    std::wstring wide(static_cast<size_t>(len), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), &wide[0], len);
    return wide;
}

std::string describeWinError(const std::string& prefix, DWORD code) {
    return prefix + " (Windows 错误 " + std::to_string(code) + ")";
}

struct WinHttpGuard {
    HINTERNET handle;
    ~WinHttpGuard() {
        if (handle != nullptr) WinHttpCloseHandle(handle);
    }
};

}  // namespace

// Windows 实现：使用系统自带的 WinHTTP（SChannel TLS），
// 证书校验、chunked 解码均由 WinHTTP 自动完成，无需 OpenSSL。
bool httpGet(const std::string& host, const std::string& path, std::string& body, std::string& error) {
    body.clear();
    error.clear();

    HINTERNET rawSession = WinHttpOpen(L"WeatherForecast/1.0",
                                       WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                       WINHTTP_NO_PROXY_NAME,
                                       WINHTTP_NO_PROXY_BYPASS,
                                       0);
    if (rawSession == nullptr) {
        error = describeWinError("初始化 WinHTTP 会话失败", GetLastError());
        return false;
    }
    WinHttpGuard sessionGuard{rawSession};

    WinHttpSetTimeouts(rawSession, 15000, 15000, 15000, 15000);
    DWORD protocols = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;
#ifdef WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3
    protocols |= WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3;
#endif
    WinHttpSetOption(rawSession, WINHTTP_OPTION_SECURE_PROTOCOLS, &protocols, sizeof(protocols));

    const std::wstring wideHost = utf8ToWide(host);
    HINTERNET rawConnect = WinHttpConnect(rawSession, wideHost.c_str(), INTERNET_DEFAULT_HTTPS_PORT, 0);
    if (rawConnect == nullptr) {
        error = describeWinError("无法连接到 " + host, GetLastError());
        return false;
    }
    WinHttpGuard connectGuard{rawConnect};

    const std::wstring widePath = utf8ToWide(path);
    HINTERNET rawRequest = WinHttpOpenRequest(rawConnect, L"GET", widePath.c_str(),
                                              nullptr, WINHTTP_NO_REFERER,
                                              WINHTTP_DEFAULT_ACCEPT_TYPES,
                                              WINHTTP_FLAG_SECURE);
    if (rawRequest == nullptr) {
        error = describeWinError("创建 HTTPS 请求失败", GetLastError());
        return false;
    }
    WinHttpGuard requestGuard{rawRequest};

    if (!WinHttpSendRequest(rawRequest, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                            WINHTTP_NO_REQUEST_DATA, 0, 0, 0)) {
        error = describeWinError("发送请求失败", GetLastError());
        return false;
    }
    if (!WinHttpReceiveResponse(rawRequest, nullptr)) {
        error = describeWinError("接收响应失败", GetLastError());
        return false;
    }

    DWORD statusCode = 0;
    DWORD statusSize = sizeof(statusCode);
    if (!WinHttpQueryHeaders(rawRequest,
                             WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                             WINHTTP_HEADER_NAME_BY_INDEX, &statusCode, &statusSize,
                             WINHTTP_NO_HEADER_INDEX)) {
        error = describeWinError("读取 HTTP 状态码失败", GetLastError());
        return false;
    }
    if (statusCode != 200) {
        error = "HTTP 请求失败: 状态码 " + std::to_string(statusCode);
        return false;
    }

    for (;;) {
        DWORD available = 0;
        if (!WinHttpQueryDataAvailable(rawRequest, &available)) {
            error = describeWinError("查询响应数据失败", GetLastError());
            return false;
        }
        if (available == 0) break;
        std::string chunk(available, '\0');
        DWORD downloaded = 0;
        if (!WinHttpReadData(rawRequest, &chunk[0], available, &downloaded)) {
            error = describeWinError("读取响应失败", GetLastError());
            return false;
        }
        if (downloaded == 0) break;
        chunk.resize(downloaded);
        body.append(chunk);
    }
    return true;
}

#else  // POSIX：OpenSSL + BSD socket 实现

bool httpGet(const std::string& host, const std::string& path, std::string& body, std::string& error) {
    body.clear();
    error.clear();

    OPENSSL_init_ssl(0, nullptr);

    SSL_CTX* rawContext = SSL_CTX_new(TLS_client_method());
    if (rawContext == nullptr) {
        error = describeSslError("初始化 TLS 上下文失败", SSL_ERROR_SSL);
        return false;
    }
    SSL_CTX_set_default_verify_paths(rawContext);
    SSL_CTX_set_verify(rawContext, SSL_VERIFY_PEER, nullptr);

    struct ContextGuard {
        SSL_CTX* ctx;
        ~ContextGuard() { SSL_CTX_free(ctx); }
    } contextGuard{rawContext};

    int fd = -1;
    if (!openTcpConnection(host, "443", fd, error)) return false;

    struct FdGuard {
        int fd;
        ~FdGuard() {
            if (fd >= 0) close(fd);
        }
    } fdGuard{fd};

    SSL* rawSsl = SSL_new(rawContext);
    if (rawSsl == nullptr) {
        error = describeSslError("创建 TLS 连接失败", SSL_ERROR_SSL);
        return false;
    }
    struct SslGuard {
        SSL* ssl;
        ~SslGuard() { SSL_free(ssl); }
    } sslGuard{rawSsl};

    SSL_set_fd(rawSsl, fd);
    SSL_set_tlsext_host_name(rawSsl, host.c_str());
    SSL_set1_host(rawSsl, host.c_str());

    if (SSL_connect(rawSsl) != 1) {
        error = describeSslError("TLS 握手失败", SSL_get_error(rawSsl, -1));
        return false;
    }

    std::ostringstream request;
    request << "GET " << path << " HTTP/1.1\r\n"
            << "Host: " << host << "\r\n"
            << "User-Agent: WeatherForecast/1.0\r\n"
            << "Accept: text/csv, */*\r\n"
            << "Connection: close\r\n\r\n";
    const std::string requestText = request.str();

    size_t sent = 0;
    while (sent < requestText.size()) {
        int n = SSL_write(rawSsl, requestText.data() + sent, static_cast<int>(requestText.size() - sent));
        if (n <= 0) {
            error = describeSslError("发送请求失败", SSL_get_error(rawSsl, n));
            return false;
        }
        sent += static_cast<size_t>(n);
    }

    std::string rawResponse;
    if (!readAll(rawSsl, rawResponse, error)) return false;

    SSL_shutdown(rawSsl);
    return parseHttpResponse(rawResponse, body, error);
}

#endif  // _WIN32

bool parseForecastCsv(const std::string& csv, Forecast& out, std::string& error) {
    error.clear();
    out.days.clear();

    std::istringstream input(csv);
    std::string line;
    bool haveHeader = false;
    int idxTime = -1;
    int idxCode = -1;
    int idxMax = -1;
    int idxMin = -1;
    int idxPrecip = -1;
    int idxWind = -1;

    while (std::getline(input, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (trim(line).empty()) continue;

        std::vector<std::string> fields = splitCsvLine(line);

        if (!haveHeader) {
            bool hasTime = false;
            bool hasCode = false;
            for (size_t i = 0; i < fields.size(); ++i) {
                std::string name = trim(fields[i]);
                if (name == "time") {
                    idxTime = static_cast<int>(i);
                    hasTime = true;
                } else if (name.rfind("weather_code", 0) == 0) {
                    idxCode = static_cast<int>(i);
                    hasCode = true;
                } else if (name.rfind("temperature_2m_max", 0) == 0) {
                    idxMax = static_cast<int>(i);
                } else if (name.rfind("temperature_2m_min", 0) == 0) {
                    idxMin = static_cast<int>(i);
                } else if (name.rfind("precipitation_probability_max", 0) == 0) {
                    idxPrecip = static_cast<int>(i);
                } else if (name.rfind("wind_speed_10m_max", 0) == 0) {
                    idxWind = static_cast<int>(i);
                }
            }
            if (hasTime && hasCode) {
                if (idxMax < 0 || idxMin < 0) {
                    error = "CSV 响应缺少气温字段";
                    return false;
                }
                haveHeader = true;
            }
            continue;
        }

        const int requiredMax = std::max(std::max(idxTime, idxCode), std::max(idxMax, idxMin));
        if (static_cast<int>(fields.size()) <= requiredMax) continue;

        DayForecast day;
        day.date = trim(fields[idxTime]);
        int year = 0;
        int month = 0;
        int dayOfMonth = 0;
        if (!parseDateParts(day.date, year, month, dayOfMonth)) continue;
        if (!parseIntValue(fields[idxCode], day.weatherCode)) continue;
        if (!parseDoubleValue(fields[idxMax], day.tempMax)) continue;
        if (!parseDoubleValue(fields[idxMin], day.tempMin)) continue;

        if (idxPrecip >= 0 && idxPrecip < static_cast<int>(fields.size())) {
            day.hasPrecipProb = parseDoubleValue(fields[idxPrecip], day.precipProb);
        }
        if (idxWind >= 0 && idxWind < static_cast<int>(fields.size())) {
            day.hasWindMax = parseDoubleValue(fields[idxWind], day.windMax);
        }
        out.days.push_back(day);
    }

    if (!haveHeader) {
        error = "响应中未找到 Open-Meteo CSV 表头";
        return false;
    }
    if (out.days.empty()) {
        error = "响应中没有可用的逐日预报数据";
        return false;
    }
    return true;
}

std::string weatherIcon(int wmoCode) {
    switch (wmoCode) {
        case 0: return "☀️";
        case 1: return "🌤️";
        case 2: return "⛅";
        case 3: return "☁️";
        case 45:
        case 48: return "🌫️";
        case 51:
        case 53:
        case 55: return "🌦️";
        case 56:
        case 57: return "🌧️";
        case 61: return "🌦️";
        case 63:
        case 65: return "🌧️";
        case 66:
        case 67: return "🌧️";
        case 71:
        case 73: return "🌨️";
        case 75:
        case 77: return "❄️";
        case 80: return "🌦️";
        case 81: return "🌧️";
        case 82: return "⛈️";
        case 85:
        case 86: return "🌨️";
        case 95:
        case 96:
        case 99: return "⛈️";
        default: return "❓";
    }
}

std::string weatherDescription(int wmoCode) {
    switch (wmoCode) {
        case 0: return "晴";
        case 1: return "大部晴朗";
        case 2: return "多云";
        case 3: return "阴";
        case 45:
        case 48: return "雾";
        case 51:
        case 53:
        case 55: return "毛毛雨";
        case 56:
        case 57: return "冻毛毛雨";
        case 61: return "小雨";
        case 63: return "中雨";
        case 65: return "大雨";
        case 66:
        case 67: return "冻雨";
        case 71: return "小雪";
        case 73: return "中雪";
        case 75: return "大雪";
        case 77: return "雪粒";
        case 80: return "小阵雨";
        case 81: return "阵雨";
        case 82: return "强阵雨";
        case 85:
        case 86: return "阵雪";
        case 95: return "雷暴";
        case 96:
        case 99: return "雷暴伴冰雹";
        default: return "未知";
    }
}

std::string weekdayCn(const std::string& date) {
    int year = 0;
    int month = 0;
    int day = 0;
    if (!parseDateParts(date, year, month, day)) return "";
    static const char* const kNames[] = {"周日", "周一", "周二", "周三", "周四", "周五", "周六"};
    int days = daysFromCivil(year, static_cast<unsigned>(month), static_cast<unsigned>(day));
    int index = ((days + 4) % 7 + 7) % 7;  // 1970-01-01 为周四
    return kNames[index];
}

std::string renderMarkdown(const Forecast& forecast) {
    std::ostringstream out;
    const std::string title = forecast.location.empty() ? "天气预报" : forecast.location;
    out << "# " << title << " " << forecast.days.size() << " 天天气预报\n\n";
    out << "- 数据来源：[Open-Meteo](https://open-meteo.com/)（免 API Key）\n";
    out << "- 坐标：" << std::fixed << std::setprecision(4) << forecast.latitude << "°N, "
        << forecast.longitude << "°E\n";
    if (!forecast.timezone.empty()) out << "- 时区：" << forecast.timezone << "\n";
    if (!forecast.retrievedAt.empty()) out << "- 生成时间：" << forecast.retrievedAt << "\n";
    out << "\n";
    out << "| 日期 | 星期 | 天气图示 | 天气 | 最高温 | 最低温 | 降水概率 | 最大风速 |\n";
    out << "| --- | --- | :---: | --- | ---: | ---: | ---: | ---: |\n";
    for (const DayForecast& day : forecast.days) {
        out << "| " << day.date
            << " | " << weekdayCn(day.date)
            << " | " << weatherIcon(day.weatherCode)
            << " | " << weatherDescription(day.weatherCode)
            << " | " << formatNumber(day.tempMax, 1) << "°C"
            << " | " << formatNumber(day.tempMin, 1) << "°C"
            << " | " << (day.hasPrecipProb ? formatNumber(day.precipProb, 0) + "%" : "-")
            << " | " << (day.hasWindMax ? formatNumber(day.windMax, 1) + " km/h" : "-")
            << " |\n";
    }
    return out.str();
}

}  // namespace weather
