#include "core/diagnostics.hpp"
#ifdef DSK_INCLUDE_E2E_HOOKS
#include "core/e2e-auto-runner.hpp"
#endif
#include "core/output-manager.hpp"
#include "integration/comment-viewer-integration.hpp"
#include "ui/canvas-dock-maximize-layout.hpp"
#include "ui/main-dock.hpp"
#include "ui/localized-text.hpp"
#include "ui/vertical-layout-editor.hpp"

#include <obs-frontend-api.h>
#include <obs-module.h>

#include <QCoreApplication>
#include <QDockWidget>
#include <QElapsedTimer>
#include <QEvent>
#include <QLabel>
#include <QMainWindow>
#include <QMouseEvent>
#include <QObject>
#include <QPointer>
#include <QResizeEvent>
#include <QScreen>
#include <QShowEvent>
#include <QStringList>
#include <QTimer>
#include <QVBoxLayout>
#include <QWidget>
#include <QWindow>

#include <algorithm>
#include <memory>

#ifdef _WIN32
#include <QAbstractNativeEventFilter>
#include <windows.h>
#endif

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE("obs-dsk-multistream", "en-US")

namespace {

std::unique_ptr<dsk::OutputManager> manager;
#ifdef DSK_INCLUDE_E2E_HOOKS
std::unique_ptr<dsk::E2eAutoRunner> e2eRunner;
#endif
std::unique_ptr<dsk::CommentViewerIntegration> commentViewerIntegration;
QPointer<dsk::MainDock> mainDock;
QPointer<QWidget> mainDockHost;
QObject *timerContext = nullptr;
QPointer<QTimer> verticalEditorLoadTimer;
QPointer<QObject> mainWindowEventFilter;
bool frontendCallbackRegistered = false;
bool frontendUiRemoved = false;
bool shutdownPrepared = false;
bool frontendExiting = false;
bool frontendUiInitialized = false;

void cancelVerticalEditorLoad();
void scheduleCanvasDockResize();
void scheduleVerticalEditorLoad(int delayMs = 0);

class VerticalLayoutDockHost : public QWidget {
public:
	explicit VerticalLayoutDockHost(dsk::OutputManager *outputManager, QWidget *parent = nullptr,
					dsk::EncoderGroup group = dsk::EncoderGroup::DskVertical)
		: QWidget(parent),
		  manager_(outputManager), group_(group),
		  layout_(new QVBoxLayout(this)),
		  placeholder_(new QLabel(dsk::localizedText("Canvas.Loading", "Loading layout…"), this))
	{
		layout_->setContentsMargins(0, 0, 0, 0);
		placeholder_->setAlignment(Qt::AlignCenter);
		placeholder_->setStyleSheet(QStringLiteral("QLabel { color: #cfd4dc; padding: 12px; }"));
		layout_->addWidget(placeholder_, 1);
	}

	void loadEditor()
	{
		if (editor_ || !manager_)
			return;

		editor_ = new dsk::VerticalLayoutEditor(manager_, this, group_);
		if (placeholder_) {
			layout_->removeWidget(placeholder_);
			placeholder_->deleteLater();
			placeholder_ = nullptr;
		}
		layout_->addWidget(editor_, 1);
		QTimer::singleShot(0, this, [this]() { fitFloatingDockToScreen(); });
		scheduleCanvasDockResize();
	}

	void prepareForUnload()
	{
		if (editor_)
			editor_->prepareForUnload();
	}

	void handleSceneCollectionChanged()
	{
		if (editor_)
			editor_->handleSceneCollectionChanged();
	}

	int normalPresentationHeightDelta() const
	{
		return editor_ ? editor_->normalPresentationHeightDelta() : 0;
	}

	bool hasEditor() const { return editor_ != nullptr; }

	QDockWidget *dockWidget() const
	{
		for (auto *widget = parentWidget(); widget; widget = widget->parentWidget()) {
			if (auto *dock = qobject_cast<QDockWidget *>(widget))
				return dock;
		}
		return nullptr;
	}

	QSize extraPreviewSize() const
	{
		if (!editor_ || !manager_)
			return QSize(0, 0);
		const bool horizontal = group_ == dsk::EncoderGroup::DskHorizontalCanvas;
		const auto *preview = editor_->findChild<QWidget *>(
			horizontal ? QStringLiteral("dskHorizontalPreview") : QStringLiteral("dskVerticalPreview"));
		if (!preview || !preview->isVisible())
			return QSize(0, 0);
		const auto &layout = manager_->layouts(group_).verticalLayout();
		const QSize canvas(layout.width, layout.height);
		return {dsk::extraCanvasPreviewWidth(preview->size(), canvas),
			dsk::extraCanvasPreviewHeight(preview->size(), canvas)};
	}

	void setOutputManager(dsk::OutputManager *outputManager) { manager_ = outputManager; }
	void setStackedDockPresentation(bool compact, int previewHeightReserve, bool shortWorkArea)
	{
		if (editor_)
			editor_->setStackedDockPresentation(compact, previewHeightReserve, shortWorkArea);
	}
#ifdef DSK_INCLUDE_E2E_HOOKS
	bool exercisePreviewCanvasReplacementForTest()
	{
		return editor_ && editor_->exercisePreviewCanvasReplacementForTest();
	}
	bool exerciseSourceVisibilityToggleForTest()
	{
		return editor_ && editor_->exerciseSourceVisibilityToggleForTest();
	}
	bool exerciseSetupVisibilityToggleForTest()
	{
		return editor_ && editor_->exerciseSetupVisibilityToggleForTest();
	}
#endif

protected:
	void hideEvent(QHideEvent *event) override
	{
		QWidget::hideEvent(event);
		scheduleCanvasDockResize();
	}

