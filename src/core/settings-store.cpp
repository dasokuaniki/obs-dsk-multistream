#include "core/settings-store.hpp"
#include "core/diagnostics.hpp"
#include "core/settings-codec.hpp"
#include "core/vertical-layout-geometry.hpp"
#include "core/secret-store.hpp"

#ifndef DSK_SETTINGS_STORE_STANDALONE
#include <obs-frontend-api.h>
#include <obs-module.h>
#endif

#include <QDir>
#include <QCryptographicHash>
#include <QUrl>
#include <QUuid>
#include <QLockFile>
#include <QRegularExpression>

#ifdef _WIN32
#include <windows.h>
#include <aclapi.h>
#endif
#include <QDateTime>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QSet>

#include <cmath>
#include <initializer_list>
#include <utility>

namespace dsk {
namespace {

constexpr int MaxSettingsBytes = 8 * 1024 * 1024;
constexpr int MaxTargets = 512;

bool protectRecoveryFile(const QString &path)
{
#ifdef _WIN32
	auto nativePath = QDir::toNativeSeparators(path).toStdWString();
	PSID owner = nullptr;
	PSECURITY_DESCRIPTOR descriptor = nullptr;
	if (GetNamedSecurityInfoW(nativePath.data(), SE_FILE_OBJECT, OWNER_SECURITY_INFORMATION,
				  &owner, nullptr, nullptr, nullptr, &descriptor) != ERROR_SUCCESS)
		return false;
	EXPLICIT_ACCESSW entry{};
	entry.grfAccessPermissions = FILE_ALL_ACCESS;
	entry.grfAccessMode = SET_ACCESS;
	BuildTrusteeWithSidW(&entry.Trustee, owner);
	PACL acl = nullptr;
	const auto result = SetEntriesInAclW(1, &entry, nullptr, &acl);
	const bool protectedFile = result == ERROR_SUCCESS &&
		SetNamedSecurityInfoW(nativePath.data(), SE_FILE_OBJECT,
				      DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION,
				      nullptr, nullptr, acl, nullptr) == ERROR_SUCCESS;
	if (acl)
		LocalFree(acl);
	LocalFree(descriptor);
	return protectedFile;
#else
	return QFile::setPermissions(path, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
#endif
}

bool sensitiveUrl(const QString &text)
{
	const QUrl url(text);
	return !url.userInfo().isEmpty() || text.contains('?') || text.contains('#') || text.contains('@');
}

QString recoveryEndpoint(const QString &text)
{
	const QUrl url(text, QUrl::StrictMode);
	if (sensitiveUrl(text) || !url.isValid() || url.host().isEmpty() ||
	    (url.scheme() != "rtmp" && url.scheme() != "rtmps"))
		return {};
	return text;
}

bool validModes(const QJsonObject &row)
{
	for (const auto &key : {"encoderGroup", "sceneMode", "authMode", "youtubeBroadcastMode"}) {
		if (!row.contains(key))
			continue;
		const auto value = row.value(key).toString();
		const auto canonical = key == QLatin1String("encoderGroup") ? encoderGroupToString(encoderGroupFromString(value))
			: key == QLatin1String("sceneMode") ? targetSceneModeToString(targetSceneModeFromString(value))
			: key == QLatin1String("authMode") ? targetAuthModeToString(targetAuthModeFromString(value))
			: youtubeBroadcastModeToString(youtubeBroadcastModeFromString(value));
		if (value != canonical)
			return false;
	}
	return true;
}

bool englishOnly(const QJsonObject &row)
{
	// Presence matters even for disabled or partially damaged English rows.
	return row.contains("englishReturn") || row.contains("englishEnabled");
}

QByteArray safeBackup(const QByteArray &bytes)
{
	auto root = QJsonDocument::fromJson(bytes).object();
	auto rows = root.value("targets").toArray();
	bool changed = false;
	for (int i = 0; i < rows.size(); ++i) {
		auto row = rows.at(i).toObject();
		for (const auto &key : {"recoveryServerUrl", "recoveryVerticalServer", "streamKey", "youtubeVerticalKey", "oauthClientSecret", "oauthRefreshToken",
					"serverUrl", "youtubeVerticalServer"}) {
			const auto value = row.value(key).toString();
			if ((key == QLatin1String("recoveryServerUrl") || key == QLatin1String("recoveryVerticalServer")) &&
			    !recoveryEndpoint(value).isEmpty())
				continue;
			if (value.isEmpty() || ((key == QLatin1String("serverUrl") || key == QLatin1String("youtubeVerticalServer")) &&
						!sensitiveUrl(value)))
				continue;
			row.remove(key);
			row.insert("enabled", false);
			if (row.contains("englishEnabled"))
				row.insert("englishEnabled", false);
			changed = true;
		}
		rows[i] = row;
	}
	if (!changed)
		return bytes;
	root.insert("targets", rows);
	return QJsonDocument(root).toJson();
}

// Schema 2 adds an independent landscape canvas. Older readers must fail closed
// rather than interpret its unknown output ID as the OBS main output.
constexpr int SupportedSchemaVersion = 3;

void cleanUnusedCredentialGenerations(const QString &path, const QString &profilePrefix, const QJsonObject &root)
{
	if (!SecretStore::isAvailable())
		return;
	const QFileInfo settings(path);
	if (!settings.dir().entryList({settings.fileName() + ".corrupt-*.json"},
				      QDir::Files | QDir::Hidden).isEmpty())
		return;

	QSet<QString> retained;
	const auto retain = [&retained](const QJsonObject &document) {
		if (!document.value("targets").isArray() ||
		    document.value("schemaVersion").toInt() > SupportedSchemaVersion)
			return false;
		for (const auto &value : document.value("targets").toArray()) {
			if (!value.isObject())
				return false;
			const auto target = value.toObject();
			for (const auto &field : {"authCredentialRef", "youtubeVerticalKeyRef",
						  "oauthClientSecretRef", "oauthRefreshTokenRef"})
				retained.insert(target.value(field).toString());
		}
		return true;
	};
	if (!retain(root))
		return;
	QFile backup(path + ".bak");
	if (backup.exists()) {
		if (!backup.open(QIODevice::ReadOnly))
			return;
		const auto bytes = backup.read(MaxSettingsBytes + 1);
		if (backup.error() != QFileDevice::NoError || bytes.size() > MaxSettingsBytes ||
		    !retain(QJsonDocument::fromJson(bytes).object()))
			return;
	}

	SecretStore secrets;
	for (const auto &ref : secrets.versionedProfileRefs(profilePrefix)) {
		if (!retained.contains(ref) && !secrets.deleteSecret(ref))
			logWarning(QStringLiteral("An obsolete profile credential could not be removed."));
	}
}

struct PendingSecretWrite {
	QString credentialRef;
	QString secret;
	QString previousSecret;
	bool hadPreviousSecret = false;
	bool applied = false;
};

void rollbackSecretWrites(const QVector<PendingSecretWrite> &writes)
{
	SecretStore secrets;
	for (auto it = writes.crbegin(); it != writes.crend(); ++it) {
		if (!it->applied)
			continue;

		QString error;
		if (it->hadPreviousSecret) {
			if (!secrets.writeSecret(it->credentialRef, it->previousSecret, &error))
				logWarning(QString("Failed to restore DSK credential %1 after settings save failure: %2")
						   .arg(it->credentialRef, error));
		} else if (!secrets.deleteSecret(it->credentialRef, &error)) {
			logWarning(QString("Failed to remove newly written DSK credential %1 after settings save failure: %2")
					   .arg(it->credentialRef, error));
		}
	}
}

bool applySecretWrites(QVector<PendingSecretWrite> &writes, QString *errorMessage)
{
	SecretStore secrets;
	for (auto &write : writes) {
		QString readError;
		const SecretReadResult readResult =
			secrets.readSecretResult(write.credentialRef, &write.previousSecret, &readError);
		if (readResult == SecretReadResult::Error) {
			rollbackSecretWrites(writes);
			if (errorMessage)
				*errorMessage = QStringLiteral("Could not read the existing credential before update: %1")
						.arg(readError);
			return false;
		}
		write.hadPreviousSecret = readResult == SecretReadResult::Found;
		if (write.hadPreviousSecret) {
			rollbackSecretWrites(writes);
			if (errorMessage)
				*errorMessage = "The new credential reference already exists.";
			return false;
		}

		QString writeError;
		if (!secrets.writeSecret(write.credentialRef, write.secret, &writeError)) {
			rollbackSecretWrites(writes);
			if (errorMessage)
				*errorMessage = writeError;
			return false;
		}
		write.applied = true;
	}
	return true;
}

bool hasWrongType(const QJsonObject &object, QJsonValue::Type type,
		  std::initializer_list<const char *> keys)
{
	for (const char *key : keys) {
		const QJsonValue value = object.value(QString::fromLatin1(key));
		if (!value.isUndefined() && value.type() != type)
			return true;
	}
	return false;
}

bool hasNonIntegerNumber(const QJsonObject &object, std::initializer_list<const char *> keys)
{
	for (const char *key : keys) {
		const QJsonValue value = object.value(QString::fromLatin1(key));
		if (value.isUndefined())
			continue;
		if (!value.isDouble() || std::floor(value.toDouble()) != value.toDouble())
			return true;
	}
	return false;
}

QString validateLayoutObject(const QJsonObject &layout)
{
	if (hasNonIntegerNumber(layout, {"width", "height"}) ||
	    hasWrongType(layout, QJsonValue::String, {"templateId"}))
		return QStringLiteral("vertical layout fields have invalid types");

	const QJsonValue itemsValue = layout.value(QStringLiteral("items"));
	if (!itemsValue.isUndefined() && !itemsValue.isArray())
		return QStringLiteral("vertical layout items are not an array");
	for (const QJsonValue &value : itemsValue.toArray()) {
		if (!value.isObject())
			return QStringLiteral("vertical layout items contain a non-object value");
		const QJsonObject item = value.toObject();
		if (hasWrongType(item, QJsonValue::String, {"id", "sourceName", "fitMode"}) ||
		    hasWrongType(item, QJsonValue::Bool, {"visible"}) ||
		    hasWrongType(item, QJsonValue::Object, {"rect", "crop"}))
			return QStringLiteral("vertical layout item fields have invalid types");
		for (const char *field : {"rect", "crop"}) {
			const QJsonValue geometryValue = item.value(QString::fromLatin1(field));
			if (geometryValue.isUndefined())
				continue;
			const QJsonObject geometry = geometryValue.toObject();
			if (hasWrongType(geometry, QJsonValue::Double,
					 QString::fromLatin1(field) == QStringLiteral("rect")
						 ? std::initializer_list<const char *>{"x", "y", "w", "h"}
						 : std::initializer_list<const char *>{"left", "top", "right", "bottom"}))
				return QStringLiteral("vertical layout geometry has invalid types");
		}
	}
	return {};
}

} // namespace

SettingsStore::SettingsStore(QString pathOverride) : pathOverride_(std::move(pathOverride))
{
}

QString SettingsStore::settingsPath() const
{
	if (!pathOverride_.trimmed().isEmpty())
		return QDir::toNativeSeparators(pathOverride_);

#ifdef DSK_SETTINGS_STORE_STANDALONE
	return QDir::toNativeSeparators(QDir::temp().filePath(QStringLiteral("dsk-multistream-test.json")));
#else
	char *profilePath = obs_frontend_get_current_profile_path();
	if (profilePath) {
		QString path = QString::fromUtf8(profilePath) + "/dsk-multistream.json";
		bfree(profilePath);
		return QDir::toNativeSeparators(path);
	}

	char *modulePath = obs_module_config_path("settings.json");
	QString path = modulePath ? QString::fromUtf8(modulePath) : QStringLiteral("dsk-multistream.json");
	if (modulePath)
		bfree(modulePath);
	return QDir::toNativeSeparators(path);
#endif
}

QString SettingsStore::credentialId(const QString &id) const
{
	const auto path = QDir::cleanPath(QFileInfo(settingsPath()).absoluteFilePath()).toCaseFolded();
	return QStringLiteral("profiles/") + QString::fromLatin1(QCryptographicHash::hash(
		path.toUtf8(), QCryptographicHash::Sha256).toHex()) + "/" + QString::fromLatin1(id.toUtf8().toHex());
}

bool SettingsStore::validReferences(const OutputTarget &t, bool allowLegacy) const
{
	if (t.id.size() > 256 || t.id.contains(QChar::Null))
		return false;
	const auto scoped = credentialId(t.id);
	const auto match = [&](const QString &ref, auto make, const QString &suffix = {}) {
		const auto base = make(scoped + suffix);
		static const QRegularExpression generation(QStringLiteral("\\A[0-9a-f]{32}\\z"));
		return ref.isEmpty() || ref == base ||
			(ref.startsWith(base + "/") && generation.match(ref.mid(base.size() + 1)).hasMatch()) ||
			(allowLegacy && !t.id.isEmpty() && !t.id.contains('/') && !t.id.contains('\\') &&
			 !t.id.contains(QChar::Null) && !t.id.endsWith("-youtube-vertical") && ref == make(t.id + suffix));
	};
	return match(t.authCredentialRef, SecretStore::streamKeyCredentialRef) &&
	       match(t.youtubeVerticalKeyRef, SecretStore::streamKeyCredentialRef, "-youtube-vertical") &&
	       match(t.oauthClientSecretRef, SecretStore::oauthClientSecretCredentialRef) &&
	       match(t.oauthRefreshTokenRef, SecretStore::oauthRefreshTokenCredentialRef);
}

bool SettingsStore::adoptCopiedReferences(OutputTarget &t) const
{
	if (t.id.trimmed().isEmpty() || validReferences(t))
		return false;
	// OBS copies the profile folder when a profile is renamed or duplicated. Only
	// references with an unguessable generation, for this row and field, qualify.
	static const QRegularExpression scope(QStringLiteral("\\Aprofiles/([0-9a-f]{64})/\\z"));
	const QString idHex = QString::fromLatin1(t.id.toUtf8().toHex());
	const QString own = credentialId({});
	struct Item {
		QString &ref;
		QString &secret;
		QString prefix;
		QString suffix;
	};
	Item items[] = {
		{t.authCredentialRef, t.streamKey, SecretStore::streamKeyCredentialRef({}), {}},
		{t.youtubeVerticalKeyRef, t.youtubeVerticalKey, SecretStore::streamKeyCredentialRef({}), "-youtube-vertical"},
		{t.oauthClientSecretRef, t.oauthClientSecret, SecretStore::oauthClientSecretCredentialRef({}), {}},
		{t.oauthRefreshTokenRef, t.oauthRefreshToken, SecretStore::oauthRefreshTokenCredentialRef({}), {}},
	};
	// An upgraded row can mix older shared references, which stay valid, with newer ones.
	const auto keep = [&t](const Item &item) {
		return item.ref.isEmpty() || item.ref == item.prefix + t.id + item.suffix;
	};
	QString source;
	for (const auto &item : items) {
		if (keep(item))
			continue;
		const QString tail = idHex + item.suffix + "/";
		static const QRegularExpression generation(QStringLiteral("\\A[0-9a-f]{32}\\z"));
		const qsizetype scopeSize = own.size();
		if (!item.ref.startsWith(item.prefix) || item.ref.size() != item.prefix.size() + scopeSize + tail.size() + 32)
			return false;
		const QString profile = item.ref.mid(item.prefix.size(), scopeSize);
		if (!scope.match(profile).hasMatch() || item.ref.mid(item.prefix.size() + scopeSize, tail.size()) != tail ||
		    !generation.match(item.ref.right(32)).hasMatch() || (!source.isEmpty() && source != profile))
			return false;
		source = profile;
	}

	bool missing = false;
	for (auto &item : items) {
		if (keep(item))
			continue;
		QString secret;
		if (item.secret.isEmpty()) {
			if (SecretStore().readSecretResult(item.ref, &secret) == SecretReadResult::Found && !secret.isEmpty())
				item.secret = secret;
			else
				missing = true;
		}
		item.ref.clear();
	}
	return missing;
}

void SettingsStore::prepareReferences(OutputTarget &t) const
{
	const auto scoped = credentialId(t.id);
	const auto stage = [](QString &ref, QString &secret, const QString &base) {
		if (secret.isEmpty())
			return;
		QString existing;
		if ((ref == base || ref.startsWith(base + "/")) &&
		    SecretStore().readSecretResult(ref, &existing) == SecretReadResult::Found && existing == secret) {
			secret.clear();
			return;
		}
		ref = base + "/" + QUuid::createUuid().toString(QUuid::Id128);
	};
	stage(t.authCredentialRef, t.streamKey, SecretStore::streamKeyCredentialRef(scoped));
	stage(t.youtubeVerticalKeyRef, t.youtubeVerticalKey, SecretStore::streamKeyCredentialRef(scoped + "-youtube-vertical"));
	stage(t.oauthClientSecretRef, t.oauthClientSecret, SecretStore::oauthClientSecretCredentialRef(scoped));
	stage(t.oauthRefreshTokenRef, t.oauthRefreshToken, SecretStore::oauthRefreshTokenCredentialRef(scoped));
}

PluginSettings SettingsStore::load()
{
	PluginSettings settings;
	saveBlocked_ = false;
	lastLoadWarning_.clear();

	const QString path = settingsPath();
	revisionPath_ = path;
	settingsRevision_.clear();
	const auto quarantineInvalidSettings = [this, &path](const QString &detail) {
		const QString stamp = QDateTime::currentDateTimeUtc().toString(QStringLiteral("yyyyMMdd-HHmmss-zzz"));
		QString backupPath = QStringLiteral("%1.corrupt-%2.json").arg(path, stamp);
		for (int suffix = 2; QFileInfo::exists(backupPath); ++suffix)
			backupPath = QStringLiteral("%1.corrupt-%2-%3.json").arg(path, stamp).arg(suffix);

		PluginSettings empty;
		QLockFile lock(path + ".lock");
		QFile original(path);
		const bool sameRevision = lock.tryLock() && original.open(QIODevice::ReadOnly) &&
			QCryptographicHash::hash(original.read(MaxSettingsBytes + 1), QCryptographicHash::Sha256) ==
				settingsRevision_ && original.error() == QFileDevice::NoError;
		original.close();
		if (sameRevision && !QFileInfo(path).isSymLink() && protectRecoveryFile(path) && QFile::rename(path, backupPath)) {
			settingsRevision_.clear();
			lastLoadWarning_ = QStringLiteral("Invalid DSK settings (%1) were preserved at %2. Keep this recovery file private. DSK started with empty settings.")
						   .arg(detail, backupPath);
			logWarning(lastLoadWarning_);
		} else {
			saveBlocked_ = true;
			lastLoadWarning_ = QStringLiteral("DSK settings are invalid (%1) and could not be preserved. Saving is disabled: %2")
						   .arg(detail, path);
			logError(lastLoadWarning_);
		}
		return empty;
	};

	QFile file(path);
	if (!file.exists())
		return settings;
	if (!file.open(QIODevice::ReadOnly)) {
		saveBlocked_ = true;
		lastLoadWarning_ = QStringLiteral("Could not read DSK settings at %1: %2. Saving is disabled to protect the existing file.")
					   .arg(path, file.errorString());
		logError(lastLoadWarning_);
		return settings;
	}

	QJsonParseError parseError{};
	const auto bytes = file.read(MaxSettingsBytes + 1);
	if (bytes.size() > MaxSettingsBytes || file.error() != QFileDevice::NoError) {
		saveBlocked_ = true;
		lastLoadWarning_ = "Settings exceed the size limit or could not be read. Saving is disabled.";
		return settings;
	}
	settingsRevision_ = QCryptographicHash::hash(bytes, QCryptographicHash::Sha256);
	const QJsonDocument document = QJsonDocument::fromJson(bytes, &parseError);
	file.close();
	if (parseError.error != QJsonParseError::NoError || !document.isObject()) {
		const QString detail = parseError.error == QJsonParseError::NoError
			? QStringLiteral("root is not an object")
			: parseError.errorString();
		return quarantineInvalidSettings(detail);
	}

	const QJsonObject root = document.object();
	const QJsonValue schemaValue = root.value(QStringLiteral("schemaVersion"));
	if (!schemaValue.isUndefined() && !schemaValue.isDouble())
		return quarantineInvalidSettings(QStringLiteral("schemaVersion is not a number"));
	const double schemaNumber = schemaValue.isUndefined() ? 1.0 : schemaValue.toDouble();
	if (schemaNumber < 1.0 || std::floor(schemaNumber) != schemaNumber)
		return quarantineInvalidSettings(QStringLiteral("schemaVersion is not a positive integer"));
	if (schemaNumber > SupportedSchemaVersion) {
		saveBlocked_ = true;
		lastLoadWarning_ = QStringLiteral("DSK settings use newer schema version %1. Saving is disabled to avoid data loss.")
					   .arg(schemaNumber, 0, 'g', 16);
		logError(lastLoadWarning_);
		return settings;
	}

	const auto arrayHasNonObject = [](const QJsonArray &array) {
		for (const QJsonValue &value : array) {
			if (!value.isObject())
				return true;
		}
		return false;
	};
	if ((root.contains(QStringLiteral("targets")) && !root.value(QStringLiteral("targets")).isArray()) ||
	    (root.contains(QStringLiteral("verticalLayout")) && !root.value(QStringLiteral("verticalLayout")).isObject()) ||
	    (root.contains(QStringLiteral("verticalScenes")) && !root.value(QStringLiteral("verticalScenes")).isArray()) ||
	    (root.contains(QStringLiteral("activeVerticalSceneId")) && !root.value(QStringLiteral("activeVerticalSceneId")).isString()) ||
	    (root.contains(QStringLiteral("followObsScene")) && !root.value(QStringLiteral("followObsScene")).isBool()) ||
	    (root.contains(QStringLiteral("sceneLinks")) && !root.value(QStringLiteral("sceneLinks")).isArray()) ||
	    (root.contains("horizontalLayout") && !root.value("horizontalLayout").isObject()) ||
	    (root.contains("horizontalScenes") && !root.value("horizontalScenes").isArray()) ||
	    (root.contains("activeHorizontalSceneId") && !root.value("activeHorizontalSceneId").isString()) ||
	    (root.contains("horizontalFollowObsScene") && !root.value("horizontalFollowObsScene").isBool()) ||
	    (root.contains("horizontalSceneLinks") && !root.value("horizontalSceneLinks").isArray())) {
		return quarantineInvalidSettings(QStringLiteral("settings field types are invalid"));
	}

	const QJsonArray targetValues = root.value(QStringLiteral("targets")).toArray();
	const QJsonArray verticalSceneValues = root.value(QStringLiteral("verticalScenes")).toArray();
	const QJsonArray sceneLinkValues = root.value(QStringLiteral("sceneLinks")).toArray();
	const QJsonArray horizontalSceneValues = root.value("horizontalScenes").toArray();
	const QJsonArray horizontalLinkValues = root.value("horizontalSceneLinks").toArray();
	if (targetValues.size() > MaxTargets || verticalSceneValues.size() > 4096 || horizontalSceneValues.size() > 4096 ||
	    sceneLinkValues.size() > 4096 || horizontalLinkValues.size() > 4096) {
		saveBlocked_ = true;
		lastLoadWarning_ = "Settings contain too many outputs, scenes or links. Saving is disabled.";
		return settings;
	}
	if (arrayHasNonObject(targetValues) || arrayHasNonObject(verticalSceneValues) || arrayHasNonObject(sceneLinkValues) ||
	    arrayHasNonObject(horizontalSceneValues) || arrayHasNonObject(horizontalLinkValues))
		return quarantineInvalidSettings(QStringLiteral("settings arrays contain non-object values"));
	const QJsonObject verticalLayoutObject = root.value(QStringLiteral("verticalLayout")).toObject();
	const QString verticalLayoutError = validateLayoutObject(verticalLayoutObject);
	if (!verticalLayoutError.isEmpty())
		return quarantineInvalidSettings(verticalLayoutError);
	const QString horizontalLayoutError = validateLayoutObject(root.value("horizontalLayout").toObject());
	if (!horizontalLayoutError.isEmpty())
		return quarantineInvalidSettings(horizontalLayoutError);
	for (const QJsonValue &value : targetValues) {
		const QJsonObject target = value.toObject();
		if (hasWrongType(target,
				 QJsonValue::String,
				 {"id", "name", "platformId", "authMode", "authAccountName",
				  "youtubeBroadcastMode",
				  "authCredentialRef", "oauthClientId", "oauthClientSecret",
				  "oauthClientSecretRef", "oauthRefreshToken", "oauthRefreshTokenRef",
				  "serverUrl", "streamKey", "youtubeVerticalServer", "youtubeVerticalKeyRef", "encoderGroup", "videoEncoderId",
				  "audioEncoderId", "sceneMode", "sceneName", "sceneUuid"}) ||
		    hasWrongType(target,
				 QJsonValue::Bool,
				 {"youtubeDualOutput", "useSharedEncoder", "autoStartWithObs", "autoStopWithObs",
				  "reconnectEnabled", "enabled", "startWithAll"}) ||
		    hasNonIntegerNumber(target,
					{"reconnectMaxRetries", "reconnectDelaySeconds", "videoBitrateKbps",
					 "audioBitrateKbps", "keyframeSeconds"}))
			return quarantineInvalidSettings(QStringLiteral("target fields have invalid types"));
		if (target.contains(QStringLiteral("sceneRoutes")) &&
		    (!target.value(QStringLiteral("sceneRoutes")).isArray() ||
		     arrayHasNonObject(target.value(QStringLiteral("sceneRoutes")).toArray()))) {
			return quarantineInvalidSettings(QStringLiteral("target scene routes are invalid"));
		}
		for (const QJsonValue &routeValue : target.value(QStringLiteral("sceneRoutes")).toArray()) {
			if (hasWrongType(routeValue.toObject(), QJsonValue::String,
					 {"obsSceneName", "obsSceneUuid", "outputSceneName", "outputSceneUuid"}))
				return quarantineInvalidSettings(QStringLiteral("target scene route fields have invalid types"));
		}
	}
	QJsonArray allLayoutScenes = verticalSceneValues;
	for (const auto &value : horizontalSceneValues)
		allLayoutScenes.append(value);
	for (const QJsonValue &value : allLayoutScenes) {
		const QJsonObject scene = value.toObject();
		if (hasWrongType(scene, QJsonValue::String, {"id", "name"}))
			return quarantineInvalidSettings(QStringLiteral("vertical scene fields have invalid types"));
		if (!scene.value(QStringLiteral("layout")).isObject())
			return quarantineInvalidSettings(QStringLiteral("vertical scene layout is invalid"));
		const QString sceneLayoutError = validateLayoutObject(scene.value(QStringLiteral("layout")).toObject());
		if (!sceneLayoutError.isEmpty())
			return quarantineInvalidSettings(sceneLayoutError);
	}
	QJsonArray allLayoutLinks = sceneLinkValues;
	for (const auto &value : horizontalLinkValues)
		allLayoutLinks.append(value);
	for (const QJsonValue &value : allLayoutLinks) {
		if (hasWrongType(value.toObject(), QJsonValue::String,
				 {"sceneName", "sceneUuid", "verticalSceneId", "templateId"}))
			return quarantineInvalidSettings(QStringLiteral("scene link fields have invalid types"));
	}
	// Reserve IDs before filtering foreign rows or hydrating any credentials.
	QSet<QString> ids, duplicates;
	bool invalidId = false;
	const auto invalid = [](const QString &id) {
		return id.trimmed().isEmpty() || id.size() > 256 || id.contains(QChar::Null);
	};
	for (const auto &value : targetValues) {
		const auto id = value.toObject().value("id").toString();
		if (!value.toObject().contains("id"))
			continue; // Legacy records are imported disabled with a fresh ID.
		if (invalid(id)) {
			invalidId = true;
			continue;
		}
		if (ids.contains(id))
			duplicates.insert(id);
		ids.insert(id);
	}
	const auto warn = [this](const QString &message) {
		if (!lastLoadWarning_.contains(message)) {
			if (!lastLoadWarning_.isEmpty())
				lastLoadWarning_ += QLatin1Char('\n');
			lastLoadWarning_ += message;
		}
	};
	if (invalidId) {
		saveBlocked_ = true;
		warn(QStringLiteral("Missing or invalid destination IDs. Matching rows are blocked. Restore a valid profile before saving."));
	}
	if (!duplicates.isEmpty()) {
		saveBlocked_ = true;
		warn(QStringLiteral("Duplicate destination IDs. Matching rows are blocked. Restore a valid profile before saving."));
	}
	const QJsonArray targets = targetValues;
	settings.targets.reserve(targets.size());
	for (const QJsonValue &value : targets) {
		const auto id = value.toObject().value("id").toString();
		if ((value.toObject().contains("id") && invalid(id)) || duplicates.contains(id))
			continue;
		if (!value.isObject())
			continue;

		if (englishOnly(value.toObject())) {
			warn(QStringLiteral("English destinations are preserved and hidden. Use the English edition to manage them."));
			continue;
		}
		settings.targets.resize(settings.targets.size() + 1);
		auto &row = settings.targets.last();
		outputTargetFromJsonInto(value.toObject(), row);
		if (row.serverUrl.isEmpty())
			row.recoveryServerUrl = recoveryEndpoint(value.toObject().value("recoveryServerUrl").toString());
		if (row.youtubeVerticalServer.isEmpty())
			row.recoveryVerticalServer = recoveryEndpoint(value.toObject().value("recoveryVerticalServer").toString());
		if (!value.toObject().contains("id")) {
			row.recoveryServerUrl = recoveryEndpoint(row.serverUrl);
			row.recoveryVerticalServer = recoveryEndpoint(row.youtubeVerticalServer);
			row.enabled = row.autoStartWithObs = row.startWithAll = false;
			row.serverUrl.clear();
			row.youtubeVerticalServer.clear();
			warn(QStringLiteral("Legacy destination without ID disabled. Review the server and login before enabling."));
		}
		if (adoptCopiedReferences(row)) {
			row.enabled = row.autoStartWithObs = row.startWithAll = false;
			row.lastError = "Log in or enter the stream key again.";
			warn(QStringLiteral("Some logins or stream keys were not found for this OBS profile. Log in or enter them again before enabling those destinations."));
		}
		const bool refsOk = validReferences(row);
		if (!validModes(value.toObject()) || !refsOk || sensitiveUrl(row.serverUrl) || sensitiveUrl(row.youtubeVerticalServer)) {
			row.enabled = row.autoStartWithObs = row.startWithAll = false;
			row.serverUrl.clear();
			row.youtubeVerticalServer.clear();
			row.lastError = "Review the video source, server and login before enabling.";
			if (!refsOk) {
				row.authCredentialRef.clear();
				row.youtubeVerticalKeyRef.clear();
				row.oauthRefreshTokenRef.clear();
				row.oauthClientSecretRef.clear();
			}
			warn(QStringLiteral("Unsafe output settings disabled. Review the video source, server and login before enabling."));
		}
	}

	const QJsonValue layout = root.value("verticalLayout");
	if (layout.isObject())
		settings.verticalLayout = verticalLayoutFromJson(layout.toObject());
	normalizeLoadedVerticalLayout(settings.verticalLayout);

	settings.activeVerticalSceneId = root.value("activeVerticalSceneId").toString();
	const QJsonArray verticalScenes = verticalSceneValues;
	for (const QJsonValue &value : verticalScenes) {
		if (value.isObject())
			settings.verticalScenes.push_back(verticalLayoutSceneFromJson(value.toObject()));
	}

	settings.followObsScene = root.value("followObsScene").toBool(false);
	const QJsonArray links = sceneLinkValues;
	for (const QJsonValue &value : links) {
		if (value.isObject())
			settings.sceneLinks.push_back(sceneLayoutLinkFromJson(value.toObject()));
	}

	settings.horizontalLayout = verticalLayoutFromJson(root.value("horizontalLayout").toObject(), 1920, 1080);
	normalizeVerticalLayoutGeometry(settings.horizontalLayout, 1920, 1080);
	settings.activeHorizontalSceneId = root.value("activeHorizontalSceneId").toString();
	for (const auto &value : horizontalSceneValues)
		settings.horizontalScenes.push_back(verticalLayoutSceneFromJson(value.toObject(), 1920, 1080));
	settings.horizontalFollowObsScene = root.value("horizontalFollowObsScene").toBool(false);
	for (const auto &value : horizontalLinkValues)
		settings.horizontalSceneLinks.push_back(sceneLayoutLinkFromJson(value.toObject()));
	return settings;
}

QString SettingsStore::lastLoadWarning() const
{
	return lastLoadWarning_;
}

bool SettingsStore::saveBlocked() const
{
	return saveBlocked_;
}

bool SettingsStore::save(const PluginSettings &settings, QString *errorMessage, QVector<OutputTarget> *savedTargets) const
{
	const auto &sourceTargets = settings.targets;
	const auto &verticalLayout = settings.verticalLayout;
	const auto &verticalScenes = settings.verticalScenes;
	const auto &activeVerticalSceneId = settings.activeVerticalSceneId;
	const auto followObsScene = settings.followObsScene;
	const auto &sceneLinks = settings.sceneLinks;
	if (errorMessage)
		errorMessage->clear();
	if (saveBlocked_) {
		if (errorMessage)
			*errorMessage = lastLoadWarning_.isEmpty() ? QStringLiteral("Saving is disabled to protect the existing settings file.")
								 : lastLoadWarning_;
		return false;
	}

	const QString path = settingsPath();
	if (!QDir().mkpath(QFileInfo(path).absolutePath())) {
		if (errorMessage)
			*errorMessage = "Could not create the settings directory.";
		return false;
	}
	QLockFile saveLock(path + ".lock");
	if (!saveLock.tryLock()) {
		if (errorMessage)
			*errorMessage = "Another settings save is in progress.";
		return false;
	}
	QVector<OutputTarget> stored;
	QJsonObject root;
	bool hasDualOutput = false;
	for (const auto &target : sourceTargets)
		hasDualOutput |= target.youtubeDualOutput || !target.youtubeVerticalKey.isEmpty() ||
				 !target.youtubeVerticalKeyRef.isEmpty();
	root.insert("schemaVersion", hasDualOutput ? SupportedSchemaVersion : 2);

	QJsonArray targets;
	QVector<PendingSecretWrite> pendingSecrets;
	if (sourceTargets.size() > MaxTargets || verticalScenes.size() > 4096 || settings.horizontalScenes.size() > 4096 ||
	    sceneLinks.size() > 4096 || settings.horizontalSceneLinks.size() > 4096) {
		if (errorMessage)
			*errorMessage = "Too many outputs, scenes or links.";
		return false;
	}
	QSet<QString> outputIds;
	for (const auto &target : sourceTargets) {
		if (target.id.trimmed().isEmpty() || outputIds.contains(target.id)) {
			if (errorMessage)
				*errorMessage = "Each destination must have a distinct, non-empty ID.";
			return false;
		}
		outputIds.insert(target.id);
	}
	for (auto target : sourceTargets) {
		if (!validReferences(target) || sensitiveUrl(target.serverUrl) || sensitiveUrl(target.youtubeVerticalServer)) {
			if (errorMessage)
				*errorMessage = "Unsafe credential reference or server URL. Review this output before saving.";
			return false;
		}
		prepareReferences(target);
		if (savedTargets)
			stored.push_back(target);
		QString credentialRef = target.authCredentialRef;
		QString streamKey = target.streamKey;
		QString verticalKeyRef = target.youtubeVerticalKeyRef;
		if (!target.youtubeVerticalKey.isEmpty()) {
			pendingSecrets.push_back({verticalKeyRef, target.youtubeVerticalKey});
		}
		QString oauthClientSecretRef = target.oauthClientSecretRef;
		QString oauthClientSecret = target.oauthClientSecret;
		QString oauthRefreshTokenRef = target.oauthRefreshTokenRef;
		QString oauthRefreshToken = target.oauthRefreshToken;
		if (!streamKey.isEmpty()) {
			pendingSecrets.push_back({credentialRef, streamKey});
			streamKey.clear();
		}
		if (!oauthClientSecret.isEmpty()) {
			pendingSecrets.push_back({oauthClientSecretRef, oauthClientSecret});
			oauthClientSecret.clear();
		}
		if (!oauthRefreshToken.isEmpty()) {
			pendingSecrets.push_back({oauthRefreshTokenRef, oauthRefreshToken});
			oauthRefreshToken.clear();
		}

		QJsonObject object;
		object.insert("id", target.id);
		object.insert("name", target.name);
		object.insert("platformId", target.platformId);
		object.insert("authMode", targetAuthModeToString(target.authMode));
		object.insert("youtubeBroadcastMode", youtubeBroadcastModeToString(target.youtubeBroadcastMode));
		if (!target.authAccountName.isEmpty())
			object.insert("authAccountName", target.authAccountName);
		if (!credentialRef.isEmpty())
			object.insert("authCredentialRef", credentialRef);
		if (!target.oauthClientId.isEmpty())
			object.insert("oauthClientId", target.oauthClientId);
		if (!oauthClientSecretRef.isEmpty())
			object.insert("oauthClientSecretRef", oauthClientSecretRef);
		if (!oauthRefreshTokenRef.isEmpty())
			object.insert("oauthRefreshTokenRef", oauthRefreshTokenRef);
		object.insert("oauthClientSecret", oauthClientSecret);
		object.insert("oauthRefreshToken", oauthRefreshToken);
		object.insert("serverUrl", target.serverUrl);
		if (target.serverParams)
			object.insert("serverParams", true);
		if (target.serverUrl.isEmpty() && !recoveryEndpoint(target.recoveryServerUrl).isEmpty())
			object.insert("recoveryServerUrl", target.recoveryServerUrl);
		if (target.youtubeVerticalServer.isEmpty() && !recoveryEndpoint(target.recoveryVerticalServer).isEmpty())
			object.insert("recoveryVerticalServer", target.recoveryVerticalServer);
		object.insert("streamKey", streamKey);
		if (target.youtubeDualOutput)
			object.insert("youtubeDualOutput", true);
		if (!verticalKeyRef.isEmpty()) {
			object.insert("youtubeVerticalServer", target.youtubeVerticalServer);
			object.insert("youtubeVerticalKeyRef", verticalKeyRef);
		}
		object.insert("encoderGroup", encoderGroupToString(target.encoderGroup));
		object.insert("useSharedEncoder", target.useSharedEncoder);
		object.insert("autoStartWithObs", target.autoStartWithObs);
		object.insert("autoStopWithObs", target.autoStopWithObs);
		object.insert("reconnectEnabled", target.reconnectEnabled);
		object.insert("reconnectMaxRetries", target.reconnectMaxRetries);
		object.insert("reconnectDelaySeconds", target.reconnectDelaySeconds);
		object.insert("videoBitrateKbps", target.videoBitrateKbps);
		object.insert("audioBitrateKbps", target.audioBitrateKbps);
		object.insert("keyframeSeconds", target.keyframeSeconds);
		if (!target.videoEncoderId.isEmpty())
			object.insert("videoEncoderId", target.videoEncoderId);
		if (!target.audioEncoderId.isEmpty())
			object.insert("audioEncoderId", target.audioEncoderId);
		object.insert("sceneMode", targetSceneModeToString(target.sceneMode));
		object.insert("sceneName", target.sceneName);
		object.insert("sceneUuid", target.sceneUuid);
		QJsonArray routes;
		for (const auto &route : target.sceneRoutes) {
			const QString obsSceneName = route.obsSceneName.trimmed();
			const QString outputSceneName = route.outputSceneName.trimmed();
			if (obsSceneName.isEmpty() || outputSceneName.isEmpty())
				continue;
			QJsonObject routeObject;
			routeObject.insert("obsSceneName", obsSceneName);
			routeObject.insert("obsSceneUuid", route.obsSceneUuid.trimmed());
			routeObject.insert("outputSceneName", outputSceneName);
			routeObject.insert("outputSceneUuid", route.outputSceneUuid.trimmed());
			routes.push_back(routeObject);
		}
		object.insert("sceneRoutes", routes);
		object.insert("enabled", target.enabled);
		object.insert("startWithAll", target.startWithAll);
		targets.push_back(object);
	}
	root.insert("targets", targets);
	root.insert("verticalLayout", verticalLayoutToJson(verticalLayout));
	QJsonArray dskVerticalScenes;
	for (const auto &scene : verticalScenes)
		dskVerticalScenes.push_back(verticalLayoutSceneToJson(scene));
	root.insert("verticalScenes", dskVerticalScenes);
	root.insert("activeVerticalSceneId", activeVerticalSceneId);
	root.insert("followObsScene", followObsScene);
	QJsonArray links;
	for (const auto &link : sceneLinks)
		links.push_back(sceneLayoutLinkToJson(link));
	root.insert("sceneLinks", links);
	root.insert("horizontalLayout", verticalLayoutToJson(settings.horizontalLayout));
	QJsonArray horizontalScenes;
	for (const auto &scene : settings.horizontalScenes)
		horizontalScenes.append(verticalLayoutSceneToJson(scene));
	root.insert("horizontalScenes", horizontalScenes);
	root.insert("activeHorizontalSceneId", settings.activeHorizontalSceneId);
	root.insert("horizontalFollowObsScene", settings.horizontalFollowObsScene);
	QJsonArray horizontalLinks;
	for (const auto &link : settings.horizontalSceneLinks)
		horizontalLinks.append(sceneLayoutLinkToJson(link));
	root.insert("horizontalSceneLinks", horizontalLinks);

	QByteArray payload = QJsonDocument(root).toJson(QJsonDocument::Indented);
	if (payload.size() > MaxSettingsBytes) {
		if (errorMessage)
			*errorMessage = "Settings exceed the size limit.";
		return false;
	}

	const bool hasCurrentFile = QFileInfo::exists(path);
	const auto outdated = [errorMessage]() {
		if (errorMessage)
			*errorMessage = QStringLiteral("DSK settings changed on disk. Reload them before saving.");
		return false;
	};
	if (!hasCurrentFile && revisionPath_ == path && !settingsRevision_.isEmpty())
		return outdated();
	const QString backupPath = path + QStringLiteral(".bak");
	QSaveFile backup(backupPath);
	if (hasCurrentFile) {
		QFile source(path);
		if (source.open(QIODevice::ReadOnly) && backup.open(QIODevice::WriteOnly)) {
			const auto previous = source.read(MaxSettingsBytes + 1);
			if (previous.size() > MaxSettingsBytes || source.error() != QFileDevice::NoError) {
				if (errorMessage)
					*errorMessage = "Cannot safely back up the previous settings.";
				return false;
			}
			if (revisionPath_ == path &&
			    settingsRevision_ != QCryptographicHash::hash(previous, QCryptographicHash::Sha256))
				return outdated();
			// Merge under the same lock and revision check, even for a fresh store.
			const auto original = QJsonDocument::fromJson(previous).object();
			const auto rows = original.value("targets").toArray();
			bool merged = false;
			for (int i = 0; i < rows.size(); ++i) {
				const auto row = rows.at(i).toObject();
				if (!englishOnly(row))
					continue;
				const auto isolated = QJsonDocument(QJsonObject{{"targets", QJsonArray{row}}}).toJson(QJsonDocument::Compact);
				if (safeBackup(isolated) != isolated) {
					if (errorMessage)
						*errorMessage = "Review sensitive English settings in the English edition before saving.";
					return false;
				}
				const auto id = row.value("id").toString();
				bool conflict = id.trimmed().isEmpty() || targets.size() >= MaxTargets;
				for (const auto &other : targets)
					conflict |= other.toObject().value("id").toString() == id;
				if (conflict) {
					if (errorMessage)
						*errorMessage = "Cannot preserve English destinations. Check IDs and output count in the English edition.";
					return false;
				}
				targets.insert(qMin(i, int(targets.size())), row);
				merged = true;
			}
			if (merged) {
				root.insert("targets", targets);
				root.insert("schemaVersion", qMax(root.value("schemaVersion").toInt(), original.value("schemaVersion").toInt()));
				payload = QJsonDocument(root).toJson(QJsonDocument::Indented);
				if (payload.size() > MaxSettingsBytes) {
					if (errorMessage)
						*errorMessage = "Settings including English destinations exceed the size limit.";
					return false;
				}
			}
			const QByteArray previousPayload = safeBackup(previous);
			if (backup.write(previousPayload) != previousPayload.size()) {
				backup.cancelWriting();
				if (errorMessage)
					*errorMessage = QStringLiteral("Could not preserve the previous DSK settings at %1: %2")
							.arg(backupPath, backup.errorString());
				return false;
			}
		} else {
			if (errorMessage) {
				const QString detail = source.isOpen() ? backup.errorString() : source.errorString();
				*errorMessage = QStringLiteral("Could not create a safety backup for DSK settings at %1: %2")
						.arg(backupPath, detail);
			}
			return false;
		}
	}

	QSaveFile file(path);
	if (!file.open(QIODevice::WriteOnly)) {
		if (errorMessage)
			*errorMessage = file.errorString();
		return false;
	}
	if (file.write(payload) != payload.size()) {
		if (errorMessage)
			*errorMessage = file.errorString();
		file.cancelWriting();
		return false;
	}
	QString secretError;
	if (!applySecretWrites(pendingSecrets, &secretError)) {
		if (errorMessage)
			*errorMessage = QString("Failed to save secret to OS credential storage: %1").arg(secretError);
		file.cancelWriting();
		return false;
	}
	if (!file.commit()) {
		rollbackSecretWrites(pendingSecrets);
		if (errorMessage)
			*errorMessage = file.errorString();
		return false;
	}
	revisionPath_ = path;
	settingsRevision_ = QCryptographicHash::hash(payload, QCryptographicHash::Sha256);
	// Rotate the backup only after the new settings and secrets are committed.
	if (!hasCurrentFile || backup.commit()) {
		cleanUnusedCredentialGenerations(path, credentialId({}), root);
	} else {
		logWarning(QStringLiteral("DSK settings were saved, but the safety backup could not be updated: %1")
				   .arg(backup.errorString()));
	}
	if (savedTargets)
		*savedTargets = std::move(stored);
	return true;
}

} // namespace dsk
