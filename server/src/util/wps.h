#pragma once

#include <optional>
#include <string>
#include <string_view>

namespace mwt::util {

// WPS exports embedded images as formulas like:
//   =DISPIMG(&quot;ID_XXXXXXXX...&quot;,1)
// We extract the ID_* token so import can map it to actual image bytes.
std::optional<std::string> extract_dispimg_id(std::string_view s);

}  // namespace mwt::util

