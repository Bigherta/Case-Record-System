#pragma once
#include <climits>
#ifndef STORAGE_HPP
#define STORAGE_HPP

#include <algorithm>
#include <cctype>
#include <cstring>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <utility>
#include <vector>
#include "case.hpp"


using std::fstream;
using std::string;


inline std::filesystem::path windows_case_data_system_dir()
{
#ifdef _WIN32
    std::filesystem::path base;
    if (const char *local = std::getenv("LOCALAPPDATA"))
        base = std::filesystem::path(local);
    else if (const char *roaming = std::getenv("APPDATA"))
        base = std::filesystem::path(roaming);
    else
        base = std::filesystem::current_path();

    // %LOCALAPPDATA%\CaseDataSystem
    return base / "CaseDataSystem";
#else
    return {};
#endif
}


/**
 * @brief 尝试在当前目录及上级目录寻找 data 文件夹，从而解析出以项目根目录为基准的绝对路径
 * @param path 原始路径（预期以 "data/" 开头）
 * @return std::string 解析后的绝对路径，如果找不到则返回原始路径
 */
inline std::string resolve_data_path(const std::string &path)
{
    std::filesystem::path p(path);
    // 如果已经是绝对路径，或者不是以 data/ 开头，不处理
    if (p.is_absolute() || path.find("data/") != 0)
        return path;

    // 允许通过环境变量显式指定数据目录（用于部署/调试）
    if (const char *override_dir = std::getenv("ARCHIVEDB_DATA_DIR"))
    {
        std::filesystem::path base(override_dir);
        return (base / path).string();
    }

#ifdef _WIN32
    // Windows 默认使用 AppData\CaseDataSystem\Data，避免在仓库/构建目录散落 data 文件。
    // 如需开发时仍使用项目根目录 data/，可设置 ARCHIVEDB_USE_REPO_DATA=1。
    const char *use_repo = std::getenv("ARCHIVEDB_USE_REPO_DATA");
    if (!(use_repo && std::strcmp(use_repo, "1") == 0))
    {
        std::filesystem::path base = windows_case_data_system_dir();
        std::filesystem::path rel = p.lexically_relative("data");
        return (base / "Data" / rel).string();
    }
#endif

    // 向上寻找项目根目录标记（开发环境）
    std::filesystem::path current = std::filesystem::current_path();
    for (int i = 0; i < 10; ++i) // 最多向上找 10 层
    {
        if (std::filesystem::exists(current / "CMakeLists.txt"))
        {
            // 找到了项目根目录标记
            std::string resolved = (current / path).string();
            // std::cout << "[Storage] Found root at " << current << ", resolved path: " << resolved << std::endl; 
            return resolved;
        }
        if (!current.has_parent_path())
            break;
        current = current.parent_path();
    }

    // 没找到项目根目录：认为是安装/发布环境，改用用户数据目录
    std::filesystem::path base;
#ifdef _WIN32
    // Windows: %LOCALAPPDATA%\CaseDataSystem\Data\...
    base = windows_case_data_system_dir();
    std::filesystem::path rel = p.lexically_relative("data");
    return (base / "Data" / rel).string();
#else
    if (const char *xdg = std::getenv("XDG_DATA_HOME"))
    {
        base = std::filesystem::path(xdg);
    }
    else if (const char *home = std::getenv("HOME"))
    {
        base = std::filesystem::path(home) / ".local" / "share";
    }
    else
    {
        base = std::filesystem::current_path();
    }

    base /= "ArchiveDB";
#endif

    // 注意：MemoryRiver::initialise 会创建父目录
    return (base / path).string();
}

/**
 * @class MemoryRiver
 * @brief 基于二进制文件的模板存储管理类，用于顺序读写对象和管理少量附加信息。
 *
 * @tparam T 存储的对象类型
 * @tparam info_len 文件开头预留的整型信息数量，默认值为 2
 */
template<class T, int info_len = 2>
class MemoryRiver
{
private:
    fstream file; ///< 文件流对象，用于读写二进制文件
    string file_name; ///< 文件名
    int sizeofT = sizeof(T); ///< 存储对象的字节大小

public:
    /**
     * @brief 默认构造函数
     */
    MemoryRiver() = default;

    /**
     * @brief 带文件名的构造函数
     * @param file_name 要操作的文件名
     */
    MemoryRiver(const string &file_name) : file_name(file_name) {}

    /**
     * @brief 析构函数，关闭文件流
     */
    ~MemoryRiver()
    {
        if (file.is_open())
            file.close();
    }

