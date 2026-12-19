#include <algorithm>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstring>
#include <ctime>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
    #ifndef WIN32_LEAN_AND_MEAN
        #define WIN32_LEAN_AND_MEAN
    #endif
    #include <winsock2.h>
    #include <ws2tcpip.h>
    #include <windows.h>
    #include <conio.h>
    #pragma comment(lib, "ws2_32.lib")
    using SocketType = SOCKET;
    using SockLenType = int;
    using PortType = USHORT;
    #define CLOSE_SOCKET closesocket
    #define INVALID_SOCK INVALID_SOCKET
    #define LAST_SOCK_ERR() WSAGetLastError()
#else
    #include <arpa/inet.h>
    #include <cerrno>
    #include <sys/socket.h>
    #include <unistd.h>
    using SocketType = int;
    using SockLenType = socklen_t;
    using PortType = uint16_t;
    #define CLOSE_SOCKET close
    #define INVALID_SOCK -1
    #define LAST_SOCK_ERR() errno
#endif

namespace {

const char* C_RESET   = "\033[0m";
const char* C_CYAN    = "\033[36m";
const char* C_GREEN   = "\033[32m";
const char* C_YELLOW  = "\033[33m";
const char* C_BLUE    = "\033[34m";
const char* C_MAGENTA = "\033[35m";
const char* C_RED     = "\033[31m";
const char* C_WHITE   = "\033[97m";
const char* C_DIM     = "\033[90m";
const char* C_BOLD    = "\033[1m";

const std::vector<std::string> LOGO_COLORS = {
    "cyan", "green", "yellow", "blue", "magenta", "red", "white"
};

enum class KeyAction {
    None,
    Up,
    Down,
    Enter,
    Back,
    Reset,
    Save,
    Custom,
    Digit1,
    Digit2,
    Digit3,
    Digit4,
    Digit5,
    Digit6,
    Digit7,
    Digit8,
    Digit9
};

struct AppSettings {
    std::string listen_ip = "0.0.0.0";
    int local_port = 8080;
    std::string target_ip = "127.0.0.1";
    int target_port = 3000;
    int buffer_kb = 8;
    int backlog = 32;
    bool log_connections = true;
    bool log_to_file = false;
    std::string log_file = "astral.log";
    bool reuse_addr = true;
    bool tcp_nodelay = true;
    std::string logo_color = "cyan";
};

std::mutex g_log_mutex;
std::ofstream g_log_stream;
std::atomic<bool> g_running{false};
std::atomic<SocketType> g_listen_sock{INVALID_SOCK};
std::atomic<uint64_t> g_total_connections{0};
std::atomic<uint64_t> g_active_connections{0};
std::atomic<uint64_t> g_bytes_forwarded{0};

const char* logo_ansi_code(const std::string& name) {
    if (name == "green") return C_GREEN;
    if (name == "yellow") return C_YELLOW;
    if (name == "blue") return C_BLUE;
    if (name == "magenta") return C_MAGENTA;
    if (name == "red") return C_RED;
    if (name == "white") return C_WHITE;
    return C_CYAN;
}

std::string next_logo_color(const std::string& current) {
    auto it = std::find(LOGO_COLORS.begin(), LOGO_COLORS.end(), current);
    if (it == LOGO_COLORS.end()) return LOGO_COLORS.front();
    size_t idx = static_cast<size_t>(std::distance(LOGO_COLORS.begin(), it));
    return LOGO_COLORS[(idx + 1) % LOGO_COLORS.size()];
}

void enable_ansi_colors() {
#ifdef _WIN32
    HANDLE hOut = GetStdHandle(STD_OUTPUT_HANDLE);
    if (hOut == INVALID_HANDLE_VALUE) return;
    DWORD mode = 0;
    if (!GetConsoleMode(hOut, &mode)) return;
    SetConsoleMode(hOut, mode | ENABLE_VIRTUAL_TERMINAL_PROCESSING);
#endif
}

void clear_screen() {
    std::cout << "\033[2J\033[3J\033[H" << std::flush;
}

void set_cursor_visible(bool visible) {
    std::cout << (visible ? "\033[?25h" : "\033[?25l") << std::flush;
}

void handle_sigint(int) {
    g_running.store(false);
    SocketType s = g_listen_sock.exchange(INVALID_SOCK);
    if (s != INVALID_SOCK) {
        shutdown(s, 2);
        CLOSE_SOCKET(s);
    }
}

std::string timestamp_now() {
    auto now = std::chrono::system_clock::now();
    std::time_t t = std::chrono::system_clock::to_time_t(now);
    std::tm tm_buf{};
#ifdef _WIN32
    localtime_s(&tm_buf, &t);
#else
    localtime_r(&t, &tm_buf);
#endif
    std::ostringstream oss;
    oss << std::put_time(&tm_buf, "%H:%M:%S");
    return oss.str();
}

std::string format_bytes(uint64_t bytes) {
    const char* units[] = {"B", "KB", "MB", "GB"};
    double val = static_cast<double>(bytes);
    int idx = 0;
    while (val >= 1024.0 && idx < 3) {
        val /= 1024.0;
        ++idx;
    }
    std::ostringstream oss;
    oss << std::fixed << std::setprecision(idx == 0 ? 0 : 2) << val << " " << units[idx];
    return oss.str();
}

std::string format_duration(long long seconds) {
    long long h = seconds / 3600;
    long long m = (seconds % 3600) / 60;
    long long s = seconds % 60;
    std::ostringstream oss;
    if (h > 0) oss << h << "h ";
    if (m > 0 || h > 0) oss << m << "m ";
    oss << s << "s";
    return oss.str();
}

void configure_log_file(const AppSettings& cfg) {
    std::lock_guard<std::mutex> lock(g_log_mutex);
    if (g_log_stream.is_open()) {
        g_log_stream.close();
    }
    if (cfg.log_to_file && !cfg.log_file.empty()) {
        g_log_stream.open(cfg.log_file, std::ios::app);
    }
}

void log_msg(const AppSettings& cfg, const std::string& color, const std::string& msg, bool force = false) {
    if (!cfg.log_connections && !force) return;
    std::string stamp = timestamp_now();
    std::lock_guard<std::mutex> lock(g_log_mutex);
    std::cout << C_DIM << "[" << stamp << "]" << C_RESET << " "
              << color << msg << C_RESET << "\n";
    if (g_log_stream.is_open()) {
        g_log_stream << "[" << stamp << "] " << msg << "\n";
        g_log_stream.flush();
    }
}

std::string trim(const std::string& s) {
    size_t start = s.find_first_not_of(" \t\r\n");
    if (start == std::string::npos) return "";
    size_t end = s.find_last_not_of(" \t\r\n");
    return s.substr(start, end - start + 1);
}

std::string to_lower(std::string s) {
    for (char& c : s) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return s;
}

std::string mode_label(const std::string& listen_ip) {
    if (listen_ip == "127.0.0.1") return "Local Device (127.0.0.1)";
    if (listen_ip == "0.0.0.0") return "Local Wi-Fi (0.0.0.0)";
    return "Custom (" + listen_ip + ")";
}

std::string toggle_label(bool enabled) {
    return enabled ? (std::string(C_GREEN) + "ON" + C_RESET) : (std::string(C_DIM) + "OFF" + C_RESET);
}

KeyAction read_key_action() {
#ifdef _WIN32
    int ch = _getch();
    if (ch == 0 || ch == 224) {
        int ext = _getch();
        if (ext == 72) return KeyAction::Up;
        if (ext == 80) return KeyAction::Down;
        return KeyAction::None;
    }
    if (ch == '\r' || ch == '\n') return KeyAction::Enter;
    if (ch == 27) return KeyAction::Back;
    if (ch == 'q' || ch == 'Q') return KeyAction::Back;
    if (ch == 's' || ch == 'S') return KeyAction::Save;
    if (ch == 'r' || ch == 'R') return KeyAction::Reset;
    if (ch == 'c' || ch == 'C') return KeyAction::Custom;
    if (ch == '1') return KeyAction::Digit1;
    if (ch == '2') return KeyAction::Digit2;
    if (ch == '3') return KeyAction::Digit3;
    if (ch == '4') return KeyAction::Digit4;
    if (ch == '5') return KeyAction::Digit5;
    if (ch == '6') return KeyAction::Digit6;
    if (ch == '7') return KeyAction::Digit7;
    if (ch == '8') return KeyAction::Digit8;
    if (ch == '9') return KeyAction::Digit9;
    return KeyAction::None;
#else
    char c = 0;
    if (read(STDIN_FILENO, &c, 1) <= 0) return KeyAction::None;
    if (c == '\n' || c == '\r') return KeyAction::Enter;
    if (c == 'q' || c == 'Q') return KeyAction::Back;
    if (c == 's' || c == 'S') return KeyAction::Save;
    if (c == 'r' || c == 'R') return KeyAction::Reset;
    if (c == 'c' || c == 'C') return KeyAction::Custom;
    if (c == '1') return KeyAction::Digit1;
    if (c == '2') return KeyAction::Digit2;
    if (c == '3') return KeyAction::Digit3;
    if (c == '4') return KeyAction::Digit4;
    if (c == '5') return KeyAction::Digit5;
    if (c == '6') return KeyAction::Digit6;
    if (c == '7') return KeyAction::Digit7;
    if (c == '8') return KeyAction::Digit8;
    if (c == '9') return KeyAction::Digit9;
    if (c == '\033') {
        char seq[2]{};
        if (read(STDIN_FILENO, &seq[0], 1) > 0 && read(STDIN_FILENO, &seq[1], 1) > 0) {
            if (seq[0] == '[') {
                if (seq[1] == 'A') return KeyAction::Up;
                if (seq[1] == 'B') return KeyAction::Down;
            }
        }
        return KeyAction::Back;
    }
    return KeyAction::None;
#endif
}

std::string detect_lan_ip() {
    SocketType s = socket(AF_INET, SOCK_DGRAM, 0);
    if (s == INVALID_SOCK) return "";

    sockaddr_in remote{};
    remote.sin_family = AF_INET;
    remote.sin_port = htons(53);
    in_addr dst{};
    inet_pton(AF_INET, "8.8.8.8", &dst);
    remote.sin_addr = dst;

    std::string ip;
    if (connect(s, reinterpret_cast<sockaddr*>(&remote), sizeof(remote)) == 0) {
        sockaddr_in local{};
        SockLenType len = sizeof(local);
        if (getsockname(s, reinterpret_cast<sockaddr*>(&local), &len) == 0) {
            char buf[INET_ADDRSTRLEN]{};
            const void* src = static_cast<const void*>(&local.sin_addr);
            if (inet_ntop(AF_INET, src, buf, sizeof(buf))) {
                ip = buf;
            }
        }
    }
    CLOSE_SOCKET(s);
    return ip;
}

bool check_target_reachable(const std::string& ip, int port) {
    SocketType s = socket(AF_INET, SOCK_STREAM, 0);
    if (s == INVALID_SOCK) return false;

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(static_cast<PortType>(port));
    in_addr dst{};
    if (inet_pton(AF_INET, ip.c_str(), &dst) <= 0) {
        CLOSE_SOCKET(s);
        return false;
    }
    addr.sin_addr = dst;

    bool ok = (connect(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0);
    CLOSE_SOCKET(s);
    return ok;
}

bool save_settings(const std::string& path, const AppSettings& cfg) {
    std::ofstream out(path);
    if (!out) return false;
    out << "listen_ip=" << cfg.listen_ip << "\n"
        << "local_port=" << cfg.local_port << "\n"
        << "target_ip=" << cfg.target_ip << "\n"
        << "target_port=" << cfg.target_port << "\n"
        << "buffer_kb=" << cfg.buffer_kb << "\n"
        << "backlog=" << cfg.backlog << "\n"
        << "log_connections=" << (cfg.log_connections ? 1 : 0) << "\n"
        << "log_to_file=" << (cfg.log_to_file ? 1 : 0) << "\n"
        << "log_file=" << cfg.log_file << "\n"
        << "reuse_addr=" << (cfg.reuse_addr ? 1 : 0) << "\n"
        << "tcp_nodelay=" << (cfg.tcp_nodelay ? 1 : 0) << "\n"
        << "logo_color=" << cfg.logo_color << "\n";
    return out.good();
}

bool load_settings(const std::string& path, AppSettings& cfg) {
    std::ifstream in(path);
    if (!in) return false;
    std::string line;
    while (std::getline(in, line)) {
        auto eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string key = trim(line.substr(0, eq));
        std::string val = trim(line.substr(eq + 1));
        try {
            if (key == "listen_ip") cfg.listen_ip = val;
            else if (key == "local_port") cfg.local_port = std::stoi(val);
            else if (key == "target_ip") cfg.target_ip = val;
            else if (key == "target_port") cfg.target_port = std::stoi(val);
            else if (key == "buffer_kb") cfg.buffer_kb = std::stoi(val);
            else if (key == "backlog") cfg.backlog = std::stoi(val);
            else if (key == "log_connections") cfg.log_connections = (val == "1" || to_lower(val) == "true");
            else if (key == "log_to_file") cfg.log_to_file = (val == "1" || to_lower(val) == "true");
            else if (key == "log_file") cfg.log_file = val;
            else if (key == "reuse_addr") cfg.reuse_addr = (val == "1" || to_lower(val) == "true");
            else if (key == "tcp_nodelay") cfg.tcp_nodelay = (val == "1" || to_lower(val) == "true");
            else if (key == "logo_color") {
                std::string low = to_lower(val);
                if (std::find(LOGO_COLORS.begin(), LOGO_COLORS.end(), low) != LOGO_COLORS.end()) {
                    cfg.logo_color = low;
                }
            }
        } catch (...) {
        }
    }
    if (cfg.buffer_kb < 1) cfg.buffer_kb = 1;
    if (cfg.buffer_kb > 256) cfg.buffer_kb = 256;
    if (cfg.backlog < 1) cfg.backlog = 1;
    return true;
}

void print_banner(const AppSettings& cfg) {
    std::cout << logo_ansi_code(cfg.logo_color) << C_BOLD << R"(
    ___   ____________  ___    ____  ___    __
   /   | / ___/_  __/ /   |  / __ \/   |  / /
  / /| | \__ \ / /   / /| | / /_/ / /| | / /
 / ___ |___/ // /   / ___ |/ _, _/ ___ |/ /___
/_/  |_/____//_/   /_/  |_/_/ |_/_/  |_/_____/
)" << C_RESET << "\n";
}

int read_int_in_range(const std::string& prompt, int min_v, int max_v, int current) {
    set_cursor_visible(true);
    int result = current;
    while (true) {
        std::cout << prompt << " [" << current << "]: ";
        std::string line;
        if (!std::getline(std::cin, line)) {
            result = current;
            break;
        }
        line = trim(line);
        if (line.empty()) {
            result = current;
            break;
        }
        try {
            int v = std::stoi(line);
            if (v >= min_v && v <= max_v) {
                result = v;
                break;
            }
        } catch (...) {}
        std::cout << C_YELLOW << "Enter a number between " << min_v << " and " << max_v << ".\n" << C_RESET;
    }
    set_cursor_visible(false);
    return result;
}

std::string read_string_default(const std::string& prompt, const std::string& current) {
    set_cursor_visible(true);
    std::cout << prompt << " [" << current << "]: ";
    std::string line;
    std::string result = current;
    if (std::getline(std::cin, line)) {
        line = trim(line);
        if (!line.empty()) result = line;
    }
    set_cursor_visible(false);
    return result;
}

bool read_bool_default(const std::string& prompt, bool current) {
    set_cursor_visible(true);
    std::cout << prompt << " [" << (current ? "on" : "off") << "] (on/off): ";
    std::string line;
    bool result = current;
    if (std::getline(std::cin, line)) {
        line = to_lower(trim(line));
        if (line == "1" || line == "on" || line == "true" || line == "y" || line == "yes") result = true;
        else if (line == "0" || line == "off" || line == "false" || line == "n" || line == "no") result = false;
    }
    set_cursor_visible(false);
    return result;
}

void edit_setting_row(AppSettings& cfg, int idx) {
    switch (idx) {
        case 0:
            cfg.listen_ip = (cfg.listen_ip == "127.0.0.1") ? "0.0.0.0" : "127.0.0.1";
            break;
        case 1:
            cfg.local_port = read_int_in_range("Local port", 1, 65535, cfg.local_port);
            break;
        case 2:
            cfg.target_ip = read_string_default("Target IP", cfg.target_ip);
            break;
        case 3:
            cfg.target_port = read_int_in_range("Target port", 1, 65535, cfg.target_port);
            break;
        case 4:
            cfg.buffer_kb = read_int_in_range("Buffer size (KB)", 1, 256, cfg.buffer_kb);
            break;
        case 5:
            cfg.backlog = read_int_in_range("Listen backlog", 1, 1024, cfg.backlog);
            break;
        case 6:
            cfg.log_connections = read_bool_default("Log connections", cfg.log_connections);
            break;
        case 7:
            cfg.log_to_file = read_bool_default("Write log file", cfg.log_to_file);
            break;
        case 8:
            cfg.reuse_addr = read_bool_default("SO_REUSEADDR", cfg.reuse_addr);
            break;
        case 9:
            cfg.logo_color = next_logo_color(cfg.logo_color);
            break;
        case 10:
            cfg.listen_ip = read_string_default("Custom listen IP", cfg.listen_ip);
            break;
        default:
            break;
    }
}

void settings_menu(AppSettings& cfg, const std::string& cfg_path) {
    int selected = 0;
    std::string status;

    while (true) {
        clear_screen();
        print_banner(cfg);
        std::cout << C_CYAN << "--- Settings (" << cfg_path << ") ---" << C_RESET << "\n\n";

        const std::vector<std::pair<std::string, std::string>> rows = {
            {"Access Mode",      mode_label(cfg.listen_ip) + " [toggle]"},
            {"Local Port",       std::to_string(cfg.local_port)},
            {"Target IP",        cfg.target_ip},
            {"Target Port",      std::to_string(cfg.target_port)},
            {"Buffer Size (KB)", std::to_string(cfg.buffer_kb)},
            {"Listen Backlog",   std::to_string(cfg.backlog)},
            {"Log Connections",  toggle_label(cfg.log_connections)},
            {"Log to File",      toggle_label(cfg.log_to_file) + " (" + cfg.log_file + ")"},
            {"SO_REUSEADDR",     toggle_label(cfg.reuse_addr)},
            {"Logo Color",       std::string(logo_ansi_code(cfg.logo_color)) + C_BOLD + cfg.logo_color + C_RESET + " [cycle]"},
            {"Custom Listen IP", cfg.listen_ip}
        };

        for (size_t i = 0; i < rows.size(); ++i) {
            bool active = (static_cast<int>(i) == selected);
            std::string tag = (i == 10) ? "C" : std::to_string(i + 1);
            std::cout << (active ? (std::string(C_CYAN) + C_BOLD + " > ") : "   ")
                      << std::setw(2) << tag << ". " << std::left << std::setw(18) << rows[i].first << " : "
                      << rows[i].second << C_RESET << "\n";
        }

        std::cout << "\n" << C_DIM << "  Totals: " << g_total_connections.load() << " conns, "
                  << format_bytes(g_bytes_forwarded.load()) << " forwarded\n"
                  << "  [Up/Down] Move   [Enter] Edit/Toggle   [S] Save & back   [R] Reset   [Q/Esc] Back"
                  << C_RESET << "\n";

        if (!status.empty()) {
            std::cout << status << "\n";
            status.clear();
        }

        KeyAction action = read_key_action();
        if (action == KeyAction::Up) {
            selected = (selected - 1 + static_cast<int>(rows.size())) % static_cast<int>(rows.size());
        } else if (action == KeyAction::Down) {
            selected = (selected + 1) % static_cast<int>(rows.size());
        } else if (action == KeyAction::Enter) {
            edit_setting_row(cfg, selected);
        } else if (action == KeyAction::Digit1) { selected = 0; edit_setting_row(cfg, 0); }
        else if (action == KeyAction::Digit2) { selected = 1; edit_setting_row(cfg, 1); }
        else if (action == KeyAction::Digit3) { selected = 2; edit_setting_row(cfg, 2); }
        else if (action == KeyAction::Digit4) { selected = 3; edit_setting_row(cfg, 3); }
        else if (action == KeyAction::Digit5) { selected = 4; edit_setting_row(cfg, 4); }
        else if (action == KeyAction::Digit6) { selected = 5; edit_setting_row(cfg, 5); }
        else if (action == KeyAction::Digit7) { selected = 6; edit_setting_row(cfg, 6); }
        else if (action == KeyAction::Digit8) { selected = 7; edit_setting_row(cfg, 7); }
        else if (action == KeyAction::Digit9) { selected = 8; edit_setting_row(cfg, 8); }
        else if (action == KeyAction::Custom) { selected = 10; edit_setting_row(cfg, 10); }
        else if (action == KeyAction::Reset) {
            cfg = AppSettings{};
            status = std::string(C_YELLOW) + "Settings reset to defaults." + C_RESET;
        } else if (action == KeyAction::Save) {
            if (save_settings(cfg_path, cfg)) {
                configure_log_file(cfg);
                return;
            }
            status = std::string(C_RED) + "Failed to save " + cfg_path + "." + C_RESET;
        } else if (action == KeyAction::Back) {
            return;
        }
    }
}

void print_help(const AppSettings& cfg) {
    clear_screen();
    print_banner(cfg);
    std::cout << C_CYAN << "--- ASTRAL Help ---" << C_RESET << "\n\n"
              << "  Controls      : Use Up/Down arrows + Enter (or number keys).\n"
              << "  (1). Start    : Clear screen, keep ASTRAL logo, and start forwarding.\n"
              << "  (2). Settings : Toggle Local Device/Wi-Fi, logo color, log file, ports.\n"
              << "  (3). Help     : Show this guide.\n"
              << "  (4). Exit     : Close the application.\n\n"
              << "  Logo Colors   : cyan, green, yellow, blue, magenta, red, white.\n"
              << "  CLI Flags     : --start, --config <file>\n\n"
              << C_DIM << "  Press Enter or Q to return..." << C_RESET << "\n";

    while (true) {
        KeyAction action = read_key_action();
        if (action == KeyAction::Enter || action == KeyAction::Back) break;
    }
}

void forward_data(SocketType src, SocketType dest, size_t buf_size, std::atomic<uint64_t>* conn_bytes) {
    std::string buffer(buf_size, '\0');
    while (g_running.load()) {
        int bytes_received = recv(src, buffer.data(), static_cast<int>(buffer.size()), 0);
        if (bytes_received <= 0) break;

        int total_sent = 0;
        while (total_sent < bytes_received) {
            int sent = send(dest, buffer.data() + total_sent, bytes_received - total_sent, 0);
            if (sent <= 0) return;
            total_sent += sent;
        }
        uint64_t sent_u64 = static_cast<uint64_t>(total_sent);
        conn_bytes->fetch_add(sent_u64, std::memory_order_relaxed);
        g_bytes_forwarded.fetch_add(sent_u64, std::memory_order_relaxed);
    }
}

void handle_client(SocketType client_sock, std::string client_ip, AppSettings cfg) {
    g_total_connections.fetch_add(1, std::memory_order_relaxed);
    uint64_t active = g_active_connections.fetch_add(1, std::memory_order_relaxed) + 1;
    std::atomic<uint64_t> conn_bytes{0};

    if (cfg.tcp_nodelay) {
        int nodelay = 1;
        setsockopt(client_sock, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&nodelay), sizeof(nodelay));
    }

