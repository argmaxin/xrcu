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

#include <array>
#include <bit>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <sys/stat.h>
#include <unistd.h>

namespace
{

using std::size_t;
using std::string;
using std::string_view;
using v16 = unsigned char __attribute__((vector_size(16)));

bool
is_hspace(char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\v' || c == '\f';
}

bool
is_digit(char c)
{
    return c >= '0' && c <= '9';
}

bool
is_ident(char c)
{
    return (c >= 'a' && c <= 'z')
        || (c >= 'A' && c <= 'Z')
        || c == '_'
        || is_digit(c);
}

template<char... Cs>
size_t
find_any(string_view s, size_t p)
{
    for (; p + 16 <= s.size(); p += 16) {
        v16 x;
        std::memcpy(&x, s.data() + p, 16);
        auto const hit = ((x == static_cast<unsigned char>(Cs)) | ...);
        std::uint64_t w[2];
        static_assert(sizeof hit == sizeof w);
        std::memcpy(w, &hit, 16);
        if constexpr (std::endian::native == std::endian::big) {
            w[0] = __builtin_bswap64(w[0]);
            w[1] = __builtin_bswap64(w[1]);
        }
        if (w[0]) {
            return p + std::countr_zero(w[0]) / 8;
        }
        if (w[1]) {
            return p + 8 + std::countr_zero(w[1]) / 8;
        }
    }
    while (p < s.size() && !((s[p] == Cs) || ...)) {
        ++p;
    }
    return p;
}

size_t
literal_end(string_view s, size_t i)
{
    char const quote = s[i++];
    while (i < s.size()) {
        if (s[i] == '\\' && i + 1 < s.size()) {
            i += 2;
        } else if (s[i++] == quote) {
            break;
        }
    }
    return i;
}

string
normalize(string_view raw)
{
    static constexpr std::array<string_view, 29> punct {
        "%:%:", ">>=", "<<=", "...", "##", "->", "++", "--", "<<", ">>",
        "<=", ">=", "==", "!=", "&&", "||",
        "*=", "/=", "%=", "+=", "-=", "&=", "^=", "|=", "<:", ":>", "<%", "%>",
        "%:"
    };

    string out;
    string_view prev;
    size_t const n = raw.size();
    for (size_t i = 0; i < n;) {
        char const c = raw[i];
        if (is_hspace(c) || c == '\n') {
            ++i;
            continue;
        }
        size_t const begin = i;
        if (is_digit(c) || (c == '.' && i + 1 < n && is_digit(raw[i + 1]))) {
            for (++i; i < n; ++i) {
                char const x = raw[i];
                bool const sign = (x == '+' || x == '-')
                               && string_view("eEpP").find(raw[i - 1])
                                      != string_view::npos;
                if (!(is_ident(x) || x == '.' || x == '\'' || sign)) {
                    break;
                }
            }
        } else if (is_ident(c)) {
            while (i < n && is_ident(raw[i])) {
                ++i;
            }
            string_view const word = raw.substr(begin, i - begin);
            if ((word == "L" || word == "u" || word == "U" || word == "u8")
                && i < n
                && (raw[i] == '"' || raw[i] == '\'')) {
                i = literal_end(raw, i);
            }
        } else if (c == '"' || c == '\'') {
            i = literal_end(raw, i);
        } else {
            size_t len = 1;
            for (auto const p : punct) {    // ordered longest first
                if (raw.substr(i).starts_with(p)) {
                    len = p.size();
                    break;
                }
            }
            i += len;
        }
        string_view const tok = raw.substr(begin, i - begin);
        if (!out.empty()
            && tok != "("
            && tok != ")"
            && tok != ","
            && prev != "("
            && prev != "!") {
            out += ' ';
        }
        out += tok;
        prev = tok;
    }
    return out;
}

class Annotator
{
  public:
    Annotator(string_view src, size_t limit)
        : s(src), n(src.size()), limit(limit)
    {
        size_t const nl = s.find('\n');
        eol = (nl != string_view::npos && nl > 0 && s[nl - 1] == '\r') ? "\r\n"
                                                                       : "\n";
    }