    /**
     * @brief 初始化文件，如果文件不存在则创建并写入 info_len 个 int 默认值 0
     * @param FN 可选的文件名，若提供则覆盖类内 file_name
     */
    void initialise(string FN = "")
    {
        if (FN != "")
            file_name = FN;
        std::filesystem::path path(file_name);
        if (path.has_parent_path())
            std::filesystem::create_directories(path.parent_path());
        std::ifstream fin(file_name, std::ios::binary);
        bool is_exist = fin.is_open();
        fin.close();
        if (!is_exist)
        {
            file.open(file_name, std::ios::out | std::ios::binary);
            int tmp = 0;
            for (int i = 0; i < info_len; ++i)
                file.write(reinterpret_cast<char *>(&tmp), sizeof(int));
        }
        file.close();
        file.open(file_name, std::ios::in | std::ios::out | std::ios::binary);
    }

    /**
     * @brief 读取文件开头第 n 个 int 信息到 tmp，1-based
     * @param tmp 读取的值
     * @param n 第 n 个 int（从 1 开始计数）
     */
    void get_info(int &tmp, int n)
    {
        if (n > info_len)
            return;

        file.seekg((n - 1) * sizeof(int));
        file.read(reinterpret_cast<char *>(&tmp), sizeof(int));
    }

    /**
     * @brief 将 tmp 写入文件开头第 n 个 int，1-based
     * @param tmp 要写入的值
     * @param n 第 n 个 int（从 1 开始计数）
     */
    void write_info(int tmp, int n)
    {
        if (n > info_len)
            return;

        file.seekp((n - 1) * sizeof(int));
        file.write(reinterpret_cast<char *>(&tmp), sizeof(int));
        file.flush();
    }

    /**
     * @brief 将对象 t 写入文件末尾
     * @param t 要写入的对象
     * @return int 写入位置的偏移（字节数）
     */
    int write(T &t)
    {
        file.seekp(0, std::ios::end);
        int pos = file.tellp();
        file.write(reinterpret_cast<char *>(&t), sizeofT);
        file.flush();
        return pos;
    }

    /**
     * @brief 更新指定位置的对象
     * @param t 要写入的新对象
     * @param index 文件内偏移位置（字节数）
     */
    void update(T &t, const int index)
    {
        file.seekp(index);
        file.write(reinterpret_cast<char *>(&t), sizeofT);
        file.flush();
    }

    /**
     * @brief 从指定位置读取对象
     * @param t 读取到的对象
     * @param index 文件内偏移位置（字节数）
     * @return true 读取成功
     * @return false 读取失败
     */
    bool read(T &t, const int index)
    {
        file.seekg(index);
        if (file.read(reinterpret_cast<char *>(&t), sizeofT))
        {
            return true;
        }
        return false;
    }

    /**
     * @brief 获取文件末尾偏移量（字节数），即文件大小
     * @return int 文件末尾位置（字节数）
     */
    int end()
    {
        file.seekg(0, std::ios::end);
        return file.tellg();
    }
};


struct index_to_head
{
    // 说明：按“标准要求最大长度(字符数) * 4 + 1(\0)”为 UTF-8 预留空间
    static constexpr std::size_t kStdKeyMaxLen = 60;
    static constexpr std::size_t kBufKey = kStdKeyMaxLen * 4 + 1;
    char name[kBufKey]{};
    int head = 0;
    index_to_head() {}
    index_to_head(std::string s)
    {
        std::memset(name, 0, sizeof(name));
        std::strncpy(name, s.c_str(), sizeof(name) - 1);
    }
};

struct IdTag
{
};
struct ClientTag
{
};
struct CounterTag
{
};
struct ThirdPartyTag
{
};

template<typename Tag>
struct StorageTraits;

template<>
struct StorageTraits<IdTag>
{
    static constexpr const char *index_file = "data/id_index";
    static constexpr const char *book_file = "data/id_case";
};

template<>
struct StorageTraits<ClientTag>
{
    static constexpr const char *index_file = "data/client_index";
    static constexpr const char *book_file = "data/client_case";
};

template<>
struct StorageTraits<CounterTag>
{
    static constexpr const char *index_file = "data/counter_index";
    static constexpr const char *book_file = "data/counter_case";
};

template<>
struct StorageTraits<ThirdPartyTag>
{
    static constexpr const char *index_file = "data/third_party_index";
    static constexpr const char *book_file = "data/third_party_case";
};


