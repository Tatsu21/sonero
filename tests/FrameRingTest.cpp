#include <QtTest>

#include <vector>

#include "audio/FrameRing.h"

using sonar::audio::FrameRing;
using sonar::audio::Playout;

class FrameRingTest : public QObject {
    Q_OBJECT

private slots:
    void survivesTheTwoSidesSwappingOrder();
    void refillsOnceAfterAnUnderrun();
    void skipsABacklogLeftWithoutAReader();
};

namespace {
constexpr std::uint32_t kCycle = 128;

void write(FrameRing<1>& ring, std::uint32_t frames = kCycle) {
    const std::vector<float> samples(frames, 1.0f);
    ring.push(samples.data(), frames);
}

std::uint32_t read(FrameRing<1>& ring, Playout& playout) {
    const std::uint32_t taken = playout.take(ring, kCycle);
    ring.consume(taken);
    return taken;
}
}  // namespace

void FrameRingTest::survivesTheTwoSidesSwappingOrder() {
    FrameRing<1> ring(16384);
    Playout playout;
    for (int i = 0; i < 4; ++i) {
        write(ring);
        (void)read(ring, playout);
    }
    // Reader first, then writer first, over and over: never a short read.
    for (int i = 0; i < 100; ++i) {
        QCOMPARE(read(ring, playout), kCycle);
        write(ring);
        write(ring);
        QCOMPARE(read(ring, playout), kCycle);
    }
}

void FrameRingTest::refillsOnceAfterAnUnderrun() {
    FrameRing<1> ring(16384);
    Playout playout;
    write(ring, kCycle + Playout::kPrefillFrames);
    while (read(ring, playout) != 0) {
    }
    write(ring);
    QCOMPARE(read(ring, playout), 0u);  // still filling, not a short read every cycle
    write(ring, Playout::kPrefillFrames);
    QCOMPARE(read(ring, playout), kCycle);
}

void FrameRingTest::skipsABacklogLeftWithoutAReader() {
    FrameRing<1> ring(16384);
    Playout playout;
    for (int i = 0; i < 200; ++i) write(ring);  // the microphone page open, no app recording
    QCOMPARE(read(ring, playout), kCycle);
    QCOMPARE(ring.available(), Playout::kPrefillFrames);
}

QTEST_GUILESS_MAIN(FrameRingTest)
#include "FrameRingTest.moc"
