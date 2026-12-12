// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

// The settings and their file (settings.h).

#include <charconv>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <locale>
#include <memory>
#include <sstream>
#include <system_error>
#include "acnl_settings/settings.h"

namespace Settings {

namespace {

// (Made on first use: entries are made while other files' globals are being set up.)
std::vector<Entry*>& EntryList() {
    static std::vector<Entry*> list;
    return list;
}

std::vector<Table*>& TableList() {
    static std::vector<Table*> list;
    return list;
}

std::string_view Trim(std::string_view s) {
    const auto blank = [](char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; };
    while (!s.empty() && blank(s.front())) {
        s.remove_prefix(1);
    }
    while (!s.empty() && blank(s.back())) {
        s.remove_suffix(1);
    }
    return s;
}

bool SameWord(std::string_view text, std::string_view word) {
    if (text.size() != word.size()) {
        return false;
    }
    for (std::size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        if ((c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c) != word[i]) {
            return false;
        }
    }
    return true;
}

// A path as the rest of the program has them: UTF-8
std::filesystem::path FilePath(const std::string& utf8) {
    return std::filesystem::path(std::u8string(utf8.begin(), utf8.end()));
}

// A value is one line: a line break in it would start a new one
std::string OneLine(std::string text) {
    for (char& c : text) {
        if (c == '\n' || c == '\r') {
            c = ' ';
        }
    }
    return text;
}

} // Anonymous namespace

Entry::Entry(std::string_view section_, std::string_view key_) : section{section_}, key{key_} {
    EntryList().push_back(this);
}

Entry::~Entry() {
    std::erase(EntryList(), this);
}

Table::Table(std::string_view section_) : section{section_} {
    TableList().push_back(this);
}

Table::~Table() {
    std::erase(TableList(), this);
}

const std::vector<Entry*>& Entries() {
    return EntryList();
}

std::string ToText(bool value) {
    return value ? "true" : "false";
}

std::string ToText(long long value) {
    return std::to_string(value);
}

std::string ToText(unsigned long long value) {
    return std::to_string(value);
}

std::string ToText(double value) {
    char buffer[64];
    const auto [end, error] = std::to_chars(buffer, buffer + sizeof(buffer), value); // (the shortest that reads back)
    return error == std::errc{} ? std::string(buffer, end) : std::string{"0"};
}

std::string ToText(float value) {
    char buffer[64];
    const auto [end, error] = std::to_chars(buffer, buffer + sizeof(buffer), value);
    return error == std::errc{} ? std::string(buffer, end) : std::string{"0"};
}

bool FromText(std::string_view text, bool& value) {
    text = Trim(text);
    if (SameWord(text, "true") || SameWord(text, "yes") || SameWord(text, "on") || text == "1") {
        value = true;
        return true;
    }
    if (SameWord(text, "false") || SameWord(text, "no") || SameWord(text, "off") || text == "0") {
        value = false;
        return true;
    }
    return false;
}

bool FromText(std::string_view text, double& value) {
    text = Trim(text);
    if (text.empty()) {
        return false;
    }
    // (not strtod: that reads by the program's locale, where the decimal sign can be a comma)
    std::istringstream stream{std::string{text}};
    stream.imbue(std::locale::classic());
    double v = 0;
    stream >> v;
    if (stream.fail() || !std::isfinite(v)) {
        return false;
    }
    stream >> std::ws;
    if (!stream.eof()) {
        return false;
    }
    value = v;
    return true;
}

bool FromText(std::string_view text, long long& value) {
    text = Trim(text);
    if (!text.empty() && text.front() == '+') {
        text.remove_prefix(1);
    }
    long long v = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), v);
    if (error == std::errc{} && end == text.data() + text.size() && !text.empty()) {
        value = v;
        return true;
    }
    // a whole number written as a decimal one ("2.0"), or true / false where a number is kept now
    if (double d = 0; FromText(text, d) && std::fabs(d) < 9.0e18) {
        value = static_cast<long long>(d);
        return true;
    }
    if (bool b = false; FromText(text, b)) {
        value = b ? 1 : 0;
        return true;
    }
    return false;
}

bool FromText(std::string_view text, unsigned long long& value) {
    text = Trim(text);
    if (!text.empty() && text.front() == '+') {
        text.remove_prefix(1);
    }
    unsigned long long v = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), v);
    if (error == std::errc{} && end == text.data() + text.size() && !text.empty()) {
        value = v;
        return true;
    }
    if (long long s = 0; FromText(text, s) && s >= 0) {
        value = static_cast<unsigned long long>(s);
        return true;
    }
    return false;
}

void Reset() {
    for (Entry* entry : EntryList()) {
        entry->Reset();
    }
}