template<typename Tag>
class storage
{
private:
    struct Block
    {
        int next_block; // 下一个块的索引，若不存在，则为-1
        int size; // 当前块存储的数据量
        Case val[256]{};
        Block() : next_block(-1), size(0) {}
    };
    std::string index_name;
    std::vector<std::pair<std::string, int>> index_pos_pair_;
    MemoryRiver<index_to_head> file; // 记录的是索引到写入头位置的映射
    MemoryRiver<Block> case_; // 记录的是书的value
public:
    storage() { init(); }

    storage(std::string s) : index_name(s) { init(); }

    /**
     * @brief 初始化索引和案件存储，从文件中加载现有索引
     */
    void init()
    {
        // 兼容旧版索引文件（index_to_head.name 为 61 字节）到新版（UTF-8 预留更大空间）
        auto migrate_index_file_if_needed = [](const std::string &filename) {
            struct index_to_head_v1
            {
                char name[61]{};
                int head = 0;
            };

            constexpr std::size_t header_bytes = 2 * sizeof(int);
            const std::size_t v1_rec = sizeof(index_to_head_v1);
            const std::size_t v2_rec = sizeof(index_to_head);

            std::ifstream fin(filename, std::ios::binary | std::ios::ate);
            if (!fin.is_open())
                return;
            std::streamoff sz = fin.tellg();
            if (sz <= static_cast<std::streamoff>(header_bytes))
                return;
            const std::size_t payload = static_cast<std::size_t>(sz) - header_bytes;
            if (payload % v2_rec == 0)
                return; // 已是新版
            if (payload % v1_rec != 0)
                return; // 非预期文件，保守不动

            fin.seekg(0);
            int info[2] = {0, 0};
            if (!fin.read(reinterpret_cast<char *>(&info[0]), header_bytes))
                return;
            const std::size_t n = payload / v1_rec;
            std::vector<index_to_head_v1> recs(n);
            for (std::size_t i = 0; i < n; ++i)
            {
                if (!fin.read(reinterpret_cast<char *>(&recs[i]), static_cast<std::streamsize>(v1_rec)))
                    return;
            }
            fin.close();

            std::ofstream fout(filename, std::ios::binary | std::ios::trunc);
            if (!fout.is_open())
                return;
            fout.write(reinterpret_cast<const char *>(&info[0]), header_bytes);
            for (std::size_t i = 0; i < n; ++i)
            {
                index_to_head out;
                std::memset(out.name, 0, sizeof(out.name));
                std::strncpy(out.name, recs[i].name, sizeof(out.name) - 1);
                out.head = recs[i].head;
                fout.write(reinterpret_cast<const char *>(&out), static_cast<std::streamsize>(v2_rec));
            }
        };

        std::string index_path = resolve_data_path(StorageTraits<Tag>::index_file);
        std::string book_path = resolve_data_path(StorageTraits<Tag>::book_file);

        migrate_index_file_if_needed(index_path);
        file.initialise(index_path);
        case_.initialise(book_path);
        index_to_head t;
        const int recordSize = static_cast<int>(sizeof(t));
        int start = 2 * static_cast<int>(sizeof(int));
        int end = file.end();
        while (start + recordSize <= end)
        {
            file.read(t, start);
            index_pos_pair_.emplace_back(t.name, start);
            start += recordSize;
        }
    }

    /**
     * @brief 收集当前索引下的所有案件
     * @param out 输出容器，追加写入
     * @param dis_time 过滤条件：当 (系统当前日期 - judge_date) <= dis_time 时保留
     */
    void Collect(std::vector<Case> &out, int dis_time = INT_MAX)
    {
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

        int case_pos = 0;
        bool is_exist = false;
        for (std::size_t i = 0; i < index_pos_pair_.size(); ++i)
        {
            if (index_pos_pair_[i].first == index_name)
            {
                is_exist = true;
                case_pos = index_pos_pair_[i].second;
                break;
            }
        }
        if (!is_exist)
            return;

        index_to_head t;
        if (!file.read(t, case_pos))
            return;

        Block temp;
        if (!case_.read(temp, t.head))
            return;

        while (true)
        {
            for (int i = 0; i < temp.size; i++)
            {
                if ((now_date - temp.val[i].get_judge_date()) <= dis_time)
                    out.push_back(temp.val[i]);
            }
            if (temp.next_block == -1)
                break;
            if (!case_.read(temp, temp.next_block))
                break;
        }
    }

