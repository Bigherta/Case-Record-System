#include "archive.hpp"
#include "httplib.h"
#include "parser.hpp"
#include <algorithm>
#include <csignal>
#include <cstdlib>
#include <iostream>
#include <sstream>

namespace
{
using namespace archive;
using Req = httplib::Request;
using Res = httplib::Response;
std::string env(const char *name, std::string fallback = {})
{
    auto value = std::getenv(name);
    return value && *value ? value : fallback;
}
void reply(Res &res, const Json &body, int status = 200)
{
    res.status = status;
    res.set_content(body.dump(), "application/json; charset=utf-8");
}
std::string token(const Req &req)
{
    std::istringstream in(req.get_header_value("Cookie"));
    for (std::string part; std::getline(in, part, ';');)
    {
        auto pos = part.find_first_not_of(" \t");
        if (pos != std::string::npos && part.compare(pos, 8, "archive=") == 0)
            return part.substr(pos + 8);
    }
    return {};
}
Json body(const Req &req)
{
    auto type = req.get_header_value("Content-Type");
    if (type.substr(0, type.find(';')) != "application/json")
        throw Failure(415, "需要 application/json");
    auto j = Json::parse(req.body, nullptr, false);
    if (!j.is_object())
        throw Failure(400, "无效的 JSON 对象");
    return j;
}
class LoginLimit
{
    using Clock = std::chrono::steady_clock;
    struct Attempts
    {
        unsigned count = 0;
        Clock::time_point start = Clock::now();
    };
    std::mutex lock;
    std::unordered_map<std::string, Attempts> attempts;

