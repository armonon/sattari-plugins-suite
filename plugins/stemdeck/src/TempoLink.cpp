#if STEMDECK_HAS_LINK
 #include <ableton/Link.hpp>
#endif
#include "TempoLink.h"

namespace stemdeck
{

#if STEMDECK_HAS_LINK

struct TempoLink::Impl
{
    explicit Impl (double bpm) : link (bpm) {}

    ableton::Link link;

    // Audio thread only.
    BlockClock blocks;
    LinkFollower follower;
    double rate = 0.0, settling = 0.0;
    std::uint32_t epoch = 0;

    void restart (double sampleRate) noexcept
    {
        blocks.reset();
        follower.reset();
        rate = sampleRate;
        settling = 0.5;      // seconds of readings before the clock may be moved
    }
};

TempoLink::TempoLink() = default;
TempoLink::~TempoLink() { live.store (nullptr); }
bool TempoLink::available() noexcept { return true; }

void TempoLink::setEnabled (bool shouldBeOn, double bpm)
{
    if (shouldBeOn == isEnabled()) return;
    if (shouldBeOn)
    {
        if (impl == nullptr) impl = std::make_unique<Impl> (bpm);
        setTempo (bpm);
        impl->link.enable (true);
        epoch.fetch_add (1, std::memory_order_relaxed);
        live.store (impl.get(), std::memory_order_release);
        on.store (true, std::memory_order_release);
        return;
    }
    on.store (false, std::memory_order_release);
    impl->link.enable (false);
}

double TempoLink::tempo() const { return impl != nullptr ? impl->link.captureAppSessionState().tempo() : 0.0; }

void TempoLink::setTempo (double bpm)
{
    if (impl == nullptr) return;
    auto state = impl->link.captureAppSessionState();
    state.setTempo (bpm, impl->link.clock().micros());
    impl->link.commitAppSessionState (state);
}

int TempoLink::peers() const noexcept
{
    const auto* i = live.load (std::memory_order_acquire);
    return i != nullptr && isEnabled() ? (int) i->link.numPeers() : 0;
}

LinkFollower::Move TempoLink::follow (double beat, double bpm, int frames, double sampleRate,
                                      double delaySamples, bool audible, bool gliding) noexcept
{
    auto* i = live.load (std::memory_order_acquire);
    if (i == nullptr || ! isEnabled() || frames <= 0 || ! (sampleRate > 0.0)) return {};
    const auto wanted = epoch.load (std::memory_order_relaxed);
    if (i->rate != sampleRate || i->epoch != wanted) { i->epoch = wanted; i->restart (sampleRate); }

    const std::chrono::microseconds now (std::llround (
        i->blocks.start ((double) i->link.clock().micros().count(), frames, sampleRate)));
    const double blockSeconds = frames / sampleRate;
    if (i->settling > 0.0) { i->settling -= blockSeconds; return {}; }

    const auto heard = now + std::chrono::microseconds (std::llround (delaySamples / sampleRate * 1.0e6));
    auto state = i->link.captureAudioSessionState();
    const auto move = i->follower.step (beat, state.beatAtTime (heard, LinkFollower::kBar), bpm, blockSeconds,
                                        audible, gliding, i->link.numPeers() == 0);
    if (move.kind != LinkFollower::Move::Kind::tellLink) return move;
    state.forceBeatAtTime (beat, heard, LinkFollower::kBar);
    i->link.commitAudioSessionState (state);
    return {};
}

#else

struct TempoLink::Impl {};
TempoLink::TempoLink() = default;
TempoLink::~TempoLink() = default;
bool TempoLink::available() noexcept { return false; }
void TempoLink::setEnabled (bool, double) {}
double TempoLink::tempo() const { return 0.0; }
void TempoLink::setTempo (double) {}
int TempoLink::peers() const noexcept { return 0; }
LinkFollower::Move TempoLink::follow (double, double, int, double, double, bool, bool) noexcept { return {}; }

#endif

} // namespace stemdeck
