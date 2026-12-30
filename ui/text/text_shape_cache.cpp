// This file is part of Desktop App Toolkit,
// a set of libraries for developing nice desktop applications.
//
// For license and copyright information please follow this link:
// https://github.com/desktop-app/legal/blob/master/LEGAL
//
#include "ui/text/text_shape_cache.h"

#include <QtCore/QCoreApplication>
#include <QtCore/QHashFunctions>
#include <QtCore/QString>
#include <QtCore/QThread>
#include <QtGui/QFont>

#include <private/qfontengine_p.h>
#include <private/qtextengine_p.h>

#include <algorithm>
#include <cstring>
#include <memory>
#include <unordered_map>
#include <utility>

namespace Ui::Text {
namespace {

// A line of a message or of a chats list fits, a whole long paragraph, that
// is laid out once, doesn't.
constexpr auto kMaxLength = 256;

// Entries live in two generations: a full young one becomes the old one, and
// what was not used since the last time that happened is dropped.
constexpr auto kGenerationSize = 512;

// HarfBuzz looks at five code points before a run and five after it, which is
// how Arabic letters join across the edge of a link. Two units for each.
constexpr auto kContextLength = 10;

using FontEnginePtr = QExplicitlySharedDataPointer<QFontEngine>;

struct Request {
	QStringView text; // With the neighbours.
	int from = 0; // Where the run starts in the text.
	int length = 0;
	QScriptAnalysis analysis;
	QFontEngine *engine = nullptr;
};

struct Entry {
	QString text;
	int from = 0;
	int length = 0;
	QScriptAnalysis analysis;

	// Both are kept: the font has the spacing and the features, and the
	// engine is what glyph indices mean something to. Holding a reference
	// also makes sure another engine never gets the same address.
	QFont font;
	FontEnginePtr engine;

