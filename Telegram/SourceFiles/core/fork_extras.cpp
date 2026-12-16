/*
Fork extras: local names and notes, hidden chats, per-account passwords,
panic button, translating own messages, chat statistics and userbot
command buttons. Everything is stored only on this computer in
tdata/fork_extras.json, nothing is sent to Telegram.
*/
#include "core/fork_extras.h"

#include "apiwrap.h"
#include "api/api_common.h"
#include "base/call_delayed.h"
#include "base/unixtime.h"
#include "base/weak_ptr.h"
#include "core/application.h"
#include "core/fork_features.h"
#include "data/data_peer.h"
#include "data/data_session.h"
#include "data/data_user.h"
#include "history/history.h"
#include "history/history_item.h"
#include "main/main_account.h"
#include "main/main_domain.h"
#include "main/main_session.h"
#include "mainwidget.h"
#include "mtproto/sender.h"
#include "settings.h"
#include "storage/storage_domain.h"
#include "ui/layers/generic_box.h"
#include "ui/qt_object_factory.h"
#include "ui/rp_widget.h"
#include "ui/widgets/fields/input_field.h"
#include "ui/widgets/fields/password_input.h"
#include "ui/widgets/labels.h"
#include "ui/widgets/menu/menu_add_action_callback_factory.h"
#include "ui/widgets/popup_menu.h"
#include "window/window_controller.h"
#include "window/window_session_controller.h"
#include "styles/style_boxes.h"
#include "styles/style_info.h"
#include "styles/style_layers.h"
#include "styles/style_menu_icons.h"
#include "styles/style_widgets.h"

#include <QtCore/QCryptographicHash>
#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QJsonArray>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtCore/QRegularExpression>
#include <QtCore/QSaveFile>
#include <QtNetwork/QNetworkAccessManager>
#include <QtNetwork/QNetworkReply>
#include <QtNetwork/QNetworkRequest>

