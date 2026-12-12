//
// Created by Ѕаadat Baig, 09.12.2026
//

#pragma once

#include <cstddef>
#include <string>
#include <string_view>


namespace CAAS
{
    struct Picture
    {
        bool text;
        std::size_t digits;
        std::size_t scale;

        [[nodiscard]] std::size_t size() const;
        [[nodiscard]] std::string empty() const;
        [[nodiscard]] std::string encode(std::string_view value) const;
        [[nodiscard]] std::string decode(std::string_view bytes) const;
    };

    [[nodiscard]] Picture parsePicture(const std::string& picture);

}
