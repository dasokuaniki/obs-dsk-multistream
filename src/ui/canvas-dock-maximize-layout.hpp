#pragma once

#include <QDockWidget>
#include <QMainWindow>
#include <QPointer>

#include <algorithm>
#include <array>

namespace dsk {

constexpr int StackedCanvasPreviewGrowth = 32;

constexpr int stackedCanvasPreviewHeightReserve(int normalHeight, int workHeight)
{
	const int growthPerDock = normalHeight > 0 ? std::max(0, workHeight - normalHeight) / 2 : 0;
	return std::max(0, StackedCanvasPreviewGrowth - growthPerDock);
}

inline int extraCanvasPreviewWidth(const QSize &preview, const QSize &canvas)
{
	if (preview.isEmpty() || canvas.isEmpty())
		return 0;
	const auto widthAtFullHeight = qint64(preview.height()) * canvas.width() / canvas.height();
	return int(std::clamp<qint64>(widthAtFullHeight - preview.width(), 0, QWIDGETSIZE_MAX));
}

inline int extraCanvasPreviewHeight(const QSize &preview, const QSize &canvas)
{
	return extraCanvasPreviewWidth(preview.transposed(), canvas.transposed());
}

struct CanvasDockSize {
	QDockWidget *dock = nullptr;
	QSize extraPreviewSize{0, 0};
};

class CanvasDockMaximizeLayout {
public:
	void apply(QMainWindow &window, bool maximized, const QSize &addedSize,
		   const std::array<CanvasDockSize, 2> &canvases)
	{
		applyAxis(window, maximized, Qt::Horizontal, std::max(0, addedSize.width()) / 4, canvases, widths_);
		applyAxis(window, maximized, Qt::Vertical, std::max(0, addedSize.height()) / 2, canvases, heights_);
	}

private:
	struct SavedSize {
		QPointer<QDockWidget> dock;
		Qt::DockWidgetArea area = Qt::NoDockWidgetArea;
		int normalExtent = 0;
		bool adjusted = false;
	};
	static void applyAxis(QMainWindow &window, bool maximized, Qt::Orientation axis, int extraPerDock,
			      const std::array<CanvasDockSize, 2> &canvases, std::array<SavedSize, 2> &sizes)
	{
		QList<QDockWidget *> docks;
		QList<int> requestedSizes;
		for (size_t i = 0; i < canvases.size(); ++i) {
			const auto &canvas = canvases[i];
			auto *dock = canvas.dock;
			auto &saved = sizes[i];
			const auto area = dock && !dock->isFloating() ? window.dockWidgetArea(dock) : Qt::NoDockWidgetArea;
			if (saved.dock != dock || saved.area != area)
				saved = {dock, area};
			if (area != Qt::LeftDockWidgetArea && area != Qt::RightDockWidgetArea)
				continue;
			if (!dock->isVisible() || !window.rect().intersects(dock->geometry()))
				continue;

			const int extent = axis == Qt::Horizontal ? dock->width() : dock->height();
			if (!maximized) {
				if (saved.adjusted) {
					docks.append(dock);
					requestedSizes.append(saved.normalExtent);
					saved.adjusted = false;
				} else {
					saved.normalExtent = extent;
				}
				continue;
			}
			// Resize only when there is a known normal extent to restore.
			const int extra = axis == Qt::Horizontal ? canvas.extraPreviewSize.width() : canvas.extraPreviewSize.height();
			if (saved.adjusted || saved.normalExtent <= 0 || extraPerDock == 0 || extra <= 0 || extent <= 0)
				continue;
			saved.adjusted = true;
			docks.append(dock);
			requestedSizes.append(extent + std::min(extraPerDock, extra));
		}
		if (!docks.isEmpty())
			window.resizeDocks(docks, requestedSizes, axis);
	}

	std::array<SavedSize, 2> widths_{};
	std::array<SavedSize, 2> heights_{};
};

} // namespace dsk
