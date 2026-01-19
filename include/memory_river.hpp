#pragma once
#ifndef MEMORY_RIVER_HPP
#define MEMORY_RIVER_HPP

#include <fstream>
#include <string>

/**
 * @brief 基于二进制文件的模板存储管理类，用于顺序读写对象和管理少量附加信息。
 * @tparam T 存储的对象类型
 * @tparam info_len 文件开头预留的整型信息数量，默认值为 2
 */
template<class T, int info_len = 2>
class MemoryRiver
{
private:
    std::fstream file;
    std::string file_name;
    int sizeofT = sizeof(T);

public:
    MemoryRiver() = default;
    explicit MemoryRiver(const std::string &file_name) : file_name(file_name) {}

    ~MemoryRiver()
    {
        if (file.is_open())
            file.close();
    }

    void initialise(std::string FN = "")
    {
        if (!FN.empty())
            file_name = std::move(FN);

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

    void get_info(int &tmp, int n)
    {
        if (n > info_len)
            return;
        file.seekg((n - 1) * static_cast<int>(sizeof(int)));
        file.read(reinterpret_cast<char *>(&tmp), sizeof(int));
    }

    void write_info(int tmp, int n)
    {
        if (n > info_len)
            return;
        file.seekp((n - 1) * static_cast<int>(sizeof(int)));
        file.write(reinterpret_cast<char *>(&tmp), sizeof(int));
    }

    int write(T &t)
    {
        file.seekp(0, std::ios::end);
        int pos = static_cast<int>(file.tellp());
        file.write(reinterpret_cast<char *>(&t), sizeofT);
        return pos;
    }

    void update(T &t, const int index)
    {
        file.seekp(index);
        file.write(reinterpret_cast<char *>(&t), sizeofT);
    }

    bool read(T &t, const int index)
    {
        file.seekg(index);
        return static_cast<bool>(file.read(reinterpret_cast<char *>(&t), sizeofT));
    }

    int end()
    {
        file.seekg(0, std::ios::end);
        return static_cast<int>(file.tellg());
    }
};

#endif // MEMORY_RIVER_HPP
