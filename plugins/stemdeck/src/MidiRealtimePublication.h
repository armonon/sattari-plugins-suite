#pragma once
#include <atomic>
#include <memory>
#include <vector>
#include <algorithm>

// Single publisher (message thread), single audio reader. The hazard protects
// immutable payloads; their final release is always performed by the publisher.
template<class T> class MidiRealtimePublication
{
public:
    void publish(std::shared_ptr<const T> next)
    {
        auto previous=std::move(owner);owner=std::move(next);current.store(owner.get());
        if(previous)retired.push_back(std::move(previous));
        const auto* pinned=hazard.load();
        std::erase_if(retired,[pinned](const auto& value){return value.get()!=pinned;});
    }
    std::shared_ptr<const T> getOnMessageThread() const {return owner;}
    const T* pin() noexcept
    {
        for(int attempt=0;attempt<2;++attempt){const auto* p=current.load();hazard.store(p);if(p==current.load())return p;}
        hazard.store(nullptr);return nullptr;
    }
    void unpin() noexcept {hazard.store(nullptr);}
private:
    std::shared_ptr<const T> owner;std::vector<std::shared_ptr<const T>> retired;
    std::atomic<const T*> current{nullptr},hazard{nullptr};
};