    /**
     * @brief 插入案件到存储，维护块链和索引
     * @param value 要插入的案件对象
     */
    void Insert(Case value)
    {
        index_to_head t;

        for (std::size_t i = 0; i < index_pos_pair_.size(); ++i)
        {
            if (index_pos_pair_[i].first == index_name)
            {
                int book_pos = index_pos_pair_[i].second;
                if (!file.read(t, book_pos))
                    return;
                Block temp;
                if (!case_.read(temp, t.head))
                    return;
                int block_index = t.head;
                while (temp.next_block != -1)
                {
                    if (insert_case(temp, value, block_index))
                    {
                        return;
                    }
                    block_index = temp.next_block;
                    case_.read(temp, temp.next_block);
                }
                if (insert_case(temp, value, block_index))
                    return;
                else
                {
                    if (temp.size < 256)
                    {
                        temp.val[temp.size] = value;
                        ++temp.size;
                        case_.update(temp, block_index);
                        return;
                    }
                    else
                    {
                        split(temp, value, 256, block_index);
                    }
                }
                return;
            }
        }

        // 没找到，新建相关信息
        t = index_to_head(index_name);
        Block new_block;
        new_block.size = 1;
        new_block.val[0] = value;
        t.head = case_.write(new_block);
        int pos = file.end();
        index_pos_pair_.push_back(std::make_pair(index_name, pos));
        file.write(t);
    }

    /**
     * @brief 查找案件是否存在
     * @param id 案件 ID
     * @return true 如果案件存在
     * @return false 如果案件不存在
     */
    bool Find(const std::string &id)
    {
        int case_pos = -1;
        for (std::size_t i = 0; i < index_pos_pair_.size(); ++i)
        {
            if (index_pos_pair_[i].first == index_name)
            {
                case_pos = index_pos_pair_[i].second;
                break;
            }
        }

        if (case_pos == -1)
        {
            return false;
        }

        index_to_head t;
        if (!file.read(t, case_pos))
        {
            return false;
        }

        Block temp;
        case_.read(temp, t.head);

        while (true)
        {
            if (temp.size != 0)
            {
                // 使用 std::lower_bound 查找 ID
                Case *pos = std::lower_bound(temp.val, temp.val + temp.size, Case(id));
                if (pos != temp.val + temp.size && *pos == Case(id))
                {
                    return true;
                }
            }
            if (temp.next_block == -1) // 已经是最后一个 block
                break;

            case_.read(temp, temp.next_block); // 继续读取下一个 block
        }

        // 遍历完 block 都没找到
        return false;
    }


    /**
     * @brief 根据 ID 返回案件副本
     * @param id 案件 ID
     * @return Case 返回案件对象，如果不存在返回默认 Case
     */
    Case Copy(const std::string &id)
    {
        int case_pos = 0;
        bool is_exist = false;
        for (std::size_t i = 0; i < index_pos_pair_.size(); ++i)
        {
            if (index_pos_pair_[i].first == index_name)
            {
                is_exist = true;
                case_pos = index_pos_pair_[i].second;
                break;
            }
        }
        if (!is_exist)
        {
            return Case();
        }

        index_to_head t;
        if (!file.read(t, case_pos))
        {
            return Case();
        }

        Block temp;

        case_.read(temp, t.head);

        while (temp.next_block != -1)
        {
            Case *pos = std::lower_bound(temp.val, temp.val + temp.size, Case(id));
            if (pos == temp.val + temp.size || !(*pos == Case(id)))
            {
                case_.read(temp, temp.next_block);
            }
            else
            {
                return *pos;
            }
        }

        Case *pos = std::lower_bound(temp.val, temp.val + temp.size, Case(id));
        if (pos == temp.val + temp.size || !(*pos == Case(id)))
        {
            return Case();
        }
        else
        {
            return *pos;
        }
    }

    /**
     * @brief 输出当前索引下的所有案件信息
     */
    void Show(int dis_time = INT_MAX)
    {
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


        int case_pos = 0;
        bool is_exist = false;
        for (std::size_t i = 0; i < index_pos_pair_.size(); ++i)
        {
            if (index_pos_pair_[i].first == index_name)
            {
                is_exist = true;
                case_pos = index_pos_pair_[i].second;
                break;
            }
        }
        if (!is_exist)
        {
            std::cout << "\n";
            return;
        }

        index_to_head t;
        if (!file.read(t, case_pos))
        {
            std::cout << "\n";
            return;
        }

        bool is_empty = true;

        Block temp;

        case_.read(temp, t.head);

        while (temp.next_block != -1)
        {
            if (temp.size != 0)
            {
                for (int i = 0; i < temp.size; i++)
                {
                    if ((now_date - temp.val[i].get_judge_date()) <= dis_time)
                    {
                        is_empty = false;
                        std::cout << temp.val[i];
                    }
                }
            }
            case_.read(temp, temp.next_block);
        }

        if (temp.size != 0)
        {
            for (int i = 0; i < temp.size; i++)
            {
                if ((now_date - temp.val[i].get_judge_date()) <= dis_time)
                {
                    is_empty = false;
                    std::cout << temp.val[i];
                }
            }
        }
        if (is_empty)
        {
            std::cout << "\n";
            return;
        }
    }

