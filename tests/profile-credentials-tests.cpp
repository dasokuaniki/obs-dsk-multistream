// Uses an in-memory SecretStore, so no real credentials are read or written.
#include "core/secret-store.hpp"
#include "core/settings-store.hpp"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QHash>
#include <QTemporaryDir>

#include <iostream>

namespace {
QHash<QString, QString> vault;
int failures = 0;

void check(bool ok, const char *what)
{
	if (!ok) {
		std::cerr << "FAIL: " << what << '\n';
		++failures;
	}
}
} // namespace

namespace dsk {
bool SecretStore::writeSecret(const QString &ref, const QString &secret, QString *) const
{
	vault.insert(ref, secret);
	return true;
}
bool SecretStore::readSecret(const QString &ref, QString *secret, QString *error) const
{
	return readSecretResult(ref, secret, error) == SecretReadResult::Found;
}
SecretReadResult SecretStore::readSecretResult(const QString &ref, QString *secret, QString *) const
{
	if (secret)
		*secret = vault.value(ref);
	return vault.contains(ref) ? SecretReadResult::Found : SecretReadResult::NotFound;
}
bool SecretStore::deleteSecret(const QString &ref, QString *) const
{
	vault.remove(ref);
	return true;
}
QStringList SecretStore::versionedProfileRefs(const QString &prefix) const
{
	QStringList refs;
	for (auto it = vault.cbegin(); it != vault.cend(); ++it) {
		if (it.key().contains("/" + prefix))
			refs << it.key();
	}
	return refs;
}
QString SecretStore::streamKeyCredentialRef(const QString &id) { return "DSK Multistream/stream-key/" + id; }
QString SecretStore::oauthClientSecretCredentialRef(const QString &id) { return "DSK Multistream/oauth-client-secret/" + id; }
QString SecretStore::oauthRefreshTokenCredentialRef(const QString &id) { return "DSK Multistream/oauth-refresh-token/" + id; }
bool SecretStore::isOwnedCredentialRef(const QString &ref) { return ref.startsWith("DSK Multistream/"); }
bool SecretStore::isAvailable() { return true; }
} // namespace dsk

using namespace dsk;

