// This file is part of Desktop App Toolkit,
// a set of libraries for developing nice desktop applications.
//
// For license and copyright information please follow this link:
// https://github.com/desktop-app/legal/blob/master/LEGAL
//
#pragma once

#include <QtCore/QStringView>

namespace Ui::Text {

// Shows custom emoji as the usual emoji they stand for, in texts parsed later.
// Icons that the app itself puts in a text stay.
void SetPlainCustomEmoji(bool plain);
[[nodiscard]] bool PlainCustomEmoji(QStringView entityData);

} // namespace Ui::Text