	QFixed ascent;
	QFixed descent;
	QFixed leading;
	QFixed width;
	int glyphsCount = 0;
	std::unique_ptr<char[]> glyphs;
	std::unique_ptr<unsigned short[]> clusters;
};

using Generation = std::unordered_map<size_t, Entry>;

struct Cache {
	Generation young;
	Generation old;
	int hits = 0;
	int misses = 0;
};

[[nodiscard]] Cache &Instance() {
	// Never destroyed, the engines must not outlive the application by going
	// away after it.
	static const auto result = new Cache();
	return *result;
}

[[nodiscard]] bool OnMainThread() {
	const auto application = QCoreApplication::instance();
	return application && (application->thread() == QThread::currentThread());
}

[[nodiscard]] bool SameAnalysis(QScriptAnalysis a, QScriptAnalysis b) {
	return (a.script == b.script)
		&& (a.flags == b.flags)
		&& (a.bidiLevel % 2 == b.bidiLevel % 2);
}

[[nodiscard]] size_t Hash(const Request &request) {
	return qHashMulti(
		size_t(0),
		request.text,
		request.from,
		request.length,
		int(request.analysis.script),
		int(request.analysis.flags),
		int(request.analysis.bidiLevel % 2),
		quintptr(request.engine));
}

[[nodiscard]] bool Matches(
		const Entry &entry,
		const Request &request,
		const QFont &font) {
	return (entry.engine.data() == request.engine)
		&& (entry.from == request.from)
		&& (entry.length == request.length)
		&& SameAnalysis(entry.analysis, request.analysis)
		&& (QStringView(entry.text) == request.text)
		&& (entry.font == font);
}

void CopyGlyphs(QGlyphLayout to, QGlyphLayout from, int count) {
	std::copy_n(from.offsets, count, to.offsets);
	std::copy_n(from.glyphs, count, to.glyphs);
	std::copy_n(from.advances, count, to.advances);
	std::copy_n(from.justifications, count, to.justifications);
	std::copy_n(from.attributes, count, to.attributes);
}

[[nodiscard]] bool Restore(
		QTextEngine &engine,
		QScriptItem &si,
		const Entry &entry) {
	const auto count = entry.glyphsCount;
	if (!engine.ensureSpace(std::max(count, entry.length))) {
		return false;
	}
	auto &data = *engine.layoutData;
	si.glyph_data_offset = data.used;
	si.num_glyphs = count;
	si.ascent = entry.ascent;
	si.descent = entry.descent;
	si.leading = entry.leading;
	si.width = entry.width;
	CopyGlyphs(
		engine.shapedGlyphs(&si),
		QGlyphLayout(entry.glyphs.get(), count),
		count);
	std::copy_n(entry.clusters.get(), entry.length, engine.logClusters(&si));
	data.used += count;
	return true;
}

[[nodiscard]] Entry Save(
		QTextEngine &engine,
		const QScriptItem &si,
		const Request &request) {
	const auto count = int(si.num_glyphs);
	auto result = Entry{
		// The text of the engine may be raw data of a string that goes away.
		.text = request.text.toString(),
		.from = request.from,
		.length = request.length,
		.analysis = request.analysis,
		.font = engine.fnt,
		.engine = FontEnginePtr(request.engine),
		.ascent = si.ascent,
		.descent = si.descent,
		.leading = si.leading,
		.width = si.width,
		.glyphsCount = count,
		.glyphs = std::make_unique<char[]>(count * QGlyphLayout::SpaceNeeded),
		.clusters = std::make_unique<unsigned short[]>(request.length),
	};
	CopyGlyphs(
		QGlyphLayout(result.glyphs.get(), count),
		engine.shapedGlyphs(&si),
		count);
	std::copy_n(
		engine.logClusters(&si),
		request.length,
		result.clusters.get());
	return result;
}

void Add(Cache &cache, size_t hash, Entry &&entry) {
	if (cache.young.size() >= kGenerationSize) {
		cache.old = std::exchange(cache.young, Generation());
	}
	cache.young.insert_or_assign(hash, std::move(entry));
}

[[nodiscard]] const Entry *Find(
		Cache &cache,
		size_t hash,
		const Request &request,
		const QFont &font) {
	const auto i = cache.young.find(hash);
	if (i != end(cache.young)) {
		return Matches(i->second, request, font) ? &i->second : nullptr;
	}
	const auto j = cache.old.find(hash);
	if (j == end(cache.old) || !Matches(j->second, request, font)) {
		return nullptr;
	}
	auto entry = std::move(j->second);
	cache.old.erase(j);
	Add(cache, hash, std::move(entry));
	return &cache.young.find(hash)->second;
}

} // namespace

void ShapeItem(QTextEngine &engine, int item) {
	auto &data = *engine.layoutData;
	auto &si = data.items[item];
	const auto length = engine.length(item);
	if (si.num_glyphs
		|| (si.analysis.flags >= QScriptAnalysis::TabOrObject)
		|| (length <= 0)
		|| (length > kMaxLength)
		|| !OnMainThread()) {
		engine.shape(item);
		return;
	}
	const auto size = int(data.string.size());
	const auto from = std::max(si.position - kContextLength, 0);
	const auto till = std::min(si.position + length + kContextLength, size);
	const auto request = Request{
		.text = QStringView(data.string).mid(from, till - from),
		.from = si.position - from,
		.length = length,
		.analysis = si.analysis,
		.engine = engine.fontEngine(si),
	};
	auto &cache = Instance();
	const auto hash = Hash(request);
	if (const auto entry = Find(cache, hash, request, engine.fnt)) {
		if (Restore(engine, si, *entry)) {
			++cache.hits;
			return;
		}
	}
	++cache.misses;

	const auto used = data.used;
	engine.shape(item);
	if (si.num_glyphs
		&& (si.glyph_data_offset == used)
		&& (data.used == used + si.num_glyphs)) {
		Add(cache, hash, Save(engine, si, request));
	}
}

ShapeCacheStats ShapeCacheStatsForTest() {
	const auto &cache = Instance();
	return {
		.hits = cache.hits,
		.misses = cache.misses,
		.entries = int(cache.young.size() + cache.old.size()),
	};
}

} // namespace Ui::Text
