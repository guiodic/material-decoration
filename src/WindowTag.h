// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include "BuildConfig.h"

#include <KDecoration3/DecoratedWindow>
#include <KDecoration3/Decoration>
#include <QVariant>

namespace Material
{
inline QString windowTag(const KDecoration3::Decoration *decoration)
{
#if HAVE_KDEC_TAG
    if (const auto *window = decoration->window()) {
        const auto tag = window->tag();
        if (!tag.isEmpty()) return tag;
    }
    // A newer library can still be paired with a pre-V5 KWin backend.
#endif
    const auto *owner = decoration->parent();
    return owner ? owner->property("tag").toString() : QString();
}
}