    string run()
    {
        out.reserve(n + n / 16);
        while (i < n) {
            line();
        }
        return std::move(out);
    }

  private:
    string_view const s;
    size_t const n;
    size_t const limit;
    string_view eol;
    size_t i = 0;
    string out;
    size_t first = 0;
    std::vector<string> stack;
    string note;
    string cond;
    bool capture = false;

    size_t splice(size_t p) const
    {
        if (p + 1 >= n || s[p] != '\\') {
            return 0;
        }
        if (s[p + 1] == '\n') {
            return 2;
        }
        return (p + 2 < n && s[p + 1] == '\r' && s[p + 2] == '\n') ? 3 : 0;
    }

    size_t unsplice(size_t p) const
    {
        while (size_t const k = splice(p)) {
            p += k;
        }
        return p;
    }

    bool at_comment() const
    {
        if (i >= n || s[i] != '/') {
            return false;
        }
        size_t const q = unsplice(i + 1);
        return q < n && (s[q] == '/' || s[q] == '*');
    }

    void copy(size_t to)
    {
        out.append(s, i, to - i);
        if (capture) {
            cond.append(s, i, to - i);
        }
        i = to;
    }

    void copy_splice()
    {
        size_t const k = splice(i);
        out.append(s, i, k);
        i += k;
    }

    size_t comment_end(size_t q) const
    {
        if (s[q] == '*') {
            for (
                size_t p = s.find('*', q + 1); p != string_view::npos;
                p = s.find('*', p + 1)
            ) {
                size_t const z = unsplice(p + 1);
                if (z < n && s[z] == '/') {
                    return z + 1;
                }
            }
            return n;
        }
        for (
            size_t p = s.find('\n', q); p != string_view::npos;
            p = s.find('\n', p + 1)
        ) {
            size_t const e = s[p - 1] == '\r' ? p - 1 : p;
            if (s[e - 1] != '\\') {
                return e;
            }
        }
        return n;
    }

    bool comment()
    {
        size_t const q = unsplice(i + 1);
        size_t const amp = unsplice(q + 1);
        size_t const end = comment_end(q);
        if (capture) {
            cond += ' ';
        }

        if (amp >= n || s[amp] != '&') {
            if (s[q] == '/'
                || s.substr(i, end - i).find('\n') != string_view::npos) {
                place_note(true);
            }
            out.append(s, i, end - i);
            i = end;
            return false;
        }

        size_t const last_nl = out.rfind('\n');
        size_t const bol = last_nl == string::npos ? 0 : last_nl + 1;
        bool const blank_before =
            out.find_first_not_of(" \t\r\v\f", bol) == string::npos;
        i = end;
        size_t p = end;
        while (p < n && is_hspace(s[p])) {
            ++p;
        }

        if (p >= n || s[p] == '\n') {
            if (blank_before && bol == first) {
                out.resize(bol);
                i = p < n ? p + 1 : n;
                return true;
            }
            trim();
            if (end < n && s[end] != '\n') {
                i = p - (s[p - 1] == '\r');
            }
        } else if (blank_before || (!out.empty() && is_hspace(out.back()))) {
            i = p;
        } else if (p == end) {
            out += ' ';
        }
        return false;
    }

    bool blanks()
    {
        for (;;) {
            if (i < n && is_hspace(s[i])) {
                copy(i + 1);
            } else if (splice(i)) {
                copy_splice();
            } else if (at_comment()) {
                if (comment()) {
                    return true;
                }
            } else {
                return false;
            }
        }
    }

    string identifier()
    {
        string word;
        for (i = unsplice(i); i < n && is_ident(s[i]); i = unsplice(i + 1)) {
            word += s[i];
        }
        return word;
    }

