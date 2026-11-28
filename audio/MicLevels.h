#pragma once

namespace sonar::audio {

// What the microphone page draws. Peaks are "loudest since last read": reading
// clears them, so a 30 Hz poll sees every transient.
struct MicLevels {
    float inputPeak = 0.0f;   // linear, before any processing
    float outputPeak = 0.0f;  // linear, what applications receive
    float gateReductionDb = 0.0f;
    float deEsserReductionDb = 0.0f;
    float compressorReductionDb = 0.0f;
    float limiterReductionDb = 0.0f;
    float noiseReductionDb = 0.0f;
    float speechProbability = 0.0f;  // the noise model's own estimate, 0..1
    bool gateOpen = false;
    bool active = false;  // the node pair exists and audio is flowing through it
};

}  // namespace sonar::audio
