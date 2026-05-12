#include <algorithm>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <mutex>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

namespace fs = std::filesystem;


static const std::set<std::string> AUDIO_EXT = {
    ".mp3", ".wav", ".flac", ".aac", ".ogg", ".wma", ".m4a",
    ".opus", ".aiff", ".ape", ".mka"};

static const std::set<std::string> VIDEO_EXT = {
    ".mp4", ".avi", ".mkv", ".mov", ".wmv", ".flv", ".webm",
    ".mpg", ".mpeg", ".m4v", ".3gp", ".ts", ".vob", ".rm",
    ".rmvb", ".divx", ".ogv"};

static const std::set<std::string> IMAGE_EXT = {
    ".jpg", ".jpeg", ".png", ".gif", ".bmp", ".tiff", ".tif",
    ".webp", ".svg", ".ico", ".heic", ".heif", ".raw", ".cr2",
    ".nef", ".arw", ".psd", ".xcf"};

struct Config {
    std::string directory;
    int interval{60}; 
    int port{1234};  
    bool writeFile{false}; 
};

struct ScanResult {
    std::vector<std::string> audio;
    std::vector<std::string> video;
    std::vector<std::string> images;
};

static ScanResult g_result;
static std::mutex g_mutex;
static std::atomic<bool> g_running{true};


static std::string toLower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), ::tolower);
    return s;
}

static std::string jsonEscape(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        switch (c) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n";  break;
            case '\r': out += "\\r";  break;
            case '\t': out += "\\t";  break;
            default:   out += c;      break;
        }
    }
    return out;
}

static std::string buildJson(const ScanResult& r) {
    auto arr = [](const std::vector<std::string>& v) -> std::string {
        std::string s = "[";
        for (size_t i = 0; i < v.size(); ++i) {
            if (i) s += ", ";
            s += "\"" + jsonEscape(v[i]) + "\"";
        }
        s += "]";
        return s;
    };

    std::string json;
    json += "{\n";
    json += "  \"audio\": "  + arr(r.audio)  + ",\n";
    json += "  \"video\": "  + arr(r.video)  + ",\n";
    json += "  \"images\": " + arr(r.images) + "\n";
    json += "}\n";
    return json;
}

static ScanResult scanDirectory(const std::string& dir) {
    ScanResult result;

    std::error_code ec;
    for (auto& entry : fs::recursive_directory_iterator(
             dir,
             fs::directory_options::skip_permission_denied,
             ec)) {
        if (!entry.is_regular_file(ec)) continue;

        std::string ext = toLower(entry.path().extension().string());
        std::string name = entry.path().filename().string();

        if (AUDIO_EXT.count(ext))       result.audio.push_back(name);
        else if (VIDEO_EXT.count(ext))  result.video.push_back(name);
        else if (IMAGE_EXT.count(ext))  result.images.push_back(name);
    }

    std::sort(result.audio.begin(),  result.audio.end());
    std::sort(result.video.begin(),  result.video.end());
    std::sort(result.images.begin(), result.images.end());

    return result;
}

static void scannerThread(const Config& cfg) {
    while (g_running) {
        std::cout << "[scanner] Scanning: " << cfg.directory << std::endl;

        ScanResult res = scanDirectory(cfg.directory);

        {
            std::lock_guard<std::mutex> lk(g_mutex);
            g_result = res;
        }

        std::cout << "[scanner] Found: "
                  << res.audio.size()  << " audio, "
                  << res.video.size()  << " video, "
                  << res.images.size() << " images." << std::endl;

        if (cfg.writeFile) {
            std::string path = cfg.directory + "/.media_files";
            std::ofstream ofs(path, std::ios::trunc);
            if (ofs) {
                std::lock_guard<std::mutex> lk(g_mutex);
                ofs << buildJson(g_result);
                std::cout << "[scanner] Written to " << path << std::endl;
            } else {
                std::cerr << "[scanner] Cannot write to " << path << std::endl;
            }
        }

        for (int i = 0; i < cfg.interval && g_running; ++i) {
            std::this_thread::sleep_for(std::chrono::seconds(1));
        }
    }
    std::cout << "[scanner] Thread stopped." << std::endl;
}

static void sendResponse(int clientFd, int status,
                         const std::string& contentType,
                         const std::string& body) {
    std::string statusLine;
    switch (status) {
        case 200: statusLine = "200 OK"; break;
        case 404: statusLine = "404 Not Found"; break;
        default:  statusLine = "500 Internal Server Error"; break;
    }

    std::ostringstream oss;
    oss << "HTTP/1.1 " << statusLine << "\r\n"
        << "Content-Type: " << contentType << "\r\n"
        << "Content-Length: " << body.size() << "\r\n"
        << "Connection: close\r\n"
        << "Access-Control-Allow-Origin: *\r\n"
        << "\r\n"
        << body;

    std::string response = oss.str();
    send(clientFd, response.c_str(), response.size(), 0);
}

