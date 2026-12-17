#pragma once

namespace stemdeck
{
/** Run-time gate for the native Core ML stem engine (AppleStemEngine.cpp).

    The macOS app runs on 13.3+, the engine only on macOS 14+ Apple Silicon: 13 is
    untested and the Swift engine has no Intel slice. When false, no Swift or Core ML
    code is called, AppleStemEngine::defaultModelFile() is empty and StemProvider uses
    ONNX. SATTARI_STEMDECK_COREML=0 forces false (tests, diagnostics).
*/
bool nativeStemsSupportedHere() noexcept;
}
