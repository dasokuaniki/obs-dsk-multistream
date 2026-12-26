#pragma once

#include "core/layout-manager.hpp"
#include "core/output-target.hpp"

#include <QByteArray>
#include <QString>
#include <QVector>

namespace dsk {

struct PluginSettings {
	QVector<OutputTarget> targets;
	VerticalLayout verticalLayout;
	QVector<VerticalLayoutScene> verticalScenes;
	QString activeVerticalSceneId;
	bool followObsScene = false;
	QVector<SceneLayoutLink> sceneLinks;
	VerticalLayout horizontalLayout{1920, 1080, "full-screen", {}};
	QVector<VerticalLayoutScene> horizontalScenes;
	QString activeHorizontalSceneId;
	bool horizontalFollowObsScene = false;
	QVector<SceneLayoutLink> horizontalSceneLinks;
};

class SettingsStore {
public:
	explicit SettingsStore(QString pathOverride = {});
	PluginSettings load();
	bool save(const PluginSettings &settings, QString *errorMessage = nullptr,
		  QVector<OutputTarget> *savedTargets = nullptr) const;
	QString settingsPath() const;
	QString credentialId(const QString &id) const;
	bool validReferences(const OutputTarget &target, bool allowLegacy = true) const;
	void prepareReferences(OutputTarget &target) const;
	// Moves secrets of a renamed or duplicated OBS profile into the row, so the next save
	// stores them for this profile. Returns true if a saved secret could not be read.
	bool adoptCopiedReferences(OutputTarget &target) const;
	QString lastLoadWarning() const;
	bool saveBlocked() const;

private:
	QString pathOverride_;
	mutable QString revisionPath_;
	mutable QByteArray settingsRevision_;
	QString lastLoadWarning_;
	bool saveBlocked_ = false;
};

} // namespace dsk
