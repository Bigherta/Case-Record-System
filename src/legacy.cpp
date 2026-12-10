#include "archive.hpp"
#include <algorithm>
#include <array>
#include <charconv>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <set>

namespace archive
{
std::filesystem::path data_directory()
{
    using std::filesystem::path;
    if (const char *base = std::getenv("ARCHIVEDB_DATA_DIR"))
        return path(base) / "data";

#ifdef _WIN32
    const char *app_data = std::getenv("LOCALAPPDATA");
    if (!app_data)
        app_data = std::getenv("APPDATA");
    auto installed = (app_data ? path(app_data) : std::filesystem::current_path()) / "CaseDataSystem" / "Data";
    const char *use_repo = std::getenv("ARCHIVEDB_USE_REPO_DATA");
    if (!use_repo || std::string_view(use_repo) != "1")
        return installed;
#endif
    auto current = std::filesystem::current_path();
    for (int depth = 0; depth < 10; ++depth)
    {
        if (std::filesystem::exists(current / "CMakeLists.txt"))
            return current / "data";
        if (current == current.root_path())
            break;
        current = current.parent_path();
    }
#ifdef _WIN32
    return installed;
#else
    path base;
    if (const char *xdg = std::getenv("XDG_DATA_HOME"))
        base = xdg;
    else if (const char *home = std::getenv("HOME"))
        base = path(home) / ".local" / "share";
    else
        base = std::filesystem::current_path();
    return base / "ArchiveDB" / "data";
#endif
}
namespace
{
struct OldDate
{
    int year, month, day;
};
struct OldCase
{
    char id[241], client[241], counterpart[241], third[241], node[53];
    unsigned char closed;
    OldDate assigned, judged;
};
struct Block
{
    int next, count;
    OldCase records[256];
};
static_assert(sizeof(OldCase) == 1044 && sizeof(int) == 4);
[[noreturn]] void damaged() { throw std::runtime_error("旧档案文件不完整或格式不兼容，未导入"); }
template <size_t N> std::string field(const char (&bytes)[N])
{
    auto end = std::find(bytes, bytes + N, '\0');
    if (end == bytes + N)
        damaged();
    return {bytes, end};
}
Json date(OldDate d)
{
    if (d.year == 1900 && d.month == 1 && d.day == 1)
        return nullptr;
    auto ymd = std::chrono::year(d.year) / d.month / d.day;
    if (d.year < 1 || d.year > 9999 || d.month < 1 || d.month > 12 || d.day < 1 || d.day > 31 || !ymd.ok())
        damaged();
    char out[16];
    std::snprintf(out, sizeof(out), "%04d-%02d-%02d", d.year, d.month, d.day);
    return out;
}
} // namespace
Legacy read_legacy(const std::filesystem::path &folder)
{
    Legacy result;
    if (std::filesystem::exists(folder / "userData"))
    {
        struct OldUser
        {
            char hash[121];
            int level;
        } user{};
        auto size = std::filesystem::file_size(folder / "userData");
        if (size != 8) // MemoryRiver can exist with only its header, before root was initialized.
        {
            std::ifstream in(folder / "userData", std::ios::binary);
            if (size != 8 + sizeof(user) ||
                !in.seekg(8).read(reinterpret_cast<char *>(&user), sizeof(user)) || user.level != 7)
                damaged();
            auto hash = field(user.hash);
            uint64_t digest = 0;
            auto parsed = std::from_chars(hash.data(), hash.data() + hash.size(), digest);
            if (parsed.ec != std::errc{} || parsed.ptr != hash.data() + hash.size() ||
                hash != std::to_string(digest))
                damaged();
            result.root_hash = std::move(hash);
        }
    }
    auto index = folder / "id_index", data = folder / "id_case";
    if (!std::filesystem::exists(index) && !std::filesystem::exists(data))
    {
        for (auto name : {"client_case", "client_index", "counter_case", "counter_index", "third_party_case",
                          "third_party_index"})
            if (std::filesystem::exists(folder / name) && std::filesystem::file_size(folder / name) != 8)
                damaged(); // secondary records without their authoritative primary file
        return result;
    }
    if (!std::filesystem::exists(index) || !std::filesystem::exists(data))
        damaged();
    auto length = std::filesystem::file_size(index);
    auto data_size = std::filesystem::file_size(data);
    if (length == 8 && data_size == 8)
        return result;
    if ((length != 8 + 68 && length != 8 + 248) || data_size < 8 || (data_size - 8) % sizeof(Block))
        damaged();
    std::ifstream keys(index, std::ios::binary), records(data, std::ios::binary);
    std::array<char, 8> key{};
    int head;
    if (!keys.seekg(8).read(key.data(), key.size()) || std::memcmp(key.data(), "case_id\0", 8) != 0 ||
        !keys.seekg(-4, std::ios::end).read(reinterpret_cast<char *>(&head), 4) || head < 8)
        damaged();
    std::set<int> seen;
    auto block = std::make_unique<Block>();
    while (head != -1)
    {
        if (head < 8 || (head - 8) % sizeof(Block) || uint64_t(head) + sizeof(Block) > data_size ||
            !seen.insert(head).second ||
            !records.seekg(head).read(reinterpret_cast<char *>(block.get()), sizeof(Block)) ||
            block->count < 0 || block->count > 256)
            damaged();
        for (int i = 0; i < block->count; ++i)
        {
            auto &c = block->records[i];
            if (c.closed > 1)
                damaged();
            auto third = field(c.third);
            result.cases.push_back({{"case_id", field(c.id)},
                                    {"client", field(c.client)},
                                    {"counterpart", field(c.counterpart)},
                                    {"third_party", third.empty() ? Json(nullptr) : Json(third)},
                                    {"timenode", field(c.node)},
                                    {"assign_date", date(c.assigned)},
                                    {"judge_date", date(c.judged)},
                                    {"is_closed", c.closed != 0}});
        }
        head = block->next;
    }
    return result;
}
} // namespace archive