    log_msg(cfg, C_GREEN, "+ Connected: " + client_ip + " -> " + cfg.target_ip + ":" +
                          std::to_string(cfg.target_port) + " (active: " + std::to_string(active) + ")");

    SocketType target_sock = socket(AF_INET, SOCK_STREAM, 0);
    if (target_sock == INVALID_SOCK) {
        log_msg(cfg, C_RED, "Failed to create target socket (err " + std::to_string(LAST_SOCK_ERR()) + ").", true);
        CLOSE_SOCKET(client_sock);
        g_active_connections.fetch_sub(1, std::memory_order_relaxed);
        return;
    }

    if (cfg.tcp_nodelay) {
        int nodelay = 1;
        setsockopt(target_sock, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&nodelay), sizeof(nodelay));
    }

    sockaddr_in target_addr{};
    target_addr.sin_family = AF_INET;
    target_addr.sin_port = htons(static_cast<PortType>(cfg.target_port));

    in_addr addr_copy{};
    if (inet_pton(AF_INET, cfg.target_ip.c_str(), &addr_copy) <= 0) {
        log_msg(cfg, C_RED, "Invalid target IP: " + cfg.target_ip, true);
        CLOSE_SOCKET(target_sock);
        CLOSE_SOCKET(client_sock);
        g_active_connections.fetch_sub(1, std::memory_order_relaxed);
        return;
    }
    target_addr.sin_addr = addr_copy;

    if (connect(target_sock, reinterpret_cast<sockaddr*>(&target_addr), sizeof(target_addr)) < 0) {
        log_msg(cfg, C_YELLOW, "! Target unreachable: " + cfg.target_ip + ":" + std::to_string(cfg.target_port), true);
        CLOSE_SOCKET(target_sock);
        CLOSE_SOCKET(client_sock);
        g_active_connections.fetch_sub(1, std::memory_order_relaxed);
        return;
    }

    size_t buf_size = static_cast<size_t>(cfg.buffer_kb) * 1024;
    std::thread t1(forward_data, client_sock, target_sock, buf_size, &conn_bytes);
    std::thread t2(forward_data, target_sock, client_sock, buf_size, &conn_bytes);
    t1.join();
    t2.join();

    CLOSE_SOCKET(target_sock);
    CLOSE_SOCKET(client_sock);
    uint64_t remaining = g_active_connections.fetch_sub(1, std::memory_order_relaxed) - 1;
    log_msg(cfg, C_DIM, "- Disconnected: " + client_ip + " (" + format_bytes(conn_bytes.load()) +
                        ", active: " + std::to_string(remaining) + ")");
}

