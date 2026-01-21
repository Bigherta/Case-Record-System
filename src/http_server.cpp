#include "../include/httplib.h"
#include "../include/storage.hpp"
#include "../include/user.hpp"
#include <algorithm>
#include <climits>
#include <ctime>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <cerrno>
#include <cstring>
#include <iostream>
#include <optional>
#include <atomic>
#include <chrono>
#include <random>
#include <regex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#if defined(__linux__)
#include <unistd.h>
#endif

#ifdef _WIN32
#include <windows.h>
#endif

#if defined(__APPLE__)
#include <mach-o/dyld.h>
#endif

namespace
{
long long now_ms()
{
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

std::string random_hex_token(std::size_t bytes)
{
    static const char *kHex = "0123456789abcdef";
    std::random_device rd;
    std::mt19937 gen(rd());
    std::uniform_int_distribution<int> dist(0, 255);
    std::string out;
    out.resize(bytes * 2);
    for (std::size_t i = 0; i < bytes; ++i)
    {
        const int v = dist(gen);
        out[i * 2] = kHex[(v >> 4) & 0xF];
        out[i * 2 + 1] = kHex[v & 0xF];
    }
    return out;
}

std::filesystem::path executable_dir()
{
#ifdef _WIN32
    std::wstring wbuf;
    wbuf.resize(32768);
    DWORD len = GetModuleFileNameW(nullptr, wbuf.data(), static_cast<DWORD>(wbuf.size()));
    if (len == 0)
        return std::filesystem::current_path();
    wbuf.resize(len);
    std::filesystem::path exe_path(wbuf);
    return exe_path.has_parent_path() ? exe_path.parent_path() : std::filesystem::current_path();
#elif defined(__linux__)
    std::string buf;
    buf.resize(4096);
    for (;;)
    {
        const ssize_t n = ::readlink("/proc/self/exe", buf.data(), buf.size());
        if (n < 0)
            return std::filesystem::current_path();
        if (static_cast<std::size_t>(n) < buf.size())
        {
            buf.resize(static_cast<std::size_t>(n));
            break;
        }
        buf.resize(buf.size() * 2);
    }
    std::filesystem::path exe_path(buf);
    return exe_path.has_parent_path() ? exe_path.parent_path() : std::filesystem::current_path();
#elif defined(__APPLE__)
    uint32_t size = 0;
    _NSGetExecutablePath(nullptr, &size);
    std::string buf;
    buf.resize(size + 1);
    if (_NSGetExecutablePath(buf.data(), &size) != 0)
        return std::filesystem::current_path();
    std::filesystem::path exe_path(buf.c_str());
    return exe_path.has_parent_path() ? exe_path.parent_path() : std::filesystem::current_path();
#else
    return std::filesystem::current_path();
#endif
}

std::optional<std::filesystem::path> resolve_web_dir()
{
    if (const char *override_dir = std::getenv("ARCHIVEDB_WEB_DIR"))
    {
        std::filesystem::path p(override_dir);
        if (std::filesystem::exists(p) && std::filesystem::is_directory(p))
            return std::filesystem::absolute(p);
    }

    const std::filesystem::path exe_dir = executable_dir();
    const std::filesystem::path cwd = std::filesystem::current_path();

    auto find_web_dir_in_candidates = [&]() -> std::optional<std::filesystem::path> {
        const std::filesystem::path candidates[] = {
            exe_dir / "web",
            exe_dir / ".." / "web",
            exe_dir / ".." / ".." / "web",
            cwd / "web",
            cwd / ".." / "web",
            cwd / ".." / ".." / "web",
        };

        for (const auto &cand: candidates)
        {
            std::error_code ec;
            if (std::filesystem::exists(cand, ec) && std::filesystem::is_directory(cand, ec))
            {
                // 至少确保主页存在，避免“找到了空目录”
                if (std::filesystem::exists(cand / "mainwindow.html", ec))
                    return std::filesystem::absolute(cand);
            }
        }
        return std::nullopt;
    };

#ifdef _WIN32
    // Windows: 优先使用 AppData\CaseDataSystem\Web
    {
        const std::filesystem::path app_base = windows_case_data_system_dir();
        const std::filesystem::path app_web = app_base / "Web";

        std::error_code ec;
        std::filesystem::create_directories(app_web, ec);

        if (std::filesystem::exists(app_web / "mainwindow.html", ec))
            return std::filesystem::absolute(app_web);

        // 如果 AppData 缺少 web 资源，则从随程序携带的 web/ 自动拷贝过去
        if (auto src_opt = find_web_dir_in_candidates())
        {
            const std::filesystem::path src = *src_opt;
            for (const auto &entry: std::filesystem::directory_iterator(src, ec))
            {
                if (ec)
                    break;
                if (!entry.is_regular_file(ec))
                    continue;
                const std::filesystem::path dst = app_web / entry.path().filename();
                if (std::filesystem::exists(dst, ec))
                    continue;
                std::filesystem::copy_file(entry.path(), dst, std::filesystem::copy_options::skip_existing, ec);
                ec.clear();
            }

            if (std::filesystem::exists(app_web / "mainwindow.html", ec))
                return std::filesystem::absolute(app_web);

            // 拷贝失败时至少让服务可用
            return src;
        }
    }
#endif

    return find_web_dir_in_candidates();
}

std::string json_escape(const std::string &in)
{
    std::string out;
    out.reserve(in.size() + 8);
    for (char ch: in)
    {
        switch (ch)
        {
            case '\\':
                out += "\\\\";
                break;
            case '"':
                out += "\\\"";
                break;
            case '\n':
                out += "\\n";
                break;
            case '\r':
                out += "\\r";
                break;
            case '\t':
                out += "\\t";
                break;
            default:
                out.push_back(ch);
                break;
        }
    }
    return out;
}

std::optional<std::string> find_string_field(const std::string &body, const std::string &key)
{
    const std::regex re("\\\"" + key + "\\\"\\s*:\\s*\\\"([^\\\"]*)\\\"");
    std::smatch m;
    if (std::regex_search(body, m, re))
        return m[1];
    return std::nullopt;
}

std::optional<bool> find_bool_field(const std::string &body, const std::string &key)
{
    const std::regex re("\\\"" + key + "\\\"\\s*:\\s*(true|false)");
    std::smatch m;
    if (std::regex_search(body, m, re))
        return m[1] == "true";
    return std::nullopt;
}

std::string date_to_string(const Date &d)
{
    std::ostringstream oss;
    oss << d;
    return oss.str();
}

std::string case_to_json(const Case &c)
{
    std::ostringstream oss;
    oss << "{\"case_id\":\"" << json_escape(c.get_case_id()) << "\",";
    oss << "\"client\":\"" << json_escape(c.get_client()) << "\",";
    oss << "\"counterpart\":\"" << json_escape(c.get_counterpart()) << "\",";
    oss << "\"third_party\":\"" << json_escape(c.get_third_party()) << "\",";
    oss << "\"assign_date\":\"" << json_escape(date_to_string(c.get_assign_date())) << "\",";
    oss << "\"judge_date\":\"" << json_escape(date_to_string(c.get_judge_date())) << "\",";
    oss << "\"timenode\":\"" << json_escape(c.get_timenode()) << "\",";
    oss << "\"is_closed\":" << (c.get_is_closed() ? "true" : "false") << "}";
    return oss.str();
}

bool is_logged_in(UserManager &userManager) { return userManager.getCurrentUser().privilegeLevel >= 1; }

bool is_valid_visible_ascii_no_quote(const std::string &s, std::size_t max_len)
{
    if (s.empty() || s.size() > max_len)
        return false;
    for (unsigned char ch: s)
    {
        if (ch < 33 || ch > 126 || ch == '"')
            return false;
    }
    return true;
}

std::string error_json(const std::string &msg)
{
    return std::string("{\"ok\":false,\"error\":\"") + json_escape(msg) + "\"}";
}

void apply_cors(httplib::Response &res)
{
    res.set_header("Access-Control-Allow-Origin", "*");
    res.set_header("Access-Control-Allow-Methods", "GET,POST,PUT,OPTIONS");
    res.set_header("Access-Control-Allow-Headers", "Content-Type");
    res.set_header("Access-Control-Max-Age", "86400");
}

void set_json(httplib::Response &res, const std::string &body, int status = 200)
{
    res.status = status;
    res.set_content(body, "application/json; charset=utf-8");
    apply_cors(res);
}
}

int server_main()
{
    httplib::Server svr;
    UserManager userManager;

    // A short-lived session id to associate the opened page with this process.
    const std::string session_id = random_hex_token(16);
    std::atomic<long long> last_ping{now_ms()};
    std::atomic<bool> got_any_ping{false};

#ifdef _WIN32
    // If this binary is built as a console app (debug/dev), hide the console.
    if (HWND hwnd = GetConsoleWindow())
        ShowWindow(hwnd, SW_HIDE);
#endif

    // 健康检查路由：方便前端/探针确认服务存活
    svr.Get("/health", [](const httplib::Request &, httplib::Response &res) {
        set_json(res, "{\"ok\":true,\"msg\":\"server alive\"}");
    });

    // 页面存活心跳：前端定期 ping，长时间无 ping 则服务自动退出。
    auto handle_ping = [&](const httplib::Request &req, httplib::Response &res) {
        const std::string sid = req.get_param_value("sid");
        if (sid.empty() || sid != session_id)
        {
            set_json(res, error_json("invalid session"), 403);
            return;
        }
        last_ping.store(now_ms(), std::memory_order_relaxed);
        got_any_ping.store(true, std::memory_order_relaxed);
        set_json(res, "{\"ok\":true}");
    };
    svr.Get("/api/ping", handle_ping);
    svr.Post("/api/ping", handle_ping);

    // 尝试在关闭/刷新时尽快通知后端（浏览器可能不保证触发）
    svr.Post("/api/bye", [&](const httplib::Request &req, httplib::Response &res) {
        const std::string sid = req.get_param_value("sid");
        if (sid.empty() || sid != session_id)
        {
            set_json(res, error_json("invalid session"), 403);
            return;
        }
        // Let the monitor thread observe timeout and stop the server.
        last_ping.store(0, std::memory_order_relaxed);
        got_any_ping.store(true, std::memory_order_relaxed);
        set_json(res, "{\"ok\":true}");
    });

    // 自动寻找 web 目录（Release 部署时优先以可执行文件所在目录为基准）
    const auto web_dir_opt = resolve_web_dir();
    const std::string web_dir = web_dir_opt ? web_dir_opt->string() : std::string();

    if (!web_dir.empty())
    {
        std::cout << "Serving static files from: " << web_dir << std::endl;
        // 未命中路由时，自动从 web_dir 提供静态文件（例如 /mainwindow.html）
        svr.set_base_dir(web_dir.c_str());
    }
    else
    {
        std::cerr << "Warning: web directory not found. You can set ARCHIVEDB_WEB_DIR to override." << std::endl;
        std::cerr << "         Expected a folder containing mainwindow.html next to the server binary (e.g. ./web)." << std::endl;
    #ifdef _WIN32
        std::cerr << "         Or place it under %LOCALAPPDATA%\\CaseDataSystem\\Web\\mainwindow.html." << std::endl;
    #endif
    }

    // 访问根目录自动跳转到主页
    svr.Get("/", [web_dir](const httplib::Request &, httplib::Response &res) {
        if (web_dir.empty())
        {
            res.status = 500;
            res.set_content(
                "Static web folder not found. Put a 'web' folder next to the server executable or set ARCHIVEDB_WEB_DIR.",
                "text/plain; charset=utf-8");
            return;
        }

        const std::filesystem::path html_path = std::filesystem::path(web_dir) / "mainwindow.html";
        std::ifstream file(html_path, std::ios::binary);
        if (file.is_open())
        {
            std::stringstream buffer;
            buffer << file.rdbuf();
            res.set_content(buffer.str(), "text/html; charset=utf-8");
        }
        else
        {
            res.status = 404;
            res.set_content("mainwindow.html not found", "text/plain; charset=utf-8");
        }
    });

    // 全局 OPTIONS 预检
    svr.Options(".*", [](const httplib::Request &, httplib::Response &res) {
        apply_cors(res);
        res.status = 204;
    });

    svr.Post("/api/login", [&](const httplib::Request &req, httplib::Response &res) {
        auto user = find_string_field(req.body, "user");
        auto pass = find_string_field(req.body, "password");
        if (!user || !pass)
        {
            set_json(res, error_json("missing user or password"), 400);
            return;
        }
        if (!userManager.login(*user, *pass))
        {
            set_json(res, error_json("login failed"), 401);
            return;
        }
        set_json(res, "{\"ok\":true}");
    });

    svr.Post("/api/logout", [&](const httplib::Request &, httplib::Response &res) {
        userManager.logout();
        set_json(res, "{\"ok\":true}");
    });

    svr.Post("/api/passwd", [&](const httplib::Request &req, httplib::Response &res) {
        if (!is_logged_in(userManager))
        {
            set_json(res, error_json("not logged in"), 401);
            return;
        }

        auto old_pass = find_string_field(req.body, "old_password").value_or("");
        auto new_pass = find_string_field(req.body, "new_password");
        
        if (!new_pass)
        {
            set_json(res, error_json("missing new_password"), 400);
            return;
        }

        // 默认只修改 root 密码
        if (userManager.passwd("root", old_pass, *new_pass))
        {
            set_json(res, "{\"ok\":true}");
        }
        else
        {
            set_json(res, error_json("change password failed"), 400);
        }
    });

    svr.Get("/api/cases", [&](const httplib::Request &req, httplib::Response &res) {
        if (!is_logged_in(userManager))
        {
            set_json(res, error_json("not logged in"), 401);
            return;
        }

        auto now_date = []() -> Date {
            std::time_t t = std::time(nullptr);
            std::tm tm{};
#ifdef _WIN32
            localtime_s(&tm, &t);
#else
            localtime_r(&t, &tm);
#endif
            return Date(tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday);
        }();

        int dis_time = INT_MAX;
        if (req.has_param("dis_time"))
        {
            try
            {
                dis_time = std::stoi(req.get_param_value("dis_time"));
            }
            catch (...)
            {
                set_json(res, error_json("invalid dis_time"), 400);
                return;
            }
        }

        std::vector<Case> result;
        
        std::string query_case_id;
        if (req.has_param("case_id")) query_case_id = req.get_param_value("case_id");

        std::string query_name;
        if (req.has_param("name")) query_name = req.get_param_value("name");

        auto case_match_name = [](const Case &cs, const std::string &name) -> bool {
            if (name.empty())
                return true;

            const std::string client = cs.get_client();
            const std::string counterpart = cs.get_counterpart();
            const std::string third_party = cs.get_third_party();

            // 前端提示“支持部分匹配”，此处采用子串匹配
            return (client.find(name) != std::string::npos) || (counterpart.find(name) != std::string::npos) ||
                   (third_party.find(name) != std::string::npos);
        };

        if (!query_case_id.empty() && !query_name.empty())
        {
            const std::string &case_id = query_case_id;
            const std::string &name = query_name;
            storage<IdTag> st("case_id");
            if (st.Find(case_id))
            {
                Case cs = st.Copy(case_id);
                if ((now_date - cs.get_judge_date()) <= dis_time && case_match_name(cs, name))
                    result.push_back(cs);
            }
        }
        else if (!query_case_id.empty())
        {
            const std::string &case_id = query_case_id;
            storage<IdTag> st("case_id");
            if (st.Find(case_id))
                result.push_back(st.Copy(case_id));
        }
        else if (!query_name.empty())
        {
            const std::string &name = query_name;
            // 前端提示“支持部分匹配”：这里采用子串匹配。
            // 由于现有 Client/Counter/ThirdParty 索引为“精确键”，无法直接支持子串查询，
            // 因此先收集符合 dis_time 的案件，再按字段子串过滤。
            storage<IdTag> st("case_id");
            st.Collect(result, dis_time);
            result.erase(std::remove_if(result.begin(), result.end(), [&](const Case &cs) {
                             return !case_match_name(cs, name);
                         }),
                         result.end());
        }
        else
        {
            storage<IdTag> st("case_id");
            st.Collect(result, dis_time);
        }

        std::sort(result.begin(), result.end());
        result.erase(std::unique(result.begin(), result.end()), result.end());

        std::ostringstream oss;
        oss << "{\"cases\":[";
        for (std::size_t i = 0; i < result.size(); ++i)
        {
            if (i)
                oss << ',';
            oss << case_to_json(result[i]);
        }
        oss << "]}";
        set_json(res, oss.str());
    });

    svr.Post("/api/select", [&](const httplib::Request &req, httplib::Response &res) {
        if (!is_logged_in(userManager))
        {
            set_json(res, error_json("not logged in"), 401);
            return;
        }
        auto case_id_opt = find_string_field(req.body, "case_id");
        if (!case_id_opt)
        {
            set_json(res, error_json("missing case_id"), 400);
            return;
        }
        const std::string case_id = *case_id_opt;
        if (!is_valid_visible_ascii_no_quote(case_id, 60))
        {
            set_json(res, error_json("invalid case_id"), 400);
            return;
        }

        storage<IdTag> st("case_id");
        if (!st.Find(case_id))
            st.Insert(Case(case_id));
        userManager.getSelectedCaseId() = case_id;

        set_json(res, std::string("{\"ok\":true,\"selected\":\"") + json_escape(case_id) + "\"}");
    });

    svr.Put("/api/case", [&](const httplib::Request &req, httplib::Response &res) {
        if (!is_logged_in(userManager) || !userManager.is_valid_to_getSelectedCaseId())
        {
            set_json(res, error_json("not logged in"), 401);
            return;
        }

        const std::string selected = userManager.getSelectedCaseId();
        if (selected.empty())
        {
            set_json(res, error_json("no case selected"), 400);
            return;
        }

        const std::string case_id = find_string_field(req.body, "case_id").value_or("");
        const std::string client = find_string_field(req.body, "client").value_or("");
        const std::string counterpart = find_string_field(req.body, "counterpart").value_or("");
        const std::string third_party = find_string_field(req.body, "third_party").value_or("");
        const std::string assign_date = find_string_field(req.body, "assign_date").value_or("");
        const std::string judge_date = find_string_field(req.body, "judge_date").value_or("");
        const std::string timenode = find_string_field(req.body, "timenode").value_or("");
        const auto is_closed_opt = find_bool_field(req.body, "is_closed");
        const std::string is_closed = is_closed_opt.has_value() ? (is_closed_opt.value() ? "1" : "0") : "";

        if (!storage<IdTag>::modify_case(case_id, client, counterpart, third_party, assign_date, judge_date, timenode,
                                         is_closed, selected))
        {
            set_json(res, error_json("modify failed"), 400);
            return;
        }

        if (!case_id.empty())
            userManager.getSelectedCaseId() = case_id;

        storage<IdTag> st("case_id");
        const Case updated = st.Copy(userManager.getSelectedCaseId());
        set_json(res, case_to_json(updated));
    });


    // Bind first so we can open browser while the server runs in a background thread.
    const int port = 8081;
    if (!svr.bind_to_port("0.0.0.0", port))
    {
        std::cerr << "Error: Failed to bind server on 0.0.0.0:" << port << ". Errno: " << strerror(errno) << std::endl;
        return 1;
    }

    std::cout << "HTTP server listening on http://127.0.0.1:" << port << " (bound to 0.0.0.0)" << std::endl;

    std::thread server_thread([&]() {
        svr.listen_after_bind();
    });

    // Auto-open the UI page.
    {
        const std::string url = std::string("http://127.0.0.1:") + std::to_string(port) + "/?sid=" + session_id;
#ifdef _WIN32
        ShellExecuteA(nullptr, "open", url.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
#elif defined(__APPLE__)
    const int rc = std::system((std::string("open ") + url).c_str());
    (void)rc;
#else
    const int rc = std::system((std::string("xdg-open ") + url + " >/dev/null 2>&1").c_str());
    (void)rc;
#endif
    }

    // Monitor for page close (best-effort): if the browser stops pinging for a while, stop the server.
    const long long start_ms = now_ms();
    const long long wait_first_ping_ms = 120000; // allow user time to open page
    const long long idle_exit_ms = 45000;        // close after 45s without heartbeat

    for (;;)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(1000));

        // If server already stopped externally, exit.
        if (!svr.is_running())
            break;

        const long long now = now_ms();
        const bool seen = got_any_ping.load(std::memory_order_relaxed);
        const long long last = last_ping.load(std::memory_order_relaxed);

        if (!seen)
        {
            if (now - start_ms > wait_first_ping_ms)
            {
                svr.stop();
                break;
            }
            continue;
        }

        // last==0 means /api/bye was received.
        if (last == 0 || (now - last) > idle_exit_ms)
        {
            svr.stop();
            break;
        }
    }

    if (server_thread.joinable())
        server_thread.join();

    return 0;
}

int main()
{
    return server_main();
}

#ifdef _WIN32
int WINAPI WinMain(HINSTANCE, HINSTANCE, LPSTR, int)
{
    return server_main();
}
#endif
