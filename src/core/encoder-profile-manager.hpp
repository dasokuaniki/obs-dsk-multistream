#pragma once

#include "core/output-target.hpp"

#include <QString>

namespace dsk {

struct EncoderProfile {
	EncoderGroup group = EncoderGroup::DskHorizontal;
	int width = 1920;
	int height = 1080;
	int fpsNumerator = 60;
	int fpsDenominator = 1;
	int videoBitrateKbps = 6000;
	int audioBitrateKbps = 160;
	int keyframeSeconds = 2;
	QString videoEncoderId;
	QString audioEncoderId;
};

inline bool wantsObsProgramEncoder(const OutputTarget &target)
{
	return target.useSharedEncoder && target.encoderGroup == EncoderGroup::DskHorizontal &&
	       target.sceneMode == TargetSceneMode::FollowObs;
}

struct ObsStreamVideo {
	QString codec;
	QString encoderId;
	QString rateControl;
	int width;
	int height;
	qint64 bitrate;
	qint64 keyframeSeconds;
};

inline bool compatibleObsStreamVideo(const OutputTarget &target, const EncoderProfile &profile,
				     const ObsStreamVideo &video)
{
	return wantsObsProgramEncoder(target) && profile.group == EncoderGroup::DskHorizontal &&
	       video.codec.compare(QStringLiteral("h264"), Qt::CaseInsensitive) == 0 &&
	       video.rateControl.compare(QStringLiteral("CBR"), Qt::CaseInsensitive) == 0 &&
	       video.width == profile.width && video.height == profile.height && video.width > video.height &&
	       video.bitrate == profile.videoBitrateKbps && video.keyframeSeconds == profile.keyframeSeconds &&
	       (target.videoEncoderId.trimmed().isEmpty() || target.videoEncoderId.trimmed() == video.encoderId);
}

class EncoderProfileManager {
public:
	EncoderProfile profileFor(EncoderGroup group) const;
	void setProfile(const EncoderProfile &profile);

private:
	EncoderProfile horizontal_{EncoderGroup::DskHorizontal, 1920, 1080, 60, 1, 6000, 160, 2, {}, {}};
	EncoderProfile vertical_{EncoderGroup::DskVertical, 1080, 1920, 60, 1, 6000, 160, 2, {}, {}};
	EncoderProfile horizontalCanvas_{EncoderGroup::DskHorizontalCanvas, 1920, 1080, 60, 1, 6000, 160, 2, {}, {}};
};

} // namespace dsk
