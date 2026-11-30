/*
Fork features: ghost mode, anonymous device info, built-in proxy.
*/
#pragma once

namespace Fork {

extern const char kOptionGhostMode[];

// No "online", "typing", read receipts and story views.
[[nodiscard]] bool GhostMode();

// Values sent to Telegram instead of the real ones.
[[nodiscard]] QString AnonDeviceModel();
[[nodiscard]] QString AnonSystemVersion();
[[nodiscard]] QString AnonSystemLangCode();
[[nodiscard]] double AnonTimezoneOffset();

// Forces the built-in proxy (if it was compiled in). Call on start.
void ApplyBuiltInProxy();

} // namespace Fork
