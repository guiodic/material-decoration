// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <KSharedConfig>
#include <kconfig_version.h>

namespace MaterialTest
{
inline bool syncConfig(const KSharedConfig::Ptr &config)
{
#if KCONFIG_VERSION >= QT_VERSION_CHECK(6, 33, 0)
    return config->syncNow();
#else
    return config->sync();
#endif
}
} // namespace MaterialTest