    void trim()
    {
        while (!out.empty() && (out.back() == ' ' || out.back() == '\t')) {
            out.pop_back();
        }
    }

    void place_note(bool before_comment)
    {
        if (note.empty()) {
            return;
        }
        size_t const last_nl = out.rfind('\n');
        size_t const column =
            out.size() - (last_nl == string::npos ? 0 : last_nl + 1);
        bool const space = !out.empty() && !is_hspace(out.back());
        if (column + space + note.size() + 6 <= limit) {
            if (space) {
                out += ' ';
            }
        } else if (before_comment) {
            return;
        } else {
            trim();
            size_t end = first;
            while (end < out.size() && (out[end] == ' ' || out[end] == '\t')) {
                ++end;
            }
            string const indent = out.substr(first, end - first);
            out += eol;
            out += indent;
        }
        out += "/*& ";
        out += note;
        out += " */";
        if (before_comment) {
            out += ' ';
        }
        note.clear();
    }

    void literal()
    {
        char const quote = s[i];
        size_t j = i;
        if (quote == '"') {
            while (j > 0 && is_ident(s[j - 1])) {
                --j;
            }
            string_view const pre = s.substr(j, i - j);
            if (pre == "R"
                || pre == "LR"
                || pre == "uR"
                || pre == "UR"
                || pre == "u8R") {
                size_t const open = s.find('(', i);
                if (open != string_view::npos && open - i <= 17) {
                    string close(")");
                    close += s.substr(i + 1, open - i - 1);
                    close += '"';
                    size_t const e = s.find(close, open + 1);
                    copy(e == string_view::npos ? n : e + close.size());
                    return;
                }
            }
        } else {
            while (
                j > 0
                && (is_ident(s[j - 1]) || s[j - 1] == '.' || s[j - 1] == '\'')
            ) {
                --j;
            }
            if (j < i
                && (is_digit(s[j]) || s[j] == '.')
                && i + 1 < n
                && is_ident(s[i + 1])) {
                copy(i + 1);
                return;
            }
        }
        copy(i + 1);
        while (i < n) {
            copy(
                quote == '"' ? find_any<'"', '\\', '\n'>(s, i)
                             : find_any<'\'', '\\', '\n'>(s, i)
            );
            if (i >= n || s[i] == '\n') {
                return;
            }
            if (s[i] == quote) {
                copy(i + 1);
                return;
            }
            if (splice(i)) {
                copy_splice();
                continue;
            }
            copy(i + 1);
            while (splice(i)) {
                copy_splice();
            }
            if (i < n) {
                copy(i + 1);
            }
        }
    }

    void code()
    {
        while (i < n) {
            copy(find_any<'/', '"', '\'', '\\', '\n'>(s, i));
            if (i >= n || s[i] == '\n') {
                return;
            }
            if (s[i] == '"' || s[i] == '\'') {
                literal();
            } else if (splice(i)) {
                copy_splice();
            } else if (at_comment()) {
                comment();
                if (i == n) {
                    return;
                }
            } else {
                copy(i + 1);
            }
        }
    }

