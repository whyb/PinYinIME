// shared/whyb_tsv.h - Reusable two-column Whyb TSV parser
#pragma once

#include <cstddef>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace whyb_tsv {

struct Row {
    std::size_t line_number = 0;
    std::string first;
    std::string second;
};

namespace detail {

inline bool IsAsciiWhitespace(unsigned char ch) noexcept {
    return ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n' ||
           ch == '\v' || ch == '\f';
}

inline std::vector<std::string> SplitTabs(std::string_view line) {
    std::vector<std::string> fields;
    std::size_t start = 0;
    for (;;) {
        const std::size_t tab = line.find('\t', start);
        if (tab == std::string_view::npos) {
            fields.emplace_back(line.substr(start));
            return fields;
        }
        fields.emplace_back(line.substr(start, tab - start));
        start = tab + 1;
    }
}

inline void SetError(std::string* error, std::string message) {
    if (error != nullptr) {
        *error = std::move(message);
    }
}

}  // namespace detail

inline char asciiLower(char ch) noexcept {
    if (ch >= 'A' && ch <= 'Z') {
        return static_cast<char>(ch - 'A' + 'a');
    }
    return ch;
}

inline std::string asciiLower(std::string_view value) {
    std::string result(value);
    for (char& ch : result) {
        ch = asciiLower(ch);
    }
    return result;
}

inline std::string trimAscii(std::string_view value) {
    std::size_t first = 0;
    std::size_t last = value.size();
    while (first < last &&
           detail::IsAsciiWhitespace(static_cast<unsigned char>(value[first]))) {
        ++first;
    }
    while (last > first &&
           detail::IsAsciiWhitespace(static_cast<unsigned char>(value[last - 1]))) {
        --last;
    }
    return std::string(value.substr(first, last - first));
}

inline bool ParseTwoColumnFile(
    const std::string& path,
    std::string_view expectedHeader,
    std::vector<Row>& rows,
    std::string* error = nullptr) {
    rows.clear();
    if (error != nullptr) {
        error->clear();
    }

    std::ifstream input(path, std::ios::binary);
    if (!input.is_open()) {
        detail::SetError(error, "cannot open TSV file: " + path);
        return false;
    }

    std::string content(
        (std::istreambuf_iterator<char>(input)),
        std::istreambuf_iterator<char>());
    if (input.bad()) {
        detail::SetError(error, "failed to read TSV file: " + path);
        return false;
    }

    static constexpr unsigned char kUtf8Bom[] = {0xEF, 0xBB, 0xBF};
    if (content.size() >= 3 &&
        static_cast<unsigned char>(content[0]) == kUtf8Bom[0] &&
        static_cast<unsigned char>(content[1]) == kUtf8Bom[1] &&
        static_cast<unsigned char>(content[2]) == kUtf8Bom[2]) {
        content.erase(0, 3);
    }

    const std::vector<std::string> expectedFields =
        detail::SplitTabs(trimAscii(expectedHeader));
    std::vector<Row> parsed;
    bool sawHeader = false;
    std::size_t lineNumber = 0;
    std::size_t start = 0;

    while (start < content.size()) {
        std::size_t end = content.find('\n', start);
        if (end == std::string::npos) {
            end = content.size();
        }
        const std::string_view line(content.data() + start, end - start);
        ++lineNumber;

        if (!trimAscii(line).empty()) {
            const std::vector<std::string> fields = detail::SplitTabs(line);
            if (!sawHeader) {
                if (fields.size() != 2) {
                    detail::SetError(
                        error,
                        "line " + std::to_string(lineNumber) +
                            ": header must have exactly two columns");
                    return false;
                }

                const std::string first =
                    asciiLower(trimAscii(fields[0]));
                const std::string second =
                    asciiLower(trimAscii(fields[1]));
                bool matches = false;
                if (expectedFields.size() == 2) {
                    matches =
                        first == asciiLower(trimAscii(expectedFields[0])) &&
                        second == asciiLower(trimAscii(expectedFields[1]));
                } else {
                    matches =
                        asciiLower(trimAscii(line)) ==
                        asciiLower(trimAscii(expectedHeader));
                }
                if (!matches) {
                    detail::SetError(
                        error,
                        "line " + std::to_string(lineNumber) +
                            ": header does not match expected header");
                    return false;
                }
                sawHeader = true;
            } else {
                std::string first;
                std::string second;
                if (fields.size() == 2) {
                    first = trimAscii(fields[0]);
                    second = trimAscii(fields[1]);
                }
                if (fields.size() != 2 || first.empty() || second.empty()) {
                    detail::SetError(
                        error,
                        "line " + std::to_string(lineNumber) +
                            ": data row must have exactly two non-empty "
                            "tab-separated columns");
                    return false;
                }
                parsed.push_back(
                    Row{lineNumber, std::move(first), std::move(second)});
            }
        }

        if (end == content.size()) {
            break;
        }
        start = end + 1;
    }

    if (!sawHeader) {
        detail::SetError(error, "missing TSV header");
        return false;
    }

    rows.swap(parsed);
    return true;
}

}  // namespace whyb_tsv