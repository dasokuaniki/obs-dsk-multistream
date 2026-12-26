#include "core/diagnostics.hpp"

#include "core/log-redaction.hpp"

#include <obs-module.h>
#include <util/base.h>

#include <cstdarg>
#include <cstdio>

namespace dsk {

namespace {

log_handler_t previousLogHandler = nullptr;

void forwardLog(int level, void *param, const char *format, ...)
{
	va_list args;
	va_start(args, format);
	previousLogHandler(level, format, args, param);
	va_end(args);
}

void redactingLogHandler(int level, const char *format, va_list args, void *param)
{
	char text[8192];
	va_list copy;
	va_copy(copy, args);
	const int length = std::vsnprintf(text, sizeof(text), format, copy);
	va_end(copy);
	if (length > 0) {
		QByteArray line(text);
		if (hideRtmpUrlParams(line)) {
			forwardLog(level, param, "%s", line.constData());
			return;
		}
	}
	previousLogHandler(level, format, args, param);
}

} // namespace

void hideRtmpUrlParamsInObsLog()
{
	if (previousLogHandler)
		return;
	// Keep the parameter of the previous handler. OBS replaces the pair without
	// a lock, so either handler must accept it if another thread logs meanwhile.
	void *param = nullptr;
	base_get_log_handler(&previousLogHandler, &param);
	base_set_log_handler(redactingLogHandler, param);
}

void restoreObsLog()
{
	log_handler_t current = nullptr;
	void *param = nullptr;
	base_get_log_handler(&current, &param);
	// A later handler may still call this one, so leave the chain alone then.
	// Keep previousLogHandler: a line may be on its way through this handler.
	if (previousLogHandler && current == redactingLogHandler)
		base_set_log_handler(previousLogHandler, param);
}

void logInfo(const QString &message)
{
	blog(LOG_INFO, "[DSK Multistream] %s", qUtf8Printable(message));
}

void logWarning(const QString &message)
{
	blog(LOG_WARNING, "[DSK Multistream] %s", qUtf8Printable(message));
}

void logError(const QString &message)
{
	blog(LOG_ERROR, "[DSK Multistream] %s", qUtf8Printable(message));
}

} // namespace dsk
