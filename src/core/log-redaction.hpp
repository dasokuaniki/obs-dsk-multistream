#pragma once

#include <QByteArray>

namespace dsk {

// OBS logs the full RTMP URL while connecting. Some services issue a URL whose
// `?...` part is a secret, so hide that part up to the next whitespace.
inline bool hideRtmpUrlParams(QByteArray &text)
{
	const auto space = [](char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; };
	bool changed = false;
	for (qsizetype start = 0; start < text.size();) {
		qsizetype end = start;
		while (end < text.size() && !space(text[end]))
			++end;
		const QByteArray word = text.mid(start, end - start).toLower();
		qsizetype url = word.indexOf("rtmp://");
		if (url < 0)
			url = word.indexOf("rtmps://");
		const qsizetype query = url < 0 ? -1 : word.indexOf('?', url);
		if (query >= 0) {
			static const QByteArray hidden("?<hidden>");
			text.replace(start + query, end - start - query, hidden);
			end = start + query + hidden.size();
			changed = true;
		}
		start = end + 1;
	}
	return changed;
}

} // namespace dsk