static void handleClient(int clientFd) {
    char buf[4096] = {};
    ssize_t n = recv(clientFd, buf, sizeof(buf) - 1, 0);
    if (n <= 0) {
        close(clientFd);
        return;
    }

    std::string request(buf, n);
    std::string method, path;
    {
        std::istringstream ss(request);
        ss >> method >> path;
    }

    if (method == "GET" && path == "/media_files") {
        std::string json;
        {
            std::lock_guard<std::mutex> lk(g_mutex);
            json = buildJson(g_result);
        }
        sendResponse(clientFd, 200, "application/json; charset=utf-8", json);
    } else {
        std::string body = "{\"error\": \"Not found. Use GET /media_files\"}\n";
        sendResponse(clientFd, 404, "application/json; charset=utf-8", body);
    }

    close(clientFd);
}

static void httpServerThread(const Config& cfg) {
    int serverFd = socket(AF_INET, SOCK_STREAM, 0);
    if (serverFd < 0) {
        std::cerr << "[http] socket() failed: " << strerror(errno) << std::endl;
        return;
    }

    int opt = 1;
    setsockopt(serverFd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    struct timeval tv{};
    tv.tv_sec  = 1;
    tv.tv_usec = 0;
    setsockopt(serverFd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    sockaddr_in addr{};
    addr.sin_family      = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port        = htons(static_cast<uint16_t>(cfg.port));

    if (bind(serverFd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0) {
        std::cerr << "[http] bind() on port " << cfg.port
                  << " failed: " << strerror(errno) << std::endl;
        close(serverFd);
        return;
    }

    listen(serverFd, 16);
    std::cout << "[http] Listening on http://localhost:" << cfg.port
              << "/media_files" << std::endl;

    while (g_running) {
        sockaddr_in clientAddr{};
        socklen_t   clientLen = sizeof(clientAddr);
        int clientFd = accept(serverFd,
                              reinterpret_cast<sockaddr*>(&clientAddr),
                              &clientLen);
        if (clientFd < 0) {
            continue;
        }
        handleClient(clientFd);
    }

    close(serverFd);
    std::cout << "[http] Server stopped." << std::endl;
}

static void sigHandler(int /*sig*/) {
    g_running = false;
}

static void printHelp(const char* prog) {
    std::cout
        << "Usage: " << prog << " [options]\n"
        << "  -d <directory> Directory to scan (default: $HOME)\n"
        << "  -i <seconds> Scan interval in seconds (default: 60)\n"
        << "  -p <port> HTTP listen port (default: 1234)\n"
        << "  -f Also write .media_files JSON to the scanned directory\n"
        << "  -h Show this help\n"
        << "\n"
        << "The latest scan result is always available at:\n"
        << "  http://localhost:<port>/media_files\n";
}

int main(int argc, char* argv[]) {
    Config cfg;

    const char* home = getenv("HOME");
    cfg.directory = home ? home : ".";

    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "-h" || arg == "--help") {
            printHelp(argv[0]);
            return 0;
        } else if (arg == "-d" && i + 1 < argc) {
            cfg.directory = argv[++i];
        } else if (arg == "-i" && i + 1 < argc) {
            cfg.interval = std::max(1, std::stoi(argv[++i]));
        } else if (arg == "-p" && i + 1 < argc) {
            cfg.port = std::stoi(argv[++i]);
        } else if (arg == "-f") {
            cfg.writeFile = true;
        } else {
            std::cerr << "Unknown option: " << arg << "\n";
            printHelp(argv[0]);
            return 1;
        }
    }

    std::cout << "=== media_scanner ===\n"
              << "Directory : " << cfg.directory << "\n"
              << "Interval  : " << cfg.interval << "s\n"
              << "HTTP port : " << cfg.port << "\n"
              << "Write file: " << (cfg.writeFile ? "yes (.media_files)" : "no") << "\n"
              << "Press Ctrl+C to stop.\n\n";

    signal(SIGINT,  sigHandler);
    signal(SIGTERM, sigHandler);

    std::thread scanner(scannerThread, std::cref(cfg));

    std::thread httpServer(httpServerThread, std::cref(cfg));

    scanner.join();
    httpServer.join();

    std::cout << "Goodbye!\n";
    return 0;
}