namespace Fork {
namespace {

constexpr auto kStatsPages = 10; // Up to 1000 last messages.
constexpr auto kStatsPageSize = 100;

struct Store {
	base::flat_map<uint64, QString> names;
	base::flat_map<uint64, QString> notes;
	base::flat_set<uint64> hidden;
	base::flat_map<uint64, QString> translate;
	base::flat_map<uint64, QString> passwords; // account user id -> hash
	QStringList userbotCommands;
	QString vaultUrl;
	QString vaultToken;
	bool loaded = false;
};

Store Stored;
bool Revealed = false;
base::flat_set<uint64> Unlocked;
uint64 PendingUnlock = 0;
rpl::event_stream<> Changes;
rpl::lifetime LocksLifetime;

// Ui::PasswordInput is not an RpWidget, so it lives inside a row widget.
not_null<Ui::PasswordInput*> AddPasswordRow(
		not_null<Ui::GenericBox*> box,
		const QString &placeholder) {
	const auto &fieldSt = st::defaultInputField;
	const auto row = box->addRow(object_ptr<Ui::RpWidget>(box));
	row->resize(row->width(), fieldSt.heightMin);
	const auto field = Ui::CreateChild<Ui::PasswordInput>(
		row,
		fieldSt,
		rpl::single(placeholder));
	row->sizeValue() | rpl::on_next([=](QSize size) {
		field->resize(size.width(), field->height());
	}, row->lifetime());
	return field;
}

[[nodiscard]] QStringList DefaultUserbotCommands() {
	return {
		u".gn "_q,
		u".gs "_q,
		u".music "_q,
		u".afk"_q,
		u".wth"_q,
		u".mute"_q,
		u".update"_q,
		u".help"_q,
	};
}

[[nodiscard]] QString StorePath() {
	return cWorkingDir() + u"tdata/fork_extras.json"_q;
}

[[nodiscard]] QJsonObject MapToJson(
		const base::flat_map<uint64, QString> &map) {
	auto result = QJsonObject();
	for (const auto &[key, value] : map) {
		result.insert(QString::number(key), value);
	}
	return result;
}

[[nodiscard]] base::flat_map<uint64, QString> MapFromJson(
		const QJsonValue &value) {
	auto result = base::flat_map<uint64, QString>();
	const auto object = value.toObject();
	for (auto i = object.begin(); i != object.end(); ++i) {
		const auto key = i.key().toULongLong();
		const auto text = i.value().toString();
		if (key && !text.isEmpty()) {
			result.emplace(key, text);
		}
	}
	return result;
}

Store &Load() {
	if (Stored.loaded) {
		return Stored;
	}
	Stored.loaded = true;
	Stored.userbotCommands = DefaultUserbotCommands();
	auto file = QFile(StorePath());
	if (!file.open(QIODevice::ReadOnly)) {
		return Stored;
	}
	const auto document = QJsonDocument::fromJson(file.readAll());
	const auto root = document.object();
	Stored.names = MapFromJson(root.value(u"names"_q));
	Stored.notes = MapFromJson(root.value(u"notes"_q));
	Stored.translate = MapFromJson(root.value(u"translate"_q));
	Stored.passwords = MapFromJson(root.value(u"passwords"_q));
	Stored.vaultUrl = root.value(u"vault_url"_q).toString();
	Stored.vaultToken = root.value(u"vault_token"_q).toString();
	for (const auto &value : root.value(u"hidden"_q).toArray()) {
		if (const auto id = value.toString().toULongLong()) {
			Stored.hidden.emplace(id);
		}
	}
	if (root.contains(u"userbot"_q)) {
		Stored.userbotCommands.clear();
		for (const auto &value : root.value(u"userbot"_q).toArray()) {
			const auto command = value.toString();
			if (!command.trimmed().isEmpty()) {
				Stored.userbotCommands.push_back(command);
			}
		}
	}
	return Stored;
}

void Save() {
	auto &data = Load();
	auto root = QJsonObject();
	root.insert(u"names"_q, MapToJson(data.names));
	root.insert(u"notes"_q, MapToJson(data.notes));
	root.insert(u"translate"_q, MapToJson(data.translate));
	root.insert(u"passwords"_q, MapToJson(data.passwords));
	auto hidden = QJsonArray();
	for (const auto id : data.hidden) {
		hidden.push_back(QString::number(id));
	}
	root.insert(u"hidden"_q, hidden);
	root.insert(u"userbot"_q, QJsonArray::fromStringList(data.userbotCommands));
	root.insert(u"vault_url"_q, data.vaultUrl);
	root.insert(u"vault_token"_q, data.vaultToken);

	QDir().mkpath(cWorkingDir() + u"tdata"_q);
	auto file = QSaveFile(StorePath());
	if (file.open(QIODevice::WriteOnly)) {
		file.write(QJsonDocument(root).toJson(QJsonDocument::Indented));
		file.commit();
	}
	Changes.fire({});
}

void SetValue(
		base::flat_map<uint64, QString> &map,
		uint64 key,
		const QString &value) {
	const auto clean = value.trimmed();
	if (clean.isEmpty()) {
		map.remove(key);
	} else {
		map[key] = clean;
	}
	Save();
}

[[nodiscard]] QString Value(
		const base::flat_map<uint64, QString> &map,
		uint64 key) {
	const auto i = map.find(key);
	return (i != end(map)) ? i->second : QString();
}

[[nodiscard]] uint64 AccountKey(not_null<Main::Account*> account) {
	return account->sessionExists()
		? account->session().userId().bare
		: 0;
}

[[nodiscard]] QString HashPassword(uint64 key, const QString &password) {
	const auto salted = u"tdesktop-fork:"_q
		+ QString::number(key)
		+ ':'
		+ password;
	return QString::fromLatin1(QCryptographicHash::hash(
		salted.toUtf8(),
		QCryptographicHash::Sha256).toHex());
}

[[nodiscard]] bool NeedsUnlock(not_null<Main::Account*> account) {
	const auto key = AccountKey(account);
	return key
		&& Load().passwords.contains(key)
		&& !Unlocked.contains(key);
}

void RefreshChatsList(const base::flat_set<uint64> &ids) {
	for (const auto &[index, account] : Core::App().domain().accounts()) {
		if (!account->sessionExists()) {
			continue;
		}
		auto &owner = account->session().data();
		for (const auto id : ids) {
			if (const auto history = owner.historyLoaded(
					PeerId(PeerIdHelper(id)))) {
				history->updateChatListExistence();
			}
		}
	}
}

void ShowInActiveWindow(object_ptr<Ui::BoxContent> box) {
	if (const auto window = Core::App().activeWindow()) {
		window->show(std::move(box));
	}
}

void TextInputBox(
		not_null<Ui::GenericBox*> box,
		const QString &title,
		const QString &about,
		const QString &placeholder,
		const QString &value,
		bool multiline,
		Fn<void(QString)> save) {
	box->setTitle(rpl::single(title));
	box->setWidth(st::boxWideWidth);
	if (!about.isEmpty()) {
		box->addRow(
			object_ptr<Ui::FlatLabel>(
				box,
				rpl::single(about),
				st::boxLabel),
			st::boxRowPadding + style::margins(0, 0, 0, st::boxPadding.bottom()));
	}
	const auto field = multiline
		? box->addRow(object_ptr<Ui::InputField>(
			box,
			st::editPeerDescription,
			Ui::InputField::Mode::MultiLine,
			rpl::single(placeholder),
			value))
		: box->addRow(object_ptr<Ui::InputField>(
			box,
			st::editPeerTitleField,
			rpl::single(placeholder),
			value));
	box->setFocusCallback([=] {
		field->setFocusFast();
	});
	const auto submit = [=] {
		const auto result = field->getLastText();
		box->closeBox();
		save(result);
	};
	if (!multiline) {
		field->submits() | rpl::on_next(submit, field->lifetime());
	}
	box->addButton(rpl::single(u"Сохранить"_q), submit);
	box->addButton(rpl::single(u"Отмена"_q), [=] { box->closeBox(); });
}

void UnlockBox(
		not_null<Ui::GenericBox*> box,
		uint64 key,
		QString accountName,
		Fn<void()> done,
		Fn<void()> cancelled) {
	box->setTitle(rpl::single(u"Аккаунт под паролем"_q));
	box->addRow(
		object_ptr<Ui::FlatLabel>(
			box,
			rpl::single(u"Введи пароль, чтобы открыть «"_q
				+ accountName
				+ u"»."_q),
			st::boxLabel),
		st::boxRowPadding + style::margins(0, 0, 0, st::boxPadding.bottom()));
	const auto field = AddPasswordRow(box, u"Пароль"_q);
	box->setFocusCallback([=] {
		field->setFocusFast();
	});
	const auto success = std::make_shared<bool>(false);
	const auto submit = [=] {
		const auto hash = HashPassword(key, field->getLastText());
		if (Value(Load().passwords, key) != hash) {
			field->showError();
			return;
		}
		*success = true;
		Unlocked.emplace(key);
		box->closeBox();
		done();
	};
	box->boxClosing() | rpl::on_next([=] {
		if (!*success && cancelled) {
			cancelled();
		}
	}, box->lifetime());
	box->addButton(rpl::single(u"Открыть"_q), submit);
	box->addButton(rpl::single(u"Отмена"_q), [=] { box->closeBox(); });
}

void SetPasswordBox(
		not_null<Ui::GenericBox*> box,
		not_null<Main::Session*> session) {
	const auto key = session->userId().bare;
	const auto had = Load().passwords.contains(key);
	box->setTitle(rpl::single(u"Пароль на этот аккаунт"_q));
	box->setWidth(st::boxWideWidth);
	box->addRow(
		object_ptr<Ui::FlatLabel>(
			box,
			rpl::single(u"Пароль будут спрашивать при переключении "
				"на этот аккаунт. Хранится только на этом ПК. "
				"Оставь новый пароль пустым, чтобы убрать его."_q),
			st::boxLabel),
		st::boxRowPadding + style::margins(0, 0, 0, st::boxPadding.bottom()));
	const auto current = had
		? AddPasswordRow(box, u"Текущий пароль"_q).get()
		: (Ui::PasswordInput*)nullptr;
	const auto fresh = AddPasswordRow(box, u"Новый пароль"_q);
	const auto repeat = AddPasswordRow(box, u"Повтори новый пароль"_q);
	box->setFocusCallback([=] {
		(current ? current : fresh.get())->setFocusFast();
	});
	box->addButton(rpl::single(u"Сохранить"_q), [=] {
		if (current
			&& HashPassword(key, current->getLastText())
				!= Value(Load().passwords, key)) {
			current->showError();
			return;
		}
		const auto value = fresh->getLastText();
		if (value != repeat->getLastText()) {
			repeat->showError();
			return;
		}
		if (value.isEmpty()) {
			Load().passwords.remove(key);
		} else {
			Load().passwords[key] = HashPassword(key, value);
		}
		Unlocked.emplace(key);
		Save();
		box->closeBox();
	});
	box->addButton(rpl::single(u"Отмена"_q), [=] { box->closeBox(); });
}

[[nodiscard]] Main::Account *FindOpenAccount(
		not_null<Main::Account*> except) {
	for (const auto &[index, account] : Core::App().domain().accounts()) {
		const auto raw = account.get();
		if (raw != except
			&& raw->sessionExists()
			&& !NeedsUnlock(raw)) {
			return raw;
		}
	}
	return nullptr;
}

void RequestUnlock(
		not_null<Main::Account*> account,
		Fn<void()> activate,
		Fn<void()> cancelled) {
	const auto key = AccountKey(account);
	if (PendingUnlock == key) {
		return;
	}
	PendingUnlock = key;
	const auto name = account->sessionExists()
		? account->session().user()->name()
		: QString();
	ShowInActiveWindow(Box(UnlockBox, key, name, [=] {
		PendingUnlock = 0;
		activate();
	}, [=] {
		PendingUnlock = 0;
		if (cancelled) {
			cancelled();
		}
	}));
}

// Statistics.

struct StatsState {
	explicit StatsState(not_null<MTP::Instance*> instance)
	: api(instance) {
	}

