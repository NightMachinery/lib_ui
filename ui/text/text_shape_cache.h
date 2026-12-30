// This file is part of Desktop App Toolkit,
// a set of libraries for developing nice desktop applications.
//
// For license and copyright information please follow this link:
// https://github.com/desktop-app/legal/blob/master/LEGAL
//
#pragma once

class QTextEngine;

namespace Ui::Text {

// Does what engine.shape(item) does, but copies the glyphs of a run that was
// shaped before with the same characters, neighbours and font.
//
// WHY: a line is shaped again for every paint, and an elided one several
// times in each. An animated emoji repaints its line for every frame, and in
// a chats list shaping took most of the time of doing that.
void ShapeItem(QTextEngine &engine, int item);

struct ShapeCacheStats {
	int hits = 0;
	int misses = 0;
	int entries = 0;
};
[[nodiscard]] ShapeCacheStats ShapeCacheStatsForTest();

} // namespace Ui::Text