void run_forwarder(const AppSettings& cfg) {
    clear_screen();
    print_banner(cfg);
    configure_log_file(cfg);

    SocketType listen_sock = socket(AF_INET, SOCK_STREAM, 0);
    if (listen_sock == INVALID_SOCK) {
        log_msg(cfg, C_RED, "Failed to create listening socket (err " + std::to_string(LAST_SOCK_ERR()) + ").", true);
        return;
    }

    if (cfg.reuse_addr) {
        int opt = 1;
        setsockopt(listen_sock, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&opt), sizeof(opt));
    }

    sockaddr_in local_addr{};
    local_addr.sin_family = AF_INET;
    local_addr.sin_port = htons(static_cast<PortType>(cfg.local_port));

    in_addr bind_addr{};
    if (inet_pton(AF_INET, cfg.listen_ip.c_str(), &bind_addr) <= 0) {
        log_msg(cfg, C_RED, "Invalid listen IP: " + cfg.listen_ip, true);
        CLOSE_SOCKET(listen_sock);
        return;
    }
    local_addr.sin_addr = bind_addr;

    if (bind(listen_sock, reinterpret_cast<sockaddr*>(&local_addr), sizeof(local_addr)) < 0) {
        log_msg(cfg, C_RED, "Bind failed on " + cfg.listen_ip + ":" + std::to_string(cfg.local_port) +
                            " (err " + std::to_string(LAST_SOCK_ERR()) + ").", true);
        CLOSE_SOCKET(listen_sock);
        return;
    }

    if (listen(listen_sock, cfg.backlog) < 0) {
        log_msg(cfg, C_RED, "Listen failed (err " + std::to_string(LAST_SOCK_ERR()) + ").", true);
        CLOSE_SOCKET(listen_sock);
        return;
    }

    g_running.store(true);
    g_listen_sock.store(listen_sock);
    auto start_time = std::chrono::steady_clock::now();
    uint64_t conns_before = g_total_connections.load();
    uint64_t bytes_before = g_bytes_forwarded.load();

    std::cout << C_CYAN << "--- Forwarding Active ---" << C_RESET << "\n";
    log_msg(cfg, C_GREEN, "Mode   : " + mode_label(cfg.listen_ip), true);
    log_msg(cfg, C_GREEN, "Route  : " + cfg.listen_ip + ":" + std::to_string(cfg.local_port) +
                          " -> " + cfg.target_ip + ":" + std::to_string(cfg.target_port), true);
    std::cout << C_DIM << "  Local  : http://127.0.0.1:" << cfg.local_port << "/" << C_RESET << "\n";
    if (cfg.listen_ip == "0.0.0.0") {
        std::string lan = detect_lan_ip();
        if (!lan.empty()) {
            std::cout << C_CYAN << "  Wi-Fi  : http://" << lan << ":" << cfg.local_port << "/" << C_RESET << "\n";
        }
    }

    if (check_target_reachable(cfg.target_ip, cfg.target_port)) {
        log_msg(cfg, C_GREEN, "Target : Reachable", true);
    } else {
        log_msg(cfg, C_YELLOW, "Target : Not responding yet (" + cfg.target_ip + ":" + std::to_string(cfg.target_port) + ")", true);
    }
    std::cout << C_DIM << "Press Ctrl+C to stop and return to menu.\n\n" << C_RESET;

    while (g_running.load()) {
        sockaddr_in client_addr{};
        SockLenType client_len = sizeof(client_addr);
        SocketType client_sock = accept(listen_sock, reinterpret_cast<sockaddr*>(&client_addr), &client_len);
        if (client_sock == INVALID_SOCK) {
            if (!g_running.load()) break;
            log_msg(cfg, C_YELLOW, "Accept failed (err " + std::to_string(LAST_SOCK_ERR()) + ").", true);
            continue;
        }

        char ip_buf[INET_ADDRSTRLEN]{};
        const void* src_addr = static_cast<const void*>(&client_addr.sin_addr);
        inet_ntop(AF_INET, src_addr, ip_buf, sizeof(ip_buf));
        std::thread(handle_client, client_sock, std::string(ip_buf), cfg).detach();
    }

    SocketType leftover = g_listen_sock.exchange(INVALID_SOCK);
    if (leftover != INVALID_SOCK) {
        CLOSE_SOCKET(leftover);
    }

    auto elapsed = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - start_time).count();
    uint64_t session_conns = g_total_connections.load() - conns_before;
    uint64_t session_bytes = g_bytes_forwarded.load() - bytes_before;

    std::cout << "\n" << C_CYAN << "--- Session Summary ---" << C_RESET << "\n"
              << "  Uptime      : " << format_duration(elapsed) << "\n"
              << "  Connections : " << session_conns << "\n"
              << "  Transferred : " << format_bytes(session_bytes) << "\n"
              << C_DIM << "  Press Enter to return to menu..." << C_RESET << "\n";

    while (true) {
        KeyAction action = read_key_action();
        if (action == KeyAction::Enter || action == KeyAction::Back) break;
    }
}

}