	void showEvent(QShowEvent *event) override
	{
		QWidget::showEvent(event);
		if (!editor_ && manager_)
			scheduleVerticalEditorLoad(0);
		scheduleCanvasDockResize();
	}

	void resizeEvent(QResizeEvent *event) override
	{
		QWidget::resizeEvent(event);
		scheduleCanvasDockResize();
	}

private:
	void fitFloatingDockToScreen()
	{
		auto *dock = dockWidget();
		if (!dock || !dock->isFloating() || !dock->screen())
			return;

		const QRect available = dock->screen()->availableGeometry().adjusted(12, 12, -12, -12);
		const QRect frame = dock->frameGeometry();
		if (available.contains(frame))
			return;

		QSize size = dock->size();
		size.setWidth(std::min(size.width(), available.width()));
		size.setHeight(std::min(size.height(), std::min(760, available.height())));
		dock->resize(size);
		const int x = std::clamp(dock->x(), available.left(), available.right() - size.width() + 1);
		const int y = std::clamp(dock->y(), available.top(), available.bottom() - size.height() + 1);
		dock->move(x, y);
	}

	dsk::OutputManager *manager_ = nullptr;
	dsk::EncoderGroup group_ = dsk::EncoderGroup::DskVertical;
	QVBoxLayout *layout_ = nullptr;
	QLabel *placeholder_ = nullptr;
	QPointer<dsk::VerticalLayoutEditor> editor_;
};

QPointer<VerticalLayoutDockHost> verticalDock;

QPointer<VerticalLayoutDockHost> horizontalDock;

void showDockForWidget(QWidget *widget)
{
	if (!widget)
		return;

	for (QWidget *parent = widget->parentWidget(); parent; parent = parent->parentWidget()) {
		if (auto *dock = qobject_cast<QDockWidget *>(parent)) {
			dock->setVisible(true);
			dock->show();
			dock->raise();
			dock->activateWindow();
			return;
		}
	}

	widget->show();
	widget->raise();
	widget->activateWindow();
}

class MainWindowEventFilter final : public QObject
#ifdef _WIN32
	, public QAbstractNativeEventFilter
#endif
{
public:
	explicit MainWindowEventFilter(QWidget *parent) : QObject(parent), window_(qobject_cast<QMainWindow *>(parent))
	{
		if (!window_)
			return;
		fullScreenExitTimer_.setSingleShot(true);
		fullScreenExitTimer_.setInterval(110);
		connect(&fullScreenExitTimer_, &QTimer::timeout, this, &MainWindowEventFilter::scheduleDockResize);
#ifdef _WIN32
		QCoreApplication::instance()->installNativeEventFilter(this);
#endif
		watchWorkArea(window_->screen());
		if (auto *handle = window_->windowHandle())
			connect(handle, &QWindow::screenChanged, this, &MainWindowEventFilter::watchWorkArea);
	}

	void scheduleDockResize()
	{
		if (resizePending_ || !window_)
			return;
		resizePending_ = true;
		QTimer::singleShot(0, this, [this]() {
			resizePending_ = false;
			if (!window_ || shutdownPrepared || frontendExiting || window_->isMinimized() ||
			    fullScreenExitTimer_.isActive())
				return;
			const bool fullScreen = window_->isFullScreen();
			const bool maximized = window_->isMaximized() && !fullScreen;
			if (!maximized && !fullScreen && !restorePending_ && !restoreScheduled_) {
				normalWindowSize_ = window_->size();
				normalMinimumHeight_ = window_->minimumHeight();
			}
			const QSize normalSize = normalWindowSize_.isEmpty() ? window_->normalGeometry().size() : normalWindowSize_;
			const auto *screen = window_->screen();
			const QRect workArea = screen ? (fullScreen ? screen->geometry() : screen->availableGeometry())
						      : window_->frameGeometry();
			const QSize usableSize = window_->size().boundedTo(workArea.size());
			auto *verticalWidget = dockWidget(verticalDock);
			auto *horizontalWidget = dockWidget(horizontalDock);
			const bool stacked = stackedSideDocks(verticalWidget, horizontalWidget);
			const bool shortWorkArea = stacked && workArea.height() < 850;
			const bool compactFullScreen = fullScreen && stacked &&
						       (shortWorkArea || normalPresentationHeight() > workArea.height());
			const bool expanded = maximized || fullScreen;
			const bool compact = stacked && (maximized || compactFullScreen);
			const int previewHeightReserve =
				compact ? dsk::stackedCanvasPreviewHeightReserve(normalSize.height(), usableSize.height()) : 0;
			if (!maximized || !stacked || compactHeightWorkArea_ != workArea)
				compactHeightWorkArea_ = {};
			const bool heightConstrained = compactHeightWorkArea_.isValid();

			applyCanvasDockPresentation(compact, heightConstrained ? 0 : previewHeightReserve,
						    shortWorkArea || heightConstrained);
			if (maximized && stacked && !shortWorkArea && !heightConstrained &&
			    maximizedDockLayoutExceedsWorkArea(workArea)) {
				// Keep this presentation until the window state, work area, or stack
				// changes. Testing the smaller layout again would alternate modes.
				compactHeightWorkArea_ = workArea;
				applyCanvasDockPresentation(true, 0, true);
			}
			const QSize addedSize = normalSize.isEmpty() ? QSize(0, 0) : usableSize - normalSize;
			layout_.apply(*window_, expanded, addedSize, {canvasDock(verticalDock), canvasDock(horizontalDock)});
			if (fullScreen)
				return;
			if (maximized && compactHeightWorkArea_.isValid())
				fitMaximizedLayoutToWorkArea(workArea);
			if (maximized) {
				if (shortWorkArea && shortStack_.screen == screen && shortStack_.workArea == workArea &&
				    shortStack_.horizontal == horizontalWidget && shortStack_.vertical == verticalWidget &&
				    shortStack_.area == window_->dockWidgetArea(horizontalWidget))
					restorePending_ = true;
			} else {
				if (restorePending_) {
					restorePending_ = false;
					scheduleShortStackRestore(shortStack_);
				}
				if (shortWorkArea) {
					fitNormalWindowToWorkArea(workArea);
					if (!restoreScheduled_) {
						shortStack_ = {window_->screen(), workArea, horizontalWidget, verticalWidget,
							       window_->dockWidgetArea(horizontalWidget), window_->size(),
							       horizontalWidget->width(), horizontalWidget->height(),
							       verticalWidget->height()};
					}
				}
			}
		});
	}

protected:
	bool eventFilter(QObject *watched, QEvent *event) override
	{
		if (!window_ || !event)
			return false;

		if (watched == window_.data()) {
			switch (event->type()) {
			case QEvent::Close:
				cancelVerticalEditorLoad();
				break;
			case QEvent::WindowStateChange:
				if (!normalWindowState()) {
					fullScreenExitTimer_.stop();
					++restoreGeneration_;
					restoreScheduled_ = false;
				} else if (static_cast<QWindowStateChangeEvent *>(event)->oldState().testFlag(Qt::WindowFullScreen)) {
					// A window manager can briefly report normal during a
					// full-screen transition. Taller lists could undo the transition.
					fullScreenExitTimer_.start();
				}
				scheduleDockResize();
				break;
			case QEvent::Resize:
			case QEvent::LayoutRequest:
				// Both window geometry and dock placement can change the preview size.
				scheduleDockResize();
				break;
			default:
				break;
			}
		}

		if (canCancelRestoreForInput() && userLayoutInput(watched, event))
			cancelRestoreForInput();
		return false;
	}

#ifdef _WIN32
	bool nativeEventFilter(const QByteArray &eventType, void *message, qintptr *) override
	{
		if (eventType != "windows_generic_MSG" || !message || !window_)
			return false;
		const auto *msg = static_cast<const MSG *>(message);
		if (msg->hwnd != reinterpret_cast<HWND>(window_->internalWinId()))
			return false;
		if (msg->message == WM_SYSCOMMAND && (msg->wParam & 0xfff0) == SC_MAXIMIZE && normalWindowState())
			prepareStackForNativeMaximize();
		// A title-bar drag or system menu can bypass Qt mouse events.
		if (msg->message == WM_ENTERSIZEMOVE && canCancelRestoreForInput())
			cancelRestoreForInput();
		return false;
	}
#endif

private:
	bool canCancelRestoreForInput() const
	{
		return window_ && (restorePending_ || restoreScheduled_) && normalWindowState();
	}

	void cancelRestoreForInput()
	{
		++restoreGeneration_;
		restorePending_ = false;
		restoreScheduled_ = false;
		scheduleDockResize();
	}

	bool normalWindowState() const
	{
		return !window_->isMaximized() && !window_->isMinimized() && !window_->isFullScreen();
	}

	bool userLayoutInput(QObject *watched, const QEvent *event) const
	{
		if (!event->spontaneous())
			return false;

		switch (event->type()) {
		case QEvent::MouseButtonPress:
		case QEvent::NonClientAreaMouseButtonPress:
		case QEvent::KeyPress:
		case QEvent::TouchBegin:
			break;
		case QEvent::MouseMove:
		case QEvent::NonClientAreaMouseMove:
			if (static_cast<const QMouseEvent *>(event)->buttons() == Qt::NoButton)
				return false;
			break;
		default:
			return false;
		}

		if (watched == window_.data() || watched == window_->windowHandle())
			return true;
		const auto *widget = qobject_cast<QWidget *>(watched);
		return widget && widget->window() == window_.data();
	}

	static void applyCanvasDockPresentation(bool compact, int previewHeightReserve, bool shortWorkArea)
	{
		if (verticalDock)
			verticalDock->setStackedDockPresentation(compact, previewHeightReserve, shortWorkArea);
		if (horizontalDock)
			horizontalDock->setStackedDockPresentation(compact, previewHeightReserve, shortWorkArea);
	}

#ifdef _WIN32
	void prepareStackForNativeMaximize()
	{
		if (shutdownPrepared || frontendExiting || !window_->screen() ||
		    !stackedSideDocks(dockWidget(verticalDock), dockWidget(horizontalDock)))
			return;
		const QRect workArea = window_->screen()->availableGeometry();
		const bool shortWorkArea = workArea.height() < 850;
		const int reserve = dsk::stackedCanvasPreviewHeightReserve(window_->height(), workArea.height());
		applyCanvasDockPresentation(true, reserve, shortWorkArea);
		if (!shortWorkArea && maximizedDockLayoutExceedsWorkArea(workArea)) {
			compactHeightWorkArea_ = workArea;
			applyCanvasDockPresentation(true, 0, true);
		}
		// Publish the new Qt minimum before Windows calculates the maximized size.
		window_->layout()->activate();
	}
#endif

	int maximizedClientHeight(const QRect &workArea) const
	{
		const int frameHeight = std::max(0, window_->frameGeometry().height() - window_->height());
		return std::max(0, workArea.height() - frameHeight);
	}

	bool maximizedDockLayoutExceedsWorkArea(const QRect &workArea) const
	{
		return window_->layout()->minimumSize().height() > maximizedClientHeight(workArea);
	}

	void fitMaximizedLayoutToWorkArea(const QRect &workArea)
	{
		auto *layout = window_->layout();
		auto contents = window_->contentsRect();
		const int visibleBottom = window_->mapFromGlobal(workArea.bottomLeft()).y();
		if (contents.bottom() <= visibleBottom)
			return;

		// Use the actual client origin in the maximized state. The frame size
		// includes invisible Windows resize borders. Qt also lays out its
		// menu bar separately from the rest of the main-window layout.
		contents.setBottom(visibleBottom);
		const auto *menu = window_->menuWidget();
		if (menu && menu->isVisible())
			contents.setTop(std::max(contents.top(), menu->geometry().bottom() + 1));
		if (layout->minimumSize().height() > contents.height())
			return;
		if (layout->geometry() != contents) {
			layout->setGeometry(contents);
			window_->update();
		}
	}

	int normalPresentationHeight() const
	{
		// The lists can be opened while maximized, after the cached normal
		// minimum was captured. Account for the height they need right now.
		const int currentMinimum = std::max(window_->minimumHeight(), window_->layout()->minimumSize().height());
		const int normalPresentationDelta = verticalDock->normalPresentationHeightDelta() +
						    horizontalDock->normalPresentationHeightDelta();
		return std::max(normalMinimumHeight_, currentMinimum + normalPresentationDelta);
	}

	struct ShortStackGeometry {
		QPointer<QScreen> screen;
		QRect workArea;
		QPointer<QDockWidget> horizontal;
		QPointer<QDockWidget> vertical;
		Qt::DockWidgetArea area = Qt::NoDockWidgetArea;
		QSize windowSize;
		int width = 0;
		int horizontalHeight = 0;
		int verticalHeight = 0;
	};

	void scheduleShortStackRestore(const ShortStackGeometry &saved)
	{
		// Let the native restore and any resulting DPI change settle before
		// applying the last normal rectangle and dock split.
		restoreScheduled_ = true;
		const auto generation = ++restoreGeneration_;
		QTimer::singleShot(110, this, [this, saved, generation]() {
			if (generation != restoreGeneration_)
				return;
			restoreScheduled_ = false;
			if (!window_ || shutdownPrepared || frontendExiting || window_->isMaximized() ||
			    window_->isMinimized() || window_->isFullScreen())
				return;
			scheduleDockResize();
			if (!saved.screen || window_->screen() != saved.screen ||
			    saved.screen->availableGeometry() != saved.workArea)
				return;
			auto *horizontal = saved.horizontal.data();
			auto *vertical = saved.vertical.data();
			if (!stackedSideDocks(horizontal, vertical) || window_->dockWidgetArea(horizontal) != saved.area)
				return;
			window_->resize(saved.windowSize);
			window_->layout()->activate();
			window_->resizeDocks({horizontal}, {saved.width}, Qt::Horizontal);
			window_->resizeDocks({horizontal, vertical}, {saved.horizontalHeight, saved.verticalHeight},
					    Qt::Vertical);
			window_->layout()->activate();
		});
	}

	void fitNormalWindowToWorkArea(const QRect &area)
	{
		const auto frame = window_->frameGeometry();
		if (area.contains(frame))
			return;
		const auto chrome = frame.size() - window_->size();
		const auto limit = (area.size() - chrome).expandedTo(QSize(1, 1));
		const auto size = window_->size().boundedTo(limit).expandedTo(window_->minimumSize());
		if (window_->size() != size)
			window_->resize(size);
		const auto adjustedFrame = window_->frameGeometry();
		const int x = std::clamp(adjustedFrame.x(), area.left(),
					 std::max(area.left(), area.right() - adjustedFrame.width() + 1));
		const int y = std::clamp(adjustedFrame.y(), area.top(),
					 std::max(area.top(), area.bottom() - adjustedFrame.height() + 1));
		if (adjustedFrame.topLeft() != QPoint(x, y))
			window_->move(x, y);
	}

	void watchWorkArea(QScreen *screen)
	{
		disconnect(workAreaChanged_);
		if (screen) {
			workAreaChanged_ = connect(screen, &QScreen::availableGeometryChanged, this,
						   &MainWindowEventFilter::scheduleDockResize);
		}
		scheduleDockResize();
	}

	static QDockWidget *dockWidget(const VerticalLayoutDockHost *host)
	{
		return host ? host->dockWidget() : nullptr;
	}

	bool stackedSideDocks(QDockWidget *first, QDockWidget *second) const
	{
		if (!first || !second || first->isFloating() || second->isFloating() || !first->isVisible() ||
		    !second->isVisible())
			return false;
		const auto area = window_->dockWidgetArea(first);
		if ((area != Qt::LeftDockWidgetArea && area != Qt::RightDockWidgetArea) ||
		    area != window_->dockWidgetArea(second) || window_->tabifiedDockWidgets(first).contains(second))
			return false;
		const auto firstBounds = first->geometry();
		const auto secondBounds = second->geometry();
		return window_->rect().intersects(firstBounds) && window_->rect().intersects(secondBounds) &&
		       firstBounds.top() != secondBounds.top() && firstBounds.left() <= secondBounds.right() &&
		       secondBounds.left() <= firstBounds.right();
	}

	static dsk::CanvasDockSize canvasDock(const VerticalLayoutDockHost *host)
	{
		return host ? dsk::CanvasDockSize{host->dockWidget(), host->extraPreviewSize()} : dsk::CanvasDockSize{};
	}

	QPointer<QMainWindow> window_;
	dsk::CanvasDockMaximizeLayout layout_;
	QSize normalWindowSize_;
	int normalMinimumHeight_ = 0;
	QMetaObject::Connection workAreaChanged_;
	QTimer fullScreenExitTimer_;
	QRect compactHeightWorkArea_;
	ShortStackGeometry shortStack_;
	bool restorePending_ = false;
	bool restoreScheduled_ = false;
	quint64 restoreGeneration_ = 0;
	bool resizePending_ = false;
};

void scheduleCanvasDockResize()
{
	if (auto *filter = static_cast<MainWindowEventFilter *>(mainWindowEventFilter.data()))
		filter->scheduleDockResize();
}

bool shouldCreateDocks()
{
	return !frontendExiting && !shutdownPrepared;
}

void registerFrontendDockShells()
{
	if (!shouldCreateDocks())
		return;
	auto *mainWindow = static_cast<QWidget *>(obs_frontend_get_main_window());
	if (!mainWindow) {
		dsk::logWarning("OBS main window is unavailable; DSK dock-shell registration is deferred.");
		return;
	}

	// OBS restores QMainWindow state after module post-load. Register only
	// lightweight shells here; profile/scene/CEF content waits for FINISHED_LOADING.
	if (!mainDockHost) {
		mainDockHost = new QWidget(mainWindow);
		mainDockHost->setObjectName(QStringLiteral("dskStreamingHost"));
		auto *layout = new QVBoxLayout(mainDockHost);
		layout->setContentsMargins(0, 0, 0, 0);
		layout->setSpacing(0);
		const QByteArray dockTitle = dsk::localizedText("DSKMultistream.Dock", "DSK Streaming").toUtf8();
		if (!obs_frontend_add_dock_by_id("dsk_multistream", dockTitle.constData(), mainDockHost)) {
			delete mainDockHost.data();
			mainDockHost = nullptr;
		}
	}
	if (!verticalDock) {
		dsk::logInfo("Creating DSK Vertical dock host");
		verticalDock = new VerticalLayoutDockHost(nullptr, mainWindow);
		dsk::logInfo("Registering DSK Vertical dock");
		const QByteArray dockTitle = dsk::localizedText("DSKVertical.Dock", "DSK Vertical").toUtf8();
		const bool verticalDockAdded =
			obs_frontend_add_dock_by_id("dsk_vertical_layout", dockTitle.constData(), verticalDock);
		dsk::logInfo(QString("Registered DSK Vertical dock: %1").arg(verticalDockAdded ? "true" : "false"));
		if (!verticalDockAdded) {
			delete verticalDock.data();
			verticalDock = nullptr;
		}
	}
	if (!horizontalDock) {
		horizontalDock = new VerticalLayoutDockHost(nullptr, mainWindow, dsk::EncoderGroup::DskHorizontalCanvas);
		const QByteArray dockTitle = dsk::localizedText("DSKHorizontal.Dock", "DSK Horizontal").toUtf8();
		if (!obs_frontend_add_dock_by_id("dsk_horizontal_layout", dockTitle.constData(), horizontalDock)) {
			delete horizontalDock.data();
			horizontalDock = nullptr;
		}
	}
	if (!commentViewerIntegration)
		commentViewerIntegration = std::make_unique<dsk::CommentViewerIntegration>();
	commentViewerIntegration->prepareDockShell();
	dsk::logInfo("Registered lightweight DSK dock shells before OBS window-state restoration.");
}

void ensureMainDockRegistered()
{
	if (!shouldCreateDocks() || !frontendUiInitialized || !manager)
		return;
	if (!mainDockHost)
		registerFrontendDockShells();
	if (!mainDock && mainDockHost) {
		mainDock = new dsk::MainDock(manager.get(), mainDockHost);
		mainDockHost->layout()->addWidget(mainDock);
		dsk::logInfo("Loaded DSK Streaming content inside its registered dock shell.");
	}
}

void ensureVerticalDockRegistered()
{
	if (!shouldCreateDocks() || !frontendUiInitialized || !manager)
		return;
	if (!verticalDock || !horizontalDock)
		registerFrontendDockShells();
	if (verticalDock)
		verticalDock->setOutputManager(manager.get());
	if (horizontalDock)
		horizontalDock->setOutputManager(manager.get());
}

void ensureVerticalDockEditorLoaded()
{
	if (!shouldCreateDocks())
		return;

	ensureVerticalDockRegistered();
	QElapsedTimer loadTimer;
	loadTimer.start();
	if (verticalDock && !verticalDock->hasEditor())
		verticalDock->loadEditor();
	if (horizontalDock && horizontalDock->isVisible() && !horizontalDock->hasEditor())
		horizontalDock->loadEditor();
	dsk::logInfo(QStringLiteral("Loaded DSK Vertical Layout editor in %1 ms").arg(loadTimer.elapsed()));
}

void showMainDock(void *);

QObject *pluginTimerContext()
{
	if (!timerContext)
		timerContext = new QObject();
	return timerContext;
}

void cancelVerticalEditorLoad()
{
	if (!verticalEditorLoadTimer)
		return;
	verticalEditorLoadTimer->stop();
	verticalEditorLoadTimer->deleteLater();
	verticalEditorLoadTimer = nullptr;
	dsk::logInfo("Cancelled delayed DSK Vertical Layout editor load.");
}

void scheduleVerticalEditorLoad(int delayMs)
{
	if (!frontendUiInitialized || !shouldCreateDocks() || ((verticalDock && verticalDock->hasEditor()) &&
				    (horizontalDock && horizontalDock->hasEditor())))
		return;

	cancelVerticalEditorLoad();
	auto *timer = new QTimer(pluginTimerContext());
	timer->setSingleShot(true);
	verticalEditorLoadTimer = timer;
	QObject::connect(timer, &QTimer::timeout, timer, [timer]() {
		if (verticalEditorLoadTimer == timer)
			verticalEditorLoadTimer = nullptr;
		timer->deleteLater();
		if (!shouldCreateDocks())
			return;
		if ((!verticalDock || !verticalDock->isVisible()) && (!horizontalDock || !horizontalDock->isVisible()))
			return;
		ensureVerticalDockEditorLoaded();
	});
	timer->start(std::max(0, delayMs));
}

void showMainDock(void *)
{
	ensureMainDockRegistered();

	showDockForWidget(mainDock);
}

void registerDskDocksDelayed()
{
	QTimer::singleShot(0, pluginTimerContext(), []() {
		if (!shouldCreateDocks())
			return;

		dsk::logInfo("Registering DSK dock shells for OBS restore/menu");
		if (commentViewerIntegration && commentViewerIntegration->enabled())
			commentViewerIntegration->registerDockShell();
		ensureMainDockRegistered();
		ensureVerticalDockRegistered();
		dsk::logInfo("DSK dock shells registered for OBS restore/menu");
		// Only restored/visible shells need their editors. A new hidden dock
		// keeps its lightweight host until the user opens it.
		scheduleVerticalEditorLoad(250);
	});
}

#ifdef DSK_INCLUDE_E2E_HOOKS
void scheduleVerticalUiStress()
{
	const QByteArray enabled = qgetenv("DSK_E2E_VERTICAL_UI_STRESS").trimmed().toLower();
	if (enabled.isEmpty() || enabled == "0" || enabled == "false")
		return;

	bool parsed = false;
	const int requestedIterations = qEnvironmentVariableIntValue("DSK_E2E_VERTICAL_UI_STRESS_ITERATIONS", &parsed);
	const int iterations = parsed ? qBound(1, requestedIterations, 1000) : 100;
	bool startDelayParsed = false;
	const int requestedStartDelay = qEnvironmentVariableIntValue("DSK_E2E_START_DELAY_MS", &startDelayParsed);
	const int stressDelayMs = startDelayParsed ? qBound(0, requestedStartDelay, 600000) + 500 : 500;
	dsk::logInfo(QStringLiteral("E2E vertical UI stress scheduled: %1 scene switches.").arg(iterations));
	QTimer::singleShot(stressDelayMs, pluginTimerContext(), [iterations]() {
		if (!shouldCreateDocks() || !manager) {
			dsk::logError("E2E vertical UI stress failed: frontend UI is unavailable.");
			return;
		}

		dsk::VerticalLayout testLayout = manager->layouts().verticalLayout();
		if (testLayout.items.isEmpty()) {
			const QString sourceName = qEnvironmentVariable("DSK_E2E_VERTICAL_SOURCE").trimmed();
			obs_source_t *source = sourceName.isEmpty() ? nullptr : obs_get_source_by_name(sourceName.toUtf8().constData());
			const bool hasVideo = source && (obs_source_get_output_flags(source) & OBS_SOURCE_VIDEO) != 0;
			if (source)
				obs_source_release(source);
			if (!hasVideo) {
				dsk::logError("E2E vertical UI stress failed: configured vertical source is unavailable.");
				return;
			}

			dsk::VerticalLayoutItem item;
			item.id = dsk::newTargetId();
			item.sourceName = sourceName;
			item.rect = QRectF(0, 0, testLayout.width, testLayout.height);
			item.fitMode = dsk::FitMode::Fill;
			testLayout.items.push_back(item);
			manager->layouts().setVerticalLayout(testLayout);
			if (!manager->saveVerticalLayout()) {
				dsk::logError("E2E vertical UI stress failed: test source could not be saved.");
				return;
			}
			dsk::logInfo(QStringLiteral("E2E vertical preview source prepared: %1.").arg(sourceName));
		}

		ensureVerticalDockRegistered();
		ensureVerticalDockEditorLoaded();
		if (auto *mainWindow = static_cast<QWidget *>(obs_frontend_get_main_window()))
			mainWindow->show();
		showDockForWidget(verticalDock);
		dsk::resetVerticalPreviewDiagnostics();
		if (!verticalDock->exerciseSourceVisibilityToggleForTest()) {
			dsk::logError("E2E vertical UI stress failed: source visibility toggle failed.");
			return;
		}
		dsk::logInfo("E2E vertical source visibility toggle complete.");
		if (!verticalDock->exerciseSetupVisibilityToggleForTest()) {
			dsk::logError("E2E vertical UI stress failed: setup visibility toggle failed.");
			return;
		}
		dsk::logInfo("E2E vertical setup visibility toggle complete.");

		const QString originalSceneId = manager->layouts().activeVerticalSceneId();
		const QString temporarySceneId = manager->createVerticalScene(QStringLiteral("DSK E2E UI CRUD"));
		if (temporarySceneId.isEmpty() ||
		    !manager->renameVerticalScene(temporarySceneId, QStringLiteral("DSK E2E UI CRUD Renamed")) ||
		    !manager->moveVerticalScene(temporarySceneId, -1) || !manager->removeVerticalScene(temporarySceneId) ||
		    (!originalSceneId.isEmpty() && !manager->layouts().selectVerticalScene(originalSceneId)) ||
		    !manager->saveVerticalLayout()) {
			dsk::logError("E2E vertical UI stress failed: scene CRUD operations failed.");
			return;
		}
		dsk::logInfo("E2E vertical scene CRUD complete.");

		QStringList sceneIds;
		for (const auto &scene : manager->layouts().verticalScenes())
			sceneIds.push_back(scene.id);
		while (sceneIds.size() < 2) {
			const QString id = manager->layouts().createVerticalScene(
				QStringLiteral("DSK E2E Stress %1").arg(sceneIds.size() + 1));
			if (id.isEmpty())
				break;
			sceneIds.push_back(id);
		}
		if (sceneIds.size() < 2) {
			dsk::logError("E2E vertical UI stress failed: two DSK scenes were not available.");
			return;
		}

		auto *timer = new QTimer(pluginTimerContext());
		timer->setInterval(15);
		auto completed = std::make_shared<int>(0);
		auto canvasReplacementExercised = std::make_shared<bool>(false);
		dsk::logInfo(QStringLiteral("E2E vertical UI stress started: %1 scene switches.").arg(iterations));
		QObject::connect(timer, &QTimer::timeout, timer,
				 [timer, sceneIds, iterations, completed, canvasReplacementExercised]() {
			if (!manager || shutdownPrepared || frontendExiting) {
				dsk::logError(QStringLiteral("E2E vertical UI stress aborted after %1 scene switches.")
						      .arg(*completed));
				timer->stop();
				timer->deleteLater();
				return;
			}
			if (!*canvasReplacementExercised && *completed >= iterations / 2) {
				if (!verticalDock || !verticalDock->exercisePreviewCanvasReplacementForTest()) {
					dsk::logError("E2E vertical UI stress failed: preview canvas replacement failed.");
					timer->stop();
					timer->deleteLater();
					return;
				}
				*canvasReplacementExercised = true;
				dsk::logInfo("E2E vertical preview canvas replacement complete.");
			}

			const QString &sceneId = sceneIds.at(*completed % sceneIds.size());
			if (!manager->layouts().selectVerticalScene(sceneId) || !manager->saveVerticalLayout()) {
				dsk::logError(QStringLiteral("E2E vertical UI stress failed at iteration %1.")
						      .arg(*completed + 1));
				timer->stop();
				timer->deleteLater();
				return;
			}

			++(*completed);
			if (*completed < iterations && *completed % 50 == 0) {
				dsk::logInfo(QStringLiteral("E2E vertical UI stress progress: %1/%2 scene switches.")
						     .arg(*completed)
						     .arg(iterations));
			}
			if (*completed >= iterations) {
				timer->stop();
				timer->deleteLater();
				QTimer::singleShot(250, pluginTimerContext(), [iterations]() {
					const dsk::VerticalPreviewDiagnostics diagnostics = dsk::verticalPreviewDiagnostics();
					if (diagnostics.callbackCount == 0 || diagnostics.renderedSnapshotCount == 0 ||
					    diagnostics.renderedGenerationCount < 2 || diagnostics.sceneWidth == 0 ||
					    diagnostics.sceneHeight == 0) {
						dsk::logError(
							QStringLiteral("E2E vertical UI stress failed: preview rendering was not exercised "
								       "(callbacks=%1, snapshots=%2, generations=%3, scene=%4x%5).")
								.arg(diagnostics.callbackCount)
								.arg(diagnostics.renderedSnapshotCount)
								.arg(diagnostics.renderedGenerationCount)
								.arg(diagnostics.sceneWidth)
								.arg(diagnostics.sceneHeight));
						return;
					}
					dsk::logInfo(QStringLiteral("E2E vertical preview rendered: callbacks=%1, snapshots=%2, "
							    "generations=%3.")
							 .arg(diagnostics.callbackCount)
							 .arg(diagnostics.renderedSnapshotCount)
							 .arg(diagnostics.renderedGenerationCount));
					dsk::logInfo(QStringLiteral("E2E vertical preview scene dimensions: %1x%2.")
							 .arg(diagnostics.sceneWidth)
							 .arg(diagnostics.sceneHeight));
					dsk::logInfo(QStringLiteral("E2E vertical UI stress complete: %1 scene switches.")
							 .arg(iterations));
				});
			}
		});
		timer->start();
	});
}
#endif

void removeFrontendUi()
{
	if (frontendUiRemoved)
		return;
	frontendUiRemoved = true;
	cancelVerticalEditorLoad();
	if (commentViewerIntegration)
		commentViewerIntegration->shutdown();
#ifdef DSK_INCLUDE_E2E_HOOKS
	e2eRunner.reset();
#endif
	if (verticalDock) {
		verticalDock->prepareForUnload();
		obs_frontend_remove_dock("dsk_vertical_layout");
		verticalDock = nullptr;
	}
	if (horizontalDock) {
		horizontalDock->prepareForUnload();
		obs_frontend_remove_dock("dsk_horizontal_layout");
		horizontalDock = nullptr;
	}
	if (mainDockHost) {
		obs_frontend_remove_dock("dsk_multistream");
		mainDockHost = nullptr;
		mainDock = nullptr;
	}
}

void prepareShutdown()
{
	if (shutdownPrepared)
		return;
	shutdownPrepared = true;
	cancelVerticalEditorLoad();
	if (commentViewerIntegration)
		commentViewerIntegration->shutdown();
	if (manager)
		manager->prepareForUnload();
}

void releaseObsSceneReferences()
{
	cancelVerticalEditorLoad();
	if (verticalDock)
		verticalDock->prepareForUnload();
	if (horizontalDock)
		horizontalDock->prepareForUnload();
	if (manager)
		manager->releaseObsSceneReferences();
}

void prepareVerticalCanvas()
{
	if (!manager || !shouldCreateDocks())
		return;
	QString error;
	if (!manager->prepareVerticalCanvas(&error) && !error.trimmed().isEmpty())
		dsk::logWarning(QStringLiteral("DSK Vertical canvas preparation failed: %1").arg(error));
}

bool deselectObsSceneItem(obs_scene_t *, obs_sceneitem_t *item, void *)
{
	if (obs_sceneitem_is_group(item))
		obs_sceneitem_group_enum_items(item, deselectObsSceneItem, nullptr);
	obs_sceneitem_select(item, false);
	return true;
}

void clearObsMainCanvasSelection()
{
	obs_source_t *sceneSource = obs_frontend_get_current_preview_scene();
	if (!sceneSource)
		sceneSource = obs_frontend_get_current_scene();
	if (!sceneSource)
		return;

	if (obs_scene_t *scene = obs_scene_from_source(sceneSource))
		obs_scene_enum_items(scene, deselectObsSceneItem, nullptr);
	obs_source_release(sceneSource);
}

void initializeFrontendUi()
{
	if (frontendUiInitialized)
		return;
	frontendUiInitialized = true;

	if (!manager)
		manager = std::make_unique<dsk::OutputManager>();
	manager->refreshSceneIdentities();
	prepareVerticalCanvas();
	if (!mainWindowEventFilter) {
		if (auto *mainWindow = static_cast<QWidget *>(obs_frontend_get_main_window())) {
			mainWindowEventFilter = new MainWindowEventFilter(mainWindow);
			QCoreApplication::instance()->installEventFilter(mainWindowEventFilter);
		}
	}

	if (!commentViewerIntegration)
		commentViewerIntegration = std::make_unique<dsk::CommentViewerIntegration>();
	commentViewerIntegration->initialize();
	registerDskDocksDelayed();

	dsk::logInfo("DSK docks registered without duplicate Tools menu shortcuts.");

#ifdef DSK_INCLUDE_E2E_HOOKS
	e2eRunner = std::make_unique<dsk::E2eAutoRunner>(manager.get());
	e2eRunner->schedule();
	scheduleVerticalUiStress();
#endif

	if (qEnvironmentVariableIsSet("DSK_AUTO_OPEN_SETTINGS")) {
		QTimer::singleShot(3000, pluginTimerContext(), []() { showMainDock(nullptr); });
	}

	dsk::logInfo("Frontend UI loaded");
}

void frontendEvent(enum obs_frontend_event event, void *)
{
	if (event == OBS_FRONTEND_EVENT_FINISHED_LOADING) {
		initializeFrontendUi();
		clearObsMainCanvasSelection();
	} else if (event == OBS_FRONTEND_EVENT_PROFILE_CHANGED) {
		if (manager) {
			manager->reloadForCurrentProfile();
			prepareVerticalCanvas();
		}
	} else if (event == OBS_FRONTEND_EVENT_STREAMING_STARTING) {
		if (manager)
			manager->handleObsStreamingStarting();
		if (mainDock)
			mainDock->handleObsNativeStreamingStarting();
	} else if (event == OBS_FRONTEND_EVENT_STREAMING_STARTED) {
		if (manager)
			manager->handleObsStreamingStarted();
		if (mainDock)
			mainDock->handleObsNativeStreamingStateChanged(true);
	} else if (event == OBS_FRONTEND_EVENT_STREAMING_STOPPING) {
		if (manager)
			manager->handleObsStreamingStopping();
	} else if (event == OBS_FRONTEND_EVENT_STREAMING_STOPPED) {
		if (manager)
			manager->handleObsStreamingStopped();
		if (mainDock)
			mainDock->handleObsNativeStreamingStateChanged(false);
	} else if (event == OBS_FRONTEND_EVENT_SCENE_CHANGED) {
		if (manager)
			manager->handleObsSceneChanged();
	} else if (event == OBS_FRONTEND_EVENT_SCENE_COLLECTION_CHANGING) {
		if (verticalDock)
			verticalDock->prepareForUnload();
		if (horizontalDock)
			horizontalDock->prepareForUnload();
		if (manager)
			manager->prepareForSceneCollectionChange();
	} else if (event == OBS_FRONTEND_EVENT_SCENE_COLLECTION_CHANGED) {
		if (manager) {
			manager->refreshSceneIdentities();
			manager->handleObsSceneChanged();
			prepareVerticalCanvas();
		}
		if (verticalDock)
			verticalDock->handleSceneCollectionChanged();
		if (horizontalDock)
			horizontalDock->handleSceneCollectionChanged();
		scheduleVerticalEditorLoad();
	} else if (event == OBS_FRONTEND_EVENT_SCENE_COLLECTION_CLEANUP ||
		   event == OBS_FRONTEND_EVENT_SCRIPTING_SHUTDOWN) {
		releaseObsSceneReferences();
	} else if (event == OBS_FRONTEND_EVENT_EXIT) {
		frontendExiting = true;
		prepareShutdown();
		removeFrontendUi();
	}
}

} // namespace

MODULE_EXPORT const char *obs_module_description()
{
	return "DSK Multistream";
}

bool obs_module_load()
{
	obs_frontend_add_event_callback(frontendEvent, nullptr);
	frontendCallbackRegistered = true;

	dsk::logInfo("Loaded");
	return true;
}

void obs_module_post_load()
{
	registerFrontendDockShells();
}

void obs_module_unload()
{
	dsk::logInfo("Unloading");
	if (frontendCallbackRegistered)
		obs_frontend_remove_event_callback(frontendEvent, nullptr);
	frontendCallbackRegistered = false;
	cancelVerticalEditorLoad();
	if (mainWindowEventFilter) {
		delete mainWindowEventFilter.data();
		mainWindowEventFilter = nullptr;
	}
	prepareShutdown();
	removeFrontendUi();
	commentViewerIntegration.reset();
	delete timerContext;
	timerContext = nullptr;
	if (manager)
		manager.reset();
	dsk::restoreObsLog();
}
