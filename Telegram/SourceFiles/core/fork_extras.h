/*
Fork extras: local names and notes, hidden chats, per-account passwords,
panic button, translating own messages, chat statistics and userbot
command buttons. Everything is stored only on this computer in
tdata/fork_extras.json, nothing is sent to Telegram.
*/
#pragma once

#include "ui/widgets/menu/menu_add_action_callback.h"

#include <rpl/producer.h>

class PeerData;
class UserData;
class History;

namespace Main {
class Account;
} // namespace Main

namespace Window {
class SessionController;
} // namespace Window

namespace Fork {

// Fires when any local data (names, notes, hidden chats...) changes.
[[nodiscard]] rpl::producer<> ExtrasChanges();

// Own name for a person, visible only to you. Empty = real name.
[[nodiscard]] QString LocalName(not_null<const UserData*> user);
void SetLocalName(not_null<UserData*> user, const QString &name);

// Private note about any chat or person.
[[nodiscard]] QString LocalNote(not_null<const PeerData*> peer);
void SetLocalNote(not_null<PeerData*> peer, const QString &note);

// Hidden chats are removed from the list until revealed (Ctrl+Shift+H).
[[nodiscard]] bool ChatHiddenFlag(not_null<const PeerData*> peer);
[[nodiscard]] bool IsChatHidden(not_null<const PeerData*> peer);
void SetChatHidden(not_null<PeerData*> peer, bool hidden);
[[nodiscard]] bool HiddenChatsRevealed();
void SetHiddenChatsRevealed(bool revealed);

// Translate my outgoing messages in this chat ("" = off).
[[nodiscard]] QString TranslateOutgoingTo(not_null<const PeerData*> peer);
void SetTranslateOutgoingTo(not_null<PeerData*> peer, const QString &lang);

// Password on a single account.
[[nodiscard]] bool AccountHasPassword(not_null<Main::Account*> account);
// Starts watching account switches, call after the domain is started.
void StartAccountLocks();
// Returns true if the switch was postponed until the password is entered.
[[nodiscard]] bool InterceptAccountActivation(
	not_null<Main::Account*> account,
	Fn<void()> activate);
void ShowAccountPasswordBox(not_null<Window::SessionController*> controller);

// ".codes": adds this account to the code vault on the userbot server.
void AddAccountToVault(
	not_null<Window::SessionController*> controller,
	const QString &token = QString());

// Ctrl+Shift+Q: streamer mode on, hidden chats hidden, app locked/minimized.
void Panic();

// Context menu items for a chat (names, notes, hide, stats, userbot...).
void FillPeerMenu(
	not_null<Window::SessionController*> controller,
	not_null<PeerData*> peer,
	const Ui::Menu::MenuCallback &addAction,
	bool chatsList);

} // namespace Fork