    /**
     * @brief 输出指定 id 的案件信息
     * @param id 案件 ID
     */
    void SearchId(const std::string &id)
    {
        int case_pos = 0;
        bool is_exist = false;
        for (std::size_t i = 0; i < index_pos_pair_.size(); ++i)
        {
            if (index_pos_pair_[i].first == index_name)
            {
                is_exist = true;
                case_pos = index_pos_pair_[i].second;
                break;
            }
        }
        if (!is_exist)
        {
            std::cout << '\n';
            return;
        }

        index_to_head t;
        if (!file.read(t, case_pos))
        {
            std::cout << '\n';
            return;
        }

        Block temp;

        case_.read(temp, t.head);

        while (temp.next_block != -1)
        {
            if (temp.size == 0)
            {
                if (!case_.read(temp, temp.next_block))
                    break;
                continue;
            }

            Case *pos = std::lower_bound(temp.val, temp.val + temp.size, Case(id));
            if (pos == temp.val + temp.size || !(*pos == Case(id)))
            {
                if (!case_.read(temp, temp.next_block))
                    break;
                continue;
            }

            std::cout << *pos;
            return;
        }

        if (temp.size == 0)
        {
            std::cout << '\n';
            return;
        }

        Case *pos = std::lower_bound(temp.val, temp.val + temp.size, Case(id));
        if (pos == temp.val + temp.size || !(*pos == Case(id)))
        {
            std::cout << '\n';
            return;
        }
        else
        {
            std::cout << *pos;
            return;
        }
    }

    /**
     * @brief 删除指定书籍，处理块合并
     * @param value 要删除的书籍对象
     */
    void Delete(Case value)
    {
        index_to_head t;
        for (std::size_t i = 0; i < index_pos_pair_.size(); ++i)
        {
            if (index_pos_pair_[i].first == index_name)
            {
                int case_pos = index_pos_pair_[i].second;
                if (!file.read(t, case_pos))
                    return;
                Block temp;

                if (!case_.read(temp, t.head))
                    return;
                int block_index = t.head;
                while (temp.next_block != -1)
                {
                    if (!delete_case(temp, value, block_index))
                    {
                        block_index = temp.next_block;
                        case_.read(temp, temp.next_block);
                    }
                    else
                    {
                        Block next;
                        while (temp.next_block != -1)
                        {

                            case_.read(next, temp.next_block);
                            if (temp.size + next.size <= 256)
                                merge(temp, block_index);
                            else
                                break;
                        }
                        return;
                    }
                }
                if (!delete_case(temp, value, block_index))
                {
                    return;
                }
            }
        }
    }


    /**
     * @brief 分裂满块，将新书插入块中并更新块链
     * @param block 当前块
     * @param val 要插入的书籍
     * @param pos 插入位置索引
     * @param offset 当前块在文件中的偏移
     */
    void split(Block &block, Case val, int pos, int offset)
    {
        int length = block.size + 1;
        std::vector<Case> storage;
        storage.resize(length);
        storage[pos] = val;
        for (int i = 0; i < pos; i++)
            storage[i] = block.val[i];
        for (int i = pos + 1; i < length; i++)
            storage[i] = block.val[i - 1];
        for (int i = 0; i < 256; i++)
            block.val[i] = Case();

        int left = length / 2;
        int right = length - left;
        for (int i = 0; i < left; i++)
        {
            block.val[i] = storage[i];
        }
        block.size = left;
        Block new_block;
        new_block.size = right;
        for (int i = left; i < length; i++)
        {
            new_block.val[i - left] = storage[i];
        }
        int next_point = block.next_block;
        new_block.next_block = next_point;
        block.next_block = case_.write(new_block);
        case_.update(block, offset);
    }

