/*
Fork features: ghost mode, anonymous device info, built-in proxy,
saving deleted / edited messages, streamer mode and others.
*/
#include "core/fork_features.h"

#include "apiwrap.h"
#include "base/random.h"
#include "base/options.h"
#include "core/application.h"
#include "core/core_settings.h"
#include "data/data_channel.h"
#include "data/data_peer.h"
#include "data/data_session.h"
#include "history/history.h"
#include "history/history_item.h"
#include "history/history_item_edition.h"
#include "main/main_account.h"
#include "main/main_domain.h"
#include "main/main_session.h"
#include "mtproto/mtproto_proxy_data.h"

#include <QtCore/QDate>
#include <QtCore/QMutex>

namespace Fork {
namespace {

const auto kDeletedMark = u"\n\n\U0001F5D1 удалено"_q;
const auto kEditedMark = u"\n\n✏️ было: "_q;

using SkippedReadKey = std::pair<const void*, uint64>;

base::flat_map<SkippedReadKey, MsgId> SkippedReads;

} // namespace

const char kOptionGhostMode[] = "fork-ghost-mode";
const char kOptionReadOnReply[] = "fork-read-on-reply";
const char kOptionSaveDeleted[] = "fork-save-deleted";
const char kOptionSaveEdits[] = "fork-save-edits";
const char kOptionHideAds[] = "fork-hide-ads";
const char kOptionHideStories[] = "fork-hide-stories";
const char kOptionStreamerMode[] = "fork-streamer-mode";
const char kOptionProofread[] = "fork-proofread-before-send";

base::options::toggle GhostModeOption({
	.id = kOptionGhostMode,
	.name = "Ghost mode",
	.description = "Don't send online status, typing, read receipts "
		"and story views.",
});

base::options::toggle ReadOnReplyOption({
	.id = kOptionReadOnReply,
	.name = "Ghost mode: read on reply",
	.description = "In ghost mode mark the chat as read "
		"when you send a message there.",
	.defaultValue = true,
});

base::options::toggle SaveDeletedOption({
	.id = kOptionSaveDeleted,
	.name = "Keep deleted messages",
	.description = "Don't remove messages deleted by others, "
		"mark them instead. Only while the app is running.",
	.defaultValue = true,
});

base::options::toggle SaveEditsOption({
	.id = kOptionSaveEdits,
	.name = "Keep edit history",
	.description = "Show the previous text of edited messages.",
	.defaultValue = true,
});

base::options::toggle HideAdsOption({
	.id = kOptionHideAds,
	.name = "Hide sponsored messages",
	.description = "Don't load ads in channels and bots.",
	.defaultValue = true,
});

base::options::toggle HideStoriesOption({
	.id = kOptionHideStories,
	.name = "Hide stories",
	.description = "Hide the stories bar above the chats list.",
	.defaultValue = true,
	.restartRequired = true,
});

base::options::toggle StreamerModeOption({
	.id = kOptionStreamerMode,
	.name = "Streamer mode",
	.description = "Hide phone numbers everywhere in the app.",
	.restartRequired = true,
});

base::options::toggle ProofreadOption({
	.id = kOptionProofread,
	.name = "Proofread before sending",
	.description = "Fix spelling and punctuation before sending, "
		"without rephrasing.",
});

bool GhostMode() {
	return GhostModeOption.value();
}

void SetGhostMode(bool enabled) {
	GhostModeOption.set(enabled);
}

rpl::producer<bool> GhostModeValue() {
	return rpl::single(
		rpl::empty
	) | rpl::then(
		GhostModeOption.changes()
	) | rpl::map([] {
		return GhostModeOption.value();
	});
}

bool ProofreadBeforeSend() {
	return ProofreadOption.value();
}

void SetProofreadBeforeSend(bool enabled) {
	ProofreadOption.set(enabled);
}

bool HideAds() {
	return HideAdsOption.value();
}

bool HideStories() {
	return HideStoriesOption.value();
}

bool StreamerMode() {
	return StreamerModeOption.value();
}

void SetStreamerMode(bool enabled) {
	StreamerModeOption.set(enabled);
}

void RememberSkippedRead(not_null<History*> history, MsgId tillId) {
	const auto key = SkippedReadKey(
		&history->session(),
		history->peer->id.value);
	auto &already = SkippedReads[key];
	if (already < tillId) {
		already = tillId;
	}
}

void OnMessageSent(not_null<History*> history) {
	if (!GhostMode() || !ReadOnReplyOption.value()) {
		return;
	}
	const auto key = SkippedReadKey(
		&history->session(),
		history->peer->id.value);
	const auto i = SkippedReads.find(key);
	if (i == end(SkippedReads)) {
		return;
	}
	const auto tillId = i->second;
	SkippedReads.erase(i);

	auto &api = history->session().api();
	if (const auto channel = history->peer->asChannel()) {
		api.request(MTPchannels_ReadHistory(
			channel->inputChannel(),
			MTP_int(tillId)
		)).send();
	} else {
		api.request(MTPmessages_ReadHistory(
			history->peer->input(),
			MTP_int(tillId)
		)).send();
	}
}

bool KeepDeletedMessage(not_null<HistoryItem*> item) {
	if (!SaveDeletedOption.value()
		|| item->isService()
		|| !item->isRegular()) {
		return false;
	}
	auto text = item->originalText();
	if (!text.text.endsWith(kDeletedMark)) {
		text.text.append(kDeletedMark);
		item->setText(std::move(text));
		item->history()->owner().requestItemTextRefresh(item);
	}
	return true;
}

void PrepareEdition(
		not_null<HistoryItem*> item,
		HistoryMessageEdition &edition) {
	if (!SaveEditsOption.value()
		|| item->out()
		|| item->isService()
		|| edition.editDate <= 0
		|| edition.textWithEntities.text.isEmpty()) {
		return;
	}
	const auto &old = item->originalText();
	const auto marker = old.text.indexOf(kEditedMark);
	const auto base = (marker >= 0) ? old.text.left(marker) : old.text;
	if (base.isEmpty()) {
		return;
	} else if (base == edition.textWithEntities.text) {
		// Same text came from the server, keep our history.
		edition.textWithEntities = old;
		return;
	}
	const auto tail = (marker >= 0) ? old.text.mid(marker) : QString();
	edition.textWithEntities.text.append(kEditedMark + base + tail);
}

QString RegistrationDateText(uint64 userId) {
	// Approximate points: user id -> year, month.
	struct Point {
		uint64 id = 0;
		int year = 0;
		int month = 0;
	};
	static constexpr auto kPoints = std::array<Point, 30>{ {
		{ 1'000'000ULL, 2013, 10 },
		{ 50'000'000ULL, 2014, 9 },
		{ 100'000'000ULL, 2015, 3 },
		{ 200'000'000ULL, 2016, 5 },
		{ 300'000'000ULL, 2016, 12 },
		{ 400'000'000ULL, 2017, 7 },
		{ 500'000'000ULL, 2018, 1 },
		{ 600'000'000ULL, 2018, 5 },
		{ 700'000'000ULL, 2018, 11 },
		{ 800'000'000ULL, 2019, 4 },
		{ 900'000'000ULL, 2019, 8 },
		{ 1'000'000'000ULL, 2019, 11 },
		{ 1'100'000'000ULL, 2020, 2 },
		{ 1'200'000'000ULL, 2020, 4 },
		{ 1'300'000'000ULL, 2020, 6 },
		{ 1'400'000'000ULL, 2020, 9 },
		{ 1'500'000'000ULL, 2020, 12 },
		{ 1'700'000'000ULL, 2021, 3 },
		{ 1'900'000'000ULL, 2021, 7 },
		{ 2'100'000'000ULL, 2021, 11 },
		{ 5'000'000'000ULL, 2021, 12 },
		{ 5'300'000'000ULL, 2022, 5 },
		{ 5'600'000'000ULL, 2022, 10 },
		{ 5'900'000'000ULL, 2023, 3 },
		{ 6'200'000'000ULL, 2023, 7 },
		{ 6'500'000'000ULL, 2023, 10 },
		{ 7'000'000'000ULL, 2024, 3 },
		{ 7'500'000'000ULL, 2024, 9 },
		{ 8'000'000'000ULL, 2025, 2 },
		{ 8'500'000'000ULL, 2025, 8 },
	} };
	const auto months = [](const Point &p) {
		return p.year * 12 + (p.month - 1);
	};
	auto total = 0;
	if (userId <= kPoints.front().id) {
		total = months(kPoints.front());
	} else if (userId >= kPoints.back().id) {
		total = months(kPoints.back());
	} else {
		for (auto i = 1; i != int(kPoints.size()); ++i) {
			const auto &to = kPoints[i];
			if (userId > to.id) {
				continue;
			}
			const auto &from = kPoints[i - 1];
			const auto part = double(userId - from.id)
				/ double(to.id - from.id);
			total = months(from)
				+ int(std::round(part * (months(to) - months(from))));
			break;
		}
	}
	static const auto kNames = std::array<QString, 12>{ {
		u"январь"_q, u"февраль"_q, u"март"_q, u"апрель"_q,
		u"май"_q, u"июнь"_q, u"июль"_q, u"август"_q,
		u"сентябрь"_q, u"октябрь"_q, u"ноябрь"_q, u"декабрь"_q,
	} };
	const auto prefix = (userId >= kPoints.back().id)
		? u"после "_q
		: u"≈ "_q;
	return prefix
		+ kNames[total % 12]
		+ ' '
		+ QString::number(total / 12);
}

const char kRandomDeviceChoice[] = "?random";

namespace {

QMutex DeviceMutex;
DevicePreset CurrentDevice;
bool DeviceApplied = false;

[[nodiscard]] DevicePreset ResolveDevice(const QString &choice) {
	const auto &list = DevicePresets();
	if (choice.isEmpty()) {
		return list.front();
	} else if (choice == QLatin1String(kRandomDeviceChoice)) {
		return list[base::RandomIndex(int(list.size()))];
	}
	for (const auto &preset : list) {
		if (preset.model == choice) {
			return preset;
		}
	}
	return { choice, u"1.0"_q, QString() };
}

} // namespace

const std::vector<DevicePreset> &DevicePresets() {
	static const auto result = std::vector<DevicePreset>{
		{ u"PlayStation 5"_q, u"PS5 System Software 11.00"_q, u"🎮"_q },
		{ u"PlayStation 2"_q, u"PS2 BIOS 2.30"_q, u"🕹"_q },
		{ u"Xbox Series X"_q, u"Xbox OS 10.0.26100"_q, u"🟩"_q },
		{ u"Nintendo Switch 2"_q, u"Horizon 20.1.0"_q, u"🍄"_q },
		{ u"Steam Deck OLED"_q, u"SteamOS 3.7"_q, u"🎲"_q },
		{ u"Game Boy Color"_q, u"Nintendo GBC"_q, u"👾"_q },
		{ u"Tamagotchi"_q, u"Bandai OS 1.0"_q, u"🥚"_q },
		{ u"Nokia 3310"_q, u"Series 30"_q, u"🧱"_q },
		{ u"iPhone 2G"_q, u"iPhone OS 1.0"_q, u"📱"_q },
		{ u"Apple Watch Ultra 3"_q, u"watchOS 26.1"_q, u"⌚"_q },
		{ u"Samsung Smart Fridge"_q, u"Tizen 7.0"_q, u"🧊"_q },
		{ u"LG Smart Microwave"_q, u"webOS 6.0"_q, u"🍿"_q },
		{ u"Xiaomi Smart Kettle"_q, u"HyperOS IoT 2.1"_q, u"🫖"_q },
		{ u"Smart Toaster"_q, u"ToasterOS 2.0"_q, u"🍞"_q },
		{ u"Roomba j9+"_q, u"iRobot OS 24.29"_q, u"🧹"_q },
		{ u"Tesla Model S"_q, u"Tesla OS 2025.44"_q, u"🚗"_q },
		{ u"Casio fx-991EX"_q, u"ClassWiz 1.0"_q, u"🧮"_q },
		{ u"Curiosity Rover"_q, u"VxWorks 6.9"_q, u"🚀"_q },
		{ u"ISS Laptop"_q, u"Debian 12 (Orbit)"_q, u"🛰"_q },
		{ u"Pentagon Mainframe"_q, u"Classified"_q, u"🕵"_q },
	};
	return result;
}

void ApplyDeviceChoice(const QString &choice) {
	auto resolved = ResolveDevice(choice);
	QMutexLocker lock(&DeviceMutex);
	CurrentDevice = std::move(resolved);
	DeviceApplied = true;
}

QString DeviceChoice() {
	return Core::App().settings().customDeviceModel();
}

void SetDeviceChoice(const QString &choice) {
	ApplyDeviceChoice(choice);
	auto &settings = Core::App().settings();
	if (settings.customDeviceModel() == choice) {
		// Same value (e.g. random again) - force the sessions list update.
		settings.setCustomDeviceModel(choice + ' ');
	}
	settings.setCustomDeviceModel(choice);
	Core::App().saveSettingsDelayed();

	// New connections send the new device in initConnection.
	for (const auto &[index, account] : Core::App().domain().accounts()) {
		if (account->sessionExists()) {
			account->mtp().restart();
		}
	}
}

QString AnonDeviceModel() {
	QMutexLocker lock(&DeviceMutex);
	return DeviceApplied
		? CurrentDevice.model
		: DevicePresets().front().model;
}

QString AnonSystemVersion() {
	QMutexLocker lock(&DeviceMutex);
	return DeviceApplied
		? CurrentDevice.system
		: DevicePresets().front().system;
}

QString AnonSystemLangCode() {
	return u"en"_q;
}

double AnonTimezoneOffset() {
	return 3600.; // Same as the proxy server (Germany).
}

void ApplyBuiltInProxy() {
#ifdef FORK_PROXY_HOST
	auto proxy = MTP::ProxyData();
	proxy.type = MTP::ProxyData::Type::Mtproto;
	proxy.host = QString::fromLatin1(QT_STRINGIFY(FORK_PROXY_HOST));
	proxy.port = uint32(FORK_PROXY_PORT);
	proxy.password = QString::fromLatin1(QT_STRINGIFY(FORK_PROXY_SECRET));
	if (!proxy.valid()) {
		return;
	}
	auto &settings = Core::App().settings().proxy();
	if (settings.indexInList(proxy) < 0) {
		settings.insertToList(0, proxy);
	}
	settings.setSelected(proxy);
	settings.setSettings(MTP::ProxyData::Settings::Enabled);
	settings.setUseProxyForCalls(true);
	settings.setTryIPv6(false);
	settings.setProxyRotationEnabled(false);
#endif // FORK_PROXY_HOST
}

} // namespace Fork
