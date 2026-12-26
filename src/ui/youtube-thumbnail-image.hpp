#pragma once

#include <QBuffer>
#include <QImageReader>

namespace dsk {

inline QImage readYouTubeThumbnailImage(const QByteArray &bytes, QByteArray *mimeType = nullptr)
{
	QBuffer buffer;
	buffer.setData(bytes);
	buffer.open(QIODevice::ReadOnly);
	QImageReader reader(&buffer);
	reader.setDecideFormatFromContent(true);
	const auto format = reader.format();
	if (format != "jpeg" && format != "png")
		return {};
	const auto size = reader.size();
	if (!size.isValid() || size.isEmpty() || qint64(size.width()) * size.height() > 32 * 1024 * 1024)
		return {};
	reader.setAutoTransform(true);
	reader.setScaledSize(size.scaled(QSize(240, 135), Qt::KeepAspectRatio));
	const auto image = reader.read();
	if (!image.isNull() && mimeType)
		*mimeType = format == "png" ? QByteArrayLiteral("image/png") : QByteArrayLiteral("image/jpeg");
	return image;
}

} // namespace dsk