    /**
     * @brief 合并当前块和下一个块
     * @param block 当前块
     * @param offset 当前块在文件中的偏移
     */
    void merge(Block &block, int offset)
    {
        Block next_block;
        case_.read(next_block, block.next_block);
        int length = block.size + next_block.size;
        std::vector<Case> storage;
        storage.resize(length);
        for (int i = 0; i < block.size; i++)
        {
            storage[i] = block.val[i];
        }
        for (int i = block.size; i < length; i++)
        {
            storage[i] = next_block.val[i - block.size];
        }
        for (int i = 0; i < 256; i++)
            block.val[i] = Case();

        for (int i = 0; i < length; i++)
        {
            block.val[i] = storage[i];
        }
        block.next_block = next_block.next_block;
        block.size = length;
        case_.update(block, offset);
    }

    /**
     * @brief 在块中插入案件，处理溢出和排序
     * @param temp 当前块
     * @param value 要插入的案件
     * @param block_index 块在文件中的偏移
     * @return true 插入成功（包括已存在的情况）
     * @return false 插入失败
     */
    bool insert_case(Block &temp, Case value, int block_index)
    {
        Case *pos = std::lower_bound(temp.val, temp.val + temp.size, value);
        int pos_index = pos - temp.val;
        if (pos_index < temp.size && *pos == value)
            return true;
        if (pos_index == temp.size)
            return false;
        if (temp.size < 256)
        {
            for (int i = temp.size; i > pos_index; --i)
            {
                temp.val[i] = temp.val[i - 1];
            }
            temp.val[pos_index] = value;
            ++temp.size;
            case_.update(temp, block_index);
            return true;
        }
        else
        {
            split(temp, value, pos_index, block_index);
            return true;
        }
    }


    /**
     * @brief 在块中删除案件
     * @param temp 当前块
     * @param value 要删除的案件
     * @param block_index 块在文件中的偏移
     * @return true 删除成功
     * @return false 未找到案件
     */
    bool delete_case(Block &temp, Case value, int block_index)
    {
        Case *pos = std::lower_bound(temp.val, temp.val + temp.size, value);
        if (pos == temp.val + temp.size || !(*pos == value))
        {
            return false;
        }
        else
        {
            int pos_index = pos - temp.val;
            for (int i = pos_index; i < temp.size - 1; i++)
            {
                temp.val[i] = temp.val[i + 1];
            }
            temp.val[temp.size - 1] = Case();
            --temp.size;
            case_.update(temp, block_index);
        }
        return true;
    }


