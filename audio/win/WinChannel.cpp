#include "audio/win/WinChannel.h"

#include <algorithm>
#include <cmath>

#include "audio/win/WinUtil.h"
#include "core/Log.h"
#include "dsp/DspMath.h"

namespace sonar::audio::win {

namespace {

// A third of a second of stereo per application.
constexpr std::uint32_t kRingFrames = 16384;
// Largest block the chain is handed at once; WASAPI asks for ~1440 at most.
constexpr std::uint32_t kMaxBlock = 4096;
// Held back before playing, and again after an underrun. Application loopback
// delivers in 10 ms packets, so one packet of margin.
constexpr std::uint32_t kPrefillFrames = 480;
// Past this much queued on top of one request, skip ahead to the margin: the two
// clocks have drifted, and the delay must not grow with them.
constexpr std::uint32_t kMaxBacklogFrames = 2400;  // 50 ms

}  // namespace

struct WinChannel::Source {
    explicit Source(std::uint32_t pid) : processId(pid), ring(kRingFrames) {}
    std::uint32_t processId;
    FrameRing<2> ring;
    bool primed = false;  // output thread only
    WasapiStream stream;
};

WinChannel::WinChannel() : mix_(static_cast<std::size_t>(kMaxBlock) * 2, 0.0f) {
    chain_.prepare(static_cast<float>(WasapiStream::kSampleRate));
}

WinChannel::~WinChannel() { stop(); }

void WinChannel::setSettings(const dsp::ChannelChainSettings& s) { settings_.set(s); }
dsp::ChannelChainSettings WinChannel::settings() const { return settings_.get(); }
void WinChannel::setEqualizer(const dsp::EqSettings& eq) { eq_.set(eq); }
dsp::EqSettings WinChannel::equalizer() const { return eq_.get(); }
void WinChannel::setBass(const dsp::BassStageSettings& bass) { bass_.set(bass); }
dsp::BassStageSettings WinChannel::bass() const { return bass_.get(); }

WinChannelLevels WinChannel::takeLevels() {
    WinChannelLevels levels;
    levels.peakLeft = peakLeft_.exchange(0.0f, std::memory_order_relaxed);
    levels.peakRight = peakRight_.exchange(0.0f, std::memory_order_relaxed);
    levels.active = output_.isOpen() && sawAudio_.load(std::memory_order_relaxed);
    return levels;
}

bool WinChannel::captures(std::uint32_t processId) const {
    const std::lock_guard<std::mutex> lock(sourcesMutex_);
    return std::any_of(sources_.begin(), sources_.end(),
                       [&](const auto& s) { return s->processId == processId; });
}

void WinChannel::update(const std::vector<std::uint32_t>& processIds, const std::wstring& output) {
    if (processIds.empty()) {
        stop();
        return;
    }

    // A process that went away cannot be refused any more; one that comes back with
    // the same id later is worth another try.
    for (auto it = refused_.begin(); it != refused_.end();) {
        const bool listed =
            std::find(processIds.begin(), processIds.end(), *it) != processIds.end();
        it = listed ? std::next(it) : refused_.erase(it);
    }

    // Captures first: drop what is no longer wanted or has died. The stream is closed
    // before the source leaves the list, so its writer is gone before its reader.
    std::vector<std::unique_ptr<Source>> dropped;
    {
        std::vector<Source*> closing;
        {
            const std::lock_guard<std::mutex> lock(sourcesMutex_);
            for (const auto& s : sources_) {
                const bool wanted = std::find(processIds.begin(), processIds.end(),
                                              s->processId) != processIds.end();
                if (!wanted || s->stream.failed()) closing.push_back(s.get());
            }
        }
        for (Source* s : closing) s->stream.close();
        const std::lock_guard<std::mutex> lock(sourcesMutex_);
        for (auto it = sources_.begin(); it != sources_.end();) {
            if (std::find(closing.begin(), closing.end(), it->get()) != closing.end()) {
                dropped.push_back(std::move(*it));
                it = sources_.erase(it);
            } else {
                ++it;
            }
        }
    }
    dropped.clear();

    for (const std::uint32_t pid : processIds) {
        if (captures(pid) || refused_.count(pid) != 0) continue;
        auto source = std::make_unique<Source>(pid);
        Source* raw = source.get();
        const bool opened = raw->stream.openProcessLoopback(pid, [raw](float* data, std::uint32_t frames) {
            raw->ring.push(data, frames);
        });
        if (!opened) {
            log::warn("Channel: could not capture process {}", pid);
            refused_.insert(pid);
            continue;
        }
        const std::lock_guard<std::mutex> lock(sourcesMutex_);
        sources_.push_back(std::move(source));
    }

    // Then the output: reopen when it moved or its device went away.
    if (!output_.isOpen() || output_.failed() || output != outputId_) {
        output_.close();
        outputId_ = output;
        if (!output_.openRender(output, 2, [this](float* out, std::uint32_t frames) {
                render(out, frames);
            })) {
            log::warn("Channel: could not open its output {}",
                      output.empty() ? std::string("(default)") : toUtf8(output));
        }
    }
}

void WinChannel::stop() {
    output_.close();
    std::vector<std::unique_ptr<Source>> all;
    {
        const std::lock_guard<std::mutex> lock(sourcesMutex_);
        all.swap(sources_);
    }
    for (auto& s : all) s->stream.close();
    refused_.clear();
    sawAudio_.store(false, std::memory_order_relaxed);
}

void WinChannel::render(float* out, std::uint32_t frames) {
    const dsp::ScopedFlushDenormals ftz;
    settings_.take([this](const auto& s) { chain_.setSettings(s); });
    eq_.take([this](const auto& eq) { chain_.setEqualizer(eq); });
    bass_.take([this](const auto& bass) { chain_.setBass(bass); });

    const std::lock_guard<std::mutex> lock(sourcesMutex_);
    std::uint32_t done = 0;
    while (done < frames) {
        const std::uint32_t block = std::min(frames - done, kMaxBlock);
        std::fill_n(mix_.begin(), static_cast<std::size_t>(block) * 2, 0.0f);

        bool any = false;
        for (const auto& s : sources_) {
            std::uint32_t available = s->ring.available();
            if (!s->primed && available >= block + kPrefillFrames) {
                s->primed = true;
            } else if (s->primed && available < block) {
                s->primed = false;  // ran dry: wait for the margin again
            }
            if (!s->primed) continue;
            if (available > block + kMaxBacklogFrames) {
                s->ring.consume(available - (block + kPrefillFrames));
                available = block + kPrefillFrames;
            }
            for (std::uint32_t i = 0; i < block; ++i) {
                const float* f = s->ring.frame(i);
                mix_[i * 2] += f[0];
                mix_[i * 2 + 1] += f[1];
            }
            s->ring.consume(block);
            any = true;
        }

        chain_.process(mix_.data(), static_cast<int>(block));
        const dsp::ChannelMeters m = chain_.meters();
        if (m.peakLeft > peakLeft_.load(std::memory_order_relaxed)) {
            peakLeft_.store(m.peakLeft, std::memory_order_relaxed);
        }
        if (m.peakRight > peakRight_.load(std::memory_order_relaxed)) {
            peakRight_.store(m.peakRight, std::memory_order_relaxed);
        }
        if (any) sawAudio_.store(true, std::memory_order_relaxed);

        std::copy_n(mix_.begin(), static_cast<std::size_t>(block) * 2,
                    out + static_cast<std::size_t>(done) * 2);
        done += block;
    }
}

}  // namespace sonar::audio::win
