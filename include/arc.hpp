#pragma once
#include <algorithm>
#include <array>
#include <list>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <unordered_map>

namespace archive
{
// T1/T2 hold resident pages, B1/B2 remember only keys. A caller's shared_ptr
// pins an immutable page even if another reader evicts its cache entry.
template <class Key, class Page, class Hash = std::hash<Key>> class Arc
{
    enum List
    {
        T1,
        T2,
        B1,
        B2
    };
    using Chain = std::list<Key>;
    struct Entry
    {
        List list;
        typename Chain::iterator position;
        std::shared_ptr<const Page> page;
    };
    std::array<Chain, 4> lists_;
    std::unordered_map<Key, Entry, Hash> entries_;
    std::mutex mutex_;
    size_t capacity_, target_ = 0;

    void move(Entry &entry, List to)
    {
        lists_[to].splice(lists_[to].begin(), lists_[entry.list], entry.position);
        entry.list = to;
    }
    void discard(List list)
    {
        entries_.erase(lists_[list].back());
        lists_[list].pop_back();
    }
    void replace(bool from_b2)
    {
        bool recent =
            !lists_[T1].empty() && (lists_[T1].size() > target_ || (from_b2 && lists_[T1].size() == target_));
        List victim = recent ? T1 : T2;
        auto &entry = entries_.at(lists_[victim].back());
        entry.page.reset();
        move(entry, recent ? B1 : B2);
    }

  public:
    explicit Arc(size_t capacity) : capacity_(capacity)
    {
        if (!capacity)
            throw std::invalid_argument("empty buffer pool");
    }
    void clear()
    {
        std::lock_guard lock(mutex_);
        entries_.clear();
        for (auto &list : lists_)
            list.clear();
        target_ = 0;
    }
    template <class Loader> std::shared_ptr<const Page> get(const Key &key, Loader load)
    {
        std::unique_lock lock(mutex_);
        auto hit = [&]() -> std::shared_ptr<const Page>
        {
            auto it = entries_.find(key);
            if (it == entries_.end() || !it->second.page)
                return {};
            move(it->second, T2);
            return it->second.page;
        };
        if (auto resident = hit())
            return resident;
        lock.unlock();
        auto page = std::make_shared<const Page>(load());
        lock.lock();
        if (auto resident = hit())
            return resident;
        auto it = entries_.find(key);
        if (it != entries_.end())
        {
            bool frequent = it->second.list == B2;
            if (frequent)
            {
                auto step = std::max<size_t>(1, lists_[B1].size() / lists_[B2].size());
                target_ -= std::min(step, target_);
            }
            else
            {
                auto step = std::max<size_t>(1, lists_[B2].size() / lists_[B1].size());
                target_ = std::min(capacity_, target_ + step);
            }
            replace(frequent);
            move(it->second, T2);
            it->second.page = page;
        }
        else
        {
            if (lists_[T1].size() + lists_[B1].size() == capacity_)
            {
                if (lists_[T1].size() == capacity_)
                    discard(T1);
                else
                {
                    discard(B1);
                    replace(false);
                }
            }
            else if (entries_.size() >= capacity_)
            {
                if (entries_.size() == 2 * capacity_)
                    discard(B2);
                replace(false);
            }
            lists_[T1].push_front(key);
            entries_.emplace(key, Entry{T1, lists_[T1].begin(), page});
        }
        return page;
    }
};
} // namespace archive
