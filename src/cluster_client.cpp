#include "cluster_client.hpp"
#include "archive.hpp"
#include "httplib.h"
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <sstream>
#include <thread>

namespace archive
{
namespace
{
constexpr size_t block_size = 4096, max_value = 32 * 1024 * 1024;
constexpr const char *delta_type = "application/vnd.archivedb.block-delta.v1";

void append_u32(std::string &out, uint32_t value)
{
    for (int shift = 24; shift >= 0; shift -= 8)
        out.push_back(static_cast<char>((value >> shift) & 0xff));
}

struct BlockDelta
{
    std::string body;
    std::vector<size_t> offsets;
};

BlockDelta make_delta(std::string_view before, std::string_view after)
{
    BlockDelta delta;
    size_t encoded_size = sizeof(uint32_t);
    if (encoded_size >= after.size())
        return delta;
    for (size_t pos = 0; pos < after.size(); pos += block_size)
    {
        auto block = after.substr(pos, block_size);
        if (pos < before.size() && block == before.substr(pos, block_size))
            continue;
        encoded_size += sizeof(uint32_t) + block.size();
        if (encoded_size >= after.size())
            return {}; // Sending the complete replacement is smaller.
        delta.offsets.push_back(pos);
    }
    delta.body.reserve(encoded_size);
    append_u32(delta.body, static_cast<uint32_t>(after.size()));
    for (auto pos : delta.offsets)
    {
        append_u32(delta.body, static_cast<uint32_t>(pos / block_size));
        delta.body.append(after.substr(pos, block_size));
    }
    return delta;
}
} // namespace

ClusterClient::~ClusterClient() = default;

std::unique_ptr<ClusterClient> ClusterClient::configured()
{
    using namespace std::chrono;
    const char *urls = std::getenv("ARCHIVEDB_CLUSTER_URLS");
    if (!urls || !*urls)
        return {};
    auto client = std::make_unique<ClusterClient>();
    std::istringstream list(urls);
    for (std::string peer; std::getline(list, peer, ',');)
    {
        const auto scheme = peer.find("://");
        if ((!peer.starts_with("https://") && !peer.starts_with("http://")) ||
            peer.size() <= scheme + 3 || peer.find_first_of("/@?# \r\n\t", scheme + 3) != std::string::npos)
            throw std::runtime_error("invalid URL in ARCHIVEDB_CLUSTER_URLS");
        auto http = std::make_unique<httplib::Client>(peer);
        http->set_connection_timeout(milliseconds(600));
        http->set_read_timeout(seconds(30));
        http->set_write_timeout(seconds(30));
        http->set_keep_alive(true);
        http->set_tcp_nodelay(true);
        if (auto ca = std::getenv("ARCHIVEDB_CLUSTER_CA"); ca && *ca)
            http->set_ca_cert_path(ca);
        client->peers.push_back(std::move(http));
    }
    if (client->peers.empty())
        throw std::runtime_error("no cluster endpoints");
    if (auto secret = std::getenv("ARCHIVEDB_CLUSTER_TOKEN"))
        client->token = secret;
    if (client->token.size() < 24 || client->token.find_first_of(" \t\r\n") != std::string::npos)
        throw std::runtime_error("invalid ARCHIVEDB_CLUSTER_TOKEN");
    auto setting = std::getenv("ARCHIVEDB_CLUSTER_KEY");
    const std::string name = setting ? setting : "archive";
    if (name.empty() || name.size() > 64 ||
        name.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") != name.npos)
        throw std::runtime_error("invalid ARCHIVEDB_CLUSTER_KEY");
    client->path = "/v1/kv/" + name;
    return client;
}

ClusterClient::Image ClusterClient::request(Method method, const std::string &etag, const std::string &id,
                                           std::string_view data)
{
    using namespace std::chrono;
    httplib::Headers headers{{"Authorization", "Bearer " + token}};
    if (method != Method::get)
    {
        headers.emplace("If-Match", etag);
        headers.emplace("Idempotency-Key", id);
    }
    else if (!etag.empty())
        headers.emplace("If-None-Match", etag);
    const auto deadline = steady_clock::now() + seconds(6);
    do
    {
        for (size_t i = 0; i < peers.size(); ++i)
        {
            auto index = (preferred + i) % peers.size();
            auto &http = *peers[index];
            httplib::Result res;
            switch (method)
            {
            case Method::get:
                res = http.Get(path, headers);
                break;
            case Method::put:
                res = http.Put(path, headers, data.data(), data.size(), "application/octet-stream");
                break;
            case Method::patch:
                res = http.Patch(path, headers, data.data(), data.size(), delta_type);
                break;
            }
            if (!res || res->status == 307 || res->status == 503)
                continue;
            if (res->status == 401 || res->status == 403)
                throw Failure(503, "存储节点认证失败");
            if (res->status == 413)
                throw Failure(507, "卷宗库已超过集群单值容量");
            if (res->status != 200 && res->status != 304 && res->status != 404 && res->status != 412)
                throw Failure(503, "存储节点拒绝请求");
            std::string revision = res->get_header_value("ETag");
            if (revision.size() < 3 || revision.front() != '"' || revision.back() != '"' ||
                revision.find_first_not_of("0123456789", 1) != revision.size() - 1)
                throw Failure(503, "存储节点返回无效版本");
            preferred = index;
            if (method == Method::get)
                accepts_delta = res->get_header_value("Accept-Patch") == delta_type;
            return {res->status, std::move(revision), std::move(res->body)};
        }
        std::this_thread::sleep_for(milliseconds(100));
    } while (steady_clock::now() < deadline);
    throw Failure(503, "分布式存储未达到多数派或副本暂不可用");
}

ClusterClient::Image ClusterClient::read(const std::string &etag) { return request(Method::get, etag, {}, {}); }

bool ClusterClient::publish(Image &confirmed, std::string_view bytes)
{
    if (bytes.size() > max_value)
        throw Failure(507, "卷宗库已超过集群单值容量");
    BlockDelta delta;
    if (accepts_delta && confirmed.status == 200)
        delta = make_delta(confirmed.bytes, bytes);
    confirmed.bytes.reserve(bytes.size());
    const auto id = random_token();
    auto result = delta.body.empty() ? request(Method::put, confirmed.etag, id, bytes)
                                     : request(Method::patch, confirmed.etag, id, delta.body);
    if (result.status == 412)
        return false;
    if (result.status != 200)
        throw Failure(503, "集群未确认提交");
    if (delta.body.empty())
        confirmed.bytes.assign(bytes);
    else
    {
        confirmed.bytes.resize(bytes.size());
        for (auto pos : delta.offsets)
            bytes.copy(confirmed.bytes.data() + pos, block_size, pos);
    }
    confirmed.status = 200;
    confirmed.etag = std::move(result.etag);
    return true;
}
} // namespace archive
