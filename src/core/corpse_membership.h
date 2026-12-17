// Membership for corpses whose actor tick this mod has stopped.
//
// Most fights have only a few sleeping corpses. In that case the caller keeps
// the old flat scan and this class owns no storage. Once the measured crossover
// is reached, the caller keeps this sorted flat index and uses binary search.
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <iterator>
#include <vector>

namespace hsp::ue {
struct UObject;
struct UClass;
}  // namespace hsp::ue

namespace hsp::core {

struct CorpseIdentity {
    ue::UObject* object = nullptr;
    int32_t index = -1;
    ue::UClass* cls = nullptr;
};

inline bool operator==(const CorpseIdentity& a, const CorpseIdentity& b) {
    return a.object == b.object && a.index == b.index && a.cls == b.cls;
}

inline bool operator<(const CorpseIdentity& a, const CorpseIdentity& b) {
    if (a.index != b.index) return a.index < b.index;
    const std::less<ue::UObject*> lessObject;
    if (lessObject(a.object, b.object)) return true;
    if (lessObject(b.object, a.object)) return false;
    return std::less<ue::UClass*>{}(a.cls, b.cls);
}

// The index threshold was selected with tests/test_corpses.cpp's benchmark on
// the release toolchain: a reused binary search wins consistently at 32
// entries, while the one-time build is amortized over the next pass. The vector
// is retained after a rebuild so later large battles do not repeatedly allocate.
class CorpseMembership {
public:
    static constexpr std::size_t kIndexThreshold = 32;

    void Clear() {
        indexed_ = false;
        sorted_.clear();
    }

    bool UsesIndex() const { return indexed_; }
    std::size_t IndexCapacity() const { return sorted_.capacity(); }

    template <class It, class KeyFn>
    void Rebuild(It first, It last, KeyFn key) {
        const auto count = static_cast<std::size_t>(std::distance(first, last));
        if (count < kIndexThreshold) {
            indexed_ = false;
            sorted_.clear();
            return;
        }
        sorted_.clear();
        if (sorted_.capacity() < count) sorted_.reserve(count);
        for (; first != last; ++first) sorted_.push_back(key(*first));
        std::sort(sorted_.begin(), sorted_.end());
        indexed_ = true;
    }

    void Add(const CorpseIdentity& key) {
        if (!indexed_) return;
        const auto it = std::lower_bound(sorted_.begin(), sorted_.end(), key);
        if (it == sorted_.end() || !(*it == key)) sorted_.insert(it, key);
    }

    bool Contains(const CorpseIdentity& key) const {
        if (!indexed_) return false;
        const auto it = std::lower_bound(sorted_.begin(), sorted_.end(), key);
        return it != sorted_.end() && *it == key;
    }

private:
    std::vector<CorpseIdentity> sorted_;
    bool indexed_ = false;
};

}  // namespace hsp::core