bool Load(const std::string& path) {
    std::ifstream file{FilePath(path), std::ios::binary};
    if (!file) {
        return false;
    }

    Table* table = nullptr; // the section being read is somebody's own list
    std::string line;
    bool first = true;
    while (std::getline(file, line)) {
        if (first) {
            first = false;
            if (line.rfind("\xEF\xBB\xBF", 0) == 0) { // (a byte order mark an editor may have put there)
                line.erase(0, 3);
            }
        }
        const std::string_view text = Trim(line);
        if (text.empty() || text.front() == '#' || text.front() == ';') {
            continue;
        }
        if (text.front() == '[') {
            const auto close = text.find(']');
            const std::string_view section =
                Trim(text.substr(1, close == std::string_view::npos ? close : close - 1));
            table = nullptr;
            for (Table* t : TableList()) {
                if (t->Section() == section) {
                    table = t;
                }
            }
            continue;
        }
        const auto equals = text.find('=');
        if (equals == std::string_view::npos) {
            continue;
        }
        const std::string_view key = Trim(text.substr(0, equals));
        const std::string_view value = Trim(text.substr(equals + 1));
        if (key.empty()) {
            continue;
        }
        if (table) {
            table->ParseLine(key, value);
            continue;
        }
        if (value.empty()) {
            continue; // (nothing given: the setting keeps its default)
        }
        for (Entry* entry : EntryList()) {
            if (entry->Key() == key) {
                entry->Parse(value);
                break;
            }
        }
    }
    return true;
}

bool Save(const std::string& path) {
    // The sections, in the order their first entry was made
    std::vector<std::string> sections;
    const auto add_section = [&sections](const std::string& name) {
        if (std::find(sections.begin(), sections.end(), name) == sections.end()) {
            sections.push_back(name);
        }
    };
    for (const Entry* entry : EntryList()) {
        add_section(entry->Section());
    }
    for (const Table* table : TableList()) {
        add_section(table->Section());
    }

    std::string out = "# Animal Crossing: New Leaf recomp - settings\n"
                      "# Written by the program whenever a setting changes. Lines are \"key = value\";\n"
                      "# a missing or empty one means the default.\n";
    for (const std::string& section : sections) {
        out += "\n[" + section + "]\n";
        for (const Entry* entry : EntryList()) {
            if (entry->Section() == section) {
                out += entry->Key() + " = " + OneLine(entry->Text()) + "\n";
            }
        }
        for (const Table* table : TableList()) {
            if (table->Section() == section) {
                for (const auto& [key, text] : table->Lines()) {
                    out += OneLine(key) + " = " + OneLine(text) + "\n";
                }
            }
        }
    }

    // Written beside the file first, so a crash or a full disk in the middle leaves the old file whole
    const std::filesystem::path target = FilePath(path);
    std::filesystem::path partial = target;
    partial += ".new";
    std::error_code error;
    std::filesystem::create_directories(target.parent_path(), error);
    {
        std::ofstream file{partial, std::ios::binary | std::ios::trunc};
        if (!file) {
            return false;
        }
        file.write(out.data(), static_cast<std::streamsize>(out.size()));
        file.flush();
        if (!file) {
            return false;
        }
    }
    std::filesystem::rename(partial, target, error);
    if (error) {
        std::filesystem::remove(partial, error);
        return false;
    }
    return true;
}

Values::Values() {
    const auto line = [this](auto* entry) { bound.emplace_back(entry); };

    for (int i = 0; i < NativeButton::NumButtons; ++i) {
        line(new Bound<std::string>("Controls", NativeButton::mapping[i], current_input_profile.buttons[i]));
    }
    for (int i = 0; i < NativeAnalog::NumAnalogs; ++i) {
        line(new Bound<std::string>("Controls", NativeAnalog::mapping[i], current_input_profile.analogs[i]));
    }
    line(new Bound<std::string>("Controls", "motion_device", current_input_profile.motion_device));
    line(new Bound<std::string>("Controls", "touch_device", current_input_profile.touch_device));
    line(new Bound<bool>("Controls", "use_touchpad", current_input_profile.use_touchpad));
    line(new Bound<std::string>("Controls", "controller_touch_device",
                                current_input_profile.controller_touch_device));

    using namespace Service::CAM;
    static constexpr std::pair<int, const char*> cameras[] = {
        {OuterRightCamera, "camera_outer_right"}, {InnerCamera, "camera_inner"}, {OuterLeftCamera, "camera_outer_left"}};
    for (const auto& [index, name] : cameras) {
        line(new Bound<std::string>("Camera", std::string{name} + "_name", camera_name[index]));
        line(new Bound<std::string>("Camera", std::string{name} + "_config", camera_config[index]));
        line(new Bound<int>("Camera", std::string{name} + "_flip", camera_flip[index]));
    }
#ifndef ANDROID
    camera_name.fill("blank"); // (the phone's front end names its own cameras)
#endif
}

Values values;
bool is_temporary_frame_limit = false;
double temporary_frame_limit = 0;

float Volume() {
    if (values.audio_muted) {
        return 0.0f;
    }
    return values.volume.GetValue();
}

} // namespace Settings
