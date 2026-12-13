/*
Fork features: ghost mode, anonymous device info, built-in proxy,
saving deleted / edited messages, streamer mode and others.
*/
#pragma once

#include "data/data_msg_id.h"

#include <rpl/producer.h>

class History;
class HistoryItem;
struct HistoryMessageEdition;

namespace Fork {

extern const char kOptionGhostMode[];
extern const char kOptionReadOnReply[];
extern const char kOptionSaveDeleted[];
extern const char kOptionSaveEdits[];
extern const char kOptionHideAds[];
extern const char kOptionHideStories[];
extern const char kOptionStreamerMode[];
extern const char kOptionProofread[];

// No "online", "typing", read receipts and story views.
[[nodiscard]] bool GhostMode();
void SetGhostMode(bool enabled);
[[nodiscard]] rpl::producer<bool> GhostModeValue();

// Check spelling and punctuation before sending.
[[nodiscard]] bool ProofreadBeforeSend();
void SetProofreadBeforeSend(bool enabled);

[[nodiscard]] bool HideAds();
[[nodiscard]] bool HideStories();
[[nodiscard]] bool StreamerMode();
void SetStreamerMode(bool enabled);

// Ghost mode read receipts: remember what we didn't send
// and send it when the user writes to the chat.
void RememberSkippedRead(not_null<History*> history, MsgId tillId);
void OnMessageSent(not_null<History*> history);

// Returns true if the item was kept and marked as deleted.
[[nodiscard]] bool KeepDeletedMessage(not_null<HistoryItem*> item);

// Appends the previous text to the edition, if needed.
void PrepareEdition(
	not_null<HistoryItem*> item,
	HistoryMessageEdition &edition);

// Approximate account registration date by user id.
[[nodiscard]] QString RegistrationDateText(uint64 userId);

// Fake device shown in active sessions.
struct DevicePreset {
	QString model;
	QString system;
	QString emoji;
};
[[nodiscard]] const std::vector<DevicePreset> &DevicePresets();

// The choice is kept in Core settings (customDeviceModel):
// empty = PlayStation 5, kRandomDeviceChoice = random on every launch,
// a preset model = that preset, anything else = own device name.
extern const char kRandomDeviceChoice[];
void ApplyDeviceChoice(const QString &choice); // Call on start.
void SetDeviceChoice(const QString &choice); // Saves and reconnects.
[[nodiscard]] QString DeviceChoice();

// Values sent to Telegram instead of the real ones (thread-safe).
[[nodiscard]] QString AnonDeviceModel();
[[nodiscard]] QString AnonSystemVersion();
[[nodiscard]] QString AnonSystemLangCode();
[[nodiscard]] double AnonTimezoneOffset();

// Forces the built-in proxy (if it was compiled in). Call on start.
void ApplyBuiltInProxy();

} // namespace Fork
