#pragma once
#include <memory>
#include <utility>

namespace hsp::core {

// Keep the state alive across a move of its call, and release engine data before leaving the use site.
// The caller can invalidate the buffer first if reflection is no longer available.
template<class Owner>
class OwnedOutputs {
public:
    explicit OwnedOutputs(std::shared_ptr<Owner> owner) : owner_(std::move(owner)) {}
    OwnedOutputs(const OwnedOutputs&) = delete;
    OwnedOutputs& operator=(const OwnedOutputs&) = delete;
    ~OwnedOutputs() { if (owner_) owner_->Release(); }
private:
    std::shared_ptr<Owner> owner_;
};

}  // namespace hsp::core