    void line()
    {
        first = out.size();
        if (blanks()) {
            return;
        }

        string kw;
        bool opens = false;
        if (i < n && s[i] == '#') {
            copy(i + 1);
            blanks();
            size_t const begin = i;
            kw = identifier();
            if (kw == "ifdef" || kw == "ifndef") {
                out += "if";
                blanks();
                if (!is_hspace(out.back())) {
                    out += ' ';
                }
                string test = kw == "ifndef" ? "!defined(" : "defined(";
                test += identifier();
                test += ')';
                out += test;
                stack.push_back(std::move(test));
            } else {
                out.append(s, begin, i - begin);
                opens = kw == "if";
                if (!stack.empty() && (kw == "elif" || kw == "endif")) {
                    note = stack.back();
                    if (kw == "endif") {
                        stack.pop_back();
                    }
                }
                capture = opens || kw == "elif";
            }
        }

        code();

        if (capture) {
            capture = false;
            if (opens) {
                stack.push_back(normalize(cond));
            } else if (!stack.empty()) {
                stack.back() = normalize(cond);
            }
            cond.clear();
        }
        if (!note.empty()) {
            bool const cr = !out.empty() && out.back() == '\r';
            if (cr) {
                out.pop_back();
            }
            place_note(false);
            if (cr) {
                out += '\r';
            }
        }
        if (i < n) {
            out += '\n';
            ++i;
        }
    }
};

std::optional<string>
read_input(string const& path)
{
    FILE* f = path == "-" ? stdin : std::fopen(path.c_str(), "rb");
    if (!f) {
        std::perror(path.c_str());
        return std::nullopt;
    }
    string data;
    std::array<char, 65536> buf;
    while (size_t const got = std::fread(buf.data(), 1, buf.size(), f)) {
        data.append(buf.data(), got);
    }
    bool const failed = std::ferror(f);
    if (failed) {
        std::perror(path.c_str());
    }
    if (f != stdin) {
        std::fclose(f);
    }
    if (failed) {
        return std::nullopt;
    }
    return data;
}

bool
write_all(FILE* f, string_view data)
{
    return std::fwrite(data.data(), 1, data.size(), f) == data.size()
        && std::fflush(f) == 0;
}

bool
replace_file(string const& path, string_view data)
{
    string tmp = path + ".tmpXXXXXX";
    int const fd = ::mkstemp(tmp.data());
    if (fd < 0) {
        std::perror("mkstemp");
        return false;
    }
    struct stat st {};
    bool ok =
        ::stat(path.c_str(), &st) == 0 && ::fchmod(fd, st.st_mode & 07777) == 0;
    FILE* f = ok ? ::fdopen(fd, "wb") : nullptr;
    ok = f && write_all(f, data) && ::fsync(fd) == 0;
    if (f) {
        ok = std::fclose(f) == 0 && ok;
    } else {
        ::close(fd);
    }
    ok = ok && std::rename(tmp.c_str(), path.c_str()) == 0;
    if (!ok) {
        std::perror(path.c_str());
        ::unlink(tmp.c_str());
    }
    return ok;
}

}    // namespace

int
main(int argc, char** argv)
{
    bool in_place = false;
    size_t limit = 80;
    std::optional<string> path;

    auto const fail = [](char const* msg) {
        std::fprintf(stderr, "%s\n", msg);
        return 2;
    };

    for (int a = 1; a < argc; ++a) {
        string_view const arg = argv[a];
        if (arg == "-i" || arg == "--in-place") {
            in_place = true;
        } else if (arg == "--col-limit") {
            if (++a == argc) {
                return fail("missing --col-limit value");
            }
            string_view const v = argv[a];
            auto const [end, ec] =
                std::from_chars(v.data(), v.data() + v.size(), limit);
            if (ec != std::errc {}
                || end != v.data() + v.size()
                || limit == 0) {
                return fail("invalid column limit");
            }
        } else if (arg.starts_with('-') && arg != "-") {
            return fail("unknown option");
        } else if (path) {
            return fail("only one input file is accepted");
        } else {
            path = string(arg);
        }
    }
    if (!path) {
        return fail("usage: ppannotate [-i] [--col-limit N] FILE");
    }
    if (in_place && *path == "-") {
        return fail("cannot use --in-place with standard input");
    }

    auto const src = read_input(*path);
    if (!src) {
        return 1;
    }
    string const result = Annotator(*src, limit).run();

    if (in_place) {
        return result == *src || replace_file(*path, result) ? 0 : 1;
    }
    if (!write_all(stdout, result)) {
        std::perror("stdout");
        return 1;
    }
    return 0;
}
