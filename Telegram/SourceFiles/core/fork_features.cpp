/*
Fork features: ghost mode, anonymous device info, built-in proxy.
*/
#include "core/fork_features.h"

#include "base/options.h"
#include "core/application.h"
#include "core/core_settings.h"
#include "mtproto/mtproto_proxy_data.h"

namespace Fork {

const char kOptionGhostMode[] = "fork-ghost-mode";

base::options::toggle GhostModeOption({
	.id = kOptionGhostMode,
	.name = "Ghost mode",
	.description = "Don't send online status, typing, read receipts "
		"and story views.",
});

bool GhostMode() {
	return GhostModeOption.value();
}

QString AnonDeviceModel() {
	return u"PlayStation 5"_q;
}

QString AnonSystemVersion() {
	return u"PS5 System Software 11.00"_q;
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
