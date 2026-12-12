//
// Created by Saadat Baig, 09.12.2026
//

#include "marshaller.h"

#include <algorithm>
#include <regex>
#include <stdexcept>


namespace CAAS
{

    namespace {

        constexpr std::size_t maxWidth = 4096;

        bool decimalDigits(std::string_view value)
        {
            return std::ranges::all_of(value, [](char c) { return c >= '0' && c <= '9'; });
        }

        bool printableAscii(std::string_view value)
        {
            return std::ranges::all_of(value, [](unsigned char c) { return c >= 32 && c <= 126; });
        }

        std::size_t width(const std::string& token)
        {
            if (token.size() > 1 && token[1] == '(') {
                const auto count = token.substr(2, token.size() - 3);
                if (count.size() > 4) {
                    throw std::invalid_argument("PIC width exceeds 4096");
                }

                return std::stoul(count);
            }

            return token.size();
        }

    }

    std::size_t Picture::size() const
    {
        return digits + scale;
    }

    std::string Picture::empty() const
    {
        return std::string(size(), text ? ' ' : '0');
    }

    Picture parsePicture(const std::string& picture)
    {
        if (picture.empty() || picture.size() > maxWidth + 16) {
            throw std::invalid_argument("Invalid PIC length");
        }

        static const std::regex textPattern(R"(^(X(?:\([1-9][0-9]*\)|X*))$)");
        static const std::regex numberPattern(R"(^(9(?:\([1-9][0-9]*\)|9*))(?:V(9(?:\([1-9][0-9]*\)|9*)))?$)");
        std::smatch match;
        Picture result{};
        if (std::regex_match(picture, match, textPattern)) {
            result = {true, width(match[1].str()), 0};
        } else if (std::regex_match(picture, match, numberPattern)) {
            result = {false, width(match[1].str()), match[2].matched ? width(match[2].str()) : 0};
        } else {
            throw std::invalid_argument("Unsupported PIC: " + picture);
        }

        if (result.size() > maxWidth) {
            throw std::invalid_argument("PIC width exceeds 4096");
        }

        return result;
    }

    std::string Picture::encode(std::string_view value) const
    {
        if (text) {
            if (value.size() > size() || !printableAscii(value)) {
                throw std::invalid_argument("Text is too long or contains non-printable/non-ASCII bytes");
            }

            return std::string(value) + std::string(size() - value.size(), ' ');
        }

        const auto dot = value.find('.');
        auto whole = value.substr(0, dot);
        auto fraction = dot == std::string_view::npos ? std::string_view{} : value.substr(dot + 1);
        if (whole.empty() || !decimalDigits(whole) || !decimalDigits(fraction) || (dot != std::string_view::npos && fraction.empty()) || fraction.size() > scale)
        {
            throw std::invalid_argument("Invalid unsigned decimal or excessive scale");
        }

        const auto first = whole.find_first_not_of('0');
        whole = first == std::string_view::npos ? whole.substr(whole.size() - 1) : whole.substr(first);
        if (whole.size() > digits) {
            throw std::invalid_argument("Decimal exceeds PIC width");
        }

        return std::string(digits - whole.size(), '0') + std::string(whole) + std::string(fraction) + std::string(scale - fraction.size(), '0');
    }

    std::string Picture::decode(std::string_view bytes) const
    {
        if (bytes.size() != size()) {
            throw std::runtime_error("Unexpected COBOL buffer size");
        }

        if (text) {
            if (!printableAscii(bytes)) {
                throw std::runtime_error("COBOL returned non-printable/non-ASCII bytes");
            }

            const auto last = bytes.find_last_not_of(' ');
            return last == std::string_view::npos ? "" : std::string(bytes.substr(0, last + 1));
        }

        if (!decimalDigits(bytes)) {
            throw std::runtime_error("COBOL returned invalid DISPLAY digits");
        }

        const auto whole = bytes.substr(0, digits);
        const auto first = whole.find_first_not_of('0');
        std::string result = first == std::string_view::npos ? "0" : std::string(whole.substr(first));
        if (scale != 0) {
            result += '.';
            result += bytes.substr(digits);
        }

        return result;
    }

}
