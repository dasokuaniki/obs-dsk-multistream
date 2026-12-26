#include "core/settings-store.hpp"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>

#include <iostream>

namespace {

int failures = 0;

void check(bool condition, const char *message)
{
	if (!condition) {
		std::cerr << "FAIL: " << message << '\n';
		++failures;
	}
}

bool writeFile(const QString &path, const QByteArray &payload)
{
	QFile file(path);
	return file.open(QIODevice::WriteOnly | QIODevice::Truncate) && file.write(payload) == payload.size();
}

QByteArray readFile(const QString &path)
{
	QFile file(path);
	if (!file.open(QIODevice::ReadOnly))
		return {};
	return file.readAll();
}

dsk::PluginSettings sampleSettings(const QString &targetName)
{
	dsk::PluginSettings settings;
	dsk::OutputTarget target;
	target.id = QStringLiteral("settings-test-target");
	target.name = targetName;
	target.platformId = QStringLiteral("youtube");
	target.youtubeBroadcastMode = dsk::YouTubeBroadcastMode::ArchiveRotation;
	target.serverUrl = QStringLiteral("rtmps://example.test/live2");
	target.encoderGroup = dsk::EncoderGroup::DskVertical;
	target.sceneMode = dsk::TargetSceneMode::FixedScene;
	target.sceneName = QStringLiteral("Vertical Test");
	target.sceneUuid = QStringLiteral("vertical-test-uuid");
	target.sceneRoutes.push_back({QStringLiteral("Game"),
				       QStringLiteral("game-uuid"),
				       QStringLiteral("YouTube Game"),
				       QStringLiteral("youtube-game-uuid")});
	target.enabled = true;
	target.startWithAll = false;
	settings.targets.push_back(target);
	settings.followObsScene = true;
	settings.sceneLinks.push_back({QStringLiteral("Game"),
				       QStringLiteral("game-uuid"),
				       QStringLiteral("vertical-scene-id"),
				       {}});
	settings.verticalLayout.width = 1080;
	settings.verticalLayout.height = 1920;
	return settings;
}

void testEnglishPreservation()
{
	QTemporaryDir dir;
	if (!dir.isValid()) {
		check(false, "temporary directory");
		return;
	}
	const auto path = dir.filePath("dsk-multistream.json");
	for (int mask : {1, 2, 3}) {
		QJsonObject foreign{{"id", "english"}, {"enabled", true}, {"future", 77}};
		if (mask & 1)
			foreign.insert("englishReturn", true);
		if (mask & 2)
			foreign.insert("englishEnabled", false);
		check(writeFile(path, QJsonDocument(QJsonObject{{"schemaVersion", 2}, {"targets", QJsonArray{foreign}}}).toJson()), "fixture");
		dsk::SettingsStore store(path);
		check(store.load().targets.isEmpty() && !store.saveBlocked(), "never expose English rows for manual start");
		auto data = sampleSettings("normal");
		check(store.save(data), "save another destination");
		const auto bytes = readFile(path);
		const auto rows = QJsonDocument::fromJson(bytes).object().value("targets").toArray();
		check(rows.size() == 2 && rows.first().toObject() == foreign && store.load().targets.size() == 1, "opaque row preserved");
		data.targets.first().id = "english";
		check(!store.save(data) && readFile(path) == bytes, "reject collision without overwriting");
		foreign.insert("streamKey", "synthetic");
		const auto unsafe = QJsonDocument(QJsonObject{{"schemaVersion", 2}, {"targets", QJsonArray{foreign}}}).toJson();
		check(writeFile(path, unsafe), "sensitive legacy fixture");
		store.load();
		check(!store.save(sampleSettings("other")) && readFile(path) == unsafe, "do not copy inline English credentials");
	}
}

void testDisconnectedRoundTrip()
{
	QTemporaryDir dir;
	if (!dir.isValid()) {
		check(false, "disconnect test directory");
		return;
	}
	const auto path = dir.filePath("settings.json");
	auto settings = sampleSettings("disconnect");
	auto &row = settings.targets.first();
	row.youtubeBroadcastMode = dsk::YouTubeBroadcastMode::Normal;
	row.encoderGroup = dsk::EncoderGroup::DskHorizontal;
	row.enabled = row.startWithAll = row.autoStartWithObs = false;
	dsk::SettingsStore store(path);
	for (const auto mode : {dsk::TargetAuthMode::TwitchOAuth, dsk::TargetAuthMode::KickOAuth, dsk::TargetAuthMode::YouTubeOAuth}) {
		row.authMode = mode;
		row.youtubeDualOutput = mode == dsk::TargetAuthMode::YouTubeOAuth;
		row.platformId = row.youtubeDualOutput ? "youtube" : mode == dsk::TargetAuthMode::TwitchOAuth ? "twitch" : "kick";
		row.serverUrl = row.youtubeDualOutput ? "rtmps://a.rtmps.youtube.com/live2" :
				mode == dsk::TargetAuthMode::TwitchOAuth ? "rtmp://live.twitch.tv/app" : "rtmps://stream.kick.com/1234567890";
		check(store.save(settings), "save disconnected profile");
		dsk::SettingsStore reader(path);
		const auto loaded = reader.load();
		check(loaded.targets.size() == 1 && reader.lastLoadWarning().isEmpty(), "reopen disconnected profile");
		if (loaded.targets.size() != 1)
			continue;
		const auto &saved = loaded.targets.first();
		check(saved.authMode == mode && saved.youtubeDualOutput == row.youtubeDualOutput &&
		      !saved.enabled && !saved.startWithAll && !saved.autoStartWithObs &&
		      saved.authCredentialRef.isEmpty() && saved.oauthRefreshTokenRef.isEmpty() &&
		      saved.youtubeVerticalKeyRef.isEmpty() && !dsk::validateOutputTargetConfig(saved, nullptr, false),
		      "saved disconnect cannot start individually or automatically");
	}
}

void testLegacyRecovery()
{
	QTemporaryDir dir;
	if (!dir.isValid()) {
		check(false, "legacy recovery directory");
		return;
	}
	const auto path = dir.filePath("settings.json");
	const QString server = "rtmps://example.test/live";
	const QJsonObject legacy{{"serverUrl", server}, {"youtubeVerticalServer", server}, {"autoStartWithObs", true}};
	const QJsonObject unsafe{{"serverUrl", server + "?marker"}, {"youtubeVerticalServer", "file:///marker"}};
	check(writeFile(path, QJsonDocument(QJsonObject{{"targets", QJsonArray{legacy, unsafe}}}).toJson()), "legacy fixture");
	dsk::SettingsStore store(path);
	auto settings = store.load();
	check(store.save(settings) && store.save(settings), "legacy migration survives backup rotation");
	settings = store.load();
	check(settings.targets.size() == 2, "legacy rows retained");
	if (settings.targets.size() != 2)
		return;
	const auto &row = settings.targets.first();
	check(row.recoveryServerUrl == server && row.recoveryVerticalServer == server && !row.enabled &&
	      !row.startWithAll && !row.autoStartWithObs && row.serverUrl.isEmpty() && row.youtubeVerticalServer.isEmpty(),
	      "legacy endpoints retained only for manual review");
	check(!readFile(path).contains("marker") && !readFile(path + ".bak").contains("marker"), "unsafe endpoints omitted");
}

void testDuplicateIds()
{
	QTemporaryDir dir;
	if (!dir.isValid()) {
		check(false, "duplicate test directory");
		return;
	}
	const auto path = dir.filePath("dsk-multistream.json");
	dsk::SettingsStore writer(path);
	auto candidate = sampleSettings("original");
	check(writer.save(candidate), "write baseline before collision");
	const auto baseline = readFile(path);
	const auto duplicate = candidate.targets.first();
	candidate.targets.push_back(duplicate);
	check(!writer.save(candidate) && readFile(path) == baseline, "reject duplicate before saving");
	candidate.targets.last().id = "  ";
	check(!writer.save(candidate) && readFile(path) == baseline, "reject blank ID before saving");
	const QJsonObject hidden{{"id", "hidden"}, {"englishReturn", true}, {"englishEnabled", true},
				 {"enabled", false}, {"encoderGroup", dsk::encoderGroupToString(dsk::EncoderGroup::DskHorizontalCanvas)}};
	const QJsonObject blank{{"id", "  "}, {"enabled", true}, {"autoStartWithObs", true}};
	const QJsonObject missing{{"enabled", true}, {"autoStartWithObs", true}};
	const QJsonObject ordinary{{"id", "same"}, {"enabled", true}};
	const QJsonArray damaged{blank, blank, missing, ordinary, ordinary, hidden};
	const auto original = QJsonDocument(QJsonObject{{"schemaVersion", 2}, {"targets", damaged}}).toJson();
	check(writeFile(path, original), "mixed damaged IDs");
	dsk::SettingsStore mixed(path);
	const auto recovered = mixed.load();
	for (const auto &target : recovered.targets)
		check(target.id == "hidden" || (!target.id.trimmed().isEmpty() && !target.enabled && !target.autoStartWithObs &&
			      !target.startWithAll && target.serverUrl.isEmpty()), "no unidentifiable output is startable");
	QString reason;
	check(!mixed.save(recovered, &reason) && reason.contains("Duplicate") && reason.contains("invalid") &&
	      readFile(path) == original, "all blocking warnings preserved alongside English status");
	for (bool english : {false, true}) {
		auto other = ordinary;
		if (english) {
			other.insert("englishReturn", true);
			other.insert("englishEnabled", true);
			other.insert("enabled", false);
		}
		const QJsonArray rows{ordinary, QJsonObject{{"id", "unique"}}, other};
		const auto bytes = QJsonDocument(QJsonObject{{"schemaVersion", 2}, {"targets", rows}}).toJson();
		check(writeFile(path, bytes), "duplicate fixture");
		dsk::SettingsStore store(path);
		const auto data = store.load();
		check(data.targets.size() == 1 && data.targets.first().id == "unique" && store.saveBlocked() &&
		      !store.save(data) && readFile(path) == bytes, "block both duplicate IDs before filtering and retain original");
	}
}

void testRoundTripAndBackup()
{
	QTemporaryDir temp;
	check(temp.isValid(), "temporary directory is available");
	if (!temp.isValid())
		return;

	const QString path = QDir(temp.path()).filePath(QStringLiteral("dsk-multistream.json"));
	dsk::SettingsStore store(path);
	QString error;
	check(store.save(sampleSettings(QStringLiteral("First Name")), &error), "initial settings save succeeds");
	check(error.isEmpty(), "initial settings save has no error");

	dsk::SettingsStore reader(path);
	const dsk::PluginSettings loaded = reader.load();
	check(!reader.saveBlocked(), "valid settings do not block saves");
	check(reader.lastLoadWarning().isEmpty(), "valid settings do not emit a warning");
	check(loaded.targets.size() == 1, "valid settings preserve target count");
	check(loaded.targets.size() == 1 && loaded.targets[0].name == QStringLiteral("First Name"),
	      "valid settings preserve target name");
	check(loaded.targets.size() == 1 && loaded.targets[0].encoderGroup == dsk::EncoderGroup::DskVertical,
	      "valid settings preserve output mode");
	check(loaded.targets.size() == 1 &&
		      loaded.targets[0].youtubeBroadcastMode == dsk::YouTubeBroadcastMode::ArchiveRotation,
	      "valid settings preserve YouTube archive rotation mode");
	check(loaded.targets.size() == 1 && loaded.targets[0].sceneUuid == QStringLiteral("vertical-test-uuid"),
	      "valid settings preserve fixed scene UUID");
	check(loaded.targets.size() == 1 && loaded.targets[0].sceneRoutes.size() == 1 &&
		      loaded.targets[0].sceneRoutes[0].obsSceneUuid == QStringLiteral("game-uuid") &&
		      loaded.targets[0].sceneRoutes[0].outputSceneUuid == QStringLiteral("youtube-game-uuid"),
	      "valid settings preserve scene route UUIDs");
	check(loaded.sceneLinks.size() == 1 && loaded.sceneLinks[0].sceneUuid == QStringLiteral("game-uuid"),
	      "valid settings preserve vertical link UUID");

	error = QStringLiteral("stale error");
	check(store.save(sampleSettings(QStringLiteral("Second Name")), &error), "updated settings save succeeds");
	check(error.isEmpty(), "successful update clears a previous error string");
	const QString backupPath = path + QStringLiteral(".bak");
	check(QFile::exists(backupPath), "updated settings create a backup");
	const QJsonDocument backup = QJsonDocument::fromJson(readFile(backupPath));
	const QString backupName = backup.object().value(QStringLiteral("targets")).toArray().at(0).toObject().value(QStringLiteral("name")).toString();
	check(backupName == QStringLiteral("First Name"), "backup contains the previous settings revision");
}

void testCorruptSettingsRecovery()
{
	QTemporaryDir temp;
	check(temp.isValid(), "corrupt test temporary directory is available");
	if (!temp.isValid())
		return;

	const QString path = QDir(temp.path()).filePath(QStringLiteral("dsk-multistream.json"));
	const QByteArray corruptPayload("{ this is not json");
	check(writeFile(path, corruptPayload), "corrupt test file is created");

	dsk::SettingsStore store(path);
	const dsk::PluginSettings loaded = store.load();
	check(loaded.targets.isEmpty(), "corrupt settings load as empty defaults");
	check(!store.saveBlocked(), "successfully quarantined corrupt settings allow recovery save");
	check(!store.lastLoadWarning().isEmpty(), "corrupt settings produce a recovery warning");
	check(!QFile::exists(path), "corrupt settings are moved away from the active path");

	const QStringList quarantined = QDir(temp.path()).entryList(
		{QStringLiteral("dsk-multistream.json.corrupt-*.json")}, QDir::Files);
	check(quarantined.size() == 1, "exactly one quarantined settings file is created");
	if (quarantined.size() == 1)
		check(readFile(QDir(temp.path()).filePath(quarantined[0])) == corruptPayload,
		      "quarantined settings preserve the original bytes");
#ifndef _WIN32
	if (quarantined.size() == 1) {
		const auto permissions = QFile::permissions(QDir(temp.path()).filePath(quarantined[0]));
		check(!(permissions & (QFileDevice::ReadGroup | QFileDevice::WriteGroup |
				       QFileDevice::ReadOther | QFileDevice::WriteOther)), "recovery data is private to its owner");
	}
#endif

	QString error;
	check(store.save(sampleSettings(QStringLiteral("Recovered")), &error), "recovery settings save succeeds");
	check(QFile::exists(path), "recovery save recreates the active settings file");
}

void testNewerSchemaProtection()
{
	QTemporaryDir temp;
	check(temp.isValid(), "schema test temporary directory is available");
	if (!temp.isValid())
		return;

	const QString path = QDir(temp.path()).filePath(QStringLiteral("dsk-multistream.json"));
	QJsonObject root;
	root.insert(QStringLiteral("schemaVersion"), 99);
	root.insert(QStringLiteral("futureField"), QStringLiteral("must survive"));
	const QByteArray original = QJsonDocument(root).toJson(QJsonDocument::Compact);
	check(writeFile(path, original), "newer-schema test file is created");

	dsk::SettingsStore store(path);
	store.load();
	check(store.saveBlocked(), "newer settings schema blocks saves");
	check(store.lastLoadWarning().contains(QStringLiteral("newer schema"), Qt::CaseInsensitive),
	      "newer settings schema explains why saving is blocked");

	QString error;
	check(!store.save(sampleSettings(QStringLiteral("Must Not Save")), &error),
	      "newer settings schema cannot be overwritten");
	check(!error.isEmpty(), "blocked newer-schema save returns an error");
	check(readFile(path) == original, "blocked save preserves newer-schema bytes exactly");
}

void testStructurallyInvalidSettingsRecovery()
{
	QTemporaryDir temp;
	check(temp.isValid(), "structure test temporary directory is available");
	if (!temp.isValid())
		return;

	const QString path = QDir(temp.path()).filePath(QStringLiteral("dsk-multistream.json"));
	QJsonObject root;
	root.insert(QStringLiteral("schemaVersion"), 1);
	root.insert(QStringLiteral("targets"), QJsonObject{{QStringLiteral("not"), QStringLiteral("an array")}});
	const QByteArray original = QJsonDocument(root).toJson(QJsonDocument::Compact);
	check(writeFile(path, original), "structurally invalid test file is created");

	dsk::SettingsStore store(path);
	const dsk::PluginSettings loaded = store.load();
	check(loaded.targets.isEmpty(), "structurally invalid settings load as empty defaults");
	check(!store.saveBlocked(), "quarantined structural corruption allows recovery save");
	check(store.lastLoadWarning().contains(QStringLiteral("field types"), Qt::CaseInsensitive),
	      "structural corruption warning identifies the invalid schema");
	const QStringList quarantined = QDir(temp.path()).entryList(
		{QStringLiteral("dsk-multistream.json.corrupt-*.json")}, QDir::Files);
	check(quarantined.size() == 1, "structural corruption creates one quarantine file");
	if (quarantined.size() == 1)
		check(readFile(QDir(temp.path()).filePath(quarantined[0])) == original,
		      "structural corruption quarantine preserves original bytes");
}

void testFractionalSchemaRecovery()
{
	QTemporaryDir temp;
	check(temp.isValid(), "fractional schema test temporary directory is available");
	if (!temp.isValid())
		return;

	const QString path = QDir(temp.path()).filePath(QStringLiteral("dsk-multistream.json"));
	QJsonObject root;
	root.insert(QStringLiteral("schemaVersion"), 1.5);
	root.insert(QStringLiteral("targets"), QJsonArray{});
	const QByteArray original = QJsonDocument(root).toJson(QJsonDocument::Compact);
	check(writeFile(path, original), "fractional schema test file is created");

	dsk::SettingsStore store(path);
	const dsk::PluginSettings loaded = store.load();
	check(loaded.targets.isEmpty(), "fractional schema settings load as empty defaults");
	check(!store.saveBlocked(), "fractional schema is quarantined instead of blocking recovery");
	check(store.lastLoadWarning().contains(QStringLiteral("positive integer"), Qt::CaseInsensitive),
	      "fractional schema warning identifies the version problem");
	const QStringList quarantined = QDir(temp.path()).entryList(
		{QStringLiteral("dsk-multistream.json.corrupt-*.json")}, QDir::Files);
	check(quarantined.size() == 1, "fractional schema creates one quarantine file");
}

void testBackupFailureBlocksOverwrite()
{
	QTemporaryDir temp;
	check(temp.isValid(), "backup failure test temporary directory is available");
	if (!temp.isValid())
		return;

	const QString path = QDir(temp.path()).filePath(QStringLiteral("dsk-multistream.json"));
	dsk::SettingsStore store(path);
	QString error;
	check(store.save(sampleSettings(QStringLiteral("Preserve Me")), &error),
	      "backup failure test initial save succeeds");
	const QByteArray original = readFile(path);
	check(QDir().mkdir(path + QStringLiteral(".bak")),
	      "backup failure test blocks the backup path with a directory");

	error.clear();
	check(!store.save(sampleSettings(QStringLiteral("Must Not Replace")), &error),
	      "backup failure prevents the active settings overwrite");
	check(!error.isEmpty(), "backup failure returns a user-facing error");
	check(readFile(path) == original, "backup failure preserves the active settings bytes");
}

void testNestedTypeCorruptionRecovery()
{
	QTemporaryDir temp;
	check(temp.isValid(), "nested type test temporary directory is available");
	if (!temp.isValid())
		return;

	const QString path = QDir(temp.path()).filePath(QStringLiteral("dsk-multistream.json"));
	QJsonObject target;
	target.insert(QStringLiteral("id"), QStringLiteral("bad-target"));
	target.insert(QStringLiteral("name"), 42);
	QJsonObject root;
	root.insert(QStringLiteral("schemaVersion"), 1);
	root.insert(QStringLiteral("targets"), QJsonArray{target});
	const QByteArray original = QJsonDocument(root).toJson(QJsonDocument::Compact);
	check(writeFile(path, original), "nested type corruption test file is created");

	dsk::SettingsStore store(path);
	store.load();
	check(!store.saveBlocked(), "nested type corruption is quarantined for recovery");
	check(store.lastLoadWarning().contains(QStringLiteral("target fields"), Qt::CaseInsensitive),
	      "nested target type warning identifies the invalid object");
	const QStringList quarantined = QDir(temp.path()).entryList(
		{QStringLiteral("dsk-multistream.json.corrupt-*.json")}, QDir::Files);
	check(quarantined.size() == 1, "nested type corruption creates one quarantine file");
	if (quarantined.size() == 1)
		check(readFile(QDir(temp.path()).filePath(quarantined[0])) == original,
		      "nested type quarantine preserves original bytes");
}

void testIndependentCanvasRoundTrip()
{
	QTemporaryDir temp;
	check(temp.isValid(), "independent canvas temporary directory is available");
	if (!temp.isValid())
		return;
	const QString path = QDir(temp.path()).filePath(QStringLiteral("dsk-multistream.json"));
	dsk::PluginSettings settings = sampleSettings(QStringLiteral("Vertical destination"));
	dsk::OutputTarget horizontal;
	horizontal.id = QStringLiteral("horizontal-destination");
	horizontal.name = QStringLiteral("Horizontal destination");
	horizontal.encoderGroup = dsk::EncoderGroup::DskHorizontalCanvas;
	settings.targets.push_back(horizontal);
	settings.verticalLayout.items.push_back({QStringLiteral("vertical-source"), QStringLiteral("Camera"),
		QRectF(0, 0, 1080, 1920), {}, dsk::FitMode::Fill, true});
	settings.verticalScenes.push_back({QStringLiteral("vertical-scene"), QStringLiteral("Portrait"), settings.verticalLayout});
	settings.activeVerticalSceneId = QStringLiteral("vertical-scene");
	settings.horizontalLayout.items.push_back({QStringLiteral("horizontal-source"), QStringLiteral("Game"),
		QRectF(10, 20, 1600, 900), {}, dsk::FitMode::Fit, true});
	settings.horizontalScenes.push_back({QStringLiteral("horizontal-scene"), QStringLiteral("Landscape"), settings.horizontalLayout});
	settings.activeHorizontalSceneId = QStringLiteral("horizontal-scene");
	settings.horizontalFollowObsScene = false;
	settings.horizontalSceneLinks.push_back({QStringLiteral("Game"), QStringLiteral("game-uuid"),
		QStringLiteral("horizontal-scene"), {}});
	dsk::SettingsStore store(path);
	QString error;
	check(store.save(settings, &error), "independent canvas settings save succeeds");
	const QJsonObject saved = QJsonDocument::fromJson(readFile(path)).object();
	check(saved.value(QStringLiteral("schemaVersion")).toInt() == 2,
	      "new schema prevents old versions from silently routing horizontal canvas to OBS main");
	dsk::SettingsStore reader(path);
	const auto loaded = reader.load();
	check(!reader.saveBlocked() && reader.lastLoadWarning().isEmpty(), "schema 2 settings can be loaded and saved");
	check(loaded.targets.size() == 2 && loaded.targets[1].encoderGroup == dsk::EncoderGroup::DskHorizontalCanvas,
	      "horizontal canvas destination round trips without becoming OBS main");
	check(loaded.verticalLayout.width == 1080 && loaded.verticalLayout.height == 1920 &&
	      loaded.verticalLayout.items.size() == 1 && loaded.verticalLayout.items[0].sourceName == QStringLiteral("Camera"),
	      "horizontal settings preserve the independent portrait layout");
	check(loaded.horizontalLayout.width == 1920 && loaded.horizontalLayout.height == 1080 &&
	      loaded.horizontalLayout.items.size() == 1 && loaded.horizontalLayout.items[0].rect == QRectF(10, 20, 1600, 900),
	      "horizontal settings preserve landscape geometry");
	check(loaded.horizontalScenes.size() == 1 && loaded.horizontalScenes[0].layout.width == 1920 &&
	      loaded.activeHorizontalSceneId == QStringLiteral("horizontal-scene"), "horizontal active scene round trips");
	check(loaded.followObsScene && !loaded.horizontalFollowObsScene && loaded.horizontalSceneLinks.size() == 1 &&
	      loaded.horizontalSceneLinks[0].verticalSceneId == QStringLiteral("horizontal-scene"),
	      "each canvas has independent OBS linking state");
}

void testLegacyCanvasSettingsMigration()
{
	QTemporaryDir temp;
	if (!temp.isValid()) {
		check(false, "legacy canvas temporary directory is available");
		return;
	}
	const QString path = QDir(temp.path()).filePath(QStringLiteral("dsk-multistream.json"));
	QJsonObject root{{QStringLiteral("schemaVersion"), 1},
		{QStringLiteral("targets"), QJsonArray{QJsonObject{{QStringLiteral("id"), QStringLiteral("legacy-main")},
			{QStringLiteral("encoderGroup"), QStringLiteral("dsk-horizontal")}}}},
		{QStringLiteral("verticalLayout"), QJsonObject{{QStringLiteral("width"), 1080}, {QStringLiteral("height"), 1920}}}};
	const QByteArray original = QJsonDocument(root).toJson();
	check(writeFile(path, original), "legacy canvas settings are created");
	dsk::SettingsStore reader(path);
	const auto loaded = reader.load();
	check(!reader.saveBlocked() && reader.lastLoadWarning().isEmpty(), "schema 1 remains readable without a warning");
	check(loaded.targets.size() == 1 && loaded.targets[0].encoderGroup == dsk::EncoderGroup::DskHorizontal,
	      "legacy horizontal mode remains OBS main, not the new canvas");
	check(loaded.horizontalLayout.width == 1920 && loaded.horizontalLayout.height == 1080 &&
	      loaded.horizontalScenes.isEmpty() && !loaded.horizontalFollowObsScene,
	      "legacy settings initialize only an empty independent landscape layout");
	check(readFile(path) == original, "reading legacy settings does not rewrite the user's file");
}

void testMalformedHorizontalSettingsRecovery()
{
	QTemporaryDir temp;
	if (!temp.isValid()) {
		check(false, "malformed horizontal temporary directory is available");
		return;
	}
	const QString path = QDir(temp.path()).filePath(QStringLiteral("dsk-multistream.json"));
	QJsonObject root{{QStringLiteral("schemaVersion"), 2},
		{QStringLiteral("horizontalLayout"), QJsonObject{{QStringLiteral("items"), QStringLiteral("not-an-array")}}}};
	const QByteArray original = QJsonDocument(root).toJson();
	check(writeFile(path, original), "malformed horizontal settings are created");
	dsk::SettingsStore reader(path);
	reader.load();
	check(!reader.saveBlocked(), "invalid schema 2 layout can recover after preserving the file");
	const auto quarantined = QDir(temp.path()).entryList({QStringLiteral("dsk-multistream.json.corrupt-*.json")}, QDir::Files);
	check(quarantined.size() == 1, "invalid horizontal layout is quarantined");
	if (quarantined.size() == 1)
		check(readFile(QDir(temp.path()).filePath(quarantined[0])) == original, "invalid horizontal bytes are preserved exactly");
}

void testOutputGuardrails()
{
	QTemporaryDir temp;
	if (!temp.isValid()) {
		check(false, "test directory available");
		return;
	}
	const QString path = temp.filePath("settings.json");
	dsk::SettingsStore store(path), other(temp.filePath("other.json"));
	auto settings = sampleSettings("Guardrails");
	auto &target = settings.targets.first();
	target.streamKey = "dummy";
	store.prepareReferences(target);
	check(store.validReferences(target) && !other.validReferences(target), "profile-specific credentials");
	const auto oldRef = target.authCredentialRef;
	target.streamKey = "replacement";
	store.prepareReferences(target);
	check(target.authCredentialRef != oldRef && store.validReferences(target), "changed secret uses a fresh reference");
	const auto replacementRef = target.authCredentialRef;
	target.authCredentialRef += "/invalid";
	check(!store.validReferences(target), "unexpected credential generation is rejected");
	target.authCredentialRef = replacementRef;
	target.oauthRefreshTokenRef = target.authCredentialRef;
	check(!store.validReferences(target), "reject credential type confusion");
	target.oauthRefreshTokenRef.clear();
	target.id += "-other";
	check(!store.validReferences(target), "reject cross-target credential reuse");
	target.authCredentialRef.clear();
	target.streamKey.clear();
	target.serverUrl = "rtmps://example.test/live?secret=marker";
	check(!store.save(settings) && !QFile::exists(path), "URL query not persisted");
	target.serverUrl = "rtmps://example.test/live";
	for (const auto &field : {"encoderGroup", "sceneMode", "youtubeBroadcastMode", "authMode", "authCredentialRef"}) {
		QJsonObject row{{"id", "test"}, {"autoStartWithObs", true}, {"serverUrl", target.serverUrl}, {field, "unknown"}};
		check(writeFile(path, QJsonDocument(QJsonObject{{"targets", QJsonArray{row}}}).toJson()), "seed bad settings");
		const auto loaded = store.load();
		check(loaded.targets.size() == 1 && !loaded.targets.first().enabled && !loaded.targets.first().startWithAll &&
		      !loaded.targets.first().autoStartWithObs && !store.lastLoadWarning().isEmpty(), "bad row disabled");
	}
	check(writeFile(path, R"({"targets":[{"streamKey":"marker","serverUrl":"rtmp://host/app?marker"}]})"),
	      "seed old settings");
	store.load();
	check(store.save(settings) && !readFile(path + ".bak").contains("marker"), "safety backup strips secrets");
	check(writeFile(path, QByteArray(8 * 1024 * 1024 + 1, ' ')), "seed oversized file");
	check(store.load().targets.isEmpty() && store.saveBlocked() && !store.save(settings), "oversized file protected");
}

void testFailedSavePreservesPreviousBackup()
{
	QTemporaryDir dir;
	const auto path = dir.filePath("settings.json");
	dsk::SettingsStore store(path);
	check(store.save(sampleSettings("first")), "first settings revision is saved");
	check(store.save(sampleSettings("second")), "second settings revision is saved");
	const auto previous = readFile(path + ".bak");
	const auto current = readFile(path);
	check(!previous.isEmpty() && previous != current, "the backup contains a distinct revision");
	QString error;
	const auto oversized = sampleSettings(QString(9 * 1024 * 1024, 'x'));
	check(!store.save(oversized, &error) && error.contains("size limit"), "oversized save is rejected");
	check(readFile(path) == current && readFile(path + ".bak") == previous,
	      "failed save preserves both current and previous revisions");
}

void testConcurrentSettingsRevision()
{
	QTemporaryDir dir;
	const auto path = dir.filePath("settings.json");
	dsk::SettingsStore first(path);
	dsk::SettingsStore second(path);
	auto initial = first.load();
	auto stale = second.load();
	initial.followObsScene = true;
	check(first.save(initial), "the first writer creates the settings");
	check(!second.save(stale), "another writer cannot overwrite a file created after its load");
	stale = second.load();
	initial.followObsScene = false;
	check(first.save(initial), "the first writer saves a new revision");
	check(!second.save(stale), "a writer with an older revision cannot overwrite settings");
	check(second.load().followObsScene == initial.followObsScene, "the latest revision survives a stale save");
	check(second.save(initial), "saving works after reloading the latest settings");
}

} // namespace

int main(int argc, char **argv)
{
	QCoreApplication app(argc, argv);
	testEnglishPreservation();
	testDisconnectedRoundTrip();
	testLegacyRecovery();
	testDuplicateIds();
	testOutputGuardrails();
	testConcurrentSettingsRevision();
	testFailedSavePreservesPreviousBackup();
	testRoundTripAndBackup();
	testCorruptSettingsRecovery();
	testNewerSchemaProtection();
	testStructurallyInvalidSettingsRecovery();
	testFractionalSchemaRecovery();
	testBackupFailureBlocksOverwrite();
	testNestedTypeCorruptionRecovery();
	testIndependentCanvasRoundTrip();
	testLegacyCanvasSettingsMigration();
	testMalformedHorizontalSettingsRecovery();

	if (failures > 0) {
		std::cerr << failures << " settings-store checks failed.\n";
		return 1;
	}

	std::cout << "All settings-store tests passed.\n";
	return 0;
}