int main(int argc, char* argv[]) {
    enable_ansi_colors();
    std::signal(SIGINT, handle_sigint);

#ifdef _WIN32
    WSADATA wsaData{};
    if (WSAStartup(MAKEWORD(2, 2), &wsaData) != 0) {
        std::cerr << "WSAStartup failed.\n";
        return 1;
    }
#endif

    std::string cfg_path = "port_forwarder.cfg";
    bool auto_start = false;

    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--start") auto_start = true;
        else if (arg == "--config" && i + 1 < argc) cfg_path = argv[++i];
    }

    AppSettings cfg;
    load_settings(cfg_path, cfg);

    if (auto_start) {
        run_forwarder(cfg);
        set_cursor_visible(true);
#ifdef _WIN32
        WSACleanup();
#endif
        return 0;
    }

    set_cursor_visible(false);
    const std::vector<std::string> menu_items = {
        "(1). Start",
        "(2). Settings",
        "(3). Help",
        "(4). Exit"
    };
    int selected = 0;

    while (true) {
        clear_screen();
        print_banner(cfg);
        std::cout << C_DIM << "  Mode: " << mode_label(cfg.listen_ip)
                  << " | " << cfg.local_port << " -> " << cfg.target_ip << ":" << cfg.target_port << C_RESET << "\n\n";

        for (size_t i = 0; i < menu_items.size(); ++i) {
            bool active = (static_cast<int>(i) == selected);
            std::cout << (active ? (std::string(logo_ansi_code(cfg.logo_color)) + C_BOLD + " > ") : "   ")
                      << menu_items[i] << C_RESET << "\n";
        }

        std::cout << "\n" << C_DIM << "  Use Up/Down arrows + Enter (or 1-4)" << C_RESET << "\n";

        KeyAction action = read_key_action();
        int choice = -1;

        if (action == KeyAction::Up) {
            selected = (selected - 1 + static_cast<int>(menu_items.size())) % static_cast<int>(menu_items.size());
            continue;
        }
        if (action == KeyAction::Down) {
            selected = (selected + 1) % static_cast<int>(menu_items.size());
            continue;
        }
        if (action == KeyAction::Enter) {
            choice = selected + 1;
        } else if (action == KeyAction::Digit1) { selected = 0; choice = 1; }
        else if (action == KeyAction::Digit2) { selected = 1; choice = 2; }
        else if (action == KeyAction::Digit3) { selected = 2; choice = 3; }
        else if (action == KeyAction::Digit4) { selected = 3; choice = 4; }
        else {
            continue;
        }

        if (choice == 1) {
            run_forwarder(cfg);
        } else if (choice == 2) {
            settings_menu(cfg, cfg_path);
        } else if (choice == 3) {
            print_help(cfg);
        } else if (choice == 4) {
            break;
        }
    }

    clear_screen();
    set_cursor_visible(true);
#ifdef _WIN32
    WSACleanup();
#endif
    return 0;
}