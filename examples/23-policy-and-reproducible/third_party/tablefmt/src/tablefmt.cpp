#include <tablefmt/tablefmt.hpp>

#include <algorithm>
#include <cstddef>

namespace tablefmt {

std::string render(const std::vector<std::vector<std::string>> &rows) {
    std::vector<std::size_t> widths;
    for (const auto &row : rows) {
        widths.resize(std::max(widths.size(), row.size()));
        for (std::size_t i = 0; i < row.size(); ++i) {
            widths[i] = std::max(widths[i], row[i].size());
        }
    }
    std::string out;
    for (const auto &row : rows) {
        for (std::size_t i = 0; i < row.size(); ++i) {
            out += i == 0 ? "" : "  ";
            out += row[i];
            if (i + 1 < row.size()) { // no trailing spaces after the last column
                out.append(widths[i] - row[i].size(), ' ');
            }
        }
        out += '\n';
    }
    return out;
}

} // namespace tablefmt
