#pragma once

#include "core/output-manager.hpp"

#include <QRectF>
#include <QWidget>

#include <cstdint>

class QCheckBox;
class QComboBox;
class QLabel;
class QListWidget;
class QListWidgetItem;
class QSpinBox;
class QTimer;
class QToolButton;

namespace dsk {

class VerticalToolbarWidget;

class VerticalPreviewWidget;

#ifdef DSK_INCLUDE_E2E_HOOKS
struct VerticalPreviewDiagnostics {
	std::uint64_t callbackCount = 0;
	std::uint64_t renderedSnapshotCount = 0;
	std::uint64_t renderedGenerationCount = 0;
	std::uint32_t sceneWidth = 0;
	std::uint32_t sceneHeight = 0;
};

VerticalPreviewDiagnostics verticalPreviewDiagnostics(EncoderGroup group = EncoderGroup::DskVertical);
void resetVerticalPreviewDiagnostics(EncoderGroup group = EncoderGroup::DskVertical);
#endif

class VerticalLayoutEditor : public QWidget {
	Q_OBJECT

public:
	explicit VerticalLayoutEditor(OutputManager *manager, QWidget *parent = nullptr,
				      EncoderGroup group = EncoderGroup::DskVertical);
	void prepareForUnload();
	void handleSceneCollectionChanged();
	void setStackedDockPresentation(bool compact, int previewHeightReserve, bool shortWorkArea);
	int normalPresentationHeightDelta() const;
#ifdef DSK_INCLUDE_E2E_HOOKS
	bool exercisePreviewCanvasReplacementForTest();
	bool exerciseSourceVisibilityToggleForTest();
	bool exerciseSetupVisibilityToggleForTest();
#endif

protected:
	void showEvent(QShowEvent *event) override;

private slots:
	void refreshSourceList();
	void refreshSceneList();
	void addItem(const QString &name);
	void refreshUsers();
	void removeItem();
	void moveItemUp();
	void moveItemDown();
	void createScene();
	void removeScene();
	void renameScene();
	void moveSceneUp();
	void moveSceneDown();
	void selectVerticalScene(int row);
	void addSceneLink();
	void removeSceneLink();
	void selectSceneLink(int row);
	void selectSceneLinkForObsScene(const QString &sceneName);
	void updateFollowScene(int state);
	void centerSelectedItem();
	void fitSelectedItemToCanvas();
	void fillSelectedItemToCanvas();
	void selectItem(int row);
	void updateItemVisibility(QListWidgetItem *item);
	void updateSelectedItem();
	void refreshItems();

private:
	int normalPreviewMinimumHeight() const;
	QString directionText(QString text) const;
	int selectedIndex() const;
	void setSelectedItemRect(const QRectF &rect);
	void scheduleSave();
	void saveNow();
	void updateItemRectFromPreview(int row, const QRectF &rect, bool save);
	void setLayerControlsEnabled(bool enabled);
	void updateSceneStatus();
	void updateObsLinkStatus();
	void setSetupVisible(bool visible, bool persist);
	void clearSourceSelection();

	OutputManager *manager_ = nullptr;
	EncoderGroup outputGroup_ = EncoderGroup::DskVertical;
	QCheckBox *followScene_ = nullptr;
	QComboBox *sceneLinkScene_ = nullptr;
	QComboBox *sceneLinkTemplate_ = nullptr;
	QLabel *obsLinkStatus_ = nullptr;
	QListWidget *verticalScenes_ = nullptr;
	QListWidget *sceneLinks_ = nullptr;
	QLabel *activeSceneStatus_ = nullptr;
	QLabel *users_ = nullptr;
	QLabel *sourcesHeader_ = nullptr;
	QComboBox *source_ = nullptr;
	QListWidget *items_ = nullptr;
	QSpinBox *x_ = nullptr;
	QSpinBox *y_ = nullptr;
	QSpinBox *w_ = nullptr;
	QSpinBox *h_ = nullptr;
	QComboBox *fit_ = nullptr;
	QCheckBox *visible_ = nullptr;
	QCheckBox *flipHorizontal_ = nullptr;
	QCheckBox *flipVertical_ = nullptr;
	QCheckBox *snapping_ = nullptr;
	QToolButton *setupToggle_ = nullptr;
	QToolButton *transformToggle_ = nullptr;
	QToolButton *obsLinksToggle_ = nullptr;
	QWidget *setupPanel_ = nullptr;
	VerticalToolbarWidget *toolbar_ = nullptr;
	VerticalPreviewWidget *preview_ = nullptr;
	QTimer *saveTimer_ = nullptr;
	int setupSelectedRow_ = -1;
	bool loading_ = false;
};

} // namespace dsk
