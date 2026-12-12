// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

#pragma once

/// The phone's settings file, <user folder>/config/config.ini, which the app's settings screens write. Making a Config
/// reads it into Settings::values (acnl_settings/settings.h), and makes the file when there is none yet (the
/// settings screens need one to be there).
class Config {
public:
    Config();
    ~Config();

    void Reload();
};
