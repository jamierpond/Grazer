#include "TextFitting.h"

using namespace eacp;

namespace
{
bool isUtf8ContinuationByte(char c)
{
    return ((unsigned char) c & 0xC0) == 0x80;
}
} // namespace

std::size_t findCharacterStart(std::string_view text, std::size_t length)
{
    while (length < text.size() && isUtf8ContinuationByte(text[length]))
        ++length;

    return length;
}

// Binary search: each measurement shapes the whole prefix, so trying every
// length was quadratic.
std::string fitTextToWidth(UI::Graphics& g, std::string_view text, float width)
{
    if (g.measureText(text) <= width)
        return std::string {text};

    static constexpr auto ellipsis = std::string_view {"…"};
    auto available = width - g.measureText(ellipsis);
    auto fitting = std::size_t {0};
    auto tooLong = text.size();

    while (tooLong - fitting > 1)
    {
        auto halfway = fitting + (tooLong - fitting) / 2;
        auto middle = findCharacterStart(text, halfway);

        // No character starts in [halfway, tooLong): look below halfway.
        if (middle >= tooLong)
        {
            tooLong = halfway;
            continue;
        }

        if (g.measureText(text.substr(0, middle)) <= available)
            fitting = middle;
        else
            tooLong = middle;
    }

    return std::string {text.substr(0, fitting)} + std::string {ellipsis};
}