  public:
    void check(const std::string &address)
    {
        std::lock_guard guard(lock);
        auto now = Clock::now();
        if (attempts.size() > 1024)
            std::erase_if(attempts, [&](const auto &item)
                          { return now - item.second.start >= std::chrono::minutes(1); });
        auto &entry = attempts[address];
        if (now - entry.start >= std::chrono::minutes(1))
            entry = Attempts{};
        if (++entry.count > 30)
            throw Failure(429, "登录尝试过于频繁");
    }
    void success(const std::string &address)
    {
        std::lock_guard guard(lock);
        attempts.erase(address);
    }
};
int serve(Archive &db, const std::filesystem::path &exe)
{
    auto cert = env("ARCHIVEDB_TLS_CERT"), key = env("ARCHIVEDB_TLS_KEY");
    if (cert.empty() != key.empty())
        throw std::runtime_error("configure both TLS certificate and key");
    std::unique_ptr<httplib::Server> server;
    if (cert.empty())
        server = std::make_unique<httplib::Server>();
    else
        server = std::make_unique<httplib::SSLServer>(cert.c_str(), key.c_str());
    if (!server->is_valid())
        throw std::runtime_error("invalid TLS configuration");
    bool secure = !cert.empty() || env("ARCHIVEDB_PROXY_HTTPS") == "1";
    std::string scheme = secure ? "https://" : "http://";
    std::string cookie_flags = "; Path=/; HttpOnly; SameSite=Strict";
    if (secure)
        cookie_flags += "; Secure";
    server->set_payload_max_length(16384);
    server->new_task_queue = []
    {
        auto n = std::clamp(std::thread::hardware_concurrency(), 8U, 32U);
        return new httplib::ThreadPool(n, 4 * n);
    };
    server->set_default_headers(
        {{"Cache-Control", "no-store"},
         {"X-Content-Type-Options", "nosniff"},
         {"Referrer-Policy", "no-referrer"},
         {"Content-Security-Policy",
          "default-src 'self'; script-src 'self' 'unsafe-inline'; style-src 'self' 'unsafe-inline'; "
          "connect-src 'self'; frame-ancestors 'none'; base-uri 'none'"}});
    server->set_pre_routing_handler(
        [&](const Req &req, Res &res)
        {
            auto origin = req.get_header_value("Origin");
            if (!origin.empty() && origin != scheme + req.get_header_value("Host"))
            {
                reply(res, {{"error", "不允许跨来源请求"}}, 403);
                return httplib::Server::HandlerResponse::Handled;
            }
            return httplib::Server::HandlerResponse::Unhandled;
        });
    server->set_exception_handler(
        [](const Req &, Res &res, std::exception_ptr ep)
        {
            try
            {
                std::rethrow_exception(ep);
            }
            catch (const Failure &e)
            {
                reply(res, {{"error", e.what()}}, e.status);
            }
            catch (const Json::exception &)
            {
                reply(res, {{"error", "字段类型错误"}}, 400);
            }
            catch (const std::exception &e)
            {
                std::cerr << "archive: " << e.what() << '\n';
                reply(res, {{"error", "数据库操作失败"}}, 500);
            }
        });
    auto web = std::filesystem::path(env("ARCHIVEDB_WEB_DIR", (exe.parent_path() / "web").string()));
    if (!server->set_mount_point("/", web.string()) ||
        !std::filesystem::is_regular_file(web / "mainwindow.html"))
        throw std::runtime_error("missing web/mainwindow.html; set ARCHIVEDB_WEB_DIR");
    server->Get("/", [](const Req &, Res &r) { r.set_redirect("/mainwindow.html"); });
    server->Get("/health", [](const Req &, Res &r) { reply(r, {{"ok", true}}); });
    LoginLimit limit;
    server->Post("/api/login",
                 [&](const Req &req, Res &res)
                 {
                     limit.check(req.remote_addr);
                     auto j = body(req);
                     auto session = db.login(j.value("user", ""), j.value("password", ""));
                     limit.success(req.remote_addr);
                     res.set_header("Set-Cookie", "archive=" + session.token + cookie_flags);
                     reply(res, {{"ok", true}, {"level", session.level}});
                 });
    server->Post("/api/logout",
                 [&](const Req &req, Res &res)
                 {
                     db.logout(token(req));
                     res.set_header("Set-Cookie", "archive=; Max-Age=0" + cookie_flags);
                     reply(res, {{"ok", true}});
                 });
    auto get = [&](const char *path, std::string op)
    {
        server->Get(path,
                    [&, op](const Req &req, Res &res)
                    {
                        Json args = Json::object();
                        for (auto &[key, value] : req.params)
                            args[key] = value;
                        reply(res, db.call(token(req), op, args));
                    });
    };
    get("/api/session", "session");
    get("/api/case", "case");
    get("/api/cases", "cases");
    get("/api/snapshots", "snapshots");
    auto write = [&](std::string op)
    {
        return [&, op](const Req &req, Res &res)
        { reply(res, db.call(token(req), op, body(req), req.get_header_value("Idempotency-Key")),
                op == "create" ? 201 : 200); };
    };
    server->Post("/api/cases", write("create"));
    server->Post("/api/select", write("select"));
    server->Put("/api/case", write("update"));
    server->Delete("/api/case", write("delete"));
    server->Post("/api/passwd", write("passwd"));
    server->Post("/api/users", write("useradd"));
    server->Delete("/api/users", write("userdel"));
    server->Post("/api/snapshot", write("snapshot"));
    auto host = env("ARCHIVEDB_BIND", cert.empty() ? "127.0.0.1" : "0.0.0.0");
    auto port = std::stoi(env("ARCHIVEDB_PORT", "8081"));
    if (port < 1 || port > 65535 || !server->bind_to_port(host, port))
        throw std::runtime_error("cannot bind server");
    std::cout << "Case Archive: " << scheme << host << ':' << port << std::endl;
    return server->listen_after_bind() ? 0 : 1;
}
} // namespace
int main(int argc, char **argv)
{
    try
    {
        bool cli = argc == 2 && std::string_view(argv[1]) == "--cli";
        if (argc != 1 && !cli)
            throw std::runtime_error("usage: server [--cli]");
#ifdef SIGPIPE
        // OpenSSL can write to a keep-alive socket just as the voter closes it.
        // Let the cluster client reconnect even in CLI mode, before a web server exists.
        if (!env("ARCHIVEDB_CLUSTER_URLS").empty())
            std::signal(SIGPIPE, SIG_IGN);
#endif
        archive::Archive db(archive::data_directory(), cli ? "88888888" : "");
        if (!db.initial_password.empty())
            std::cerr << "Initial root password: " << db.initial_password << std::endl;
        if (cli)
        {
            archive::run_cli(db, std::cin, std::cout);
            return 0;
        }
        return serve(db, std::filesystem::absolute(argv[0]));
    }
    catch (const std::exception &e)
    {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
