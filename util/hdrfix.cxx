/*$
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 *
 * xRCU: a Read-Copy-Update (RCU) implementation based on
 * Quiescent Hazard-Based Reclamation (QHBR).
 *
 * Copyright (C) 2027 Subhadip Roy Chowdhury <mail@argmax.in>
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License as published by the
 * Free Software Foundation; either version 2.1 of the License, or (at your
 * option) any later version.
 *
 * This library is distributed in the hope that it will be useful, but WITHOUT
 * ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or
 * FITNESS FOR A PARTICULAR PURPOSE. See the GNU Lesser General Public License
 * for more details.
 *
 * You should have received a copy of the GNU Lesser General Public License
 * along with this library; if not, write to the Free Software Foundation, Inc.,
 * 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA
 */

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <unordered_map>

namespace fs = std::filesystem;

static std::unordered_map<std::string, std::string> const extensions = {
    {   ".c",    "c"},
    {   ".h",    "c"},
    {  ".cc",    "c"},
    { ".cpp",    "c"},
    { ".cxx",    "c"},
    {  ".hh",    "c"},
    { ".hpp",    "c"},
    { ".hxx",    "c"},
    {".lean", "lean"},
    {  ".mk", "make"}
};

static std::string
read_file(fs::path const& path)
{
    std::ifstream file(path, std::ios::binary);

    if (!file) {
        throw std::runtime_error("Cannot open " + path.string());
    }

    return {
        std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()
    };
}

static std::string
make_header(std::string const& license, std::string const& style)
{
    std::string const prefix = style == "c"    ? " *"
                             : style == "lean" ? "--"
                                               : "#";

    std::string const marker = style == "c"    ? "/*$"
                             : style == "lean" ? "--$"
                                               : "#$";

    std::string result = marker + '\n';

    std::size_t start = 0;

    while (start < license.size()) {
        auto end = license.find('\n', start);

        if (end == std::string::npos) {
            end = license.size();
        }

        std::string line = license.substr(start, end - start);

        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }

        result += prefix;

        if (!line.empty()) {
            result += ' ' + line;
        }

        result += '\n';
        start = end + 1;
    }

    if (style == "c") {
        result += " */\n\n";
    } else {
        result += '\n';
    }

    return result;
}

static std::string
get_style(fs::path const& path)
{
    auto const name = path.filename().string();

    if (name == "Makefile" || name == "makefile" || name == "GNUmakefile") {
        return "make";
    }

    auto it = extensions.find(path.extension().string());

    return it == extensions.end() ? "" : it->second;
}

static bool
has_header(std::string const& content, std::string const& style)
{
    std::string const marker = style == "c"    ? "/*$"
                             : style == "lean" ? "--$"
                                               : "#$";

    return content.starts_with(marker);
}

static void
process_file(fs::path const& path, std::string const& license)
{
    auto const style = get_style(path);

    if (style.empty()) {
        return;
    }

    try {
        auto const content = read_file(path);

        if (has_header(content, style)) {
            std::cout << "SKIP  " << path << '\n';
            return;
        }

        auto const header = make_header(license, style);

        std::ofstream file(path, std::ios::binary | std::ios::trunc);

        if (!file) {
            throw std::runtime_error("Cannot write file");
        }

        file << header << content;

        if (!file) {
            throw std::runtime_error("Write failed");
        }

        std::cout << "ADDED " << path << '\n';
    } catch (std::exception const& e) {
        std::cerr << "ERROR " << path << ": " << e.what() << '\n';
    }
}

int
main(int argc, char** argv)
{
    auto const script_dir = fs::canonical(fs::path(__FILE__)).parent_path();

    auto const license_path = script_dir / "license_header.txt";

    if (!fs::is_regular_file(license_path)) {
        std::cerr << "Missing license_header.txt\n";
        return 1;
    }

    auto const license = read_file(license_path);

    if (license.empty()) {
        std::cerr << "Empty license_header.txt\n";
        return 1;
    }

    fs::path const root = argc > 1 ? argv[1] : ".";

    if (!fs::is_directory(root)) {
        std::cerr << "Invalid directory: " << root << '\n';
        return 1;
    }

    for (auto const& entry : fs::recursive_directory_iterator(root)) {
        if (entry.is_regular_file()) {
            process_file(entry.path(), license);
        }
    }

    return 0;
}
