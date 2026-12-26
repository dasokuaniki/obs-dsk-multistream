#include "core/vertical-scene-builder.hpp"
#include "core/vertical-layout-geometry.hpp"

#include <graphics/matrix4.h>
#include <graphics/vec2.h>
#include <graphics/vec3.h>
#include <obs.h>

#include <QPolygonF>
#include <QSet>
#include <QVector>

#include <utility>

namespace dsk {
namespace {

bool collectVideoBounds(obs_scene_t *, obs_sceneitem_t *item, void *data)
{
	obs_source_t *source = obs_sceneitem_get_source(item);
	if (!obs_sceneitem_visible(item) || !(obs_source_get_output_flags(source) & OBS_SOURCE_VIDEO))
		return true;

	matrix4 transform{};
	obs_sceneitem_get_box_transform(item, &transform);
	QPolygonF corners;
	for (const QPointF &corner : {QPointF(0, 0), QPointF(1, 0), QPointF(0, 1), QPointF(1, 1)}) {
		vec3 point;
		vec3_set(&point, float(corner.x()), float(corner.y()), 0.0f);
		vec3_transform(&point, &point, &transform);
		corners.append(QPointF(point.x, point.y));
	}
	const QRectF bounds = corners.boundingRect();
	if (bounds.isValid()) {
		auto &content = *static_cast<QRectF *>(data);
		content = content.united(bounds);
	}
	return true;
}

QRectF effectiveCrop(obs_source_t *source, const VerticalLayout &layout, const VerticalLayoutItem &item)
{
	if (layout.width < layout.height && item.fitMode == FitMode::Fill && item.rect.width() < item.rect.height() &&
	    item.crop == QRectF())
		return portraitSceneFillCrop(source).value_or(item.crop);
	return item.crop;
}

void applyItemTransform(obs_sceneitem_t *item, const VerticalLayoutItem &layoutItem, const QRectF &cropRect)
{
	vec2 pos;
	pos.x = float(layoutItem.rect.x());
	pos.y = float(layoutItem.rect.y());
	obs_sceneitem_set_pos(item, &pos);

	vec2 bounds;
	bounds.x = float(layoutItem.rect.width());
	bounds.y = float(layoutItem.rect.height());
	obs_sceneitem_set_bounds(item, &bounds);
	obs_sceneitem_set_bounds_alignment(item, OBS_ALIGN_CENTER);
	obs_sceneitem_set_bounds_crop(item, true);

	if (layoutItem.fitMode == FitMode::Fit)
		obs_sceneitem_set_bounds_type(item, OBS_BOUNDS_SCALE_INNER);
	else if (layoutItem.fitMode == FitMode::Fill)
		obs_sceneitem_set_bounds_type(item, OBS_BOUNDS_SCALE_OUTER);
	else
		obs_sceneitem_set_bounds_type(item, OBS_BOUNDS_STRETCH);
	vec2 scale = {layoutItem.flipHorizontal ? -1.0f : 1.0f, layoutItem.flipVertical ? -1.0f : 1.0f};
	obs_sceneitem_set_scale(item, &scale);

	obs_sceneitem_crop crop;
	crop.left = int(cropRect.x());
	crop.top = int(cropRect.y());
	crop.right = int(cropRect.width());
	crop.bottom = int(cropRect.height());
	obs_sceneitem_set_crop(item, &crop);
}

struct TransformUpdateData {
	const VerticalLayout *layout = nullptr;
	const QHash<QString, obs_sceneitem_t *> *itemsById = nullptr;
	const QHash<QString, QRectF> *cropsById = nullptr;
	bool valid = false;
};

void updateTransformsAtomically(void *param, obs_scene_t *scene)
{
	auto *data = static_cast<TransformUpdateData *>(param);
	if (!data || !data->layout || !data->itemsById || !data->cropsById)
		return;

	QSet<obs_sceneitem_t *> liveItems;
	obs_scene_enum_items(
		scene,
		[](obs_scene_t *, obs_sceneitem_t *item, void *itemsParam) {
			static_cast<QSet<obs_sceneitem_t *> *>(itemsParam)->insert(item);
			return true;
		},
		&liveItems);

	for (auto crop = data->cropsById->cbegin(); crop != data->cropsById->cend(); ++crop) {
		obs_sceneitem_t *item = data->itemsById->value(crop.key(), nullptr);
		if (!item || !liveItems.contains(item))
			return;
	}

	if (data->cropsById->size() != data->itemsById->size() || liveItems.size() != data->cropsById->size())
		return;

	for (const auto &layoutItem : data->layout->items) {
		obs_sceneitem_t *item = data->itemsById->value(layoutItem.id, nullptr);
		if (item)
			applyItemTransform(item, layoutItem, data->cropsById->value(layoutItem.id));
	}
	data->valid = true;
}

} // namespace

std::optional<QRectF> portraitSceneFillCrop(obs_source_t *source)
{
	if (!source || obs_source_filter_count(source) != 0)
		return std::nullopt;
	obs_scene_t *scene = obs_scene_from_source(source);
	if (!scene)
		return std::nullopt;
	const QSizeF sourceSize(obs_source_get_width(source), obs_source_get_height(source));
	if (sourceSize.width() <= sourceSize.height())
		return std::nullopt;

	// The original scene keeps its OBS canvas. Crop the padding on the nested item only.
	QRectF content;
	obs_scene_enum_items(scene, collectVideoBounds, &content);
	return portraitScenePaddingCrop(sourceSize, content);
}

VerticalSceneBuilder::VerticalSceneBuilder(QString sceneName)
	: sceneName_(sceneName.trimmed().isEmpty() ? QStringLiteral("DSK Vertical Program") : std::move(sceneName))
{
}

VerticalSceneBuilder::~VerticalSceneBuilder()
{
	release();
}

obs_source_t *VerticalSceneBuilder::rebuild(const VerticalLayout &layout, obs_canvas_t *canvas, QString *errorMessage)
{
	if (scene_ && canvas) {
		obs_source_t *sceneSource = source();
		obs_canvas_t *sceneCanvas = sceneSource ? obs_source_get_canvas(sceneSource) : nullptr;
		const bool matchesCanvas = sceneCanvas == canvas;
		if (sceneCanvas)
			obs_canvas_release(sceneCanvas);
		if (!matchesCanvas)
			release();
	}

	if (!scene_) {
		const QByteArray sceneName = sceneName_.toUtf8();
		if (canvas) {
			// A non-ephemeral canvas may have been saved by OBS before a crash.
			// Adopt the restored scene to keep one stable program scene instead of
			// creating a deduplicated copy on every recovery.
			scene_ = obs_canvas_get_scene_by_name(canvas, sceneName.constData());
			if (!scene_)
				scene_ = obs_canvas_scene_create(canvas, sceneName.constData());
			sceneUsesCanvas_ = scene_ != nullptr;
		} else {
#ifdef DSK_ENABLE_OBS_CANVAS_API
			if (errorMessage)
				*errorMessage = "A canvas is required to create a vertical scene.";
			return nullptr;
#else
			scene_ = obs_scene_create_private(sceneName.constData());
			sceneUsesCanvas_ = false;
#endif
		}
		if (!scene_) {
			if (errorMessage)
				*errorMessage = "Failed to create private vertical scene.";
			return nullptr;
		}
	}

	clear();

	// OBS source lists place the front-most item first. Scene rendering draws
	// later-added items on top, so build from the back of the DSK list.
	for (auto it = layout.items.crbegin(); it != layout.items.crend(); ++it) {
		const auto &layoutItem = *it;
		if (!layoutItem.visible || layoutItem.sourceName.isEmpty())
			continue;

		obs_source_t *source = obs_get_source_by_name(layoutItem.sourceName.toUtf8().constData());
		if (!source)
			continue;

		obs_sceneitem_t *item = obs_scene_add(scene_, source);
		if (!item) {
			obs_source_release(source);
			continue;
		}

		applyItemTransform(item, layoutItem, effectiveCrop(source, layout, layoutItem));
		obs_sceneitem_addref(item);
		if (obs_sceneitem_t *previous = sceneItems_.take(layoutItem.id))
			obs_sceneitem_release(previous);
		sceneItems_.insert(layoutItem.id, item);
		obs_source_release(source);
	}

	return source();
}

bool VerticalSceneBuilder::updateItemTransforms(const VerticalLayout &layout)
{
	if (!scene_)
		return false;

	QHash<QString, QRectF> cropsById;
	for (const auto &layoutItem : layout.items) {
		if (!layoutItem.visible || layoutItem.sourceName.isEmpty())
			continue;
		obs_source_t *source = obs_get_source_by_name(layoutItem.sourceName.toUtf8().constData());
		if (!source)
			continue;
		cropsById.insert(layoutItem.id, effectiveCrop(source, layout, layoutItem));
		obs_source_release(source);
	}

	TransformUpdateData data{&layout, &sceneItems_, &cropsById, false};
	obs_scene_atomic_update(scene_, updateTransformsAtomically, &data);
	return data.valid;
}

obs_source_t *VerticalSceneBuilder::source() const
{
	return scene_ ? obs_scene_get_source(scene_) : nullptr;
}

void VerticalSceneBuilder::clear()
{
	for (obs_sceneitem_t *item : std::as_const(sceneItems_))
		obs_sceneitem_release(item);
	sceneItems_.clear();
	if (!scene_)
		return;

	QVector<obs_sceneitem_t *> items;
	obs_scene_enum_items(
		scene_,
		[](obs_scene_t *, obs_sceneitem_t *item, void *param) {
			auto *items = static_cast<QVector<obs_sceneitem_t *> *>(param);
			obs_sceneitem_addref(item);
			items->push_back(item);
			return true;
		},
		&items);

	for (auto *item : items) {
		obs_sceneitem_remove(item);
		obs_sceneitem_release(item);
	}
}

void VerticalSceneBuilder::release(bool removeFromCanvas)
{
	clear();
	if (scene_) {
		if (sceneUsesCanvas_ && removeFromCanvas)
			obs_canvas_scene_remove(scene_);
		obs_scene_release(scene_);
		scene_ = nullptr;
		sceneUsesCanvas_ = false;
	}
}

} // namespace dsk
