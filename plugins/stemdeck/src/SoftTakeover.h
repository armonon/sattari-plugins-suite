#pragma once

/**
 * Prevents parameter jumps when a hardware absolute-encoder value doesn't match
 * the current software value.
 *
 * Self-calibrating: call update(hwValue, currentParamValue) on every incoming CC.
 * Returns true when the hardware has caught up and the value should be applied.
 * Automatically re-gates if the parameter is moved externally (preset load, automation).
 *
 * Ported from Mixxx's src/controllers/softtakeover.cpp, simplified for JUCE
 * float-param use. Changed from the original: one value at a time, no clock.
 *
 * Mixxx, Digital DJ'ing software (https://mixxx.org)
 * Copyright (C) 2001-2026 Mixxx Development Team
 * Mixxx is free software under the GNU General Public License, version 2 or (at
 * your option) any later version; used here under version 3 (see /LICENSE).
 * WITHOUT ANY WARRANTY. A commercial JUCE or Rubber Band licence does not cover
 * this file: a closed-source build would need it rewritten (/LICENSING.md).
 */
class SoftTakeover
{
public:
    /**
     * Call with each incoming normalized [0,1] hardware value and the current [0,1]
     * parameter value. Returns true when the value should be applied to the parameter.
     */
    bool update (float hwValue, float currentParamValue) noexcept
    {
        // Once tracking: keep applying hardware directly.
        // Re-gate only if the param diverged significantly (preset load, automation).
        if (tracking)
        {
            if (std::abs (currentParamValue - lastApplied) > threshold)
                tracking = false;   // param was changed externally — wait for hw to catch up
            else
            {
                lastHw = hwValue;
                lastApplied = hwValue;
                return true;
            }
        }

        // Not tracking: wait for the hardware to reach the current parameter value.
        const bool closeEnough = std::abs (hwValue - currentParamValue) <= threshold;
        const bool justCrossed = (lastHw >= 0.0f)
                              && ((lastHw < currentParamValue && hwValue >= currentParamValue)
                               || (lastHw > currentParamValue && hwValue <= currentParamValue));

        lastHw = hwValue;

        if (closeEnough || justCrossed)
        {
            tracking  = true;
            lastApplied = hwValue;
            return true;
        }

        return false;
    }

    void setThreshold (float t) noexcept { threshold = juce::jlimit (0.001f, 0.1f, t); }
    void reset() noexcept
    {
        lastHw = -1.0f;
        lastApplied = 0.0f;
        tracking = false;
    }

private:
    float threshold   = 0.02f;   // 2 % of normalized range
    float lastHw      = -1.0f;   // -1 = no prior hw value
    float lastApplied = 0.0f;    // last value we wrote to the param
    bool  tracking    = false;   // true once hw caught up
};
