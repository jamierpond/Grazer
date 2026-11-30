#pragma once

#include <eacp/UI/UI.h>

#include <cstddef>
#include <string>
#include <string_view>

// The first UTF-8 character boundary at or after `length`.
std::size_t findCharacterStart(std::string_view text, std::size_t length);

// `text` cut to fit `width` in the painter's current font, with "…" after it
// when it was cut. Cuts land between UTF-8 characters.
std::string fitTextToWidth(eacp::UI::Graphics& g, std::string_view text, float width);