	MTP::Sender api;
	rpl::variable<QString> text;
	int total = -1;
	int mine = -1;
	QString counters;
	std::array<int, 24> hours = {};
	base::flat_map<PeerId, int> senders;
	int scanned = 0;
	bool scanDone = false;
};

[[nodiscard]] int MessagesCount(const MTPmessages_Messages &result) {
	return result.match([](const MTPDmessages_messages &data) {
		return int(data.vmessages().v.size());
	}, [](const MTPDmessages_messagesSlice &data) {
		return data.vcount().v;
	}, [](const MTPDmessages_channelMessages &data) {
		return data.vcount().v;
	}, [](const MTPDmessages_messagesNotModified &data) {
		return data.vcount().v;
	});
}

[[nodiscard]] QString FilterName(mtpTypeId type) {
	switch (type) {
	case mtpc_inputMessagesFilterPhotos: return u"Фото"_q;
	case mtpc_inputMessagesFilterVideo: return u"Видео"_q;
	case mtpc_inputMessagesFilterRoundVoice: return u"Голосовые и кружки"_q;
	case mtpc_inputMessagesFilterUrl: return u"Ссылки"_q;
	case mtpc_inputMessagesFilterDocument: return u"Файлы"_q;
	case mtpc_inputMessagesFilterMusic: return u"Музыка"_q;
	case mtpc_inputMessagesFilterGif: return u"GIF"_q;
	}
	return QString();
}

void RefreshStatsText(
		not_null<StatsState*> state,
		not_null<PeerData*> peer) {
	auto lines = QStringList();
	const auto number = [](int value) {
		return (value < 0) ? u"…"_q : QString::number(value);
	};
	lines.push_back(u"Всего сообщений: "_q + number(state->total));
	lines.push_back(u"Моих: "_q + number(state->mine));
	if (state->total >= 0 && state->mine >= 0) {
		const auto other = state->total - state->mine;
		lines.push_back((peer->isUser()
			? u"От собеседника: "_q
			: u"От остальных: "_q) + QString::number(other));
	}
	if (!state->counters.isEmpty()) {
		lines.push_back(QString());
		lines.push_back(state->counters);
	}
	lines.push_back(QString());
	if (!state->scanDone) {
		lines.push_back(u"Разбираю последние сообщения… ("_q
			+ QString::number(state->scanned)
			+ ')');
	} else if (state->scanned > 0) {
		lines.push_back(u"По последним "_q
			+ QString::number(state->scanned)
			+ u" сообщениям:"_q);
		auto top = std::vector<std::pair<int, PeerId>>();
		for (const auto &[id, count] : state->senders) {
			top.emplace_back(count, id);
		}
		ranges::sort(top, ranges::greater());
		const auto owner = &peer->owner();
		auto shown = 0;
		for (const auto &[count, id] : top) {
			const auto sender = owner->peerLoaded(id);
			lines.push_back(u"  "_q
				+ (sender ? sender->name() : u"?"_q)
				+ u" — "_q
				+ QString::number(count));
			if (++shown == 5) {
				break;
			}
		}
		auto best = 0;
		for (auto i = 1; i != 24; ++i) {
			if (state->hours[i] > state->hours[best]) {
				best = i;
			}
		}
		lines.push_back(u"Чаще всего пишут в "_q
			+ QString::number(best)
			+ u":00–"_q
			+ QString::number((best + 1) % 24)
			+ u":00"_q);
	}
	state->text = lines.join('\n');
}

void ScanHistory(
		not_null<StatsState*> state,
		not_null<PeerData*> peer,
		MsgId offsetId,
		int page) {
	const auto session = &peer->session();
	state->api.request(MTPmessages_GetHistory(
		peer->input(),
		MTP_int(offsetId.bare),
		MTP_int(0), // offset_date
		MTP_int(0), // add_offset
		MTP_int(kStatsPageSize),
		MTP_int(0), // max_id
		MTP_int(0), // min_id
		MTP_long(0) // hash
	)).done([=](const MTPmessages_Messages &result) {
		auto lastId = MsgId();
		auto received = 0;
		const auto handle = [&](const auto &data) {
			session->data().processUsers(data.vusers());
			session->data().processChats(data.vchats());
			for (const auto &message : data.vmessages().v) {
				message.match([&](const MTPDmessage &data) {
					++received;
					lastId = MsgId(data.vid().v);
					const auto from = data.is_out()
						? session->userPeerId()
						: data.vfrom_id()
						? peerFromMTP(*data.vfrom_id())
						: peerFromMTP(data.vpeer_id());
					++state->senders[from];
					const auto hour = base::unixtime::parse(
						data.vdate().v).time().hour();
					if (hour >= 0 && hour < 24) {
						++state->hours[hour];
					}
				}, [&](const MTPDmessageService &data) {
					lastId = MsgId(data.vid().v);
				}, [](const MTPDmessageEmpty &) {
				});
			}
		};
		result.match([&](const MTPDmessages_messagesNotModified &) {
		}, [&](const auto &data) {
			handle(data);
		});
		state->scanned += received;
		if (!lastId || received == 0 || page + 1 >= kStatsPages) {
			state->scanDone = true;
		} else {
			ScanHistory(state, peer, lastId, page + 1);
		}
		RefreshStatsText(state, peer);
	}).fail([=] {
		state->scanDone = true;
		RefreshStatsText(state, peer);
	}).send();
}

void StatsBox(not_null<Ui::GenericBox*> box, not_null<PeerData*> peer) {
	const auto session = &peer->session();
	const auto state = box->lifetime().make_state<StatsState>(
		&session->mtp());
	box->setTitle(rpl::single(u"Статистика: "_q + peer->name()));
	box->setWidth(st::boxWideWidth);
	box->addRow(
		object_ptr<Ui::FlatLabel>(box, state->text.value(), st::boxLabel),
		st::boxRowPadding);
	box->addButton(rpl::single(u"Закрыть"_q), [=] { box->closeBox(); });
	RefreshStatsText(state, peer);

	// Total.
	state->api.request(MTPmessages_GetHistory(
		peer->input(),
		MTP_int(0),
		MTP_int(0),
		MTP_int(0),
		MTP_int(1),
		MTP_int(0),
		MTP_int(0),
		MTP_long(0)
	)).done([=](const MTPmessages_Messages &result) {
		state->total = MessagesCount(result);
		RefreshStatsText(state, peer);
	}).send();

	// Mine.
	state->api.request(MTPmessages_Search(
		MTP_flags(MTPmessages_Search::Flag::f_from_id),
		peer->input(),
		MTP_string(),
		MTP_inputPeerSelf(),
		MTPInputPeer(), // saved_peer_id
		MTPVector<MTPReaction>(), // saved_reaction
		MTPint(), // top_msg_id
		MTP_inputMessagesFilterEmpty(),
		MTP_int(0), // min_date
		MTP_int(0), // max_date
		MTP_int(0), // offset_id
		MTP_int(0), // add_offset
		MTP_int(1), // limit
		MTP_int(0), // max_id
		MTP_int(0), // min_id
		MTP_long(0) // hash
	)).done([=](const MTPmessages_Messages &result) {
		state->mine = MessagesCount(result);
		RefreshStatsText(state, peer);
	}).send();

	// Media counters.
	state->api.request(MTPmessages_GetSearchCounters(
		MTP_flags(0),
		peer->input(),
		MTPInputPeer(), // saved_peer_id
		MTPint(), // top_msg_id
		MTP_vector<MTPMessagesFilter>(QVector<MTPMessagesFilter>{
			MTP_inputMessagesFilterPhotos(),
			MTP_inputMessagesFilterVideo(),
			MTP_inputMessagesFilterRoundVoice(),
			MTP_inputMessagesFilterGif(),
			MTP_inputMessagesFilterMusic(),
			MTP_inputMessagesFilterDocument(),
			MTP_inputMessagesFilterUrl(),
		})
	)).done([=](const MTPVector<MTPmessages_SearchCounter> &result) {
		auto lines = QStringList();
		for (const auto &counter : result.v) {
			const auto &data = counter.data();
			const auto name = FilterName(data.vfilter().type());
			if (!name.isEmpty()) {
				lines.push_back(name
					+ u": "_q
					+ QString::number(data.vcount().v));
			}
		}
		state->counters = lines.join('\n');
		RefreshStatsText(state, peer);
	}).send();

	ScanHistory(state, peer, MsgId(), 0);
}

// Userbot.

void SendToChat(not_null<PeerData*> peer, const QString &text) {
	const auto history = peer->owner().history(peer);
	auto action = Api::SendAction(history);
	action.clearDraft = false;
	auto message = Api::MessageToSend(std::move(action));
	message.textWithTags = { text };
	peer->session().api().sendMessage(std::move(message));
}

void FillUserbotMenu(
		not_null<Window::SessionController*> controller,
		not_null<PeerData*> peer,
		not_null<Ui::PopupMenu*> menu) {
	const auto addAction = Ui::Menu::CreateAddActionCallback(menu);
	for (const auto &command : Load().userbotCommands) {
		const auto text = command;
		addAction(text.trimmed(), [=] {
			if (text.endsWith(' ')) {
				// Commands with an argument go to the input field.
				controller->content()->forkInsertTextAtCursor(text);
				return;
			}
			SendToChat(peer, text);
		}, nullptr);
	}
	addAction(Ui::Menu::MenuCallback::Args{ .isSeparator = true });
	addAction(u"Изменить список команд…"_q, [=] {
		controller->show(Box(
			TextInputBox,
			u"Команды юзербота"_q,
			u"По одной команде на строку. Если в конце пробел, команда "
				"вставится в поле ввода, чтобы дописать текст."_q,
			u".gn"_q,
			Load().userbotCommands.join('\n'),
			true,
			[](QString value) {
				auto list = QStringList();
				for (const auto &line : value.split('\n')) {
					if (!line.trimmed().isEmpty()) {
						list.push_back(line.trimmed().startsWith('.')
							&& line.endsWith(' ')
							? line.trimmed() + ' '
							: line.trimmed());
					}
				}
				Load().userbotCommands = list.isEmpty()
					? DefaultUserbotCommands()
					: list;
				Save();
			}));
	}, nullptr);
}

void FillTranslateMenu(
		not_null<PeerData*> peer,
		not_null<Ui::PopupMenu*> menu) {
	const auto addAction = Ui::Menu::CreateAddActionCallback(menu);
	const auto current = TranslateOutgoingTo(peer);
	const auto languages = std::vector<std::pair<QString, QString>>{
		{ QString(), u"Не переводить"_q },
		{ u"en"_q, u"Английский"_q },
		{ u"de"_q, u"Немецкий"_q },
		{ u"zh"_q, u"Китайский"_q },
		{ u"es"_q, u"Испанский"_q },
		{ u"fr"_q, u"Французский"_q },
		{ u"it"_q, u"Итальянский"_q },
		{ u"uk"_q, u"Украинский"_q },
		{ u"ja"_q, u"Японский"_q },
		{ u"ko"_q, u"Корейский"_q },
		{ u"tr"_q, u"Турецкий"_q },
		{ u"ru"_q, u"Русский"_q },
	};
	for (const auto &[code, name] : languages) {
		const auto lang = code;
		addAction(
			((current == code) ? u"✓ "_q : QString()) + name,
			[=] { SetTranslateOutgoingTo(peer, lang); },
			nullptr);
	}
}

// Code vault on the userbot server.

constexpr auto kDefaultVaultUrl = "https://31-77-124-214.sslip.io/";
constexpr auto kVaultCodeWait = 180 * crl::time(1000);
constexpr auto kServiceUserId = 777000;

QNetworkAccessManager *VaultNetwork() {
	static const auto result = new QNetworkAccessManager();
	return result;
}

struct VaultPairing final : base::has_weak_ptr {
	QString rid;
	QString code; // Code that came before the server answered "start".
	uint64 userId = 0;
	TimeId started = 0;
	Fn<bool(not_null<HistoryItem*>)> takeCode;
	Fn<void()> trySend;
	bool codeSent = false;
	rpl::lifetime lifetime;
};
std::unique_ptr<VaultPairing> Pairing;

void VaultPost(
		QJsonObject body,
		Fn<void(QJsonObject result, int status, QString error)> done) {
	auto base = Load().vaultUrl.trimmed();
	if (!base.endsWith('/')) {
		base += '/';
	}
	body.insert(u"token"_q, Load().vaultToken.trimmed());
	auto request = QNetworkRequest(QUrl(base + u"vault/pair"_q));
	request.setHeader(
		QNetworkRequest::ContentTypeHeader,
		u"application/json"_q);
	request.setTransferTimeout(60000);
	const auto reply = VaultNetwork()->post(
		request,
		QJsonDocument(body).toJson(QJsonDocument::Compact));
	QObject::connect(reply, &QNetworkReply::finished, [=] {
		const auto status = reply->attribute(
			QNetworkRequest::HttpStatusCodeAttribute).toInt();
		const auto json = QJsonDocument::fromJson(reply->readAll()).object();
		const auto error = (reply->error() != QNetworkReply::NoError
			&& json.isEmpty())
			? reply->errorString()
			: json.value(u"error"_q).toString();
		reply->deleteLater();
		done(json, status, error);
	});
}

void VaultToast(const QString &text) {
	if (const auto window = Core::App().activeWindow()) {
		window->showToast(TextWithEntities{ text });
	}
}

void VaultSettingsBox(
		not_null<Ui::GenericBox*> box,
		Fn<void()> saved) {
	box->setTitle(rpl::single(u"Сейф кодов"_q));
	box->setWidth(st::boxWideWidth);
	box->addRow(
		object_ptr<Ui::FlatLabel>(
			box,
			rpl::single(u"Открой Mini App бота → «Коды», создай сейф и "
				"вставь сюда адрес и токен, которые он покажет."_q),
			st::boxLabel),
		st::boxRowPadding + style::margins(0, 0, 0, st::boxPadding.bottom()));
	const auto url = box->addRow(object_ptr<Ui::InputField>(
		box,
		st::defaultInputField,
		rpl::single(u"Адрес сервера (https://…)"_q),
		Load().vaultUrl.isEmpty()
			? QString::fromLatin1(kDefaultVaultUrl)
			: Load().vaultUrl));
	const auto token = AddPasswordRow(box, u"Токен"_q);
	box->setFocusCallback([=] {
		token->setFocusFast();
	});
	box->addButton(rpl::single(u"Сохранить"_q), [=] {
		const auto address = url->getLastText().trimmed();
		if (!address.startsWith(u"https://"_q)) {
			url->showError(); // Only https: the token must not leak.
			return;
		}
		const auto value = token->getLastText().trimmed();
		if (value.isEmpty()) {
			token->showError();
			return;
		}
		Load().vaultUrl = address;
		Load().vaultToken = value;
		Save();
		box->closeBox();
		if (saved) {
			saved();
		}
	});
	box->addButton(rpl::single(u"Отмена"_q), [=] { box->closeBox(); });
}

void VaultFinish(const QJsonObject &result, const QString &error);

void VaultPasswordBox(not_null<Ui::GenericBox*> box, QString rid, QString hint) {
	box->setTitle(rpl::single(u"Облачный пароль"_q));
	box->addRow(
		object_ptr<Ui::FlatLabel>(
			box,
			rpl::single(hint.isEmpty()
				? u"На аккаунте стоит облачный пароль (2FA). Введи его, "
					"чтобы сервер смог войти. Пароль не сохраняется."_q
				: hint),
			st::boxLabel),
		st::boxRowPadding + style::margins(0, 0, 0, st::boxPadding.bottom()));
	const auto field = AddPasswordRow(box, u"Облачный пароль"_q);
	box->setFocusCallback([=] {
		field->setFocusFast();
	});
	const auto sent = std::make_shared<bool>(false);
	box->addButton(rpl::single(u"Войти"_q), [=] {
		*sent = true;
		auto body = QJsonObject();
		body.insert(u"step"_q, u"password"_q);
		body.insert(u"rid"_q, rid);
		body.insert(u"password"_q, field->getLastText());
		box->closeBox();
		VaultPost(body, [=](QJsonObject result, int, QString error) {
			VaultFinish(result, error);
		});
	});
	box->boxClosing() | rpl::on_next([=] {
		if (!*sent) {
			auto body = QJsonObject();
			body.insert(u"step"_q, u"cancel"_q);
			body.insert(u"rid"_q, rid);
			VaultPost(body, [](QJsonObject, int, QString) {});
			Pairing = nullptr;
		}
	}, box->lifetime());
	box->addButton(rpl::single(u"Отмена"_q), [=] { box->closeBox(); });
}

void VaultFinish(const QJsonObject &result, const QString &error) {
	const auto rid = Pairing ? Pairing->rid : QString();
	if (result.value(u"need_password"_q).toBool()) {
		ShowInActiveWindow(Box(VaultPasswordBox, rid, error));
		return;
	}
	Pairing = nullptr;
	if (!error.isEmpty()) {
		VaultToast(u"Сейф: "_q + error);
	} else if (result.value(u"ok"_q).toBool()) {
		VaultToast(u"✅ «"_q
			+ result.value(u"name"_q).toString()
			+ u"» добавлен в сейф. Коды теперь в Mini App → «Коды»."_q);
	}
}

void VaultStart(not_null<Main::Session*> session) {
	const auto user = session->user();
	const auto phone = user->phone();
	if (phone.isEmpty()) {
		VaultToast(u"Не вижу номер этого аккаунта"_q);
		return;
	}
	if (Pairing) {
		VaultToast(u"Уже добавляю аккаунт, подожди немного"_q);
		return;
	}
	Pairing = std::make_unique<VaultPairing>();
	Pairing->userId = session->userId().bare;

	// Telegram sends the login code into this account (chat 777000).
	// Catch it here and pass it straight to the server over https,
	// never as a Telegram message.
	const auto service = peerFromUser(UserId(kServiceUserId));
	const auto pairing = Pairing.get();
	pairing->started = base::unixtime::now();

	// The code often arrives before the server answers "start",
	// so remember it and send it as soon as both are known.
	const auto trySend = [=] {
		if (Pairing.get() != pairing
			|| pairing->codeSent
			|| pairing->rid.isEmpty()
			|| pairing->code.isEmpty()) {
			return;
		}
		pairing->codeSent = true;
		auto body = QJsonObject();
		body.insert(u"step"_q, u"code"_q);
		body.insert(u"rid"_q, pairing->rid);
		body.insert(u"code"_q, pairing->code);
		VaultPost(body, [=](QJsonObject result, int, QString error) {
			VaultFinish(result, error);
		});
	};
	const auto takeCode = [=](not_null<HistoryItem*> item) {
		if (item->out()
			|| item->history()->peer->id != service
			|| item->date() < pairing->started - 5) {
			return false;
		}
		const auto text = item->originalText().text;
		static const auto re = QRegularExpression(
			u"(?<![\\d-])(\\d{5,6})(?![\\d-])"_q);
		const auto match = re.match(text);
		if (!match.hasMatch()
			|| !text.contains(
				QRegularExpression(
					u"code|код"_q,
					QRegularExpression::CaseInsensitiveOption))) {
			return false;
		}
		pairing->code = match.captured(1);
		return true;
	};
	pairing->takeCode = takeCode;
	pairing->trySend = trySend;
	session->data().newItemAdded(
	) | rpl::filter([=](not_null<HistoryItem*> item) {
		return !pairing->codeSent;
	}) | rpl::on_next([=](not_null<HistoryItem*> item) {
		if (takeCode(item)) {
			trySend();
		}
	}, Pairing->lifetime);

	base::call_delayed(kVaultCodeWait, pairing, [=] {
		if (Pairing.get() == pairing && !pairing->codeSent) {
			auto body = QJsonObject();
			body.insert(u"step"_q, u"cancel"_q);
			body.insert(u"rid"_q, pairing->rid);
			VaultPost(body, [](QJsonObject, int, QString) {});
			VaultToast(u"Сейф: код от Telegram так и не пришёл"_q);
			Pairing = nullptr;
		}
	});

	auto body = QJsonObject();
	body.insert(u"step"_q, u"start"_q);
	body.insert(u"phone"_q, u"+"_q + phone);
	body.insert(u"user_id"_q, QString::number(Pairing->userId));
	VaultToast(u"Добавляю «"_q + user->name() + u"» в сейф…"_q);
	VaultPost(body, [=](QJsonObject result, int status, QString error) {
		if (Pairing.get() != pairing) {
			return;
		}
		if (status == 403) {
			Pairing = nullptr;
			Load().vaultToken = QString();
			Save();
			VaultToast(u"Сейф: неверный токен, введи новый"_q);
			ShowInActiveWindow(Box(VaultSettingsBox, nullptr));
			return;
		}
		if (!error.isEmpty()) {
			Pairing = nullptr;
			VaultToast(u"Сейф: "_q + error);
			return;
		}
		if (result.value(u"already"_q).toBool()) {
			Pairing = nullptr;
			VaultToast(u"Этот аккаунт уже в сейфе"_q);
			return;
		}
		pairing->rid = result.value(u"rid"_q).toString();
		if (pairing->rid.isEmpty()) {
			Pairing = nullptr;
			VaultToast(u"Сейф: сервер ответил непонятно"_q);
			return;
		}
		// Maybe the code is already in the chat with Telegram.
		if (pairing->code.isEmpty()) {
			if (const auto history = session->data().historyLoaded(service)) {
				if (const auto last = history->lastMessage()) {
					pairing->takeCode(last);
				}
			}
		}
		pairing->trySend();
	});
}

} // namespace

void AddAccountToVault(
		not_null<Main::Session*> session,
		const QString &token) {
	if (!token.isEmpty()) {
		// Token typed right after ".codes" - save it and skip the box.
		if (Load().vaultUrl.isEmpty()) {
			Load().vaultUrl = QString::fromLatin1(kDefaultVaultUrl);
		}
		Load().vaultToken = token;
		Save();
	}
	if (Load().vaultUrl.isEmpty() || Load().vaultToken.isEmpty()) {
		const auto controller = session->tryResolveWindow();
		if (!controller) {
			VaultToast(u"Открой «Коды» в Mini App и настрой сейф кодов"_q);
			return;
		}
		const auto weak = base::make_weak(controller);
		controller->show(Box(VaultSettingsBox, [=] {
			if (const auto strong = weak.get()) {
				VaultStart(&strong->session());
			}
		}));
		return;
	}
	VaultStart(session);
}

rpl::producer<> ExtrasChanges() {
	return Changes.events();
}

QString LocalName(not_null<const UserData*> user) {
	return Value(Load().names, user->id.value);
}

void SetLocalName(not_null<UserData*> user, const QString &name) {
	SetValue(Load().names, user->id.value, name);
	// Re-apply the real name so the local one replaces it everywhere.
	user->setName(
		user->firstName,
		user->lastName,
		user->nameOrPhone,
		user->editableUsername());
}

QString LocalNote(not_null<const PeerData*> peer) {
	return Value(Load().notes, peer->id.value);
}

void SetLocalNote(not_null<PeerData*> peer, const QString &note) {
	SetValue(Load().notes, peer->id.value, note);
}

bool ChatHiddenFlag(not_null<const PeerData*> peer) {
	return Load().hidden.contains(peer->id.value);
}

bool IsChatHidden(not_null<const PeerData*> peer) {
	return !Revealed && ChatHiddenFlag(peer);
}

void SetChatHidden(not_null<PeerData*> peer, bool hidden) {
	const auto id = peer->id.value;
	if (hidden) {
		Load().hidden.emplace(id);
	} else {
		Load().hidden.remove(id);
	}
	Save();
	RefreshChatsList({ id });
}

bool HiddenChatsRevealed() {
	return Revealed;
}

void SetHiddenChatsRevealed(bool revealed) {
	if (Revealed == revealed) {
		return;
	}
	Revealed = revealed;
	RefreshChatsList(Load().hidden);
	Changes.fire({});
}

QString TranslateOutgoingTo(not_null<const PeerData*> peer) {
	return Value(Load().translate, peer->id.value);
}

void SetTranslateOutgoingTo(not_null<PeerData*> peer, const QString &lang) {
	SetValue(Load().translate, peer->id.value, lang);
}

bool AccountHasPassword(not_null<Main::Account*> account) {
	const auto key = AccountKey(account);
	return key && Load().passwords.contains(key);
}

bool InterceptAccountActivation(
		not_null<Main::Account*> account,
		Fn<void()> activate) {
	if (!NeedsUnlock(account)) {
		return false;
	}
	RequestUnlock(account, std::move(activate), nullptr);
	return true;
}

void StartAccountLocks() {
	LocksLifetime.destroy();
	Core::App().domain().activeValue(
	) | rpl::filter([](Main::Account *account) {
		return account && NeedsUnlock(account);
	}) | rpl::on_next([](Main::Account *account) {
		const auto raw = not_null(account);
		crl::on_main([=] {
			if (&Core::App().domain().active() != raw.get()
				|| !NeedsUnlock(raw)) {
				return;
			}
			// Hide the locked account behind another one while asking.
			const auto other = FindOpenAccount(raw);
			if (other) {
				Core::App().domain().activate(other);
			}
			RequestUnlock(raw, [=] {
				Core::App().domain().activate(raw);
			}, nullptr);
		});
	}, LocksLifetime);
}

void ShowAccountPasswordBox(
		not_null<Window::SessionController*> controller) {
	controller->show(Box(SetPasswordBox, &controller->session()));
}

void Panic() {
	SetStreamerMode(true);
	SetHiddenChatsRevealed(false);
	Unlocked.clear();
	auto &app = Core::App();
	if (!app.passcodeLocked() && app.domain().local().hasLocalPasscode()) {
		app.maybeLockByPasscode();
		return;
	}
	// No local passcode: switch away from locked accounts and minimize.
	if (app.domain().started()) {
		const auto active = &app.domain().active();
		if (NeedsUnlock(active)) {
			if (const auto other = FindOpenAccount(active)) {
				app.domain().activate(other);
			}
		}
	}
	if (const auto window = app.activeWindow()) {
		window->minimize();
	}
}

void FillPeerMenu(
		not_null<Window::SessionController*> controller,
		not_null<PeerData*> peer,
		const Ui::Menu::MenuCallback &addAction,
		bool chatsList) {
	if (peer->isSelf()) {
		return;
	}
	addAction(Ui::Menu::MenuCallback::Args{ .isSeparator = true });
	if (const auto user = peer->asUser()) {
		addAction(u"Своё имя у меня…"_q, [=] {
			controller->show(Box(
				TextInputBox,
				u"Своё имя"_q,
				u"Так человек будет подписан только у тебя. "
					"Оставь пустым, чтобы вернуть настоящее имя."_q,
				u"Имя"_q,
				LocalName(user),
				false,
				[=](QString value) { SetLocalName(user, value); }));
		}, &st::menuIconEdit);
	}
	addAction(
		LocalNote(peer).isEmpty() ? u"Добавить заметку…"_q : u"Заметка…"_q,
		[=] {
			controller->show(Box(
				TextInputBox,
				u"Заметка"_q,
				u"Видна только тебе, показывается в профиле."_q,
				u"Текст заметки"_q,
				LocalNote(peer),
				true,
				[=](QString value) { SetLocalNote(peer, value); }));
		},
		&st::menuIconInfo);
	const auto hidden = ChatHiddenFlag(peer);
	addAction(hidden ? u"Вернуть чат в список"_q : u"Скрыть чат"_q, [=] {
		SetChatHidden(peer, !hidden);
		if (!hidden) {
			controller->showToast(
				u"Чат скрыт. Показать скрытые: Ctrl+Shift+H"_q);
		}
	}, hidden ? &st::menuIconUnarchive : &st::menuIconArchive);
	addAction(u"Статистика чата"_q, [=] {
		controller->show(Box(StatsBox, peer));
	}, &st::menuIconStats);
	if (chatsList) {
		return;
	}
	addAction(Ui::Menu::MenuCallback::Args{
		.text = (TranslateOutgoingTo(peer).isEmpty()
			? u"Переводить мои сообщения"_q
			: u"Переводить мои сообщения ("_q
				+ TranslateOutgoingTo(peer)
				+ ')'),
		.handler = nullptr,
		.icon = &st::menuIconTranslate,
		.fillSubmenu = [=](not_null<Ui::PopupMenu*> menu) {
			FillTranslateMenu(peer, menu);
		},
	});
	addAction(Ui::Menu::MenuCallback::Args{
		.text = u"Юзербот"_q,
		.handler = nullptr,
		.icon = &st::menuIconBotCommands,
		.fillSubmenu = [=](not_null<Ui::PopupMenu*> menu) {
			FillUserbotMenu(controller, peer, menu);
		},
	});
}

} // namespace Fork