    /**
     * @brief 修改指定案件的信息（ID，委托人，被委托人，第三方，委托时间，结案时间，当前时间节点，是否结案）
     *
     */
    static bool modify_case(const std::string &case_id_, const std::string &client_, const std::string &counterpart_,
                            const std::string &third_party_, const std::string &assign_date_,
                            const std::string &judge_date_, const std::string &timenode_, const std::string &is_closed_,
                            const std::string &selected_case_id)
    {
        auto is_valid_token = [](const std::string &s, std::size_t max_len, bool forbid_quote) -> bool {
            if (s.empty())
                return false;
            if (s.size() > max_len)
                return false;
            for (unsigned char ch: s)
            {
                if (ch < 33 || ch > 126)
                    return false;
                if (forbid_quote && ch == '"')
                    return false;
            }
            return true;
        };

        auto utf8_char_len = [](unsigned char ch) -> int {
            if ((ch & 0b10000000) == 0)
                return 1;
            else if ((ch & 0b11100000) == 0b11000000)
                return 2;
            else if ((ch & 0b11110000) == 0b11100000)
                return 3;
            else if ((ch & 0b11111000) == 0b11110000)
                return 4;
            else
                return -1;
        };
        auto is_hanzi = [](int code) -> bool {
            return (code >= 0x4E00 && code <= 0x9FFF) || (code >= 0x3400 && code <= 0x4DBF) ||
                   (code >= 0x20000 && code <= 0x2A6DF) || (code >= 0x2A700 && code <= 0x2B73F) ||
                   (code >= 0x2B740 && code <= 0x2B81F) || (code >= 0x2B820 && code <= 0x2CEAF) ||
                   (code >= 0x2CEB0 && code <= 0x2EBEF) || (code >= 0x30000 && code <= 0x3134F) ||
                   (code >= 0x31350 && code <= 0x323AF);
        };
        auto is_special = [](int code_point) -> bool {
            return code_point == 0x00B7 || code_point == 0x2014 || code_point == 0xFF08 || code_point == 0xFF09 ||
                   code_point == 0xFF1A;
        };
        auto is_chinese_valid = [&](const std::string &str, std::size_t max_chars) -> bool {
            if (str.empty())
                return false;
            if (str.size() > max_chars * 4)
                return false;
            std::size_t column = 0;
            std::size_t count = 0;
            while (column < str.size())
            {
                int char_len = utf8_char_len(static_cast<unsigned char>(str[column]));
                int code_point;
                switch (char_len)
                {
                    case 1: {
                        code_point = static_cast<unsigned char>(str[column]);
                        if (code_point < 0x0021 || code_point > 0x007E || code_point == 0x0022)
                            return false;
                        column++;
                        break;
                    }
                    case 2: {
                        if (column + 1 >= str.size())
                            return false;
                        unsigned char ch1 = static_cast<unsigned char>(str[column]);
                        unsigned char ch2 = static_cast<unsigned char>(str[column + 1]);
                        if (ch1 < 0xC2 || ch1 > 0xDF)
                            return false;
                        if ((ch2 & 0b11000000) != 0b10000000)
                            return false;
                        int x = ch1 & 0b00011111;
                        int y = ch2 & 0b00111111;
                        code_point = x * 64 + y;
                        if (code_point < 0x80)
                            return false;
                        if (!is_special(code_point))
                            return false;
                        column += 2;
                        break;
                    }
                    case 3: {
                        if (column + 2 >= str.size())
                            return false;
                        unsigned char ch1 = static_cast<unsigned char>(str[column]);
                        if (ch1 < 0xE0 || ch1 > 0xEF)
                            return false;
                        unsigned char ch2 = static_cast<unsigned char>(str[column + 1]);
                        if ((ch2 & 0b11000000) != 0b10000000)
                            return false;
                        unsigned char ch3 = static_cast<unsigned char>(str[column + 2]);
                        if ((ch3 & 0b11000000) != 0b10000000)
                            return false;
                        int x = ch1 & 0b00001111;
                        int y = ch2 & 0b00111111;
                        int z = ch3 & 0b00111111;
                        code_point = x * 4096 + y * 64 + z;
                        if (code_point < 0x800)
                            return false;
                        if (!is_hanzi(code_point) && !is_special(code_point))
                            return false;
                        column += 3;
                        break;
                    }
                    case 4: {
                        if (column + 3 >= str.size())
                            return false;
                        unsigned char ch1 = static_cast<unsigned char>(str[column]);
                        if (ch1 < 0xF0 || ch1 > 0xF4)
                            return false;
                        unsigned char ch2 = static_cast<unsigned char>(str[column + 1]);
                        if ((ch2 & 0b11000000) != 0b10000000)
                            return false;
                        unsigned char ch3 = static_cast<unsigned char>(str[column + 2]);
                        if ((ch3 & 0b11000000) != 0b10000000)
                            return false;
                        unsigned char ch4 = static_cast<unsigned char>(str[column + 3]);
                        if ((ch4 & 0b11000000) != 0b10000000)
                            return false;
                        int x = ch1 & 0b00000111;
                        int y = ch2 & 0b00111111;
                        int z = ch3 & 0b00111111;
                        int w = ch4 & 0b00111111;
                        code_point = x * 262144 + y * 4096 + z * 64 + w;
                        if (code_point < 0x10000 || code_point > 0x10FFFF)
                            return false;
                        if (!is_hanzi(code_point))
                            return false;
                        column += 4;
                        break;
                    }
                    default:
                        return false;
                }
                ++count;
                if (count > max_chars)
                    return false;
            }
            return true;
        };

        auto parse_date = [](const std::string &s, Date &out) -> bool {
            // 支持 yyyy-m-d 或 yyyy-mm-dd
            if (s.empty())
                return false;
            int parts[3] = {0, 0, 0};
            int part = 0;
            int cur = 0;
            bool has_digit = false;
            for (std::size_t i = 0; i < s.size(); ++i)
            {
                char ch = s[i];
                if (ch == '-')
                {
                    if (!has_digit)
                        return false;
                    if (part >= 2)
                        return false;
                    parts[part++] = cur;
                    cur = 0;
                    has_digit = false;
                    continue;
                }
                if (!std::isdigit(static_cast<unsigned char>(ch)))
                    return false;
                has_digit = true;
                cur = cur * 10 + (ch - '0');
                if (cur > 1000000)
                    return false;
            }
            if (!has_digit)
                return false;
            parts[part] = cur;
            if (part != 2)
                return false;

            int yy = parts[0], mm = parts[1], dd = parts[2];
            if (yy < 1 || yy > 9999)
                return false;
            if (mm < 1 || mm > 12)
                return false;
            auto days_in_month = [](int y, int m) -> int {
                static const int md[] = {0, 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
                if (m == 2)
                    return md[m] + (Date::IsRunYear(y) ? 1 : 0);
                return md[m];
            };
            int lim = days_in_month(yy, mm);
            if (dd < 1 || dd > lim)
                return false;

            out = Date(yy, mm, dd);
            return true;
        };

        // 必须已经 select 了一个卷宗（selected_case_id 作为“当前选中”主键）
        if (!is_valid_token(selected_case_id, 60, true))
            return false;

        // 约定：IdTag 作为主索引（case_id），Name/Author/Keyword 作为二级索引
        storage<IdTag> primary("case_id");
        if (!primary.Find(selected_case_id))
            return false;

        Case old_case = primary.Copy(selected_case_id);
        const std::string old_id = old_case.get_case_id();
        const std::string old_client = old_case.get_client();
        const std::string old_counterpart = old_case.get_counterpart();
        const std::string old_third = old_case.get_third_party();

        // 检查 case_id 是否冲突（若要改）
        if (!case_id_.empty())
        {
            if (!is_valid_token(case_id_, 60, true))
                return false;
            if (case_id_ != old_id && primary.Find(case_id_))
                return false;
        }
        if (!client_.empty() && !is_chinese_valid(client_, 60))
            return false;
        if (!counterpart_.empty() && !is_chinese_valid(counterpart_, 60))
            return false;
        if (!third_party_.empty() && !is_chinese_valid(third_party_, 60))
            return false;
        if (!timenode_.empty() && !is_chinese_valid(timenode_, 13))
            return false;
        if (!is_closed_.empty() && !(is_closed_ == "0" || is_closed_ == "1"))
            return false;

        Date new_assign;
        Date new_judge;
        bool change_assign = false;
        bool change_judge = false;
        if (!assign_date_.empty())
        {
            if (!parse_date(assign_date_, new_assign))
                return false;
            change_assign = true;
        }
        if (!judge_date_.empty())
        {
            if (!parse_date(judge_date_, new_judge))
                return false;
            change_judge = true;
        }
        if (!assign_date_.empty() && !judge_date_.empty())
        {
            if (new_judge < new_assign)
                return false;
        }
        // 三个“人名字段”最终值不能重复（按最终写入值判定；空串不参与比较）
        const std::string final_client = client_.empty() ? old_client : client_;
        const std::string final_counterpart = counterpart_.empty() ? old_counterpart : counterpart_;
        const std::string final_third = third_party_.empty() ? old_third : third_party_;
        if (!final_client.empty() && final_client == final_counterpart)
            return false;
        if (!final_client.empty() && final_client == final_third)
            return false;
        if (!final_counterpart.empty() && final_counterpart == final_third)
            return false;

        // 从旧索引删除
        primary.Delete(old_case);
        if (!old_client.empty())
        {
            storage<ClientTag> idx(old_client);
            idx.Delete(old_case);
        }
        if (!old_counterpart.empty())
        {
            storage<CounterTag> idx(old_counterpart);
            idx.Delete(old_case);
        }
        if (!old_third.empty())
        {
            storage<ThirdPartyTag> idx(old_third);
            idx.Delete(old_case);
        }

        // 生成新 case 并更新字段
        Case new_case = old_case;
        if (!case_id_.empty())
            new_case.set_case_id(case_id_);
        if (!client_.empty())
            new_case.set_client(client_);
        if (!counterpart_.empty())
            new_case.set_counterpart(counterpart_);
        if (!third_party_.empty())
            new_case.set_third_party(third_party_);
        if (change_assign)
            new_case.set_assign_date(new_assign);
        if (change_judge)
            new_case.set_judge_date(new_judge);
        if (!timenode_.empty())
            new_case.set_timenode(timenode_);
        if (!is_closed_.empty())
            new_case.set_is_closed(is_closed_ == "1");

        // 插入到新索引
        const std::string new_id = new_case.get_case_id();
        storage<IdTag> new_primary("case_id");
        new_primary.Insert(new_case);
        const std::string new_client_v = new_case.get_client();
        const std::string new_counterpart_v = new_case.get_counterpart();
        const std::string new_third_v = new_case.get_third_party();
        if (!new_client_v.empty())
        {
            storage<ClientTag> idx(new_client_v);
            idx.Insert(new_case);
        }
        if (!new_counterpart_v.empty())
        {
            storage<CounterTag> idx(new_counterpart_v);
            idx.Insert(new_case);
        }
        if (!new_third_v.empty())
        {
            storage<ThirdPartyTag> idx(new_third_v);
            idx.Insert(new_case);
        }

        (void) new_id;
        return true;
    }
};

#endif
