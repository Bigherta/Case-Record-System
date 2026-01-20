#include "../web/httplib.h"
#include "../include/storage.hpp"
#include "../include/user.hpp"
#include <algorithm>
#include <climits>
#include <filesystem>
#include <fstream>
#include <cerrno>
#include <cstring>
#include <iostream>
#include <optional>
#include <regex>
#include <sstream>
#include <string>
#include <vector>

namespace
{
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
    res.set_content(body, "application/json");
    apply_cors(res);
}
}

int main()
{
    httplib::Server svr;
    UserManager userManager;

    // 健康检查路由：方便前端/探针确认服务存活
    svr.Get("/health", [](const httplib::Request &, httplib::Response &res) {
        set_json(res, "{\"ok\":true,\"msg\":\"server alive\"}");
    });

    // 自动寻找 web 目录
    std::string web_dir = "./web";
    if (!std::filesystem::exists(web_dir)) {
        web_dir = "../web";
        if (!std::filesystem::exists(web_dir)) {
            web_dir = "../../web";
        }
    }
    
    std::cout << "Serving static files from: " << std::filesystem::absolute(web_dir) << std::endl;

    // 访问根目录自动跳转到主页
    svr.Get("/", [web_dir](const httplib::Request &, httplib::Response &res) {
        std::string html_path = web_dir + "/mainwindow.html";
        std::ifstream file(html_path, std::ios::binary);
        if (file.is_open()) {
            std::stringstream buffer;
            buffer << file.rdbuf();
            res.set_content(buffer.str(), "text/html; charset=utf-8");
        } else {
            res.status = 404;
            res.set_content("mainwindow.html not found", "text/plain");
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

        if (!query_case_id.empty())
        {
            const std::string &case_id = query_case_id;
            storage<IdTag> st("case_id");
            if (st.Find(case_id))
                result.push_back(st.Copy(case_id));
        }
        else if (!query_name.empty())
        {
            const std::string &name = query_name;
            storage<ClientTag> a(name);
            storage<CounterTag> b(name);
            storage<ThirdPartyTag> c(name);
            a.Collect(result, dis_time);
            b.Collect(result, dis_time);
            c.Collect(result, dis_time);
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

    std::cout << "HTTP server listening on http://0.0.0.0:8081" << std::endl;
    if (!svr.listen("0.0.0.0", 8081)) {
        std::cerr << "Error: Failed to start server on 0.0.0.0:8081. Errno: " << strerror(errno) << std::endl;
        return 1;
    }
    return 0;
}
