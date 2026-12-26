#pragma once

#include <QString>

namespace dsk {

// OBS themes give every QPushButton a height, maximum height and margin. Left in
// place they shift a fixed-size button down and clip its lower edge.
inline QString fixedButtonHeightStyle(int height)
{
	return QStringLiteral("margin: 0; height: %1px; min-height: %1px; max-height: %1px;").arg(height);
}

} // namespace dsk