int main(int argc, char **argv)
{
	QCoreApplication app(argc, argv);
	QTemporaryDir temp;
	const auto file = [&](const char *profile) {
		QDir(temp.path()).mkpath(profile);
		return temp.filePath(QString::fromLatin1(profile) + "/dsk-multistream.json");
	};
	const QString oldPath = file("old"), newPath = file("new");

	OutputTarget target;
	target.id = "target-1";
	target.name = "YouTube";
	target.platformId = "youtube";
	target.authMode = TargetAuthMode::YouTubeOAuth;
	target.serverUrl = "rtmps://a.rtmps.youtube.com/live2";
	target.enabled = true;
	target.streamKey = "key-1";
	target.youtubeVerticalServer = target.serverUrl;
	target.youtubeVerticalKey = "vertical-1";
	target.oauthRefreshToken = "token-1";
	PluginSettings settings;
	settings.targets = {target};
	QVector<OutputTarget> saved;
	SettingsStore source(oldPath);
	check(source.save(settings, nullptr, &saved) && vault.size() == 3, "the source profile is saved");
	const auto original = vault;
	const auto savedRow = saved.value(0);

	// Rename: OBS copies the folder, activates it and removes the old one.
	check(QFile::copy(oldPath, newPath), "the profile folder is copied");
	SettingsStore renamed(newPath);
	auto loaded = renamed.load();
	auto row = loaded.targets.value(0);
	check(renamed.lastLoadWarning().isEmpty(), "a renamed profile loads without a warning");
	check(row.enabled && row.serverUrl == target.serverUrl && row.streamKey == "key-1" &&
	      row.youtubeVerticalKey == "vertical-1" && row.oauthRefreshToken == "token-1",
	      "the server, keys and login survive a rename");
	check(renamed.validReferences(row) && renamed.save(loaded, nullptr, &saved), "the renamed profile can be saved");
	check(renamed.validReferences(saved.value(0), false) && !source.validReferences(saved.value(0)),
	      "the renamed profile owns its credentials");
	check(vault.size() == 6, "a duplicate keeps the source credentials");
	SettingsStore again(newPath);
	row = again.load().targets.value(0);
	QString key;
	check(row.enabled && row.streamKey.isEmpty() && SecretStore().readSecret(row.authCredentialRef, &key) && key == "key-1",
	      "a later start reads the new credentials");

	// Changing the source must not affect the duplicate.
	auto edited = source.load();
	edited.targets.first().streamKey = "key-2";
	check(source.save(edited) && SecretStore().readSecret(row.authCredentialRef, &key) && key == "key-1",
	      "a duplicate is independent of its source");

	// Another PC: the settings were copied but the credentials do not exist.
	const auto writeRow = [&](const QString &path, const OutputTarget &value) {
		QFile in(oldPath + ".template"), out(path);
		if (!in.open(QIODevice::ReadOnly) || !out.open(QIODevice::WriteOnly | QIODevice::Truncate))
			return false;
		auto bytes = in.readAll();
		bytes.replace(savedRow.authCredentialRef.toUtf8(), value.authCredentialRef.toUtf8());
		return out.write(bytes) == bytes.size();
	};
	{
		vault = original;
		QFile::remove(oldPath);
		SettingsStore fresh(oldPath);
		PluginSettings one;
		one.targets = {savedRow};
		one.targets.first().streamKey.clear();
		one.targets.first().youtubeVerticalKey.clear();
		one.targets.first().oauthRefreshToken.clear();
		check(fresh.save(one) && QFile::copy(oldPath, oldPath + ".template"), "a template is written");
	}
	vault.clear();
	const QString movedPath = file("moved");
	check(writeRow(movedPath, savedRow), "a moved profile is written");
	SettingsStore moved(movedPath);
	loaded = moved.load();
	row = loaded.targets.value(0);
	check(!row.enabled && !row.startWithAll && !row.autoStartWithObs && row.serverUrl == target.serverUrl &&
	      row.authCredentialRef.isEmpty() && row.oauthRefreshTokenRef.isEmpty(),
	      "missing credentials disable the row and keep its server");
	check(moved.lastLoadWarning().contains("not found for this OBS profile") && moved.save(loaded),
	      "missing credentials are explained and saving still works");

	// A row upgraded from 0.5.5 keeps its shared key reference after a newer login.
	{
		vault = original;
		const QString legacy = SecretStore::streamKeyCredentialRef(target.id);
		vault.insert(legacy, "legacy-key");
		auto mixed = savedRow;
		mixed.authCredentialRef = legacy;
		const QString path = file("mixed");
		check(writeRow(path, mixed), "a mixed profile is written");
		SettingsStore store(path);
		const auto settings = store.load();
		row = settings.targets.value(0);
		check(store.lastLoadWarning().isEmpty() && row.enabled && row.serverUrl == target.serverUrl &&
		      row.authCredentialRef == legacy && row.oauthRefreshToken == "token-1" &&
		      row.youtubeVerticalKey == "vertical-1" && store.save(settings),
		      "a row with older and newer references survives a rename");
	}

	// References that are not this row's own versioned credentials stay rejected.
	vault = original;
	const QString valid = savedRow.authCredentialRef;
	const auto rejected = [&](const QString &ref, const char *what) {
		auto bad = savedRow;
		bad.authCredentialRef = ref;
		const QString path = file("bad");
		vault.insert(ref, "other-secret");
		check(writeRow(path, bad), "a crafted profile is written");
		SettingsStore store(path);
		const auto result = store.load().targets.value(0);
		check(!result.enabled && result.streamKey.isEmpty() && result.oauthRefreshToken.isEmpty() && result.serverUrl.isEmpty(), what);
	};
	rejected(valid.left(valid.lastIndexOf('/')), "a reference without a generation is rejected");
	rejected(QString(valid).replace(QString::fromLatin1(target.id.toUtf8().toHex()), QString::fromLatin1(QByteArray("target-2").toHex())),
		 "another destination's reference is rejected");
	rejected(savedRow.oauthRefreshTokenRef, "another credential type is rejected");
	rejected("Unrelated App/credential", "a foreign credential is rejected");

	if (!failures)
		std::cout << "profile credential tests passed\n";
	return failures ? 1 : 0;
}
